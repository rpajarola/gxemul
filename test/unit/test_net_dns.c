/*
 *  Unit test of the DNS answers that the NAT makes up (net_dns_synth_ptr() and
 *  net_dns_synth_a() in src/net/net_ip.c): a reverse lookup without an answer
 *  gives the name ip-a-b-c-d.nat, and a lookup of that name gives a.b.c.d.
 *
 *  Replies are sent through a real socket, from a "nameserver" on this host.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "emul.h"
#include "misc.h"
#include "net.h"
#include "settings.h"

#include "unit.h"

#define	TYPE_A		1
#define	TYPE_PTR	12
#define	NXDOMAIN	3

/*  Ethernet, IP, and UDP headers:  */
#define	HEADERS		(14 + 20 + 8)

extern struct settings *global_settings;

static struct net *net;
static struct nic_data nic;
static int nameserver;
static struct sockaddr_in nat_addr;


/*
 *  Makes a DNS reply without an answer, but with some bytes of an authority
 *  section. name has a length byte before each label. Returns its length.
 */
static int make_reply(unsigned char *buf, const char *name, int type, int rcode)
{
	static const unsigned char header[12] = { 0x12, 0x34, 0x81, 0x80, 0, 1,
	    0, 0, 0, 1, 0, 0 };
	int n = strlen(name) + 1;

	memcpy(buf, header, 12);
	buf[3] |= rcode;
	memcpy(buf + 12, name, n);
	buf[12 + n] = 0;
	buf[13 + n] = type;
	buf[14 + n] = 0;
	buf[15 + n] = 1;
	memset(buf + 16 + n, 0xaa, 30);
	return 16 + n + 30;
}


/*  Sends a reply through the NAT, and returns the length of what the guest
    gets.  */
static int relay(const unsigned char *buf, int len, unsigned char *result)
{
	unsigned char *packet;
	int packet_len = 0;
	struct pollfd pfd;

	if (sendto(nameserver, buf, len, 0, (struct sockaddr *) &nat_addr,
	    sizeof(nat_addr)) != len) {
		CHECK(!"sendto failed");
		return 0;
	}

	/*  On some hosts (macOS) the datagram can be read from the loopback
	    interface only a moment after sendto() returns:  */
	pfd.fd = net->udp_connections[0].socket;
	pfd.events = POLLIN;
	pfd.revents = 0;
	if (poll(&pfd, 1, 1000) != 1) {
		CHECK(!"the datagram did not come");
		return 0;
	}

	net_udp_rx_avail(net, &nic);
	if (!net_ethernet_rx(net, &nic, &packet, &packet_len)) {
		CHECK(!"no packet for the guest");
		return 0;
	}
	CHECK(packet_len >= HEADERS);
	CHECK_EQ(packet[38] << 8 | packet[39], packet_len - 34);
	memcpy(result, packet + HEADERS, packet_len - HEADERS);
	free(packet);
	return packet_len - HEADERS;
}


/*  The reply is changed to one with this answer:  */
static void check_answer(const char *name, int type, int rcode,
	const char *rdata, int rdata_len)
{
	unsigned char buf[600], result[2000];
	unsigned char answer[12] = { 0xc0, 0x0c, 0, type, 0, 1, 0, 0, 0, 60,
	    0, rdata_len };
	int question_end = 12 + strlen(name) + 1 + 4, failed = unit_n_failed;
	int len = make_reply(buf, name, type, rcode);

	len = relay(buf, len, result);
	CHECK_EQ(len, question_end + 12 + rdata_len);
	CHECK_EQ(result[0] << 8 | result[1], 0x1234);	/*  the ID  */
	CHECK_EQ(result[2] << 8 | result[3], 0x8180);	/*  no error  */
	CHECK_EQ(result[4] << 8 | result[5], 1);	/*  questions  */
	CHECK_EQ(result[6] << 8 | result[7], 1);	/*  answers  */
	CHECK_EQ(result[8] << 8 | result[9], 0);
	CHECK_EQ(result[10] << 8 | result[11], 0);
	CHECK(memcmp(result + 12, buf + 12, question_end - 12) == 0);
	CHECK(memcmp(result + question_end, answer, 12) == 0);
	CHECK(memcmp(result + question_end + 12, rdata, rdata_len) == 0);

	if (unit_n_failed != failed)
		printf("    ^ %s, type %i, rcode %i\n", name, type, rcode);
}


/*  The reply isn't changed:  */
static void check_same(const unsigned char *buf, int len, const char *what)
{
	unsigned char result[2000];
	int failed = unit_n_failed;

	CHECK_EQ(relay(buf, len, result), len);
	CHECK(memcmp(buf, result, len) == 0);
	if (unit_n_failed != failed)
		printf("    ^ %s\n", what);
}


static void check_name_same(const char *name, int type, int rcode)
{
	unsigned char buf[600];

	check_same(buf, make_reply(buf, name, type, rcode), name);
}


static void test_answers(void)
{
	int rcode;

	for (rcode = 0; rcode <= NXDOMAIN; rcode += NXDOMAIN) {
		check_answer("\00214\00210\0010\00210\007in-addr\004arpa",
		    TYPE_PTR, rcode, "\015ip-10-0-10-14\003nat", 19);
		check_answer("\015ip-10-0-10-14\003nat", TYPE_A, rcode,
		    "\012\000\012\016", 4);
	}

	/*  The shortest and the longest, and upper case:  */
	check_answer("\012ip-0-0-0-0\003nat", TYPE_A, 0, "\0\0\0\0", 4);
	check_answer("\022ip-255-255-255-255\003nat", TYPE_A, 0,
	    "\377\377\377\377", 4);
	check_answer("\012IP-1-2-3-4\003NAT", TYPE_A, 0, "\1\2\3\4", 4);
}


static void test_other_names(void)
{
	static const char *names[] = {
		"\003www\007example\003org",
		"\012ip-1-2-3-4\007example",
		"\012ip-1-2-3-4\003nat\003org",
		"\012ip-1-2-3-4",
		"\012ix-1-2-3-4\003nat",
		"\011ip-1-2-34\003nat",		/*  three numbers  */
		"\012ip-11-2-34\003nat",
		"\014ip-1-2-3-4-5\003nat",	/*  five  */
		"\014ip-1-2-3-256\003nat",
		"\012ip-1-2-3-x\003nat",
		"\013ip-1-2--3-4\003nat",
		"\013ip--1-2-3-4\003nat",
		"\013ip-1-2-3-4-\003nat",
		"\023ip-0255-255-255-255\003nat",
		"" };
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		check_name_same(names[i], TYPE_A, NXDOMAIN);

	/*  Other types, and errors:  */
	check_name_same("\012ip-1-2-3-4\003nat", 28, 0);
	check_name_same("\012ip-1-2-3-4\003nat", TYPE_PTR, 0);
	check_name_same("\012ip-1-2-3-4\003nat", TYPE_A, 2);
}


static void test_other_messages(void)
{
	unsigned char buf[600], copy[600];
	int len = make_reply(buf, "\012ip-1-2-3-4\003nat", TYPE_A, 0), i;

	/*  Cut off anywhere up to the end of the question (the last byte of
	    which is number 12 + 16 + 4):  */
	for (i = 1; i < 12 + 16 + 4; i++)
		check_same(buf, i, "a short message");

	memcpy(copy, buf, len);
	copy[2] &= ~0x80;
	check_same(copy, len, "a query");

	memcpy(copy, buf, len);
	copy[7] = 1;
	check_same(copy, len, "a reply that has an answer");

	memcpy(copy, buf, len);
	copy[5] = 2;
	check_same(copy, len, "a reply to two questions");

	/*  Another server than the host's nameserver:  */
	net->udp_connections[0].fake_ns = 0;
	check_same(buf, len, "not from the nameserver");
	net->udp_connections[0].fake_ns = 1;
}


int main(void)
{
	static char network[] = "10.0.0.0";
	struct sockaddr_in sin;
	socklen_t len = sizeof(nat_addr);
	struct udp_connection *con;
	int s;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);

	net = net_init(emul_new(NULL), NET_INIT_FLAG_GATEWAY, NULL, network, 8,
	    NULL, NULL, 0, 0, "");
	if (net == NULL) {
		CHECK(!"net_init failed");
		return unit_result();
	}
	net_add_nic(net, &nic);

	/*  A connection of the guest, from its port 1234:  */
	nameserver = socket(AF_INET, SOCK_DGRAM, 0);
	s = socket(AF_INET, SOCK_DGRAM, 0);
	memset(&sin, 0, sizeof(sin));
	sin.sin_family = AF_INET;
	sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	if (nameserver < 0 || s < 0 ||
	    bind(s, (struct sockaddr *) &sin, sizeof(sin)) != 0 ||
	    getsockname(s, (struct sockaddr *) &nat_addr, &len) != 0) {
		CHECK(!"no socket");
		return unit_result();
	}
	socket_set_nonblocking(s);
	con = &net->udp_connections[0];
	con->in_use = 1;
	con->socket = s;
	con->fake_ns = 1;
	con->inside_udp_port = 1234;

	test_answers();
	test_other_names();
	test_other_messages();

	return unit_result();
}
