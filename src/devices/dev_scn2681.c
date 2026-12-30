/*
 *  Copyright (C) 2026  Antoni Sawicki.  All rights reserved.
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
 *  COMMENT: Signetics SCN2681 dual UART (DUART)
 *
 *  Two serial channels (A and B), a counter/timer, a 7-bit input port and
 *  an 8-bit output port, behind 16 registers.  The machine maps the
 *  registers (dev_scn2681_read() and dev_scn2681_write()); a channel
 *  without a console (a keyboard or mouse line with nothing on it) sends
 *  into the void and never receives.
 *
 *  Emulated: the mode, status, command, holding, interrupt and port
 *  registers, local loopback (which diagnostics use), and a counter/timer
 *  that is ready as soon as it is started.  Baud rates are ignored, and a
 *  character is sent the moment it is written.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


#define	SCN_TICK_SHIFT		14
#define	SCN_FIFO		3

/*  Status register:  */
#define	SR_RXRDY		0x01
#define	SR_FFULL		0x02
#define	SR_TXRDY		0x04
#define	SR_TXEMT		0x08
#define	SR_BREAK		0x80

/*  Interrupt status and mask (channel B's bits are 4 higher):  */
#define	ISR_TXRDY		0x01
#define	ISR_RXRDY		0x02
#define	ISR_BREAK		0x04
#define	ISR_COUNTER		0x08
#define	ISR_INPUT		0x80

struct scn_channel {
	int		console_handle;		/*  -1: nothing connected  */
	uint8_t		mr[2];
	int		mr_ptr;
	uint8_t		csr;
	int		rx_enabled;
	int		tx_enabled;
	uint8_t		fifo[SCN_FIFO];
	int		fifo_len;
	uint64_t	next_rx_instr;
	int		break_change;
	int		break_received;

	/*  A device on the line, instead of a console:  */
	void		(*tx_func)(void *extra, uint8_t ch);
	void		*tx_extra;
};

struct scn2681_data {
	struct machine	*machine;
	struct interrupt irq;
	int		irq_asserted;

	struct scn_channel ch[2];

	uint8_t		acr;
	uint8_t		imr;
	uint8_t		opcr;
	uint8_t		opr;
	uint8_t		ip;		/*  input port pins  */
	uint8_t		ipcr;		/*  ... and their change bits  */
	uint8_t		ivr;		/*  MC68681 interrupt vector reg  */
	uint16_t	ct_preset;
	uint16_t	ct_latched;
	int		ct_ready;
	int		ct_running;
	uint32_t	xtal_hz;	/*  0 = instant ct_ready (legacy)  */
	uint32_t	cpu_hz;
	uint64_t	ct_start_instr;
	uint64_t	ct_expire_instr;
	void		(*ct_irq_cb)(void *extra, int asserted);
	void		*ct_irq_extra;
	int		ct_irq_asserted;
	void		(*outport_cb)(void *extra, uint8_t pins);
	void		*outport_extra;
	bool		rx_paced;	/*  pull console chars on tick only  */
};

static uint64_t scn_current_instrs(const struct scn2681_data *d)
{
	struct cpu *c;

	if (d->machine == NULL || d->machine->cpus == NULL)
		return 0;
	c = d->machine->cpus[d->machine->bootstrap_cpu];
	if (c == NULL)
		return 0;
	return (uint64_t) (c->ninstrs + c->n_translated_instrs);
}

static uint64_t scn_ct_clk_hz(const struct scn2681_data *d)
{
	/*  ACR[6:4]: 011 = counter X1/16, 110 = timer X1, 111 = timer X1/16.  */
	switch ((d->acr >> 4) & 7) {
	case 3:
	case 7:
		return d->xtal_hz / 16;
	case 6:
	default:
		return d->xtal_hz;
	}
}

static uint64_t scn_ct_period_instrs(const struct scn2681_data *d)
{
	uint64_t count = d->ct_preset == 0 ? 65536ULL : (uint64_t) d->ct_preset;
	uint64_t clk_hz;

	if (d->xtal_hz == 0 || d->cpu_hz == 0)
		return 0;

	clk_hz = scn_ct_clk_hz(d);
	if (clk_hz == 0)
		clk_hz = 1;
	return (count * (uint64_t) d->cpu_hz) / clk_hz;
}

static uint16_t scn_ct_current(const struct scn2681_data *d)
{
	uint64_t now, elapsed_instr, clk_hz, ticks;

	if (d->xtal_hz == 0 || d->cpu_hz == 0)
		return d->ct_preset;
	if (!d->ct_running)
		return d->ct_latched;

	now = scn_current_instrs(d);
	if (now <= d->ct_start_instr)
		return d->ct_preset;
	elapsed_instr = now - d->ct_start_instr;
	clk_hz = scn_ct_clk_hz(d);
	ticks = (elapsed_instr * clk_hz) / d->cpu_hz;
	return (uint16_t) ((d->ct_preset - ticks) & 0xffff);
}

static void scn_update_irq(struct scn2681_data *d);

static void scn_ct_event_cb(struct cpu *cpu, void *extra)
{
	struct scn2681_data *d = (struct scn2681_data *) extra;

	(void) cpu;
	scn_update_irq(d);
}

static void scn_ct_sync(struct scn2681_data *d)
{
	if (!d->ct_running || d->xtal_hz == 0)
		return;
	if (scn_current_instrs(d) >= d->ct_expire_instr) {
		d->ct_ready = 1;
		if (d->acr & 0x40) {
			/*  Timer mode: continuous periodic reload.  */
			uint64_t period = scn_ct_period_instrs(d);
			d->ct_expire_instr = scn_current_instrs(d) +
			    (period > 0 ? period : 1);
			if (d->machine != NULL)
				machine_add_event(d->machine,
				    d->ct_expire_instr, scn_ct_event_cb, d);
		} else {
			/*  Counter mode: one-shot until stopped/restarted.  */
			d->ct_running = 0;
		}
	}
}


/*  Moves a waiting character of the console into the receiver:  */
static void scn_receive(struct scn2681_data *d, struct scn_channel *c)
{
	if (c->console_handle < 0 || !c->rx_enabled)
		return;
	if ((c->mr[1] & 0xc0) == 0x80)		/*  local loopback  */
		return;
	if (c->next_rx_instr != 0 && scn_current_instrs(d) < c->next_rx_instr)
		return;
	if (c->fifo_len < 1 && console_charavail(c->console_handle))
		c->fifo[c->fifo_len++] =
		    console_readchar(c->console_handle);
}


static uint8_t scn_isr(struct scn2681_data *d)
{
	uint8_t isr = 0;
	int i;

	scn_ct_sync(d);

	for (i = 0; i < 2; i++) {
		struct scn_channel *c = &d->ch[i];
		int shift = i * 4;

		if (!d->rx_paced)
			scn_receive(d, c);
		if (c->tx_enabled)
			isr |= ISR_TXRDY << shift;
		/*  MR1 bit 6 selects FFULL instead of RxRDY:  */
		if (c->mr[0] & 0x40? c->fifo_len >= SCN_FIFO : c->fifo_len > 0)
			isr |= ISR_RXRDY << shift;
		if (c->break_change)
			isr |= ISR_BREAK << shift;
	}
	if (d->ct_ready)
		isr |= ISR_COUNTER;
	if (d->ipcr & 0xf0 & (d->acr << 4))
		isr |= ISR_INPUT;

	return isr;
}


static void scn_update_irq(struct scn2681_data *d)
{
	int assert = (scn_isr(d) & d->imr) != 0;
	int ct_assert = (d->opcr & 0x04) != 0 && d->ct_ready != 0;

	if (assert && !d->irq_asserted)
		INTERRUPT_ASSERT(d->irq);
	else if (!assert && d->irq_asserted)
		INTERRUPT_DEASSERT(d->irq);
	d->irq_asserted = assert;

	if (d->ct_irq_cb != NULL && ct_assert != d->ct_irq_asserted) {
		d->ct_irq_asserted = ct_assert;
		d->ct_irq_cb(d->ct_irq_extra, ct_assert);
	}
}


DEVICE_TICK(scn2681)
{
	struct scn2681_data *d = (struct scn2681_data *) extra;
	if (d->rx_paced) {
		scn_receive(d, &d->ch[0]);
		scn_receive(d, &d->ch[1]);
	}
	scn_update_irq(d);
}


static void scn_command(struct scn_channel *c, uint8_t cr)
{
	if (cr & 0x01)
		c->rx_enabled = 1;
	if (cr & 0x02)
		c->rx_enabled = 0;
	if (cr & 0x04)
		c->tx_enabled = 1;
	if (cr & 0x08)
		c->tx_enabled = 0;

	switch ((cr >> 4) & 7) {
	case 1:	c->mr_ptr = 0;			/*  reset MR pointer  */
		break;
	case 2:	c->rx_enabled = 0;		/*  reset receiver  */
		c->fifo_len = 0;
		break;
	case 3:	c->tx_enabled = 0;		/*  reset transmitter  */
		break;
	case 4:	c->break_received = 0;		/*  reset error status  */
		break;
	case 5:	c->break_change = 0;		/*  reset break change  */
		break;
	}
}


static void scn_transmit(struct scn_channel *c, uint8_t ch)
{
	if (!c->tx_enabled)
		return;

	if ((c->mr[1] & 0xc0) == 0x80) {
		/*  Local loopback: TX feeds RX internally even when CR[0] is
		    not set (MC68681/SCN2681 datasheet).  */
		if (c->fifo_len < SCN_FIFO)
			c->fifo[c->fifo_len++] = ch;
		return;
	}

	if (c->tx_func != NULL)
		c->tx_func(c->tx_extra, ch);
	else if (c->console_handle >= 0)
		console_putchar(c->console_handle, ch);
}


uint8_t dev_scn2681_read(struct scn2681_data *d, int reg)
{
	struct scn_channel *c = &d->ch[(reg >> 3) & 1];
	uint8_t odata = 0;

	switch (reg & 15) {

	case 0:		/*  MRA, MRB  */
	case 8:	odata = c->mr[c->mr_ptr];
		c->mr_ptr = 1;
		break;

	case 1:		/*  SRA, SRB  */
	case 9:	if (!d->rx_paced)
			scn_receive(d, c);
		if (c->fifo_len > 0)
			odata |= SR_RXRDY;
		if (c->fifo_len >= SCN_FIFO)
			odata |= SR_FFULL;
		if (c->tx_enabled)
			odata |= SR_TXRDY | SR_TXEMT;
		if (c->break_received)
			odata |= SR_BREAK;
		break;

	case 3:		/*  RHRA, RHRB  */
	case 11:
		if (!d->rx_paced)
			scn_receive(d, c);
		if (c->fifo_len > 0) {
			odata = c->fifo[0];
			c->fifo_len --;
			memmove(c->fifo, c->fifo + 1, c->fifo_len);
			if (d->cpu_hz != 0)
				c->next_rx_instr = scn_current_instrs(d) +
				    4096;
		}
		break;

	case 4:		/*  IPCR: reading it clears the change bits  */
		odata = d->ipcr | (d->ip & 0x0f);
		d->ipcr = 0;
		break;

	case 5:		/*  ISR  */
		odata = scn_isr(d);
		break;

	case 6:		/*  CTU  */
		odata = scn_ct_current(d) >> 8;
		break;

	case 7:		/*  CTL  */
		odata = scn_ct_current(d) & 0xff;
		break;

	case 12:	/*  IVR (MC68681)  */
		odata = d->ivr;
		break;

	case 13:	/*  input port  */
		odata = d->ip;
		break;

	case 14:	/*  start counter command  */
		if (d->xtal_hz != 0) {
			uint64_t period = scn_ct_period_instrs(d);
			d->ct_ready = 0;
			d->ct_running = 1;
			d->ct_start_instr = scn_current_instrs(d);
			d->ct_expire_instr = d->ct_start_instr +
			    (period > 0 ? period : 1);
			if (d->machine != NULL)
				machine_add_event(d->machine,
				    d->ct_expire_instr, scn_ct_event_cb, d);
		} else {
			d->ct_ready = 1;
		}
		break;

	case 15:	/*  stop counter command  */
		if (d->xtal_hz != 0 && !(d->acr & 0x40)) {
			d->ct_latched = scn_ct_current(d);
			d->ct_running = 0;
		}
		d->ct_ready = 0;
		break;
	}

	scn_update_irq(d);
	return odata;
}


void dev_scn2681_write(struct scn2681_data *d, int reg, uint8_t idata)
{
	struct scn_channel *c = &d->ch[(reg >> 3) & 1];

	switch (reg & 15) {

	case 0:		/*  MRA, MRB  */
	case 8:	c->mr[c->mr_ptr] = idata;
		c->mr_ptr = 1;
		break;

	case 1:		/*  CSRA, CSRB  */
	case 9:	c->csr = idata;
		break;

	case 2:		/*  CRA, CRB  */
	case 10:
		scn_command(c, idata);
		break;

	case 3:		/*  THRA, THRB  */
	case 11:
		scn_transmit(c, idata);
		break;

	case 4:		/*  ACR  */
		d->acr = idata;
		break;

	case 5:		/*  IMR  */
		d->imr = idata;
		break;

	case 6:		/*  CTUR  */
		d->ct_preset = (d->ct_preset & 0x00ff) | (idata << 8);
		break;

	case 7:		/*  CTLR  */
		d->ct_preset = (d->ct_preset & 0xff00) | idata;
		if (d->xtal_hz != 0) {
			d->ct_latched = d->ct_preset;
			d->ct_start_instr = scn_current_instrs(d);
			d->ct_running = 1;
		}
		break;

	case 12:	/*  IVR (MC68681)  */
		d->ivr = idata;
		break;

	case 13:	/*  OPCR  */
		d->opcr = idata;
		break;

	case 14:	/*  set output port bits  */
		d->opr |= idata;
		if (d->outport_cb != NULL)
			d->outport_cb(d->outport_extra, (uint8_t) (d->opr ^ 0xff));
		break;

	case 15:	/*  reset output port bits  */
		d->opr &= ~idata;
		if (d->outport_cb != NULL)
			d->outport_cb(d->outport_extra, (uint8_t) (d->opr ^ 0xff));
		break;
	}

	scn_update_irq(d);
}


/*
 *  dev_scn2681_set_input():
 *
 *  Sets the level of the input port's pins (IP0 to IP6).  Changes of IP0
 *  to IP3 are recorded in the IPCR.
 */
void dev_scn2681_set_input(struct scn2681_data *d, uint8_t ip)
{
	d->ipcr |= ((d->ip ^ ip) & 0x0f) << 4;
	d->ip = ip & 0x7f;
	scn_update_irq(d);
}


/*
 *  dev_scn2681_connect():
 *
 *  Connects a device to a channel's line: tx gets what the channel sends,
 *  and dev_scn2681_receive() is what the device sends.
 */
void dev_scn2681_connect(struct scn2681_data *d, int channel,
	void (*tx)(void *extra, uint8_t ch), void *extra)
{
	d->ch[channel & 1].tx_func = tx;
	d->ch[channel & 1].tx_extra = extra;
}


/*
 *  dev_scn2681_receive():
 *
 *  A character arrives on a channel's line.  Returns 1 if the receiver
 *  took it, 0 if it has no room (try again later), and -1 if the
 *  receiver is off (the character is lost).
 */
int dev_scn2681_receive(struct scn2681_data *d, int channel, uint8_t ch)
{
	struct scn_channel *c = &d->ch[channel & 1];

	if (!c->rx_enabled || (c->mr[1] & 0xc0) == 0x80)
		return -1;
	if (c->fifo_len >= SCN_FIFO)
		return 0;

	c->fifo[c->fifo_len++] = ch;
	scn_update_irq(d);
	return 1;
}


void dev_scn2681_reset(struct scn2681_data *d)
{
	int i;

	for (i = 0; i < 2; i++) {
		d->ch[i].mr[0] = d->ch[i].mr[1] = 0;
		d->ch[i].mr_ptr = 0;
		d->ch[i].csr = 0;
		d->ch[i].rx_enabled = 0;
		d->ch[i].tx_enabled = 0;
		d->ch[i].fifo_len = 0;
		d->ch[i].break_change = 0;
		d->ch[i].break_received = 0;
	}
	d->acr = 0;
	d->imr = 0;
	d->opcr = 0;
	d->opr = 0;
	d->ipcr = 0;
	d->ivr = 0x0f;
	d->ct_preset = 0;
	d->ct_latched = 0;
	d->ct_ready = 0;
	d->ct_running = 0;
	if (d->outport_cb != NULL)
		d->outport_cb(d->outport_extra, (uint8_t) (d->opr ^ 0xff));
	scn_update_irq(d);
}


void dev_scn2681_set_clock(struct scn2681_data *d, uint32_t xtal_hz,
	uint32_t cpu_hz)
{
	d->xtal_hz = xtal_hz;
	d->cpu_hz = cpu_hz;
}


void dev_scn2681_set_ct_irq(struct scn2681_data *d,
	void (*cb)(void *extra, int asserted), void *extra)
{
	d->ct_irq_cb = cb;
	d->ct_irq_extra = extra;
	d->ct_irq_asserted = 0;
}


void dev_scn2681_set_outport_cb(struct scn2681_data *d,
	void (*cb)(void *extra, uint8_t pins), void *extra)
{
	d->outport_cb = cb;
	d->outport_extra = extra;
	if (d->outport_cb != NULL)
		d->outport_cb(d->outport_extra, (uint8_t) (d->opr ^ 0xff));
}


void dev_scn2681_set_rx_pacing(struct scn2681_data *d, bool paced)
{
	d->rx_paced = paced;
}


int dev_scn2681_console_handle(struct scn2681_data *d, int channel)
{
	return d->ch[channel & 1].console_handle;
}


/*
 *  dev_scn2681_init():
 *
 *  name_a and name_b name the consoles of the two channels; NULL leaves a
 *  channel with nothing connected.
 */
struct scn2681_data *dev_scn2681_init(struct machine *machine,
	const char *irq_path, const char *name_a, int in_use_a,
	const char *name_b, int in_use_b)
{
	struct scn2681_data *d;

	CHECK_ALLOCATION(d = (struct scn2681_data *) malloc(sizeof(*d)));
	memset(d, 0, sizeof(*d));
	d->machine = machine;
	d->ivr = 0x0f;

	d->ch[0].console_handle = name_a == NULL? -1 :
	    console_start_slave(machine, name_a, in_use_a);
	d->ch[1].console_handle = name_b == NULL? -1 :
	    console_start_slave(machine, name_b, in_use_b);

	INTERRUPT_CONNECT(irq_path, d->irq);

	machine_add_tickfunction(machine, dev_scn2681_tick, d,
	    SCN_TICK_SHIFT);

	return d;
}
