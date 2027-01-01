/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *
 *  Unit test of broken packets from the guest, and of harmless network errors:
 *  the emulator must ignore them, and not read or write outside of the packet.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "misc.h"
#include "net.h"
#include "unit.h"

extern bool emul_executing;

static struct net net;
static struct nic_data nic;

static const unsigned char gw_mac[6] = { 0x60, 0x50, 0x40, 0x30, 0x20, 0x10 };
static const unsigned char gw_ip[4] = { 10, 0, 0, 254 };
static const unsigned char my_mac[6] = { 8, 0, 0x2b, 1, 2, 3 };
static const unsigned char my_ip[4] = { 10, 0, 0, 1 };


/*
 *  Sends the first len bytes of a packet, in a buffer of exactly that size
 *  (for the address sanitizer). Returns the answer's length, and the answer
 *  itself in reply, or 0 if there was none.
 */
static int transmit(const unsigned char *packet, int len, unsigned char *reply,
	size_t size)
{
	unsigned char *copy = (unsigned char *) malloc(len), *rx = NULL;
	int rxlen = 0;

	memcpy(copy, packet, len);
	fatal_error_dropped = false;
	net_ethernet_tx(&net, &nic, copy, len);
	CHECK(!fatal_error_dropped);
	free(copy);

	if (!net_ethernet_rx(&net, &nic, &rx, &rxlen))
		return 0;
	CHECK((size_t) rxlen <= size);
	memcpy(reply, rx, (size_t) rxlen < size? (size_t) rxlen : size);
	free(rx);
	return rxlen;
}

/*
 *  Likewise, but what would follow the len bytes is there, in the same buffer.
 *  Without the address sanitizer, this shows that it is used.
 */
static int transmit_part(unsigned char *packet, int len)
{
	unsigned char *rx = NULL;
	int rxlen = 0;

	fatal_error_dropped = false;
	net_ethernet_tx(&net, &nic, packet, len);
	CHECK(!fatal_error_dropped);

	if (!net_ethernet_rx(&net, &nic, &rx, &rxlen))
		return 0;
	free(rx);
	return rxlen;
}


static void test_arp(bool reverse)
{
	static const unsigned char arp[8] = { 0, 1, 8, 0, 6, 4, 0, 1 };
	unsigned char p[1500], r[1500];
	static const int lens[] = { 42, 60, 74, 75, 200, 1500 };
	int i;

	/*  A request, with other data as the padding:  */
	memset(p, 0xee, sizeof(p));
	memset(p, 0xff, 6);
	memcpy(p + 6, my_mac, 6);
	p[12] = reverse? 0x80 : 0x08; p[13] = reverse? 0x35 : 0x06;
	memcpy(p + 14, arp, 8);
	p[21] = reverse? 3 : 1;
	memcpy(p + 22, my_mac, 6);
	memcpy(p + 28, my_ip, 4);
	memcpy(p + 32, my_mac, 6);
	memcpy(p + 38, gw_ip, 4);

	for (i = 0; i < (int) (sizeof(lens) / sizeof(lens[0])); i++) {
		CHECK_EQ(transmit(p, lens[i], r, sizeof(r)), 74);
		CHECK(memcmp(r, my_mac, 6) == 0);
		CHECK(memcmp(r + 6, gw_mac, 6) == 0);
		CHECK_EQ(r[21], reverse? 4 : 2);
		CHECK(memcmp(r + 22, gw_mac, 6) == 0);
		CHECK(memcmp(r + 28, gw_ip, 4) == 0);
		CHECK(memcmp(r + 32, my_mac, 6) == 0);
		CHECK(memcmp(r + 38, my_ip, 4) == 0);
		/*  The padding isn't copied:  */
		CHECK_EQ(r[42], 0);
		CHECK_EQ(r[73], 0);
	}

	for (i = 20; i < 42; i++) {
		CHECK_EQ(transmit(p, i, r, sizeof(r)), 0);
		CHECK_EQ(transmit_part(p, i), 0);
	}
}


/*  An IP packet to the gateway, with data_len bytes after the IP header:  */
static int make_ip(unsigned char *p, int protocol, int data_len)
{
	memset(p, 0, 34);
	memcpy(p, gw_mac, 6);
	memcpy(p + 6, my_mac, 6);
	p[12] = 0x08;
	p[14] = 0x45;
	p[16] = (20 + data_len) >> 8;
	p[17] = 20 + data_len;
	p[22] = 64;
	p[23] = protocol;
	memcpy(p + 26, my_ip, 4);
	memcpy(p + 30, gw_ip, 4);
	net_ip_checksum(p + 14, 10, 20);
	return 34 + data_len;
}

static void test_ip(void)
{
	unsigned char p[200], r[200];
	int i, len;

	memset(p, 0, sizeof(p));
	p[34] = 8;		/*  ICMP echo request  */

	/*  Packets without all of the IP header or the ICMP header:  */
	for (i = 20; i < 42; i++) {
		make_ip(p, 1, i < 34? 30 : i - 34);
		CHECK_EQ(transmit(p, i, r, sizeof(r)), 0);
		CHECK_EQ(transmit_part(p, i), 0);
	}

	/*  The total length in the IP header is too short:  */
	for (i = 0; i < 28; i++) {
		make_ip(p, 1, 30);
		p[16] = 0;
		p[17] = i;
		CHECK_EQ(transmit(p, 64, r, sizeof(r)), 0);
	}

	/*  Normal ones, also with an odd length. (The sum over a packet with
	    its checksum is 0xffff, so that the checksum of that is 0.)  */
	for (i = 8; i < 70; i++) {
		memset(p + 42, 0xa5, sizeof(p) - 42);
		len = make_ip(p, 1, i);
		memset(r, 0, sizeof(r));
		CHECK_EQ(transmit(p, len, r, sizeof(r)), len);
		CHECK_EQ(r[34], 0);
		p[0] = r[36]; p[1] = r[37];
		r[len] = 0;
		net_ip_checksum(r + 34, 2, (i + 1) & ~1);
		CHECK_EQ(r[36], p[0]);
		CHECK_EQ(r[37], p[1]);
	}
}


static int connections(void)
{
	int i, n = 0;

	for (i = 0; i < MAX_TCP_CONNECTIONS; i++)
		n += net.tcp_connections[i].in_use;
	for (i = 0; i < MAX_UDP_CONNECTIONS; i++)
		n += net.udp_connections[i].in_use;
	return n;
}

static void test_tcp_udp(void)
{
	unsigned char p[200], r[200];
	int i, len;

	/*  A SYN, with an impossible length of the TCP header:  */
	for (i = 0; i < 16; i++) {
		if (i == 5)
			continue;
		memset(p, 0, sizeof(p));
		p[34] = 4;
		p[37] = 9;
		p[46] = i << 4;
		p[47] = 2;
		len = make_ip(p, 6, 20);
		net_ip_tcp_checksum(p + 34, 16, 20, p + 26, p + 30, 0);
		CHECK_EQ(transmit(p, len, r, sizeof(r)), 0);
		CHECK_EQ(connections(), 0);
	}

	/*  Less than a TCP or UDP header:  */
	for (i = 0; i < 20; i++) {
		memset(p, 0, sizeof(p));
		p[34] = 4;
		p[37] = 9;
		len = make_ip(p, 6, i);
		CHECK_EQ(transmit(p, len, r, sizeof(r)), 0);
		CHECK_EQ(connections(), 0);
		if (i >= 8)
			continue;
		len = make_ip(p, 17, i);
		CHECK_EQ(transmit(p, len, r, sizeof(r)), 0);
		CHECK_EQ(connections(), 0);
	}
}


/*
 *  Errors of the host's network: a broadcast isn't allowed without
 *  SO_BROADCAST, for example.
 */
static void test_send_udp(void)
{
	unsigned char data[20] = { 0 };
	struct in_addr a;

	a.s_addr = htonl(INADDR_BROADCAST);
	fatal_error_dropped = false;
	send_udp(&a, 9, data, sizeof(data));
	CHECK(!fatal_error_dropped);

	net_debugaddr(data, 12345);
	CHECK(!fatal_error_dropped);
}


int main(void)
{
	debugmsg_init();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);

	/*  A fatal error is then a stop, instead of an exit:  */
	emul_executing = true;

	net.gateway = true;
	net.netmask_ipv4_len = 8;
	((unsigned char *) &net.netmask_ipv4)[0] = 10;
	memcpy(net.gateway_ipv4_addr, gw_ip, 4);
	memcpy(net.gateway_ethernet_addr, gw_mac, 6);
	memcpy(nic.mac_address, my_mac, 6);
	net_add_nic(&net, &nic);

	test_arp(false);
	test_arp(true);
	test_ip();
	test_tcp_udp();
	test_send_udp();

	return unit_result();
}
