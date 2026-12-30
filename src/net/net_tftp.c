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
 *  Built-in read-only TFTP server (RFC 1350, UDP port 69) on the simulated
 *  NAT gateway.  Supports serving either a host directory (rejecting path
 *  traversal and symlink escapes) or a single regular file.
 */

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "misc.h"
#include "net.h"

#define	TFTP_OP_RRQ		1
#define	TFTP_OP_WRQ		2
#define	TFTP_OP_DATA		3
#define	TFTP_OP_ACK		4
#define	TFTP_OP_ERROR		5

#define	TFTP_ERR_NOT_FOUND	1
#define	TFTP_ERR_ACCESS		2
#define	TFTP_ERR_ILLEGAL_OP	4

#define	TFTP_PORT_BASE		49152
#define	TFTP_PORT_MASK		0x3fff


static void tftp_session_close(struct tftp_session *s)
{
	if (s->fp != NULL) {
		fclose(s->fp);
		s->fp = NULL;
	}
	s->in_use = 0;
}

void net_tftp_cleanup(struct net *net)
{
	int i;

	if (net == NULL)
		return;
	for (i = 0; i < MAX_TFTP_SESSIONS; i++)
		tftp_session_close(&net->tftp_sessions[i]);
	free(net->tftp_root);
	net->tftp_root = NULL;
	net->tftp_root_is_file = false;
	free(net->tftp_bootfile);
	net->tftp_bootfile = NULL;
}

static const char *path_basename(const char *path)
{
	const char *slash = strrchr(path, '/');
	return slash != NULL ? slash + 1 : path;
}

bool net_tftp_set_root(struct net *net, const char *path, const char *bootfile)
{
	struct stat st;

	if (net == NULL || path == NULL || path[0] == '\0')
		return false;

	if (stat(path, &st) != 0 ||
	    (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) {
		debugmsg(SUBSYS_NET, "tftp", VERBOSITY_ERROR,
		    "tftp root '%s' is not a readable file or directory", path);
		return false;
	}

	net_tftp_cleanup(net);
	CHECK_ALLOCATION(net->tftp_root = strdup(path));
	net->tftp_root_is_file = S_ISREG(st.st_mode);
	net->tftp_next_port = TFTP_PORT_BASE;

	if (bootfile != NULL && bootfile[0] != '\0') {
		CHECK_ALLOCATION(net->tftp_bootfile = strdup(bootfile));
	} else if (net->tftp_root_is_file) {
		const char *base = path_basename(path);
		if (base[0] != '\0')
			CHECK_ALLOCATION(net->tftp_bootfile = strdup(base));
	}

	debugmsg(SUBSYS_NET, "tftp", VERBOSITY_INFO,
	    "TFTP root: %s (%s%s%s)", net->tftp_root,
	    net->tftp_root_is_file ? "file" : "dir",
	    net->tftp_bootfile != NULL ? ", bootfile=" : "",
	    net->tftp_bootfile != NULL ? net->tftp_bootfile : "");
	return true;
}

static void tftp_send_udp(struct net *net, struct nic_data *nic,
	const unsigned char client_eth[6], const unsigned char client_ip[4],
	uint16_t src_port, uint16_t dst_port,
	const uint8_t *payload, size_t payload_len)
{
	size_t udp_len = 8 + payload_len;
	size_t ip_len = 20 + udp_len;
	size_t eth_len = 14 + ip_len;
	struct ethernet_packet_link *lp;
	uint16_t ip_id = (uint16_t) (++net->timestamp & 0xffff);

	lp = net_allocate_ethernet_packet_link(net, nic, eth_len);
	memset(lp->data, 0, eth_len);

	/*  Ethernet header:  */
	memcpy(lp->data + 0, client_eth, 6);
	memcpy(lp->data + 6, net->gateway_ethernet_addr, 6);
	lp->data[12] = 0x08;
	lp->data[13] = 0x00;

	/*  IPv4 header:  */
	lp->data[14] = 0x45;
	lp->data[15] = 0x00;
	lp->data[16] = (uint8_t) (ip_len >> 8);
	lp->data[17] = (uint8_t) (ip_len & 0xff);
	lp->data[18] = (uint8_t) (ip_id >> 8);
	lp->data[19] = (uint8_t) (ip_id & 0xff);
	lp->data[20] = 0x00;
	lp->data[21] = 0x00;
	lp->data[22] = 0x40;
	lp->data[23] = 17;	/*  UDP  */
	memcpy(lp->data + 26, net->gateway_ipv4_addr, 4);
	memcpy(lp->data + 30, client_ip, 4);
	net_ip_checksum(lp->data + 14, 10, 20);

	/*  UDP header:  */
	lp->data[34] = (uint8_t) (src_port >> 8);
	lp->data[35] = (uint8_t) (src_port & 0xff);
	lp->data[36] = (uint8_t) (dst_port >> 8);
	lp->data[37] = (uint8_t) (dst_port & 0xff);
	lp->data[38] = (uint8_t) (udp_len >> 8);
	lp->data[39] = (uint8_t) (udp_len & 0xff);
	memcpy(lp->data + 42, payload, payload_len);
	net_ip_tcp_checksum(lp->data + 34, 6, (int) udp_len,
	    lp->data + 26, lp->data + 30, 1);
}

static void tftp_send_error(struct net *net, struct nic_data *nic,
	const unsigned char client_eth[6], const unsigned char client_ip[4],
	uint16_t src_port, uint16_t dst_port,
	uint16_t errcode, const char *msg)
{
	uint8_t pkt[128];
	size_t msglen = strlen(msg);

	if (msglen > sizeof(pkt) - 5)
		msglen = sizeof(pkt) - 5;
	pkt[0] = 0;
	pkt[1] = TFTP_OP_ERROR;
	pkt[2] = (uint8_t) (errcode >> 8);
	pkt[3] = (uint8_t) (errcode & 0xff);
	memcpy(pkt + 4, msg, msglen);
	pkt[4 + msglen] = '\0';

	tftp_send_udp(net, nic, client_eth, client_ip, src_port, dst_port,
	    pkt, 4 + msglen + 1);
}

static void tftp_send_data(struct net *net, struct nic_data *nic,
	const struct tftp_session *s)
{
	uint8_t pkt[4 + TFTP_BLOCK_SIZE];

	pkt[0] = 0;
	pkt[1] = TFTP_OP_DATA;
	pkt[2] = (uint8_t) (s->block_num >> 8);
	pkt[3] = (uint8_t) (s->block_num & 0xff);
	if (s->last_data_len > 0)
		memcpy(pkt + 4, s->last_data, s->last_data_len);

	tftp_send_udp(net, nic, s->client_eth, s->client_ip,
	    s->server_port, s->client_port, pkt, 4 + s->last_data_len);
}

static bool tftp_validate_relpath(const char *name, const char **clean_out)
{
	const char *p = name;

	if (p == NULL)
		return false;
	while (*p == '/')
		p++;
	if (*p == '\0')
		return false;

	/*  Reject backslashes, control chars, and any ".." path component:  */
	for (const char *q = p; *q != '\0'; q++) {
		unsigned char ch = (unsigned char) *q;
		if (ch < 0x20 || ch == '\\')
			return false;
		if (q[0] == '.' && q[1] == '.' &&
		    (q == p || q[-1] == '/') &&
		    (q[2] == '\0' || q[2] == '/'))
			return false;
	}

	*clean_out = p;
	return true;
}

static FILE *tftp_open_readonly(struct net *net, const char *filename)
{
	const char *clean = NULL;
	struct stat st;

	if (!tftp_validate_relpath(filename, &clean))
		return NULL;

	if (net->tftp_root_is_file) {
		const char *base = path_basename(net->tftp_root);
		if (strcmp(clean, base) != 0 &&
		    (net->tftp_bootfile == NULL ||
		     strcmp(clean, net->tftp_bootfile) != 0))
			return NULL;
		return fopen(net->tftp_root, "rb");
	}

	size_t rootlen = strlen(net->tftp_root);
	size_t cleanlen = strlen(clean);
	size_t fullsz = rootlen + 1 + cleanlen + 1;
	char *fullpath = (char *) malloc(fullsz);
	if (fullpath == NULL)
		return NULL;
	snprintf(fullpath, fullsz, "%s/%s", net->tftp_root, clean);

	if (stat(fullpath, &st) != 0 || !S_ISREG(st.st_mode)) {
		free(fullpath);
		return NULL;
	}

#ifndef _WIN32
	/*  Verify realpath stays inside realpath(tftp_root) (no symlink escape):  */
	char root_real[PATH_MAX];
	char file_real[PATH_MAX];
	if (realpath(net->tftp_root, root_real) == NULL ||
	    realpath(fullpath, file_real) == NULL) {
		free(fullpath);
		return NULL;
	}
	size_t rlen = strlen(root_real);
	if (strncmp(file_real, root_real, rlen) != 0 ||
	    (file_real[rlen] != '/' && rlen > 1)) {
		free(fullpath);
		return NULL;
	}
#endif

	FILE *fp = fopen(fullpath, "rb");
	free(fullpath);
	return fp;
}

static uint16_t tftp_alloc_port(struct net *net)
{
	int tries;

	if (net->tftp_next_port < TFTP_PORT_BASE)
		net->tftp_next_port = TFTP_PORT_BASE;

	for (tries = 0; tries < 64; tries++) {
		uint16_t port = (uint16_t) (TFTP_PORT_BASE +
		    ((net->tftp_next_port++ - TFTP_PORT_BASE) & TFTP_PORT_MASK));
		bool used = false;
		int i;
		for (i = 0; i < MAX_TFTP_SESSIONS; i++) {
			if (net->tftp_sessions[i].in_use &&
			    net->tftp_sessions[i].server_port == port) {
				used = true;
				break;
			}
		}
		if (!used)
			return port;
	}
	return TFTP_PORT_BASE;
}

static bool tftp_parse_rrq(const uint8_t *payload, size_t payload_len,
	const char **filename_out, const char **mode_out)
{
	size_t i = 2;
	const char *fname, *mode;

	if (payload_len < 6)
		return false;

	fname = (const char *) (payload + i);
	while (i < payload_len && payload[i] != '\0')
		i++;
	if (i >= payload_len || i == 2)
		return false;
	i++;	/*  skip NUL  */

	mode = (const char *) (payload + i);
	while (i < payload_len && payload[i] != '\0')
		i++;
	if (i >= payload_len)
		return false;

	if (strcasecmp(mode, "octet") != 0 &&
	    strcasecmp(mode, "netascii") != 0)
		return false;

	*filename_out = fname;
	*mode_out = mode;
	return true;
}

static struct tftp_session *tftp_alloc_session(struct net *net,
	const unsigned char client_ip[4], uint16_t client_port)
{
	int i, free_idx = -1, oldest_idx = 0;
	int64_t oldest_ts = INT64_MAX;

	for (i = 0; i < MAX_TFTP_SESSIONS; i++) {
		struct tftp_session *s = &net->tftp_sessions[i];
		if (s->in_use && s->client_port == client_port &&
		    memcmp(s->client_ip, client_ip, 4) == 0) {
			tftp_session_close(s);
			return s;
		}
		if (!s->in_use && free_idx < 0)
			free_idx = i;
		if (s->in_use && s->last_used_timestamp < oldest_ts) {
			oldest_ts = s->last_used_timestamp;
			oldest_idx = i;
		}
	}

	if (free_idx >= 0)
		return &net->tftp_sessions[free_idx];

	tftp_session_close(&net->tftp_sessions[oldest_idx]);
	return &net->tftp_sessions[oldest_idx];
}

bool net_tftp_handle_udp(struct net *net, struct nic_data *nic,
	const unsigned char *packet, int len)
{
	uint16_t srcport, dstport, udp_len, opcode;
	const uint8_t *payload;
	size_t payload_len;
	int i;

	if (net == NULL || net->tftp_root == NULL || len < 42 + 4)
		return false;

	if (memcmp(packet + 30, net->gateway_ipv4_addr, 4) != 0)
		return false;

	srcport = (uint16_t) ((packet[34] << 8) | packet[35]);
	dstport = (uint16_t) ((packet[36] << 8) | packet[37]);
	udp_len = (uint16_t) ((packet[38] << 8) | packet[39]);
	if (udp_len < 12)
		return false;

	payload = packet + 42;
	payload_len = (size_t) (len - 42);
	if ((size_t) (udp_len - 8) < payload_len)
		payload_len = (size_t) (udp_len - 8);
	if (payload_len < 4)
		return false;

	opcode = (uint16_t) ((payload[0] << 8) | payload[1]);

	if (dstport == 69) {
		if (opcode == TFTP_OP_WRQ) {
			tftp_send_error(net, nic, packet + 6, packet + 26,
			    69, srcport, TFTP_ERR_ACCESS,
			    "TFTP server is read-only");
			return true;
		}
		if (opcode != TFTP_OP_RRQ) {
			tftp_send_error(net, nic, packet + 6, packet + 26,
			    69, srcport, TFTP_ERR_ILLEGAL_OP,
			    "Illegal TFTP operation");
			return true;
		}

		const char *filename = NULL, *mode = NULL;
		if (!tftp_parse_rrq(payload, payload_len, &filename, &mode)) {
			tftp_send_error(net, nic, packet + 6, packet + 26,
			    69, srcport, TFTP_ERR_ILLEGAL_OP,
			    "Malformed RRQ");
			return true;
		}

		FILE *fp = tftp_open_readonly(net, filename);
		if (fp == NULL) {
			debugmsg(SUBSYS_NET, "tftp", VERBOSITY_DEBUG,
			    "RRQ '%s' (%s): not found", filename, mode);
			tftp_send_error(net, nic, packet + 6, packet + 26,
			    69, srcport, TFTP_ERR_NOT_FOUND,
			    "File not found");
			return true;
		}

		struct tftp_session *s = tftp_alloc_session(net, packet + 26,
		    srcport);
		memset(s, 0, sizeof(*s));
		s->in_use = 1;
		s->last_used_timestamp = ++net->timestamp;
		memcpy(s->client_eth, packet + 6, 6);
		memcpy(s->client_ip, packet + 26, 4);
		s->client_port = srcport;
		s->server_port = tftp_alloc_port(net);
		s->fp = fp;
		s->block_num = 1;

		size_t n = fread(s->last_data, 1, TFTP_BLOCK_SIZE, s->fp);
		s->last_data_len = (uint16_t) n;
		s->last_block_sent = (n < TFTP_BLOCK_SIZE) ? 1 : 0;

		debugmsg(SUBSYS_NET, "tftp", VERBOSITY_DEBUG,
		    "RRQ '%s' (%s) -> port %u (block 1, %zu bytes)",
		    filename, mode, s->server_port, n);
		tftp_send_data(net, nic, s);
		return true;
	}

	/*  Existing transfer session on ephemeral server TID:  */
	for (i = 0; i < MAX_TFTP_SESSIONS; i++) {
		struct tftp_session *s = &net->tftp_sessions[i];
		if (!s->in_use || s->server_port != dstport ||
		    s->client_port != srcport ||
		    memcmp(s->client_ip, packet + 26, 4) != 0)
			continue;

		s->last_used_timestamp = ++net->timestamp;

		if (opcode == TFTP_OP_ACK) {
			uint16_t ack_blk = (uint16_t) ((payload[2] << 8) |
			    payload[3]);
			if (ack_blk == s->block_num) {
				if (s->last_block_sent) {
					tftp_session_close(s);
					return true;
				}
				s->block_num = (uint16_t) (s->block_num + 1);
				size_t n = fread(s->last_data, 1,
				    TFTP_BLOCK_SIZE, s->fp);
				s->last_data_len = (uint16_t) n;
				s->last_block_sent = (n < TFTP_BLOCK_SIZE) ?
				    1 : 0;
				tftp_send_data(net, nic, s);
			} else if (ack_blk == (uint16_t) (s->block_num - 1)) {
				/*  Retransmit current unacknowledged block:  */
				tftp_send_data(net, nic, s);
			}
			return true;
		}

		if (opcode == TFTP_OP_ERROR) {
			tftp_session_close(s);
			return true;
		}

		tftp_send_error(net, nic, s->client_eth, s->client_ip,
		    s->server_port, s->client_port, TFTP_ERR_ILLEGAL_OP,
		    "Illegal TFTP operation");
		tftp_session_close(s);
		return true;
	}

	return false;
}
