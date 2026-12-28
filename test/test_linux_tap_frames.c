#include <sys/types.h>
#include <sys/socket.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "misc.h"
#include "net.h"

int debugmsg_active_verbosity, debugmsg_destinations, control_log_level = -1;
int *debugmsg_current_verbosity;
size_t debugmsg_nr_of_subsystems;
bool single_step, about_to_enter_single_step;

void (debugmsg)(int subsystem, const char *name, int verbosity,
	const char *format, ...)
{
	va_list ap;
	(void)subsystem;
	(void)name;
	(void)verbosity;
	va_start(ap, format);
	vfprintf(stderr, format, ap);
	fputc('\n', stderr);
	va_end(ap);
}

int net_ether_eq(const uint8_t *a, const uint8_t *b)
{
	return memcmp(a, b, 6) == 0;
}

int net_ether_multicast(const uint8_t *a)
{
	return (a[0] & 1) != 0;
}

static struct ethernet_packet_link received;
static unsigned char received_data[1518];
static size_t received_len;

struct ethernet_packet_link *net_allocate_ethernet_packet_link(
	struct net *net, struct nic_data *nic, size_t len)
{
	(void)net;
	(void)nic;
	if (len > sizeof(received_data))
		abort();
	received.data = received_data;
	received_len = len;
	return &received;
}

int main(void)
{
	struct net net = {0};
	struct nic_data nic = {0}, *nics[] = { &nic };
	struct sockaddr_ll addr = {0};
	struct pollfd pfd;
	unsigned char frame[60] = {0}, buf[1518];
	int fd, i;
	ssize_t n;

	if (!net_tap_init(&net, "tapframes"))
		return 1;
	net.n_nics = 1;
	net.nic_data = nics;
	nic.promiscuous_mode = 1;

	fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (fd < 0) {
		perror("socket");
		return 1;
	}
	addr.sll_family = AF_PACKET;
	addr.sll_protocol = htons(ETH_P_ALL);
	addr.sll_ifindex = if_nametoindex("tapframes");
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		perror("bind");
		return 1;
	}
	memset(frame, 0xff, 6);
	frame[6] = 0x02;
	frame[12] = 0x88;
	frame[13] = 0xb5;
	frame[14] = 0x42;

	if (send(fd, frame, sizeof(frame), 0) != sizeof(frame)) {
		perror("send");
		return 1;
	}
	for (i = 0; i < 100 && received_len == 0; i++) {
		net_tap_rx_avail(&net);
		usleep(10000);
	}
	if (received_len != sizeof(frame) ||
	    memcmp(received_data, frame, sizeof(frame)) != 0) {
		fprintf(stderr, "host-to-guest frame mismatch\n");
		return 1;
	}

	frame[14] = 0x43;
	net_tap_tx(&net, &nic, frame, sizeof(frame));
	pfd.fd = fd;
	pfd.events = POLLIN;
	for (i = 0; i < 100; i++) {
		if (poll(&pfd, 1, 100) <= 0)
			continue;
		n = recv(fd, buf, sizeof(buf), 0);
		if (n == sizeof(frame) && memcmp(buf, frame, sizeof(frame)) == 0)
			break;
	}
	if (i == 100) {
		fprintf(stderr, "guest-to-host frame not received\n");
		return 1;
	}
	close(fd);
	close(net.tap_fd);
	free((void *)net.tapdev);
	return 0;
}
