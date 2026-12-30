/*
 *  Unit tests for built-in read-only TFTP server (RFC 1350) and BOOTP
 *  siaddr / bootfile replies in src/net/net_tftp.c and src/net/net_ip.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "net.h"
#include "unit.h"


static void make_udp_frame(uint8_t *buf, size_t *len_out,
	const uint8_t src_mac[6], const uint8_t dst_mac[6],
	const uint8_t src_ip[4], const uint8_t dst_ip[4],
	uint16_t src_port, uint16_t dst_port,
	const uint8_t *payload, size_t payload_len)
{
	size_t udp_len = 8 + payload_len;
	size_t ip_len = 20 + udp_len;
	size_t eth_len = 14 + ip_len;

	memset(buf, 0, eth_len);
	memcpy(buf + 0, dst_mac, 6);
	memcpy(buf + 6, src_mac, 6);
	buf[12] = 0x08;
	buf[13] = 0x00;

	buf[14] = 0x45;
	buf[16] = (uint8_t) (ip_len >> 8);
	buf[17] = (uint8_t) (ip_len & 0xff);
	buf[22] = 0x40;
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
	memcpy(buf + 42, payload, payload_len);
	net_ip_tcp_checksum(buf + 34, 6, (int) udp_len, buf + 26, buf + 30, 1);

	*len_out = eth_len;
}

static size_t build_rrq(uint8_t *out, uint16_t opcode, const char *name,
	const char *mode)
{
	size_t nlen = strlen(name) + 1;
	size_t mlen = strlen(mode) + 1;

	out[0] = (uint8_t) (opcode >> 8);
	out[1] = (uint8_t) (opcode & 0xff);
	memcpy(out + 2, name, nlen);
	memcpy(out + 2 + nlen, mode, mlen);
	return 2 + nlen + mlen;
}

static void init_test_net(struct net *net, struct nic_data *nic)
{
	memset(net, 0, sizeof(*net));
	memset(nic, 0, sizeof(*nic));

	net->gateway = true;
	net->netmask_ipv4_len = 8;
	((uint8_t *) &net->netmask_ipv4)[0] = 10;
	net->gateway_ipv4_addr[0] = 10;
	net->gateway_ipv4_addr[1] = 0;
	net->gateway_ipv4_addr[2] = 0;
	net->gateway_ipv4_addr[3] = 254;
	net->gateway_ethernet_addr[0] = 0x10;
	net->gateway_ethernet_addr[5] = 0xfe;

	nic->net = net;
	nic->mac_address[0] = 0x00;
	nic->mac_address[1] = 0x00;
	nic->mac_address[2] = 0xa7;
	nic->mac_address[3] = 0x19;
	nic->mac_address[4] = 0x00;
	nic->mac_address[5] = 0x01;
	net_add_nic(net, nic);
}

static void cleanup_test_net(struct net *net)
{
	unsigned char *pkt = NULL;
	int len = 0;

	while (net_ethernet_rx(net, net->nic_data[0], &pkt, &len))
		free(pkt);
	net_tftp_cleanup(net);
	free(net->nic_data);
	net->nic_data = NULL;
	net->n_nics = 0;
}

static void test_tftp_dir_and_exact_512_boundary(void)
{
	char tmpl[] = "/tmp/gxemul_tftp_test_XXXXXX";
	char *dir = mkdtemp(tmpl);
	char fpath[256];
	uint8_t expected[1024];
	uint8_t received[1024];
	FILE *fp;
	struct net net;
	struct nic_data nic;
	uint8_t client_ip[4] = { 10, 0, 0, 1 };
	uint8_t frame[1600], payload[128];
	size_t flen, plen;
	unsigned char *rx = NULL;
	int rxlen = 0;
	uint16_t srv_port;
	int i;

	CHECK(dir != NULL);
	if (dir == NULL)
		return;

	for (i = 0; i < (int) sizeof(expected); i++)
		expected[i] = (uint8_t) ((i * 73 + 19) & 0xff);

	snprintf(fpath, sizeof(fpath), "%s/exact1k.bin", dir);
	fp = fopen(fpath, "wb");
	CHECK(fp != NULL);
	if (fp != NULL) {
		fwrite(expected, 1, sizeof(expected), fp);
		fclose(fp);
	}

	init_test_net(&net, &nic);
	CHECK(net_tftp_set_root(&net, dir, "exact1k.bin"));
	CHECK(net.tftp_bootfile != NULL &&
	    strcmp(net.tftp_bootfile, "exact1k.bin") == 0);

	/*  1. RRQ for exact 1024-byte file (must send block 1=512, 2=512, 3=0):  */
	plen = build_rrq(payload, 1, "/exact1k.bin", "octet");
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2000, 69, payload, plen);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));

	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ(rxlen, 42 + 4 + 512);
	srv_port = (uint16_t) ((rx[34] << 8) | rx[35]);
	CHECK(srv_port >= 49152);
	CHECK_EQ((rx[42] << 8) | rx[43], 3);	/*  DATA  */
	CHECK_EQ((rx[44] << 8) | rx[45], 1);	/*  block 1  */
	memcpy(received, rx + 46, 512);
	free(rx);

	/*  2. ACK block 1 -> expect block 2 (512 bytes):  */
	payload[0] = 0; payload[1] = 4; payload[2] = 0; payload[3] = 1;
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2000, srv_port, payload, 4);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));

	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ(rxlen, 42 + 4 + 512);
	CHECK_EQ((rx[44] << 8) | rx[45], 2);	/*  block 2  */
	memcpy(received + 512, rx + 46, 512);
	free(rx);

	/*  3. Duplicate ACK block 1 -> expect retransmit of block 2:  */
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2000, srv_port, payload, 4);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ(rxlen, 42 + 4 + 512);
	CHECK_EQ((rx[44] << 8) | rx[45], 2);
	free(rx);

	/*  4. ACK block 2 -> expect trailing 0-byte block 3 (EOF):  */
	payload[3] = 2;
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2000, srv_port, payload, 4);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ(rxlen, 42 + 4);
	CHECK_EQ((rx[44] << 8) | rx[45], 3);
	free(rx);

	/*  5. ACK block 3 -> session closes cleanly, no extra packet:  */
	payload[3] = 3;
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2000, srv_port, payload, 4);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(!net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK(memcmp(expected, received, sizeof(expected)) == 0);

	/*  6. Missing file -> ERROR 1 (File not found):  */
	plen = build_rrq(payload, 1, "does_not_exist", "octet");
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2001, 69, payload, plen);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ((rx[42] << 8) | rx[43], 5);	/*  ERROR  */
	CHECK_EQ((rx[44] << 8) | rx[45], 1);	/*  Not found  */
	free(rx);

	/*  7. Path traversal ("../etc/passwd") -> rejected with ERROR 1:  */
	plen = build_rrq(payload, 1, "../etc/passwd", "octet");
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2002, 69, payload, plen);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ((rx[42] << 8) | rx[43], 5);
	CHECK_EQ((rx[44] << 8) | rx[45], 1);
	free(rx);

	/*  8. WRQ -> read-only server returns ERROR 2 (Access violation):  */
	plen = build_rrq(payload, 2, "upload.bin", "octet");
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2003, 69, payload, plen);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ((rx[42] << 8) | rx[43], 5);
	CHECK_EQ((rx[44] << 8) | rx[45], 2);	/*  Access violation  */
	free(rx);

	/*  9. Single-file root mode + BOOTP siaddr & bootfile check:  */
	CHECK(net_tftp_set_root(&net, fpath, NULL));
	CHECK(net.tftp_root_is_file);
	CHECK(net.tftp_bootfile != NULL &&
	    strcmp(net.tftp_bootfile, "exact1k.bin") == 0);

	/*  Requesting another name in single-file mode returns ERROR 1:  */
	plen = build_rrq(payload, 1, "other.bin", "octet");
	make_udp_frame(frame, &flen, nic.mac_address, net.gateway_ethernet_addr,
	    client_ip, net.gateway_ipv4_addr, 2004, 69, payload, plen);
	CHECK(net_tftp_handle_udp(&net, &nic, frame, (int) flen));
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK_EQ((rx[42] << 8) | rx[43], 5);
	CHECK_EQ((rx[44] << 8) | rx[45], 1);
	free(rx);

	/*  BOOTP broadcast reply sets siaddr=10.0.0.254 and file="exact1k.bin":  */
	uint8_t bootp[300];
	uint8_t bcast_mac[6] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	uint8_t zero_ip[4] = { 0, 0, 0, 0 };
	uint8_t bcast_ip[4] = { 255, 255, 255, 255 };
	memset(bootp, 0, sizeof(bootp));
	bootp[0] = 1;		/*  BOOTREQUEST  */
	bootp[1] = 1;		/*  Ethernet  */
	bootp[2] = 6;		/*  hlen  */
	memcpy(bootp + 28, nic.mac_address, 6);
	make_udp_frame(frame, &flen, nic.mac_address, bcast_mac,
	    zero_ip, bcast_ip, 68, 67, bootp, sizeof(bootp));
	net_ip_broadcast(&net, &nic, frame, (int) flen);
	CHECK(net_ethernet_rx(&net, &nic, &rx, &rxlen));
	CHECK(rxlen >= 300);
	CHECK_EQ(rx[42], 2);	/*  BOOTREPLY  */
	CHECK_EQ(rx[58], 10); CHECK_EQ(rx[59], 0);
	CHECK_EQ(rx[60], 0);  CHECK_EQ(rx[61], 1);	/*  yiaddr 10.0.0.1  */
	CHECK_EQ(rx[62], 10); CHECK_EQ(rx[63], 0);
	CHECK_EQ(rx[64], 0);  CHECK_EQ(rx[65], 254);	/*  siaddr 10.0.0.254  */
	CHECK(strcmp((const char *) (rx + 150), "exact1k.bin") == 0);
	free(rx);

	cleanup_test_net(&net);
	unlink(fpath);
	rmdir(dir);
}

int main(void)
{
	test_tftp_dir_and_exact_512_boundary();
	return unit_result();
}
