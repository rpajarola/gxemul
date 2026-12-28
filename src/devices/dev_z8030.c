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
 *  COMMENT: Zilog Z8030 Z-SCC (Z-Bus direct-register serial controller)
 *
 *  Z-Bus addressing exposes all 16 registers of both channels directly:
 *    normal mode (ch B WR0[2:0] != 1): offset 0..15 = ch B, 16..31 = ch A
 *    shift-right mode (ch B WR0[2:0] == 1): bit 0 = A/!B, bits 4..1 = reg
 *  Register 8 is the RX/TX data register; WR2 and WR9 are shared.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_z8030.h"
#include "device.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/z8530reg.h"


#define	Z8030_TICK_SHIFT	14
#define	Z8030_NREGS		16
#define	Z8030_RX_FIFO_SIZE	16

/*  Channel indices: 0 = Channel B, 1 = Channel A (matches Z-Bus A/!B bit):  */
#define	Z8030_CH_B		0
#define	Z8030_CH_A		1

/*  WR0 Z-Bus shift-right mode select:  */
#define	Z8030_WR0_SHFT_RIGHT	1

/*  WR14 local loopback bit:  */
#define	Z8030_WR14_LOOPBACK	0x10

/*  WR9 reset bits (bits 7..6):  */
#define	Z8030_WR9_RESET_MASK	0xc0
#define	Z8030_WR9_RESET_B	0x40
#define	Z8030_WR9_RESET_A	0x80
#define	Z8030_WR9_RESET_FHW	0xc0

struct z8030_chan {
	int		console_handle;
	uint8_t		wr[Z8030_NREGS];
	uint8_t		rr[Z8030_NREGS];

	int		tx_ip;
	int		stat_ip;

	uint8_t		rx_fifo[Z8030_RX_FIFO_SIZE];
	int		rx_head;
	int		rx_count;
};

struct z8030_data {
	struct machine	*machine;
	char		*name;
	unsigned int	stride;

	void		(*irq_cb)(void *extra, int asserted);
	void		*irq_extra;
	int		irq_asserted;

	struct z8030_chan ch[2];
};


static void z8030_reset_chan(struct z8030_chan *c)
{
	int handle = c->console_handle;

	memset(c, 0, sizeof(*c));
	c->console_handle = handle;
	c->rr[0] = ZSRR0_TX_READY | ZSRR0_DCD | ZSRR0_CTS;
	c->rr[1] = 0x01;	/*  All Sent  */
}

static void z8030_reset(struct z8030_data *d)
{
	z8030_reset_chan(&d->ch[Z8030_CH_B]);
	z8030_reset_chan(&d->ch[Z8030_CH_A]);
	d->irq_asserted = 0;
	if (d->irq_cb != NULL)
		d->irq_cb(d->irq_extra, 0);
}

static void z8030_rx_push(struct z8030_chan *c, uint8_t b)
{
	if (c->rx_count < Z8030_RX_FIFO_SIZE) {
		int tail = (c->rx_head + c->rx_count) % Z8030_RX_FIFO_SIZE;
		c->rx_fifo[tail] = b;
		c->rx_count++;
	} else {
		c->rr[1] |= 0x20;	/*  RX Overrun  */
	}
	c->rr[0] |= ZSRR0_RX_READY;
}

static uint8_t z8030_rx_pop(struct z8030_chan *c)
{
	uint8_t b = 0;

	if (c->rx_count > 0) {
		b = c->rx_fifo[c->rx_head];
		c->rx_head = (c->rx_head + 1) % Z8030_RX_FIFO_SIZE;
		c->rx_count--;
	}
	if (c->rx_count == 0)
		c->rr[0] &= ~ZSRR0_RX_READY;
	return b;
}

static void z8030_poll_console(struct z8030_data *d)
{
	int ci;

	for (ci = 0; ci < 2; ci++) {
		struct z8030_chan *c = &d->ch[ci];
		if (c->console_handle < 0)
			continue;
		if (c->wr[14] & Z8030_WR14_LOOPBACK)
			continue;
		while (c->rx_count < Z8030_RX_FIFO_SIZE &&
		    console_charavail(c->console_handle)) {
			int ch = console_readchar(c->console_handle);
			if (ch < 0)
				break;
			z8030_rx_push(c, (uint8_t) ch);
		}
	}
}

static void z8030_update_irq(struct z8030_data *d)
{
	uint8_t ip = 0;
	int asserted = 0;

	/*  Channel A pending bits (in ch A RR3):  */
	if (d->ch[Z8030_CH_A].rx_count > 0)
		ip |= ZSRR3_IP_A_RX;
	if (d->ch[Z8030_CH_A].tx_ip)
		ip |= ZSRR3_IP_A_TX;
	if (d->ch[Z8030_CH_A].stat_ip)
		ip |= ZSRR3_IP_A_STAT;

	/*  Channel B pending bits (also reported in ch A RR3):  */
	if (d->ch[Z8030_CH_B].rx_count > 0)
		ip |= ZSRR3_IP_B_RX;
	if (d->ch[Z8030_CH_B].tx_ip)
		ip |= ZSRR3_IP_B_TX;
	if (d->ch[Z8030_CH_B].stat_ip)
		ip |= ZSRR3_IP_B_STAT;

	d->ch[Z8030_CH_A].rr[3] = ip;
	d->ch[Z8030_CH_B].rr[3] = 0;

	if (d->ch[Z8030_CH_A].wr[9] & ZSWR9_MASTER_IE) {
		if ((ip & ZSRR3_IP_A_RX) && (d->ch[Z8030_CH_A].wr[1] & 0x18) != 0)
			asserted = 1;
		if ((ip & ZSRR3_IP_A_TX) && (d->ch[Z8030_CH_A].wr[1] & ZSWR1_TIE))
			asserted = 1;
		if ((ip & ZSRR3_IP_A_STAT) && (d->ch[Z8030_CH_A].wr[1] & ZSWR1_SIE))
			asserted = 1;
		if ((ip & ZSRR3_IP_B_RX) && (d->ch[Z8030_CH_B].wr[1] & 0x18) != 0)
			asserted = 1;
		if ((ip & ZSRR3_IP_B_TX) && (d->ch[Z8030_CH_B].wr[1] & ZSWR1_TIE))
			asserted = 1;
		if ((ip & ZSRR3_IP_B_STAT) && (d->ch[Z8030_CH_B].wr[1] & ZSWR1_SIE))
			asserted = 1;
	}

	if (asserted != d->irq_asserted) {
		d->irq_asserted = asserted;
		if (d->irq_cb != NULL)
			d->irq_cb(d->irq_extra, asserted);
	}
}

static uint8_t z8030_modified_vector(const struct z8030_data *d)
{
	uint8_t base = d->ch[Z8030_CH_B].wr[2];
	uint8_t ip = d->ch[Z8030_CH_A].rr[3];
	uint8_t code = 0x06;	/*  No IP -> ch B special/none  */

	if (!(d->ch[Z8030_CH_A].wr[9] & 0x01))	/*  VIS bit  */
		return base;

	if (ip & ZSRR3_IP_A_RX)
		code = 0x06;
	else if (ip & ZSRR3_IP_A_TX)
		code = 0x04;
	else if (ip & ZSRR3_IP_A_STAT)
		code = 0x05;
	else if (ip & ZSRR3_IP_B_RX)
		code = 0x02;
	else if (ip & ZSRR3_IP_B_TX)
		code = 0x00;
	else if (ip & ZSRR3_IP_B_STAT)
		code = 0x01;

	if (d->ch[Z8030_CH_A].wr[9] & 0x10)	/*  Status High  */
		return (uint8_t) ((base & 0x8f) | (code << 4));
	return (uint8_t) ((base & 0xf1) | (code << 1));
}

static uint8_t z8030_read_reg(struct z8030_data *d, int ch_idx, int reg)
{
	struct z8030_chan *c = &d->ch[ch_idx];
	uint8_t val = 0;

	z8030_poll_console(d);
	z8030_update_irq(d);

	c->rr[0] |= ZSRR0_TX_READY | ZSRR0_DCD | ZSRR0_CTS;

	switch (reg) {
	case 0:
		val = c->rr[0];
		break;
	case 1:
		val = c->rr[1] | 0x01;	/*  All Sent  */
		break;
	case 2:
		val = (ch_idx == Z8030_CH_B) ?
		    z8030_modified_vector(d) : d->ch[Z8030_CH_A].wr[2];
		break;
	case 3:
		val = (ch_idx == Z8030_CH_A) ? d->ch[Z8030_CH_A].rr[3] : 0;
		break;
	case 8:
		val = z8030_rx_pop(c);
		z8030_update_irq(d);
		break;
	case 10:
		val = c->rr[10];
		break;
	case 12:
		val = c->wr[12];
		break;
	case 13:
		val = c->wr[13];
		break;
	case 15:
		val = c->wr[15];
		break;
	default:
		val = c->rr[reg];
		break;
	}

	return val;
}

static void z8030_write_reg(struct z8030_data *d, int ch_idx, int reg,
	uint8_t val)
{
	struct z8030_chan *c = &d->ch[ch_idx];

	switch (reg) {
	case 0:
		c->wr[0] = val;
		switch (val & 0x38) {
		case 0x10:	/*  Reset Ext/Status Interrupts  */
			c->stat_ip = 0;
			break;
		case 0x28:	/*  Reset TX Interrupt Pending  */
			c->tx_ip = 0;
			break;
		case 0x30:	/*  Error Reset  */
			c->rr[1] &= ~0x70;
			break;
		case 0x38:	/*  Reset Highest IUS  */
			break;
		}
		break;

	case 2:
		d->ch[Z8030_CH_A].wr[2] = val;
		d->ch[Z8030_CH_B].wr[2] = val;
		break;

	case 8:
		/*  Transmit data byte:  */
		if (c->wr[14] & Z8030_WR14_LOOPBACK) {
			z8030_rx_push(c, val);
		} else if (c->console_handle >= 0) {
			console_putchar(c->console_handle, val);
		}
		/*  TX buffer immediately ready again -> set TX IP:  */
		c->tx_ip = 1;
		break;

	case 9:
		switch (val & Z8030_WR9_RESET_MASK) {
		case Z8030_WR9_RESET_FHW:
			z8030_reset(d);
			break;
		case Z8030_WR9_RESET_A:
			z8030_reset_chan(&d->ch[Z8030_CH_A]);
			break;
		case Z8030_WR9_RESET_B:
			z8030_reset_chan(&d->ch[Z8030_CH_B]);
			break;
		}
		d->ch[Z8030_CH_A].wr[9] = val & 0x3f;
		d->ch[Z8030_CH_B].wr[9] = val & 0x3f;
		break;

	default:
		c->wr[reg] = val;
		break;
	}

	z8030_update_irq(d);
}

static void dev_z8030_tick(struct cpu *cpu, void *extra)
{
	struct z8030_data *d = (struct z8030_data *) extra;

	(void) cpu;
	z8030_poll_console(d);
	z8030_update_irq(d);
}

static int dev_z8030_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct z8030_data *d = (struct z8030_data *) extra;
	unsigned int off = (unsigned int) ((relative_addr / d->stride) & 31);
	int ch_idx, reg;

	(void) mem;

	if ((d->ch[Z8030_CH_B].wr[0] & 7) == Z8030_WR0_SHFT_RIGHT) {
		ch_idx = off & 1;
		reg = (int) (off >> 1);
	} else {
		ch_idx = (off >> 4) & 1;
		reg = (int) (off & 15);
	}

	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		z8030_write_reg(d, ch_idx, reg, (uint8_t) (idata & 0xff));
	} else {
		uint8_t odata = z8030_read_reg(d, ch_idx, reg);
		memory_writemax64(cpu, data, len, odata);
	}

	return 1;
}

struct z8030_data *dev_z8030_init(struct machine *machine, const char *name,
	uint64_t baseaddr, unsigned int stride, int console_ch_a,
	void (*irq_cb)(void *extra, int asserted), void *irq_extra,
	int *console_handle_out)
{
	struct z8030_data *d;
	char tmp[128];

	CHECK_ALLOCATION(d = (struct z8030_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->name = strdup(name != NULL ? name : "z8030");
	d->stride = stride > 0 ? stride : 1;
	d->irq_cb = irq_cb;
	d->irq_extra = irq_extra;

	snprintf(tmp, sizeof(tmp), "%s [ch-a]", d->name);
	d->ch[Z8030_CH_A].console_handle = console_start_slave(machine, tmp,
	    console_ch_a ? 1 : 0);

	snprintf(tmp, sizeof(tmp), "%s [ch-b]", d->name);
	d->ch[Z8030_CH_B].console_handle = console_start_slave(machine, tmp, 0);

	if (console_handle_out != NULL)
		*console_handle_out = d->ch[Z8030_CH_A].console_handle;

	z8030_reset(d);

	memory_device_register(machine->memory, d->name, baseaddr,
	    32ULL * d->stride, dev_z8030_access, d, DM_DEFAULT, NULL);

	machine_add_tickfunction(machine, dev_z8030_tick, d, Z8030_TICK_SHIFT);

	return d;
}
