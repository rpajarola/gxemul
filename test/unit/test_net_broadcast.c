/*
 *  Unit tests for IPv4 broadcast handling in src/net/net_ip.c and broadcast
 *  forwarding to local NICs, UDP, and L2TPv3 remote peers in src/net/net.c.
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "misc.h"
#include "net.h"
#include "unit.h"


static void make_udp_bcast(uint8_t *buf, size_t *len_out,
	const uint8_t src_mac[6], const uint8_t src_ip[4],
	const uint8_t dst_ip[4], uint16_t src_port, uint16_t dst_port,
	const uint8_t *payload, size_t payload_len)
{
	static const uint8_t bcast_mac[6] = {
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff
	};
	size_t udp_len = 8 + payload_len;
	size_t ip_len = 20 + udp_len;
	size_t eth_len = 14 + ip_len;

	memset(buf, 0, eth_len);
	memcpy(buf + 0, bcast_mac, 6);
	memcpy(buf + 6, src_mac, 6);
	buf[12] = 0x08;
	buf[13] = 0x00;

	buf[14] = 0x45;
	buf[16] = (uint8_t) (ip_len >> 8);
	buf[17] = (uint8_t) (ip_len & 0xff);
	buf[22] = 0x10;
	buf[23] = 17;
	memcpy(buf + 26, src_ip, 4);
	memcpy(buf + 30, dst_ip, 4);
	net_ip_checksum(buf + 14, 10, 20);

	buf[34] = (uint8_t) (src_port >> 8);
	buf[35] = (uint8_t) (src_port & 0xff);
	buf[36] = (uint8_t) (dst_port >> 8);
	buf[37] = (uint8_t) (dst_port & 0xff);
	buf[38] = (uint8_t) (udp_len >> 8);
	buf[39] = (uint8_t) (udp_len & 0xff);
	if (payload_len > 0)
		memcpy(buf + 42, payload, payload_len);
	net_ip_tcp_checksum(buf + 34, 6, (int) udp_len, buf + 26, buf + 30, 1);

	*len_out = eth_len;
}

static void init_bcast_net(struct net *net, struct nic_data *nic0,
	struct nic_data *nic1)
{
	memset(net, 0, sizeof(*net));
	memset(nic0, 0, sizeof(*nic0));
	memset(nic1, 0, sizeof(*nic1));

	net->gateway = true;
	net->netmask_ipv4_len = 8;
	((uint8_t *) &net->netmask_ipv4)[0] = 10;
	net->gateway_ipv4_addr[0] = 10;
	net->gateway_ipv4_addr[1] = 0;
	net->gateway_ipv4_addr[2] = 0;
	net->gateway_ipv4_addr[3] = 254;
	net->gateway_ethernet_addr[0] = 0x60;
	net->gateway_ethernet_addr[1] = 0x50;
	net->gateway_ethernet_addr[2] = 0x40;
	net->gateway_ethernet_addr[3] = 0x30;
	net->gateway_ethernet_addr[4] = 0x20;
	net->gateway_ethernet_addr[5] = 0x10;

	nic0->net = net;
	nic0->mac_address[0] = 0x08;
	nic0->mac_address[1] = 0x00;
	nic0->mac_address[2] = 0x11;
	nic0->mac_address[5] = 0x01;
	net_add_nic(net, nic0);

	nic1->net = net;
	nic1->mac_address[0] = 0x08;
	nic1->mac_address[1] = 0x00;
	nic1->mac_address[2] = 0x11;
	nic1->mac_address[5] = 0x02;
	net_add_nic(net, nic1);
}

static void cleanup_bcast_net(struct net *net)
{
	for (int i = 0; i < net->n_nics; i++) {
		unsigned char *pkt = NULL;
		int len = 0;
		while (net_ethernet_rx(net, net->nic_data[i], &pkt, &len))
			free(pkt);
	}
	free(net->nic_data);
	net->nic_data = NULL;
	net->n_nics = 0;
}

static int bind_loopback_udp(int *port_out)
{
	struct sockaddr_in sa;
	socklen_t slen = sizeof(sa);
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0)
		return -1;

	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	sa.sin_port = 0;
	if (bind(fd, (struct sockaddr *) &sa, sizeof(sa)) < 0) {
		close(fd);
		return -1;
	}
	if (getsockname(fd, (struct sockaddr *) &sa, &slen) < 0) {
		close(fd);
		return -1;
	}
	*port_out = ntohs(sa.sin_port);
	return fd;
}

/*
 *  Verify that an old-style 4.2BSD all-zeros broadcast (10.0.0.0, e.g.
 *  SunRPC/portmap ypbind) is forwarded to other local NICs and to both
 *  raw UDP and L2TPv3 remote peers, while not generating an error from
 *  the simulated NAT gateway.
 */
static void test_allzeros_broadcast_forwarded_udp_and_l2tp(void)
{
	struct net net;
	struct nic_data nic0, nic1;
	struct remote_net rnet;
	uint8_t src_ip[4] = { 10, 0, 0, 1 };
	uint8_t bcast_zeros[4] = { 10, 0, 0, 0 };
	uint8_t rpc_payload[24] = {
		0x6b, 0x40, 0x0b, 0x77, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x02, 0x00, 0x01, 0x86, 0xa0,
		0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x05
	};
	uint8_t frame[256];
	size_t flen = 0;
	unsigned char *rx = NULL;
	int rxlen = 0;
	int peer_port = 0;
	int peer_fd = bind_loopback_udp(&peer_port);
	CHECK(peer_fd >= 0);
	if (peer_fd < 0)
		return;

	init_bcast_net(&net, &nic0, &nic1);
	memset(&rnet, 0, sizeof(rnet));
	rnet.name = "loopback-peer";
	rnet.ipv4_addr.s_addr = htonl(INADDR_LOOPBACK);
	rnet.portnr = peer_port;
	net.remote_nets = &rnet;

	make_udp_bcast(frame, &flen, nic0.mac_address, src_ip, bcast_zeros,
	    8293, 111, rpc_payload, sizeof(rpc_payload));

	/*  1. Raw UDP remote forwarding + local NIC copy:  */
	net_ethernet_tx(&net, &nic0, frame, (int) flen);

	/*  Other local NIC received the broadcast; sender did not get a reply:  */
	CHECK(net_ethernet_rx(&net, &nic1, &rx, &rxlen));
	CHECK_EQ(rxlen, (int) flen);
	CHECK(memcmp(rx, frame, flen) == 0);
	free(rx);
	CHECK(!net_ethernet_rx(&net, &nic0, &rx, &rxlen));

	/*  UDP remote peer received the raw Ethernet broadcast frame:  */
	{
		unsigned char ubuf[512];
		ssize_t n = recv(peer_fd, ubuf, sizeof(ubuf), MSG_DONTWAIT);
		CHECK_EQ(n, (ssize_t) flen);
		if (n == (ssize_t) flen)
			CHECK(memcmp(ubuf, frame, flen) == 0);
	}

	/*  2. L2TPv3 remote forwarding of the same all-zeros broadcast:  */
	CHECK(net_l2tp_init(&net, 0x12345678U, "01020304", true));
	net_ethernet_tx(&net, &nic0, frame, (int) flen);

	CHECK(net_ethernet_rx(&net, &nic1, &rx, &rxlen));
	free(rx);
	CHECK(!net_ethernet_rx(&net, &nic0, &rx, &rxlen));

	{
		unsigned char lbuf[512];
		ssize_t n = recv(peer_fd, lbuf, sizeof(lbuf), MSG_DONTWAIT);
		CHECK(n > (ssize_t) flen);
		if (n > 0) {
			int dlen = (int) n;
			unsigned char *dec = net_distributed_decode(&net, lbuf,
			    &dlen);
			CHECK(dec != NULL);
			CHECK_EQ(dlen, (int) flen);
			if (dec != NULL && dlen == (int) flen)
				CHECK(memcmp(dec, frame, flen) == 0);
		}
	}

	close(peer_fd);
	cleanup_bcast_net(&net);
}

/*
 *  Verify BOOTP/DHCP broadcast replies work for both old-style all-zeros
 *  (10.0.0.0 and 0.0.0.0) and standard all-ones (255.255.255.255) targets.
 */
static void test_dhcp_on_allzeros_and_allones_broadcast(void)
{
	static const uint8_t targets[3][4] = {
		{ 10, 0, 0, 0 },
		{ 0, 0, 0, 0 },
		{ 255, 255, 255, 255 }
	};
	struct net net;
	struct nic_data nic0, nic1;
	uint8_t src_ip[4] = { 0, 0, 0, 0 };
	uint8_t bootp[300];
	uint8_t frame[512];
	size_t flen = 0;

	init_bcast_net(&net, &nic0, &nic1);
	memset(bootp, 0, sizeof(bootp));
	bootp[0] = 1;		/*  BOOTREQUEST  */
	bootp[1] = 1;		/*  Ethernet  */
	bootp[2] = 6;		/*  hlen  */
	memcpy(bootp + 28, nic0.mac_address, 6);

	for (int i = 0; i < 3; i++) {
		unsigned char *rx = NULL;
		int rxlen = 0;

		make_udp_bcast(frame, &flen, nic0.mac_address, src_ip,
		    targets[i], 68, 67, bootp, sizeof(bootp));
		net_ethernet_tx(&net, &nic0, frame, (int) flen);

		/*  Gateway replied with BOOTREPLY (op=2) on nic0:  */
		CHECK(net_ethernet_rx(&net, &nic0, &rx, &rxlen));
		if (rx != NULL) {
			CHECK(rxlen >= 300);
			CHECK_EQ(rx[42], 2);	/*  BOOTREPLY  */
			free(rx);
		}
		/*  Drain nic1's broadcast copy:  */
		if (net_ethernet_rx(&net, &nic1, &rx, &rxlen))
			free(rx);
	}

	cleanup_bcast_net(&net);
}

int main(void)
{
	debugmsg_init();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);

	test_allzeros_broadcast_forwarded_udp_and_l2tp();
	test_dhcp_on_allzeros_and_allones_broadcast();

	return unit_result();
}
