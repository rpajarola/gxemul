/*
 *  Copyright (C) 2026  Anders Gavare, Art Yerkes, and contributors.
 *  All rights reserved.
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
 *  National Semiconductor DP8390D / NE2000-compatible Ethernet controller and
 *  IBM Credit Card Adapter for Ethernet II PCMCIA card wrapper.
 *
 *  Implemented from the National Semiconductor DP8390D/NS32490D NIC Data Sheet
 *  (July 1995).  PCMCIA CIS attribute ROM layout credited to Art Yerkes'
 *  BSD-3-Clause dev_ibm_ethernet_ii in prozacchiwawa/gxemul-rs6000-860.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_rs6000_860.h"
#include "device.h"
#include "emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "net.h"

#define	DP8390_TICK_SHIFT	15
#define	DP8390_RAM_START	0x4000U
#define	DP8390_RAM_SIZE		0x4000U		/*  16 KB: pages 0x40..0x7f  */
#define	DP8390_RAM_END		(DP8390_RAM_START + DP8390_RAM_SIZE)
#define	DP8390_PROM_SIZE	32U
#define	DP8390_MAX_FRAME	1518U

/*  Command Register (CR, offset 0x00) bits (DP8390D datasheet Table 4):  */
#define	DP8390_CR_STP		0x01U
#define	DP8390_CR_STA		0x02U
#define	DP8390_CR_TXP		0x04U
#define	DP8390_CR_RD_MASK	0x38U
#define	DP8390_CR_RD_READ	0x08U
#define	DP8390_CR_RD_WRITE	0x10U
#define	DP8390_CR_RD_SEND	0x18U
#define	DP8390_CR_RD_ABORT	0x20U
#define	DP8390_CR_PS_SHIFT	6

/*  Interrupt Status / Mask Register (ISR / IMR) bits:  */
#define	DP8390_ISR_PRX		0x01U
#define	DP8390_ISR_PTX		0x02U
#define	DP8390_ISR_RXE		0x04U
#define	DP8390_ISR_TXE		0x08U
#define	DP8390_ISR_OVW		0x10U
#define	DP8390_ISR_CNT		0x20U
#define	DP8390_ISR_RDC		0x40U
#define	DP8390_ISR_RST		0x80U

/*  Transmit Status Register (TSR) bits:  */
#define	DP8390_TSR_PTX		0x01U

/*  Receive Configuration Register (RCR) bits:  */
#define	DP8390_RCR_SEP		0x01U
#define	DP8390_RCR_AR		0x02U
#define	DP8390_RCR_AB		0x04U
#define	DP8390_RCR_AM		0x08U
#define	DP8390_RCR_PRO		0x10U
#define	DP8390_RCR_MON		0x20U

/*  Receive Status Register (RSR) bits:  */
#define	DP8390_RSR_PRX		0x01U
#define	DP8390_RSR_PHY		0x20U

/*  Transmit Configuration Register (TCR) bits:  */
#define	DP8390_TCR_LB_MASK	0x06U

/*  Data Configuration Register (DCR) bits:  */
#define	DP8390_DCR_WTS		0x01U
#define	DP8390_DCR_BOS		0x02U

/*
 *  PCMCIA Card Information Structure (CIS) tuples for the IBM Credit Card
 *  Adapter for Ethernet II (MANFID 0x00a4:0x0002, FUNCID 0x06 Network Adapter,
 *  "IBM Corp.", "Ethernet", "0934214", "PC-NIC ENCC 990010759-001A").
 */
static const uint8_t ibm_eth2_cis[] = {
	0x01, 0x03, 0xd4, 0x0a, 0xff,
	0x1c, 0x04, 0x01, 0xd4, 0x0a, 0xff,
	0x17, 0x03, 0x53, 0x09, 0xff,
	0x20, 0x04, 0xa4, 0x00, 0x02, 0x00,
	0x21, 0x02, 0x06, 0x03,
	0x15, 0x39, 0x04, 0x01,
	'I', 'B', 'M', ' ', 'C', 'o', 'r', 'p', '.', 0x00,
	'E', 't', 'h', 'e', 'r', 'n', 'e', 't', 0x00,
	'0', '9', '3', '4', '2', '1', '4', 0x00,
	'P', 'C', '-', 'N', 'I', 'C', ' ', 'E', 'N', 'C', 'C', ' ',
	'9', '9', '0', '0', '1', '0', '7', '5', '9', '-', '0', '0', '1', 'A',
	0x00, 0xff,
	0x1a, 0x06, 0x02, 0x01, 0x00, 0x00, 0x02, 0x0b,
	0x1b, 0x13, 0xc1, 0x81, 0x7e, 0x19, 0x55, 0x15, 0x26, 0x01, 0x0e,
	0xfc, 0x33, 0x45, 0x70, 0xff, 0xff, 0x48, 0x40, 0x10, 0x01,
	0x18, 0x05, 0x00, 0x00, 0x89, 0xb8, 0xff,
	0x19, 0x03, 0x89, 0xb8, 0xff,
	0x14, 0x00,
	0x10, 0x05, 0x80, 0xff, 0x86, 0x00, 0x00,
	0xff, 0x00
};

struct dp8390_data {
	struct machine		*machine;
	struct nic_data		nic;
	struct interrupt	irq;
	int			has_irq;
	int			irq_asserted;

	/*  NE2000 station address PROM and 16 KB internal packet buffer:  */
	uint8_t			mac[6];
	uint8_t			prom[DP8390_PROM_SIZE];
	uint8_t			ram[DP8390_RAM_SIZE];

	/*  PCMCIA Card Configuration Registers (at attr 0x20000..0x20007):  */
	uint8_t			pcmcia_ccr[8];

	/*  DP8390 core registers (Pages 0, 1, 2):  */
	uint8_t			cr;
	uint8_t			pstart;
	uint8_t			pstop;
	uint8_t			bnry;
	uint8_t			tpsr;
	uint16_t		tbcr;
	uint8_t			tsr;
	uint8_t			isr;
	uint16_t		rsar;
	uint16_t		rbcr;
	uint8_t			rcr;
	uint8_t			rsr;
	uint8_t			tcr;
	uint8_t			dcr;
	uint8_t			imr;

	/*  Page 1 registers:  */
	uint8_t			par[6];
	uint8_t			curr;
	uint8_t			mar[8];

	/*  Error tally counters:  */
	uint8_t			cntr[3];
};


static void dp8390_update_irq(struct dp8390_data *d)
{
	int want = ((d->isr & d->imr & 0x7fU) != 0);

	if (!d->has_irq || want == d->irq_asserted)
		return;

	if (want)
		INTERRUPT_ASSERT(d->irq);
	else
		INTERRUPT_DEASSERT(d->irq);
	d->irq_asserted = want;
}


static uint32_t dp8390_crc32(const uint8_t *buf, size_t len)
{
	uint32_t crc = 0xffffffffU;
	size_t i;
	int b;

	for (i = 0; i < len; i++) {
		crc ^= buf[i];
		for (b = 0; b < 8; b++) {
			if (crc & 1U)
				crc = (crc >> 1) ^ 0xedb88320U;
			else
				crc >>= 1;
		}
	}
	return crc ^ 0xffffffffU;
}


/*
 *  DP8390D multicast hash: 6 MSBs of the big-endian (uninverted) Ethernet
 *  CRC32 computed over the 6-byte destination address select bit (hash & 7)
 *  of MAR[hash >> 3] (DP8390D datasheet, Section 4.1).
 */
static int dp8390_multicast_match(const struct dp8390_data *d,
	const uint8_t *dst)
{
	uint32_t crc = 0xffffffffU;
	int i, b;

	for (i = 0; i < 6; i++) {
		uint8_t cur = dst[i];
		for (b = 0; b < 8; b++) {
			uint32_t carry = ((crc >> 31) ^ (cur & 1U)) & 1U;
			crc <<= 1;
			if (carry)
				crc ^= 0x04c11db7U;
			cur >>= 1;
		}
	}

	{
		unsigned int idx = (crc >> 26) & 63U;
		return (d->mar[idx >> 3] & (1U << (idx & 7U))) != 0;
	}
}


static int dp8390_addr_accept(const struct dp8390_data *d, const uint8_t *dst,
	int *is_mcast)
{
	int bcast = (dst[0] == 0xff && dst[1] == 0xff && dst[2] == 0xff &&
	    dst[3] == 0xff && dst[4] == 0xff && dst[5] == 0xff);
	int mcast = (dst[0] & 1U) != 0;

	*is_mcast = mcast;

	if (d->rcr & DP8390_RCR_PRO)
		return 1;
	if (bcast)
		return (d->rcr & DP8390_RCR_AB) != 0;
	if (mcast)
		return (d->rcr & DP8390_RCR_AM) != 0 &&
		    dp8390_multicast_match(d, dst);
	return memcmp(dst, d->par, 6) == 0;
}


static uint8_t dp8390_internal_read8(const struct dp8390_data *d, uint16_t addr)
{
	if (addr < DP8390_PROM_SIZE)
		return d->prom[addr];
	if (addr >= DP8390_RAM_START && addr < DP8390_RAM_END)
		return d->ram[addr - DP8390_RAM_START];
	return 0xff;
}


static void dp8390_internal_write8(struct dp8390_data *d, uint16_t addr,
	uint8_t val)
{
	if (addr >= DP8390_RAM_START && addr < DP8390_RAM_END)
		d->ram[addr - DP8390_RAM_START] = val;
}


static uint8_t dp8390_ring_next_page(const struct dp8390_data *d, uint8_t page)
{
	page++;
	if (page >= d->pstop || page < d->pstart)
		page = d->pstart;
	return page;
}


/*
 *  Deliver an incoming Ethernet frame (without FCS) into the DP8390 receive
 *  buffer ring [PSTART..PSTOP).  Returns 1 if accepted and stored, 0 otherwise.
 */
int dev_dp8390_rx_frame(struct dp8390_data *d, const uint8_t *frame, size_t len)
{
	uint8_t buf[DP8390_MAX_FRAME];
	size_t padded_len, total_len, pages_needed, free_pages, pos, i;
	uint32_t fcs;
	uint8_t hdr[4];
	uint8_t cur_page, next_page, pstart, pstop, bnry;
	int is_mcast = 0;

	if (d == NULL || frame == NULL || len < 14)
		return 0;
	if ((d->cr & DP8390_CR_STP) || (d->rcr & DP8390_RCR_MON))
		return 0;

	pstart = d->pstart;
	pstop = d->pstop;
	if (pstart < (DP8390_RAM_START >> 8) || pstop > (DP8390_RAM_END >> 8) ||
	    pstart >= pstop)
		return 0;

	if (!dp8390_addr_accept(d, frame, &is_mcast))
		return 0;

	if (len > DP8390_MAX_FRAME - 4U)
		len = DP8390_MAX_FRAME - 4U;

	memcpy(buf, frame, len);
	padded_len = len < 60U ? 60U : len;
	if (padded_len > len)
		memset(buf + len, 0, padded_len - len);

	fcs = dp8390_crc32(buf, padded_len);
	buf[padded_len + 0] = (uint8_t) (fcs & 0xffU);
	buf[padded_len + 1] = (uint8_t) ((fcs >> 8) & 0xffU);
	buf[padded_len + 2] = (uint8_t) ((fcs >> 16) & 0xffU);
	buf[padded_len + 3] = (uint8_t) ((fcs >> 24) & 0xffU);
	total_len = padded_len + 4U;

	/*  4-byte DP8390 header + frame + FCS, rounded up to 256-byte pages:  */
	pages_needed = (total_len + 4U + 255U) >> 8;

	cur_page = d->curr;
	if (cur_page < pstart || cur_page >= pstop)
		cur_page = pstart;
	bnry = d->bnry;

	/*  Available pages between CURR and BNRY (ring full if next == BNRY):  */
	if (bnry > cur_page)
		free_pages = (size_t) (bnry - cur_page);
	else if (bnry < cur_page)
		free_pages = (size_t) ((pstop - cur_page) + (bnry - pstart));
	else
		free_pages = (size_t) (pstop - pstart);

	if (pages_needed >= free_pages) {
		d->isr |= DP8390_ISR_OVW;
		dp8390_update_irq(d);
		return 0;
	}

	next_page = cur_page;
	for (i = 0; i < pages_needed; i++)
		next_page = dp8390_ring_next_page(d, next_page);

	hdr[0] = (uint8_t) (DP8390_RSR_PRX | (is_mcast ? DP8390_RSR_PHY : 0U));
	hdr[1] = next_page;
	hdr[2] = (uint8_t) ((total_len + 4U) & 0xffU);
	hdr[3] = (uint8_t) (((total_len + 4U) >> 8) & 0xffU);

	/*  Write 4-byte header + frame data across ring pages:  */
	{
		uint8_t page = cur_page;
		size_t page_ofs = 0;

		for (i = 0; i < 4U; i++) {
			dp8390_internal_write8(d,
			    (uint16_t) (((uint16_t) page << 8) | page_ofs),
			    hdr[i]);
			page_ofs++;
		}
		for (pos = 0; pos < total_len; pos++) {
			if (page_ofs >= 256U) {
				page = dp8390_ring_next_page(d, page);
				page_ofs = 0;
			}
			dp8390_internal_write8(d,
			    (uint16_t) (((uint16_t) page << 8) | page_ofs),
			    buf[pos]);
			page_ofs++;
		}
	}

	d->curr = next_page;
	d->rsr = hdr[0];
	d->isr |= DP8390_ISR_PRX;
	dp8390_update_irq(d);
	return 1;
}


static void dp8390_transmit(struct dp8390_data *d)
{
	uint8_t pkt[DP8390_MAX_FRAME];
	size_t len = d->tbcr;
	uint32_t addr = (uint32_t) d->tpsr << 8;
	size_t i;

	if (len == 0 || len > DP8390_MAX_FRAME) {
		d->cr &= (uint8_t) ~DP8390_CR_TXP;
		return;
	}

	for (i = 0; i < len; i++) {
		uint32_t a = addr + (uint32_t) i;
		if (a >= DP8390_RAM_START && a < DP8390_RAM_END)
			pkt[i] = d->ram[a - DP8390_RAM_START];
		else
			pkt[i] = 0;
	}

	if ((d->tcr & DP8390_TCR_LB_MASK) != 0) {
		/*  Internal loopback mode (used by driver self-tests):  */
		dev_dp8390_rx_frame(d, pkt, len);
	} else if (d->nic.net != NULL) {
		net_ethernet_tx(d->nic.net, &d->nic, pkt, (int) len);
	}

	d->tsr = DP8390_TSR_PTX;
	d->isr |= DP8390_ISR_PTX;
	d->cr &= (uint8_t) ~DP8390_CR_TXP;
	dp8390_update_irq(d);
}


void dev_dp8390_reset(struct dp8390_data *d)
{
	int i;

	if (d == NULL)
		return;

	d->cr = DP8390_CR_STP | DP8390_CR_RD_ABORT;
	d->isr = DP8390_ISR_RST;
	d->imr = 0;
	d->tsr = 0;
	d->rsr = 0;
	d->rcr = 0;
	d->tcr = 0;
	d->dcr = 0;
	d->pstart = 0x46;
	d->pstop = 0x80;
	d->bnry = 0x46;
	d->curr = 0x47;
	d->tpsr = 0x40;
	d->tbcr = 0;
	d->rsar = 0;
	d->rbcr = 0;
	memset(d->cntr, 0, sizeof(d->cntr));

	for (i = 0; i < 6; i++) {
		d->prom[i * 2] = d->mac[i];
		d->prom[i * 2 + 1] = d->mac[i];
		d->par[i] = d->mac[i];
	}
	for (i = 12; i < (int) DP8390_PROM_SIZE; i++)
		d->prom[i] = 0x57;

	dp8390_update_irq(d);
}


static uint8_t dp8390_reg_read(struct dp8390_data *d, uint32_t reg)
{
	unsigned int page = (d->cr >> DP8390_CR_PS_SHIFT) & 3U;

	if (reg == 0x00)
		return d->cr;

	switch (page) {
	case 0:
		switch (reg) {
		case 0x01: return (uint8_t) (d->rsar & 0xffU);	/*  CLDA0  */
		case 0x02: return (uint8_t) (d->rsar >> 8);	/*  CLDA1  */
		case 0x03: return d->bnry;
		case 0x04: return d->tsr;
		case 0x05: return 0;				/*  NCR  */
		case 0x06: return 0;				/*  FIFO  */
		case 0x07: return d->isr;
		case 0x08: return (uint8_t) (d->rsar & 0xffU);	/*  CRDA0  */
		case 0x09: return (uint8_t) (d->rsar >> 8);	/*  CRDA1  */
		case 0x0c: return d->rsr;
		case 0x0d: { uint8_t v = d->cntr[0]; d->cntr[0] = 0; return v; }
		case 0x0e: { uint8_t v = d->cntr[1]; d->cntr[1] = 0; return v; }
		case 0x0f: { uint8_t v = d->cntr[2]; d->cntr[2] = 0; return v; }
		default:   return 0;
		}

	case 1:
		if (reg >= 0x01 && reg <= 0x06)
			return d->par[reg - 1];
		if (reg == 0x07)
			return d->curr;
		if (reg >= 0x08 && reg <= 0x0f)
			return d->mar[reg - 8];
		return 0;

	case 2:
		switch (reg) {
		case 0x01: return d->pstart;
		case 0x02: return d->pstop;
		case 0x04: return d->tpsr;
		case 0x0c: return d->rcr;
		case 0x0d: return d->tcr;
		case 0x0e: return d->dcr;
		case 0x0f: return d->imr;
		default:   return 0;
		}

	default:
		return 0;
	}
}


static void dp8390_reg_write(struct dp8390_data *d, uint32_t reg, uint8_t val)
{
	unsigned int page = (d->cr >> DP8390_CR_PS_SHIFT) & 3U;

	if (reg == 0x00) {
		uint8_t rd = val & DP8390_CR_RD_MASK;
		d->cr = val;

		if (val & DP8390_CR_STP) {
			d->cr &= (uint8_t) ~(DP8390_CR_STA | DP8390_CR_TXP);
			d->isr |= DP8390_ISR_RST;
			dp8390_update_irq(d);
			return;
		}
		if (val & DP8390_CR_STA) {
			d->cr &= (uint8_t) ~DP8390_CR_STP;
			d->isr &= (uint8_t) ~DP8390_ISR_RST;
		}
		if (rd == DP8390_CR_RD_ABORT) {
			d->rbcr = 0;
		} else if ((rd == DP8390_CR_RD_READ ||
		    rd == DP8390_CR_RD_WRITE) && d->rbcr == 0) {
			d->isr |= DP8390_ISR_RDC;
		}
		if ((val & DP8390_CR_TXP) && (d->cr & DP8390_CR_STA))
			dp8390_transmit(d);
		dp8390_update_irq(d);
		return;
	}

	switch (page) {
	case 0:
		switch (reg) {
		case 0x01: d->pstart = val; break;
		case 0x02: d->pstop = val; break;
		case 0x03: d->bnry = val; break;
		case 0x04: d->tpsr = val; break;
		case 0x05: d->tbcr = (uint16_t) ((d->tbcr & 0xff00U) | val); break;
		case 0x06: d->tbcr = (uint16_t) ((d->tbcr & 0x00ffU) | ((uint16_t) val << 8)); break;
		case 0x07:
			/*  Write 1 to clear ISR bits (except RST):  */
			d->isr &= (uint8_t) ~(val & 0x7fU);
			dp8390_update_irq(d);
			break;
		case 0x08: d->rsar = (uint16_t) ((d->rsar & 0xff00U) | val); break;
		case 0x09: d->rsar = (uint16_t) ((d->rsar & 0x00ffU) | ((uint16_t) val << 8)); break;
		case 0x0a: d->rbcr = (uint16_t) ((d->rbcr & 0xff00U) | val); break;
		case 0x0b: d->rbcr = (uint16_t) ((d->rbcr & 0x00ffU) | ((uint16_t) val << 8)); break;
		case 0x0c:
			d->rcr = val;
			d->nic.promiscuous_mode = (val & DP8390_RCR_PRO) != 0;
			break;
		case 0x0d: d->tcr = val; break;
		case 0x0e: d->dcr = val; break;
		case 0x0f:
			d->imr = val;
			dp8390_update_irq(d);
			break;
		}
		break;

	case 1:
		if (reg >= 0x01 && reg <= 0x06) {
			d->par[reg - 1] = val;
			d->nic.mac_address[reg - 1] = val;
		} else if (reg == 0x07) {
			d->curr = val;
		} else if (reg >= 0x08 && reg <= 0x0f) {
			d->mar[reg - 8] = val;
		}
		break;

	default:
		break;
	}
}


static void dp8390_dma_step(struct dp8390_data *d, size_t nbytes)
{
	if (d->rsar >= DP8390_RAM_START && d->rsar < DP8390_RAM_END) {
		uint32_t next = (uint32_t) d->rsar + (uint32_t) nbytes;
		if (next >= DP8390_RAM_END)
			next = DP8390_RAM_START + (next - DP8390_RAM_END);
		d->rsar = (uint16_t) next;
	} else {
		d->rsar = (uint16_t) (d->rsar + nbytes);
	}

	if (d->rbcr > 0) {
		if (d->rbcr <= nbytes) {
			d->rbcr = 0;
			d->isr |= DP8390_ISR_RDC;
			dp8390_update_irq(d);
		} else {
			d->rbcr = (uint16_t) (d->rbcr - nbytes);
		}
	}
}


/*
 *  NE2000-compatible 32-byte I/O window access (0x00..0x1f):
 *    0x00..0x0f  DP8390 core registers (paged by CR[7:6])
 *    0x10..0x17  NE2000 ASIC remote DMA data port (8/16/32-bit LE)
 *    0x1f        NE2000 ASIC reset port
 */
int dev_dp8390_io_access(struct dp8390_data *d, struct cpu *cpu,
	uint32_t offset, unsigned char *data, size_t len, int writeflag)
{
	uint32_t reg = offset & 0x1fU;
	size_t i;

	(void) cpu;

	if (d == NULL)
		return 0;

	if (reg >= 0x10U && reg <= 0x17U) {
		if (writeflag == MEM_READ) {
			for (i = 0; i < len; i++) {
				data[i] = dp8390_internal_read8(d, d->rsar);
				dp8390_dma_step(d, 1U);
			}
		} else {
			for (i = 0; i < len; i++) {
				dp8390_internal_write8(d, d->rsar, data[i]);
				dp8390_dma_step(d, 1U);
			}
		}
		return 1;
	}

	if (reg == 0x1fU) {
		if (writeflag == MEM_READ) {
			dev_dp8390_reset(d);
			memset(data, 0, len);
		}
		return 1;
	}

	if (reg < 0x10U) {
		for (i = 0; i < len; i++) {
			uint32_t r = (reg + (uint32_t) i) & 0x0fU;
			if (writeflag == MEM_READ)
				data[i] = dp8390_reg_read(d, r);
			else
				dp8390_reg_write(d, r, data[i]);
		}
		return 1;
	}

	if (writeflag == MEM_READ)
		memset(data, 0xff, len);
	return 1;
}


/*
 *  PCMCIA Attribute / Common memory space access for IBM Credit Card Adapter
 *  for Ethernet II:
 *    Attribute space (attr_space != 0):
 *      0x0000..0x01ff  CIS tuples (at even byte offsets, offset >> 1)
 *      0x0ff0..0x0fff  Station address PROM (MAC bytes duplicated)
 *      0x20000..0x2000f PCMCIA Card Configuration Registers (COR/CCSR/PRR/SCR)
 *    Common space (attr_space == 0):
 *      0x0000..0x3fff  Direct access to 16 KB NIC buffer RAM
 */
int dev_dp8390_mem_access(struct dp8390_data *d, struct cpu *cpu,
	uint32_t offset, unsigned char *data, size_t len, int writeflag,
	int attr_space)
{
	size_t i;

	(void) cpu;

	if (d == NULL)
		return 0;

	if (attr_space) {
		for (i = 0; i < len; i++) {
			uint32_t a = offset + (uint32_t) i;
			if (a >= 0x0ff0U && a <= 0x0fffU) {
				if (writeflag == MEM_READ)
					data[i] = d->prom[a - 0x0ff0U];
			} else if (a >= 0x20000U && a < 0x20010U) {
				uint32_t idx = (a - 0x20000U) >> 1;
				if (idx < sizeof(d->pcmcia_ccr)) {
					if (writeflag == MEM_WRITE) {
						d->pcmcia_ccr[idx] = data[i];
						if (idx == 0 && (data[i] & 0x80U))
							dev_dp8390_reset(d);
					} else {
						data[i] = d->pcmcia_ccr[idx];
					}
				} else if (writeflag == MEM_READ) {
					data[i] = 0;
				}
			} else if (writeflag == MEM_READ) {
				uint32_t cis_idx = a >> 1;
				if (cis_idx < sizeof(ibm_eth2_cis))
					data[i] = ibm_eth2_cis[cis_idx];
				else
					data[i] = 0xff;
			}
		}
		return 1;
	}

	/*  Common memory: 16 KB packet RAM (mirrored across common space):  */
	for (i = 0; i < len; i++) {
		uint32_t a = (offset + (uint32_t) i) & (DP8390_RAM_SIZE - 1U);
		if (writeflag == MEM_READ)
			data[i] = d->ram[a];
		else
			d->ram[a] = data[i];
	}
	return 1;
}


DEVICE_TICK(dp8390)
{
	struct dp8390_data *d = (struct dp8390_data *) extra;
	int budget = 8;

	(void) cpu;

	if (d->nic.net == NULL || (d->cr & DP8390_CR_STP))
		return;

	while (budget-- > 0 && net_ethernet_rx_avail(d->nic.net, &d->nic)) {
		unsigned char *pkt = NULL;
		int pkt_len = 0;

		if (!net_ethernet_rx(d->nic.net, &d->nic, &pkt, &pkt_len))
			break;
		if (pkt != NULL) {
			if (pkt_len > 0)
				dev_dp8390_rx_frame(d, pkt, (size_t) pkt_len);
			free(pkt);
		}
	}
}


struct dp8390_data *dev_dp8390_init(struct machine *machine,
	const char *irq_path)
{
	struct dp8390_data *d;

	CHECK_ALLOCATION(d = (struct dp8390_data *) calloc(1, sizeof(*d)));
	d->machine = machine;

	if (irq_path != NULL && irq_path[0] != '\0') {
		INTERRUPT_CONNECT(irq_path, d->irq);
		d->has_irq = 1;
	}

	if (machine != NULL) {
		net_generate_unique_mac(machine, d->mac);
		memcpy(d->nic.mac_address, d->mac, sizeof(d->nic.mac_address));
		if (machine->emul != NULL && machine->emul->net != NULL)
			net_add_nic(machine->emul->net, &d->nic);
		machine_add_tickfunction(machine, dev_dp8390_tick, d,
		    DP8390_TICK_SHIFT);
	} else {
		/*  Deterministic fallback MAC for standalone unit tests:  */
		static const uint8_t def_mac[6] = {
			0x08, 0x00, 0x5a, 0x0f, 0x35, 0x04
		};
		memcpy(d->mac, def_mac, 6);
		memcpy(d->nic.mac_address, def_mac, 6);
	}

	dev_dp8390_reset(d);

	return d;
}
