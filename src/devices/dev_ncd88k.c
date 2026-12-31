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
 *  COMMENT: Network Computing Devices NCD 19c / MCX (MC88100 X Terminal)
 *
 *  Hardware map and RAM/RAMDAC/keyboard logic referenced from Boot Monitor
 *  V2.7.3 EPROM and MAME's BSD-3-Clause src/mame/ncd/{ncd88k.cpp,
 *  ncd88k_ram.cpp} (AJR, Patrick Mackinlay).
 *
 *  Physical memory map (no MC88200 CMMUs):
 *	0x00000000..0x0003ffff	256 KB Boot Monitor EPROM
 *	0x00c00000..0x00cfffff	AMD Am7990 LANCE Ethernet (RDP +0, RAP +2)
 *	0x01000000..0x0100003f	SCN2681 DUART (stride-4 MSB; OP4-6/IP2 = 93C66)
 *	0x01400000..0x0140001f	Bt458 (19c) / Bt477 (MCX) RAMDAC
 *	0x01440000..0x014c0003	MCX vctrl/mid_210, kbd data/status, msk2
 *	0x01580001		ICD2061A video clock serial interface
 *	0x01cc0000..0x01d40003	Video control & MCX monitor ID registers
 *	0x01d80000..0x01e00003	Interrupt status/mask, soft/timer/vsync clear,
 *				19c kbd data/ack, 312.5 kHz hardware timer
 *	0x02000000..0x03ffffff	NCD88K dynamic RAM controller (address-encoded)
 *	0x04000000..0x07ffffff	Code RAM (2 SIMM slots, up to 64 MB)
 *	0x08000000..0x0dffffff	Data RAM (3 SIMM slots, up to 96 MB)
 *	0x0e000000..0x0e1fffff	2 MB VRAM (19c: 1280x1024x8, stride 2048)
 *	0x0e000000..0x0e3fffff	4 MB VRAM (MCX: 1024x768x8 / 1152x900x8)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_ncd88k.h"
#include "device.h"
#include "devices.h"
#include "display.h"
#include "emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


#define	NCD88K_19C_HZ		15000000U
#define	NCD88K_MCX_HZ		20000000U
#define	NCD88K_TMR_CLK_HZ	(20000000U / 64U)	/*  312.5 kHz  */
#define	NCD88K_DUART_XTAL_HZ	3686400U
#define	NCD88K_VSYNC_HZ		70U

/*  Interrupt bits in m_int / m_msk (0x01d80000):  */
#define	NCD88K_IRQ_SOFT		0x01
#define	NCD88K_IRQ_KBD19C	0x02
#define	NCD88K_IRQ_LANCE	0x04
#define	NCD88K_IRQ_DUART	0x08
#define	NCD88K_IRQ_VSYNC	0x10
#define	NCD88K_IRQ_TIMER	0x40
#define	NCD88K_IRQ_MCX		0x80


/*****************************************************************************
 *  93C66 16-bit Microwire Serial EEPROM (CAT35C104P, 256 x 16-bit)
 */

void ncd88k_eeprom93c66_init(struct eeprom93c66 *e)
{
	int i;

	memset(e, 0, sizeof(*e));
	for (i = 0; i < EEPROM93C66_WORDS; i++)
		e->data[i] = 0xffff;
	e->do_bit = 1;
}

int ncd88k_eeprom93c66_do(const struct eeprom93c66 *e)
{
	return e->do_bit;
}

void ncd88k_eeprom93c66_finish_write(struct eeprom93c66 *e)
{
	e->busy = 0;
	e->do_bit = 1;
}

void ncd88k_eeprom93c66_write_pins(struct eeprom93c66 *e, int cs, int clk,
	int di)
{
	int rising;

	cs = cs ? 1 : 0;
	clk = clk ? 1 : 0;
	di = di ? 1 : 0;
	rising = (clk && !e->clk);
	e->clk = clk;
	e->di = di;

	if (!cs) {
		if (e->cs && e->write_pending) {
			e->write_pending = 0;
			e->busy = 1;
		}
		e->cs = 0;
		e->state = 0;
		e->shift = 0;
		e->bits = 0;
		e->do_bit = 1;
		return;
	}

	if (!e->cs) {
		e->cs = 1;
		e->state = 0;
		e->shift = 0;
		e->bits = 0;
		e->do_bit = e->busy ? 0 : 1;
	}

	if (e->busy) {
		e->do_bit = 0;
		return;
	}

	if (!rising)
		return;

	switch (e->state) {
	case 0:
		/*  Wait for start bit (DI = 1):  */
		if (di) {
			e->state = 1;
			e->shift = 0;
			e->bits = 0;
		}
		break;

	case 1:
		/*  Shift 2-bit opcode + 8-bit address (10 bits total):  */
		e->shift = (e->shift << 1) | (uint32_t) di;
		e->bits++;
		if (e->bits == 10) {
			int op = (int) ((e->shift >> 8) & 3);
			int addr = (int) (e->shift & 0xff);
			e->addr = addr;
			switch (op) {
			case 2:	/*  READ:  */
				e->state = 2;
				e->shift = e->data[e->addr];
				e->bits = 16;
				e->do_bit = 0;	/*  dummy 0 bit  */
				break;
			case 1:	/*  WRITE:  */
				e->state = 3;
				e->shift = 0;
				e->bits = 0;
				break;
			case 3:	/*  ERASE:  */
				if (e->ewen) {
					e->data[e->addr] = 0xffff;
					e->write_pending = 1;
				}
				e->state = 0;
				e->do_bit = 1;
				break;
			case 0:	/*  EWDS / WRAL / ERAL / EWEN:  */
				switch ((addr >> 6) & 3) {
				case 0:
					e->ewen = 0;
					e->state = 0;
					break;
				case 3:
					e->ewen = 1;
					e->state = 0;
					break;
				case 2:	/*  ERAL  */
					if (e->ewen) {
						int i;
						for (i = 0; i < EEPROM93C66_WORDS; i++)
							e->data[i] = 0xffff;
						e->write_pending = 1;
					}
					e->state = 0;
					break;
				case 1:	/*  WRAL  */
					e->state = 4;
					e->shift = 0;
					e->bits = 0;
					break;
				}
				e->do_bit = 1;
				break;
			}
		}
		break;

	case 2:
		/*  Shift out 16 data bits MSB-first:  */
		if (e->bits > 0) {
			e->bits--;
			e->do_bit = (int) ((e->shift >> e->bits) & 1U);
		} else {
			/*  Sequential read wraps to next word:  */
			e->addr = (e->addr + 1) & (EEPROM93C66_WORDS - 1);
			e->shift = e->data[e->addr];
			e->bits = 15;
			e->do_bit = (int) ((e->shift >> 15) & 1U);
		}
		break;

	case 3:
		/*  Shift in 16 data bits MSB-first for WRITE:  */
		e->shift = (e->shift << 1) | (uint32_t) di;
		e->bits++;
		if (e->bits == 16) {
			if (e->ewen) {
				e->data[e->addr] = (uint16_t) e->shift;
				e->write_pending = 1;
			}
			e->state = 0;
			e->do_bit = 1;
		}
		break;

	case 4:
		/*  Shift in 16 data bits MSB-first for WRAL:  */
		e->shift = (e->shift << 1) | (uint32_t) di;
		e->bits++;
		if (e->bits == 16) {
			if (e->ewen) {
				int i;
				for (i = 0; i < EEPROM93C66_WORDS; i++)
					e->data[i] = (uint16_t) e->shift;
				e->write_pending = 1;
			}
			e->state = 0;
			e->do_bit = 1;
		}
		break;
	}
}


/*****************************************************************************
 *  NCD88K Dynamic RAM Controller (5 SIMM slots, 10 banks, 8 ctrl regs)
 */

static void ncd88k_ram_recompute(struct ncd88k_ram *r)
{
	static const uint32_t win_sz[4] = {
		0, 0x00100000U, 0x00400000U, 0x01000000U
	};
	int i;

	for (i = 0; i < NCD88K_RAM_BANKS; i++) {
		r->bank[i].mapped_base = 0;
		r->bank[i].mapped_win = 0;
		r->bank[i].is_code = (i >= 6);
	}

	for (i = 0; i < NCD88K_RAM_REGS; i++) {
		uint32_t c = r->ctrl[i];
		uint32_t ws0 = win_sz[(c >> 18) & 3U];
		uint32_t ws1 = win_sz[(c >> 20) & 3U];

		switch (i) {
		case 0:
			r->bank[0].mapped_base = NCD88K_DATA_BASE;
			r->bank[0].mapped_win = ws0;
			r->bank[1].mapped_base = NCD88K_DATA_BASE +
			    ((c & 0x3ffffU) << 10);
			r->bank[1].mapped_win = ws1;
			break;
		case 1:
			r->bank[2].mapped_base = NCD88K_DATA_BASE +
			    ((c & 0x3ffffU) << 10);
			r->bank[2].mapped_win = ws1;
			break;
		case 2:
			r->bank[3].mapped_base = NCD88K_DATA_BASE +
			    ((c & 0x0ffffU) << 10);
			r->bank[3].mapped_win = ws1;
			break;
		case 3:
			r->bank[4].mapped_base = NCD88K_DATA_BASE +
			    ((c & 0x3ffffU) << 10);
			r->bank[4].mapped_win = ws1;
			break;
		case 4:
			r->bank[5].mapped_base = NCD88K_DATA_BASE +
			    ((c & 0x3ffffU) << 10);
			r->bank[5].mapped_win = ws1;
			break;
		case 5:
			r->bank[6].mapped_base = NCD88K_CODE_BASE;
			r->bank[6].mapped_win = ws0;
			r->bank[7].mapped_base = NCD88K_CODE_BASE +
			    ((c & 0x0ffffU) << 10);
			r->bank[7].mapped_win = ws1;
			break;
		case 6:
			r->bank[8].mapped_base = NCD88K_CODE_BASE +
			    ((c & 0x0ffffU) << 10);
			r->bank[8].mapped_win = ws1;
			break;
		case 7:
			r->bank[9].mapped_base = NCD88K_CODE_BASE +
			    ((c & 0x0ffffU) << 10);
			r->bank[9].mapped_win = ws1;
			break;
		}
	}
}

void ncd88k_ram_init(struct ncd88k_ram *r, const uint32_t slot_sizes[5])
{
	int s;

	memset(r, 0, sizeof(*r));
	for (s = 0; s < NCD88K_RAM_SLOTS; s++) {
		uint32_t sz = slot_sizes[s] & 0x03f00000U;
		r->slot_size[s] = sz;
		/*  2M, 8M, and 32M SIMMs are double-sided (two half banks):  */
		if (sz & 0x02a00000U) {
			uint32_t half = sz >> 1;
			CHECK_ALLOCATION(r->bank[s * 2 + 0].ptr =
			    (uint8_t *) calloc(1, half));
			r->bank[s * 2 + 0].size = half;
			CHECK_ALLOCATION(r->bank[s * 2 + 1].ptr =
			    (uint8_t *) calloc(1, half));
			r->bank[s * 2 + 1].size = half;
		} else if (sz != 0) {
			CHECK_ALLOCATION(r->bank[s * 2 + 0].ptr =
			    (uint8_t *) calloc(1, sz));
			r->bank[s * 2 + 0].size = sz;
		}
	}
	ncd88k_ram_recompute(r);
}

void ncd88k_ram_destroy(struct ncd88k_ram *r)
{
	int i;

	for (i = 0; i < NCD88K_RAM_BANKS; i++) {
		free(r->bank[i].ptr);
		r->bank[i].ptr = NULL;
		r->bank[i].size = 0;
	}
}

void ncd88k_ram_reset(struct ncd88k_ram *r)
{
	memset(r->ctrl, 0, sizeof(r->ctrl));
	ncd88k_ram_recompute(r);
}

bool ncd88k_ram_ctrl_w(struct ncd88k_ram *r, uint32_t offset)
{
	unsigned int reg = (offset >> 22) & 7U;
	uint32_t val = offset & 0x003fffffU;

	if (r->ctrl[reg] == val)
		return false;
	r->ctrl[reg] = val;
	ncd88k_ram_recompute(r);
	return true;
}

bool ncd88k_ram_rw(struct ncd88k_ram *r, uint32_t paddr, uint8_t *buf,
	size_t len, int writeflag)
{
	int i;

	/*  Search highest bank index last (matching later install_ram override):  */
	for (i = NCD88K_RAM_BANKS - 1; i >= 0; i--) {
		struct ncd88k_ram_bank *b = &r->bank[i];
		uint32_t off;
		if (b->size == 0 || b->mapped_win == 0)
			continue;
		if (paddr < b->mapped_base ||
		    paddr - b->mapped_base >= b->mapped_win)
			continue;
		off = (paddr - b->mapped_base) & (b->size - 1U);
		if (off + len <= b->size) {
			if (writeflag == MEM_READ)
				memcpy(buf, b->ptr + off, len);
			else
				memcpy(b->ptr + off, buf, len);
		} else {
			size_t k;
			for (k = 0; k < len; k++) {
				uint32_t pos = ((paddr - b->mapped_base) +
				    (uint32_t) k) & (b->size - 1U);
				if (writeflag == MEM_READ)
					buf[k] = b->ptr[pos];
				else
					b->ptr[pos] = buf[k];
			}
		}
		return true;
	}

	/*  Unpopulated SIMM window: open bus (no bus error):  */
	if (writeflag == MEM_READ)
		memset(buf, 0xff, len);
	return false;
}


/*****************************************************************************
 *  PS/2 AT Keyboard Byte-Level Emulation (for at_ssrt host interface)
 */

static void ncd88k_kbd_pump_rx(struct ncd88k_kbd *k)
{
	if (!k->rx_ready && k->rx_count > 0) {
		k->rx_latch = k->rx_q[k->rx_head];
		k->rx_head = (k->rx_head + 1) % NCD88K_KBD_QSIZE;
		k->rx_count--;
		k->rx_ready = true;
	}
}

void ncd88k_kbd_push_rx(struct ncd88k_kbd *k, uint8_t byte)
{
	if (k->rx_count < NCD88K_KBD_QSIZE) {
		int tail = (k->rx_head + k->rx_count) % NCD88K_KBD_QSIZE;
		k->rx_q[tail] = byte;
		k->rx_count++;
	}
	ncd88k_kbd_pump_rx(k);
}

void ncd88k_kbd_init(struct ncd88k_kbd *k)
{
	memset(k, 0, sizeof(*k));
	k->scancode_set = 2;
	k->scanning = true;
}

uint8_t ncd88k_kbd_read_data(struct ncd88k_kbd *k)
{
	return k->rx_latch;
}

void ncd88k_kbd_ack_rx(struct ncd88k_kbd *k)
{
	k->rx_ready = false;
	ncd88k_kbd_pump_rx(k);
}

void ncd88k_kbd_ack_tx(struct ncd88k_kbd *k)
{
	k->tx_done = false;
}

void ncd88k_kbd_host_write(struct ncd88k_kbd *k, uint8_t byte)
{
	k->tx_done = true;

	if (k->pending_cmd != 0) {
		uint8_t cmd = k->pending_cmd;
		k->pending_cmd = 0;
		ncd88k_kbd_push_rx(k, 0xfa);	/*  ACK  */
		if (cmd == 0xf0) {
			if (byte == 0)
				ncd88k_kbd_push_rx(k, k->scancode_set);
			else if (byte >= 1 && byte <= 3)
				k->scancode_set = byte;
		}
		return;
	}

	switch (byte) {
	case 0xff:	/*  Reset + BAT  */
		k->rx_head = 0;
		k->rx_count = 0;
		k->rx_ready = false;
		k->scancode_set = 2;
		k->scanning = true;
		k->esc_len = 0;
		k->esc_deadline = 0;
		k->hold_next = false;
		k->n_held = 0;
		ncd88k_kbd_push_rx(k, 0xfa);	/*  ACK  */
		ncd88k_kbd_push_rx(k, 0xaa);	/*  BAT OK  */
		break;
	case 0xf2:	/*  Identify MF2 AT keyboard  */
		ncd88k_kbd_push_rx(k, 0xfa);
		ncd88k_kbd_push_rx(k, 0xab);
		ncd88k_kbd_push_rx(k, 0x83);
		break;
	case 0xee:	/*  Echo  */
		ncd88k_kbd_push_rx(k, 0xee);
		break;
	case 0xed:	/*  Set LEDs (1 arg)  */
	case 0xf0:	/*  Get/Set scancode set (1 arg)  */
	case 0xf3:	/*  Set typematic rate (1 arg)  */
		k->pending_cmd = byte;
		ncd88k_kbd_push_rx(k, 0xfa);
		break;
	case 0xf4:	/*  Enable scanning  */
		k->scanning = true;
		ncd88k_kbd_push_rx(k, 0xfa);
		break;
	case 0xf5:	/*  Disable scanning  */
		k->scanning = false;
		ncd88k_kbd_push_rx(k, 0xfa);
		break;
	case 0xf6:	/*  Set defaults  */
		k->scancode_set = 2;
		k->scanning = true;
		ncd88k_kbd_push_rx(k, 0xfa);
		break;
	default:
		ncd88k_kbd_push_rx(k, 0xfa);
		break;
	}
}


/*****************************************************************************
 *  Board state & RAMDAC (Bt458 on 19c, Bt477 on MCX)
 */

struct ncd88k_ramdac {
	uint8_t		addr;
	uint8_t		rgb_idx;
	uint8_t		read_mask;
	uint8_t		blink_mask;
	uint8_t		command;
	uint8_t		control;
	uint8_t		palette[256][3];
	uint8_t		overlay[16][3];
};

struct ncd88k_ram_seg {
	struct ncd88k_ram_bank	*bank;
	uint32_t		offset;
};

struct ncd88k_data {
	int			subsys;
	struct machine		*machine;
	bool			is_mcx;
	uint32_t		cpu_hz;

	struct interrupt	cpu_irq;
	int			irq_asserted;

	uint8_t			*rom;
	struct ncd88k_ram	ram;
	int			n_mapped_devs;
	char			mapped_dev_names[32][32];
	struct ncd88k_ram_seg	mapped_segs[32];

	struct scn2681_data	*duart;
	struct le_data		*lance;
	struct vfb_data		*fb;

	struct eeprom93c66	eeprom;
	uint64_t		eeprom_ready_instr;
	char			*nvram_file;
	uint8_t			duart_ip;

	struct ncd88k_kbd	kbd;
	int			kbd_console_handle;
	struct ncd88k_ramdac	ramdac;

	/*  Serial 3-button Mouse Systems (MSC) mouse on DUART channel A:  */
	int			mouse_buttons;
	uint8_t			mouse_q[32];
	int			mouse_q_head;
	int			mouse_q_len;
	bool			mouse_synced;

	/*  Interrupt controller & board registers:  */
	uint8_t			int_stat;
	uint8_t			int_mask;
	uint8_t			msk2;		/*  MCX secondary IRQ mask  */
	uint8_t			ack;		/*  MCX ctl echo  */
	uint8_t			vctrl;		/*  MCX video ctrl  */
	uint8_t			mid;		/*  MCX monitor ID pins  */
	uint8_t			monitor_cfg;	/*  MCX monitor type (0x62 = 1H0H)  */
	uint8_t			gclk;

	uint32_t		vreg[3];

	/*  NCD88K hardware PixBlt ASIC (0x01c00000..0x01c80000, 0x20000000..0x37ffffff):  */
	uint32_t		blt_pmask;
	uint32_t		blt_mode;
	uint32_t		blt_ctrl;
	int			blt_phase;	/*  0=idle, 1=src, 2=dst_rd, 3=dst_wr  */
	uint32_t		blt_src_q[16];
	int			blt_src_head;
	int			blt_src_tail;
	int			blt_expand_sub;
	uint32_t		blt_dst_addr[16];
	uint32_t		blt_dst_val[16];
	uint32_t		blt_dst_mask[16];
	int			blt_dst_head;
	int			blt_dst_tail;

	/*  MCX VRAM 16-pixel block-write registers (0x4e/0x8e/0xce000000):  */
	uint8_t			mcx_wmask;
	uint8_t			mcx_color;

	/*  312.5 kHz virtual-time hardware timer & VSYNC:  */
	uint16_t		tmr_ctrl;
	uint16_t		tmr_period;
	uint64_t		tmr_next_instr;
	uint64_t		vsync_next_instr;
};

static struct ncd88k_data *ncd88k_nvram_dev;


static uint64_t ncd88k_cur_instrs(const struct ncd88k_data *d)
{
	struct cpu *c = d->machine->cpus[0];
	return (uint64_t) (c->ninstrs + c->n_translated_instrs);
}

static void ncd88k_update_irq(struct ncd88k_data *d)
{
	int active = (d->int_stat & d->int_mask) != 0;

	if (active && !d->irq_asserted)
		INTERRUPT_ASSERT(d->cpu_irq);
	else if (!active && d->irq_asserted)
		INTERRUPT_DEASSERT(d->cpu_irq);
	d->irq_asserted = active;
}

static void ncd88k_set_irq(struct ncd88k_data *d, uint8_t bit, int asserted)
{
	if (asserted)
		d->int_stat |= bit;
	else
		d->int_stat &= (uint8_t) ~bit;
	ncd88k_update_irq(d);
}

static void ncd88k_update_kbd_irq(struct ncd88k_data *d)
{
	int active = d->kbd.rx_ready || d->kbd.tx_done;

	if (d->is_mcx)
		ncd88k_set_irq(d, NCD88K_IRQ_MCX,
		    active && ((d->msk2 & 0x01) != 0));
	else
		ncd88k_set_irq(d, NCD88K_IRQ_KBD19C, active);
}

static void ncd88k_duart_irq_assert(struct interrupt *interrupt)
{
	ncd88k_set_irq((struct ncd88k_data *) interrupt->extra,
	    NCD88K_IRQ_DUART, 1);
}

static void ncd88k_duart_irq_deassert(struct interrupt *interrupt)
{
	ncd88k_set_irq((struct ncd88k_data *) interrupt->extra,
	    NCD88K_IRQ_DUART, 0);
}

static void ncd88k_lance_irq_assert(struct interrupt *interrupt)
{
	ncd88k_set_irq((struct ncd88k_data *) interrupt->extra,
	    NCD88K_IRQ_LANCE, 1);
}

static void ncd88k_lance_irq_deassert(struct interrupt *interrupt)
{
	ncd88k_set_irq((struct ncd88k_data *) interrupt->extra,
	    NCD88K_IRQ_LANCE, 0);
}

static void ncd88k_duart_outport(void *extra, uint8_t pins)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	uint8_t new_ip = d->duart_ip;

	/*  SCN2681 OP5=CS, OP4=DI, OP6=CLK -> 93C66 DO on IP2:  */
	ncd88k_eeprom93c66_write_pins(&d->eeprom,
	    (pins >> 5) & 1, (pins >> 6) & 1, (pins >> 4) & 1);
	if (d->eeprom.busy && d->eeprom_ready_instr == 0)
		d->eeprom_ready_instr = ncd88k_cur_instrs(d) + 2000;
	if (ncd88k_eeprom93c66_do(&d->eeprom))
		new_ip |= (1U << 2);
	else
		new_ip &= (uint8_t) ~(1U << 2);

	/*  Headless serial console loopback (OP0 -> IP6) when no display is
	    attached: Boot Monitor V2.7.3 checks OP0->IP6 (0x0000bfe8) when
	    no PS/2 keyboard responds and automatically switches its console
	    to DUART channel B ("aux").  */
	if (!d->machine->display_md.in_use) {
		if (pins & 0x01)
			new_ip |= (1U << 6);
		else
			new_ip &= (uint8_t) ~(1U << 6);
	}

	if (new_ip != d->duart_ip) {
		d->duart_ip = new_ip;
		dev_scn2681_set_input(d->duart, d->duart_ip);
	}
}


/*****************************************************************************
 *  NVRAM (93C66 EEPROM) persistence
 */

/*
 *  Pre-populate factory-default 93C66 NVRAM (matching Boot Monitor V2.7.3
 *  "nv" -> "L" defaults, with an NCD OUI 00:00:a7 Ethernet MAC and valid
 *  byte checksum at offset 0x001 = sum(bytes[2..511]) & 0xff).
 */
static void ncd88k_nvram_init_defaults(struct ncd88k_data *d)
{
	uint8_t raw[EEPROM93C66_WORDS * 2];
	uint32_t sn = (uint32_t) d->machine->serial_nr;
	unsigned int sum = 0;
	int i;

	memset(raw, 0, sizeof(raw));

	/*  0x002..0x007: Ethernet MAC (configured NIC MAC or NCD OUI):  */
	if (d->machine->nic_mac_set) {
		memcpy(raw + 0x002, d->machine->nic_mac, 6);
	} else {
		raw[0x002] = 0x00;
		raw[0x003] = 0x00;
		raw[0x004] = 0xa7;
		raw[0x005] = d->is_mcx ? 0x1c : 0x19;
		raw[0x006] = (uint8_t) (sn >> 8);
		raw[0x007] = (uint8_t) ((sn & 0xffU) ? (sn & 0xffU) : 0x01U);
	}

	/*  Boot Monitor V2.7.3 X-server default parameters:
	    Bit 4 of byte 0x010 controls autoboot; clear it by default so a
	    blank NVRAM drops cleanly to the interactive '>' Boot Monitor.  */
	raw[0x00c] = 0x0b; raw[0x00d] = 0x98;
	raw[0x00e] = 0x0b; raw[0x00f] = 0x98;
	raw[0x010] = 0x6a; raw[0x011] = 0x85; raw[0x012] = 0x60;
	raw[0x013] = 0xff; raw[0x014] = 0xff; raw[0x015] = 0xff;
	raw[0x01b] = 0xff; raw[0x01c] = 0xff;
	raw[0x01d] = 0xff; raw[0x01e] = 0xff;
	raw[0x021] = 0x08;
	raw[0x051] = 0x81; raw[0x053] = 0x88;
	raw[0x054] = 0x0b; raw[0x055] = 0x98;

	if (d->is_mcx) {
		raw[0x186] = 0x05; raw[0x187] = 0x58;
		/*  Monitor ID string ("1H0H" = 1024x768 @ 70Hz):  */
		raw[0x1b8] = '1'; raw[0x1b9] = 'H';
		raw[0x1ba] = '0'; raw[0x1bb] = 'H';
	} else {
		raw[0x186] = 0x05; raw[0x187] = 0x6c;
	}

	for (i = 2; i < (int) sizeof(raw); i++)
		sum += raw[i];
	raw[0x001] = (uint8_t) (sum & 0xffU);

	for (i = 0; i < EEPROM93C66_WORDS; i++)
		d->eeprom.data[i] =
		    (uint16_t) (((uint16_t) raw[i * 2] << 8) | raw[i * 2 + 1]);
}

static void ncd88k_nvram_load(struct ncd88k_data *d)
{
	FILE *f;
	uint8_t raw[EEPROM93C66_WORDS * 2];
	int i;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "rb");
	if (f == NULL)
		return;
	if (fread(raw, 1, sizeof(raw), f) == sizeof(raw)) {
		for (i = 0; i < EEPROM93C66_WORDS; i++)
			d->eeprom.data[i] =
			    (uint16_t) (((uint16_t) raw[i * 2] << 8) |
			    raw[i * 2 + 1]);
	}
	fclose(f);
}

static void ncd88k_nvram_save(struct ncd88k_data *d)
{
	FILE *f;
	uint8_t raw[EEPROM93C66_WORDS * 2];
	int i;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "wb");
	if (f == NULL)
		return;
	for (i = 0; i < EEPROM93C66_WORDS; i++) {
		raw[i * 2] = (uint8_t) (d->eeprom.data[i] >> 8);
		raw[i * 2 + 1] = (uint8_t) d->eeprom.data[i];
	}
	fwrite(raw, 1, sizeof(raw), f);
	fclose(f);
}

static void ncd88k_nvram_save_atexit(void)
{
	if (ncd88k_nvram_dev != NULL)
		ncd88k_nvram_save(ncd88k_nvram_dev);
}


/*****************************************************************************
 *  RAM dynamic mapping into GXemul memory
 */

DEVICE_ACCESS(ncd88k_ram_bank)
{
	struct ncd88k_ram_seg *seg = (struct ncd88k_ram_seg *) extra;
	struct ncd88k_ram_bank *b = seg->bank;
	uint32_t off = seg->offset + (uint32_t) relative_addr;

	(void) cpu;
	(void) mem;

	if (b->size == 0) {
		if (writeflag == MEM_READ)
			memset(data, 0xff, len);
		return 1;
	}

	off &= (b->size - 1U);
	if (off + len <= b->size) {
		if (writeflag == MEM_READ)
			memcpy(data, b->ptr + off, len);
		else
			memcpy(b->ptr + off, data, len);
	} else {
		size_t i;
		for (i = 0; i < len; i++) {
			uint32_t p = (seg->offset + (uint32_t) relative_addr +
			    (uint32_t) i) & (b->size - 1U);
			if (writeflag == MEM_READ)
				data[i] = b->ptr[p];
			else
				b->ptr[p] = data[i];
		}
	}
	return 1;
}

DEVICE_ACCESS(ncd88k_openbus)
{
	(void) cpu;
	(void) mem;
	(void) relative_addr;
	(void) extra;

	if (writeflag == MEM_READ)
		memset(data, 0xff, len);
	return 1;
}

static void ncd88k_ram_sync_range(struct ncd88k_data *d, uint32_t range_start,
	uint32_t range_end)
{
	struct memory *mem = d->machine->memory;
	uint32_t pts[NCD88K_RAM_BANKS * 2 + 2];
	int npts = 0, i, j;

	pts[npts++] = range_start;
	pts[npts++] = range_end;

	for (i = 0; i < NCD88K_RAM_BANKS; i++) {
		struct ncd88k_ram_bank *b = &d->ram.bank[i];
		uint32_t s, e;
		if (b->size == 0 || b->mapped_win == 0)
			continue;
		s = b->mapped_base;
		e = b->mapped_base + b->mapped_win;
		if (e <= range_start || s >= range_end)
			continue;
		if (s < range_start)
			s = range_start;
		if (e > range_end)
			e = range_end;
		pts[npts++] = s;
		pts[npts++] = e;
	}

	/*  Insertion sort + deduplicate endpoints:  */
	for (i = 1; i < npts; i++) {
		uint32_t key = pts[i];
		j = i - 1;
		while (j >= 0 && pts[j] > key) {
			pts[j + 1] = pts[j];
			j--;
		}
		pts[j + 1] = key;
	}

	for (i = 0; i + 1 < npts; i++) {
		uint32_t s = pts[i], e = pts[i + 1];
		struct ncd88k_ram_bank *winner = NULL;
		int idx;

		if (s >= e || d->n_mapped_devs >= 32)
			continue;

		for (j = NCD88K_RAM_BANKS - 1; j >= 0; j--) {
			struct ncd88k_ram_bank *b = &d->ram.bank[j];
			if (b->size == 0 || b->mapped_win == 0)
				continue;
			if (s >= b->mapped_base &&
			    e <= b->mapped_base + b->mapped_win) {
				winner = b;
				break;
			}
		}

		idx = d->n_mapped_devs++;
		snprintf(d->mapped_dev_names[idx],
		    sizeof(d->mapped_dev_names[idx]), "ncd88k_seg_%d", idx);

		if (winner == NULL) {
			memory_device_register(mem, d->mapped_dev_names[idx],
			    s, e - s, dev_ncd88k_openbus_access, d,
			    DM_DEFAULT, NULL);
		} else {
			d->mapped_segs[idx].bank = winner;
			d->mapped_segs[idx].offset = s - winner->mapped_base;
			if (winner->size >= winner->mapped_win) {
				memory_device_register(mem,
				    d->mapped_dev_names[idx], s, e - s,
				    dev_ncd88k_ram_bank_access,
				    &d->mapped_segs[idx],
				    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
				    DM_READS_HAVE_NO_SIDE_EFFECTS,
				    winner->ptr + (s - winner->mapped_base));
			} else {
				memory_device_register(mem,
				    d->mapped_dev_names[idx], s, e - s,
				    dev_ncd88k_ram_bank_access,
				    &d->mapped_segs[idx],
				    DM_DEFAULT, NULL);
			}
		}
	}
}

static void ncd88k_ram_sync_memory(struct ncd88k_data *d)
{
	struct memory *mem = d->machine->memory;
	int i, j;

	/*  Remove previously registered bank/gap segments:  */
	for (i = 0; i < d->n_mapped_devs; i++) {
		for (j = 0; j < mem->n_mmapped_devices; j++) {
			if (strcmp(mem->devices[j].name,
			    d->mapped_dev_names[i]) == 0) {
				memory_device_remove(mem, j);
				break;
			}
		}
	}
	d->n_mapped_devs = 0;

	ncd88k_ram_sync_range(d, NCD88K_CODE_BASE,
	    NCD88K_CODE_BASE + NCD88K_CODE_SIZE);
	ncd88k_ram_sync_range(d, NCD88K_DATA_BASE,
	    NCD88K_DATA_BASE + NCD88K_DATA_SIZE);

	if (d->machine->cpus != NULL && d->machine->cpus[0] != NULL)
		d->machine->cpus[0]->invalidate_translation_caches(
		    d->machine->cpus[0], 0, INVALIDATE_ALL);
}

DEVICE_ACCESS(ncd88k_ram_ctrl)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;

	(void) cpu;
	(void) mem;
	(void) len;

	if (writeflag == MEM_WRITE) {
		if (ncd88k_ram_ctrl_w(&d->ram, (uint32_t) relative_addr))
			ncd88k_ram_sync_memory(d);
	} else {
		memset(data, 0xff, len);
	}
	return 1;
}


/*****************************************************************************
 *  LANCE DMA into Data RAM (0x08000000 + offset)
 */

static void ncd88k_lance_mem(void *extra, uint32_t addr,
	unsigned char *buf, size_t len, int writeflag)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	ncd88k_ram_rw(&d->ram, NCD88K_DATA_BASE + (addr & 0x00ffffffU),
	    buf, len, writeflag);
}

DEVICE_ACCESS(ncd88k_lance)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	int rap = (relative_addr & 2U) ? 1 : 0;

	(void) mem;

	if (writeflag == MEM_WRITE) {
		uint16_t val = (uint16_t) memory_readmax64(cpu, data, len);
		dev_le_reg_access(cpu, d->lance, rap, MEM_WRITE, val);
	} else {
		uint16_t val = dev_le_reg_access(cpu, d->lance, rap,
		    MEM_READ, 0);
		memory_writemax64(cpu, data, len, val);
	}
	return 1;
}


/*****************************************************************************
 *  RAMDAC (Bt458 on 19c, Bt477 on MCX) -> vfb_data->rgb_palette
 */

static void ncd88k_ramdac_sync_fb(struct ncd88k_data *d, uint8_t idx)
{
	uint8_t r, g, b;

	if (d->fb == NULL)
		return;
	r = d->ramdac.palette[idx][0];
	g = d->ramdac.palette[idx][1];
	b = d->ramdac.palette[idx][2];
	if (d->is_mcx && (d->ramdac.command & 0x02U) == 0) {
		/*  Bt477 6-bit DAC compatibility mode  */
		r = (uint8_t) ((r & 0x3fU) << 2);
		g = (uint8_t) ((g & 0x3fU) << 2);
		b = (uint8_t) ((b & 0x3fU) << 2);
	}
	d->fb->rgb_palette[idx * 3 + 0] = r;
	d->fb->rgb_palette[idx * 3 + 1] = g;
	d->fb->rgb_palette[idx * 3 + 2] = b;
	d->fb->update_x1 = 0;
	d->fb->update_y1 = 0;
	d->fb->update_x2 = d->fb->xsize - 1;
	d->fb->update_y2 = d->fb->ysize - 1;
}

static uint8_t ncd88k_ramdac_read(struct ncd88k_data *d, unsigned int reg)
{
	struct ncd88k_ramdac *r = &d->ramdac;
	uint8_t val = 0;

	if (!d->is_mcx) {
		/*  Bt458: 0=addr, 1=palette, 2=ctrl reg, 3=overlay  */
		switch (reg & 3U) {
		case 0:
			return r->addr;
		case 1:
			val = r->palette[r->addr][r->rgb_idx++];
			if (r->rgb_idx >= 3) {
				r->rgb_idx = 0;
				r->addr++;
			}
			return val;
		case 2:
			switch (r->addr) {
			case 0x04: return r->read_mask;
			case 0x05: return r->blink_mask;
			case 0x06: return r->command;
			case 0x07: return r->control;
			default: return 0;
			}
		case 3:
			val = r->overlay[r->addr & 3U][r->rgb_idx++];
			if (r->rgb_idx >= 3) {
				r->rgb_idx = 0;
				r->addr++;
			}
			return val;
		}
	} else {
		/*  Bt477: 0/3/4/7=addr, 1=palette, 2=read_mask, 5=overlay, 6=cmd  */
		switch (reg & 7U) {
		case 0: case 3: case 4: case 7:
			return r->addr;
		case 1:
			val = r->palette[r->addr][r->rgb_idx++];
			if (r->rgb_idx >= 3) {
				r->rgb_idx = 0;
				r->addr++;
			}
			return val;
		case 2:
			return r->read_mask;
		case 5:
			val = r->overlay[r->addr & 15U][r->rgb_idx++];
			if (r->rgb_idx >= 3) {
				r->rgb_idx = 0;
				r->addr++;
			}
			return val;
		case 6:
			return r->command;
		}
	}
	return 0;
}

static void ncd88k_ramdac_write(struct ncd88k_data *d, unsigned int reg,
	uint8_t val)
{
	struct ncd88k_ramdac *r = &d->ramdac;

	if (!d->is_mcx) {
		switch (reg & 3U) {
		case 0:
			r->addr = val;
			r->rgb_idx = 0;
			break;
		case 1:
			r->palette[r->addr][r->rgb_idx++] = val;
			if (r->rgb_idx >= 3) {
				uint8_t idx = r->addr;
				r->rgb_idx = 0;
				r->addr++;
				ncd88k_ramdac_sync_fb(d, idx);
			}
			break;
		case 2:
			switch (r->addr) {
			case 0x04: r->read_mask = val; break;
			case 0x05: r->blink_mask = val; break;
			case 0x06: r->command = val; break;
			case 0x07: r->control = val; break;
			default: break;
			}
			break;
		case 3:
			r->overlay[r->addr & 3U][r->rgb_idx++] = val;
			if (r->rgb_idx >= 3) {
				r->rgb_idx = 0;
				r->addr++;
			}
			break;
		}
	} else {
		switch (reg & 7U) {
		case 0: case 3: case 4: case 7:
			r->addr = val;
			r->rgb_idx = 0;
			break;
		case 1:
			r->palette[r->addr][r->rgb_idx++] = val;
			if (r->rgb_idx >= 3) {
				uint8_t idx = r->addr;
				r->rgb_idx = 0;
				r->addr++;
				ncd88k_ramdac_sync_fb(d, idx);
			}
			break;
		case 2:
			r->read_mask = val;
			break;
		case 5:
			r->overlay[r->addr & 15U][r->rgb_idx++] = val;
			if (r->rgb_idx >= 3) {
				r->rgb_idx = 0;
				r->addr++;
			}
			break;
		case 6:
			r->command = val;
			break;
		}
	}
}


/*****************************************************************************
 *  Hardware timer & video registers
 */

static void ncd88k_timer_arm(struct ncd88k_data *d)
{
	if ((d->tmr_ctrl & 0x0100U) != 0 && d->tmr_period != 0) {
		uint64_t ticks = ((uint64_t) d->tmr_period * d->cpu_hz) /
		    NCD88K_TMR_CLK_HZ;
		if (ticks < 100)
			ticks = 100;
		d->tmr_next_instr = ncd88k_cur_instrs(d) + ticks;
	} else {
		d->tmr_next_instr = 0;
	}
}

static void ncd88k_update_mid(struct ncd88k_data *d, uint32_t vreg2)
{
	uint8_t mid = 0;
	unsigned int bit;

	for (bit = 0; bit < 4; bit++) {
		unsigned int mode = (d->monitor_cfg >> (bit * 2)) & 3U;
		if (mode == 1)
			mid |= (uint8_t) (1U << bit);
		else if (mode == 2 && ((vreg2 >> 30) & 1U))
			mid |= (uint8_t) (1U << bit);
		else if (mode == 3 && ((vreg2 >> 31) & 1U))
			mid |= (uint8_t) (1U << bit);
	}
	d->mid = mid;
}


/*****************************************************************************
 *  MMIO device handlers
 */

DEVICE_ACCESS(ncd88k_rom_b0)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;

	(void) cpu;
	(void) mem;

	if (relative_addr + len > NCD88K_BANK0_SIZE)
		return 0;
	if (writeflag == MEM_READ)
		memcpy(data, d->rom + relative_addr, len);
	return 1;
}

DEVICE_ACCESS(ncd88k_rom_b1)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;

	(void) cpu;
	(void) mem;

	if (relative_addr + len > NCD88K_BANK1_SIZE)
		return 0;
	if (writeflag == MEM_READ)
		memcpy(data, d->rom + NCD88K_BANK0_SIZE + relative_addr, len);
	return 1;
}

DEVICE_ACCESS(ncd88k_rom_b2)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;

	(void) cpu;
	(void) mem;

	if (relative_addr + len > NCD88K_BANK2_SIZE)
		return 0;
	if (writeflag == MEM_READ)
		memcpy(data, d->rom + NCD88K_BANK0_SIZE + NCD88K_BANK1_SIZE +
		    relative_addr, len);
	return 1;
}

DEVICE_ACCESS(ncd88k_duart)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	int reg = (int) ((relative_addr >> 2) & 0x0f);

	(void) mem;

	/*  SCN2681 mapped at MSB byte of each 32-bit word (umask32 0xff000000):  */
	if (writeflag == MEM_WRITE) {
		uint8_t val = data[0];
		dev_scn2681_write(d->duart, reg, val);
		if (reg <= 2) {
			/*  DUART ChA reconfigured: re-sync Mouse Systems mouse  */
			d->mouse_synced = false;
			d->mouse_q_head = 0;
			d->mouse_q_len = 0;
		}
	} else {
		uint8_t val = dev_scn2681_read(d->duart, reg);
		memset(data, 0, len);
		data[0] = val;
	}
	return 1;
}

static uint8_t ncd88k_io_read8(struct ncd88k_data *d, uint32_t addr)
{
	if (d->is_mcx) {
		switch (addr) {
		case 0x01440000U:
			return (uint8_t) ((d->mid & 0x07U) << 4);
		case 0x01440001U:
			return ncd88k_kbd_read_data(&d->kbd);
		case 0x01480000U:
			return (d->kbd.rx_ready || d->kbd.tx_done) ?
			    0x01U : 0x00U;
		case 0x01480001U:
			return (uint8_t) ((d->kbd.rx_ready ? 0x40U : 0U) |
			    (d->kbd.tx_done ? 0x80U : 0U));
		case 0x014c0000U:
			return d->msk2;
		}
	}

	switch (addr) {
	case 0x01d80000U:
		return d->int_stat;
	case 0x01d80001U:
		if (d->is_mcx)
			return d->ack;
		else {
			/*  Bit 7 echoes ctl bit 7 on 19c color monitor:  */
			uint8_t ks = (uint8_t) ((d->kbd.rx_ready ? 0x10U : 0U) |
			    (d->kbd.tx_done ? 0x20U : 0U));
			return (uint8_t) ((ks ^ 0x10U) | (d->ack & 0x80U));
		}
	case 0x01d80002U:
		if (d->is_mcx)
			return (uint8_t) (((d->mid >> 3) & 1U) << 6);
		return 0;
	case 0x01d80003U:
		if (!d->is_mcx)
			return ncd88k_kbd_read_data(&d->kbd);
		return 0;
	}
	return 0;
}

static void ncd88k_io_write8(struct ncd88k_data *d, uint32_t addr, uint8_t val)
{
	if (d->is_mcx) {
		switch (addr) {
		case 0x01440000U:
			d->vctrl = val;
			return;
		case 0x01440001U:
			if (d->machine->display_md.in_use) {
				ncd88k_kbd_host_write(&d->kbd, val);
				ncd88k_update_kbd_irq(d);
			}
			return;
		case 0x01480001U:
			if (val & 0x40U)
				ncd88k_kbd_ack_rx(&d->kbd);
			if (val & 0x80U)
				ncd88k_kbd_ack_tx(&d->kbd);
			ncd88k_update_kbd_irq(d);
			return;
		case 0x014c0000U:
			d->msk2 = val;
			ncd88k_update_kbd_irq(d);
			return;
		}
	}

	switch (addr) {
	case 0x01d80000U:
		d->int_mask = val;
		ncd88k_update_irq(d);
		break;
	case 0x01d80001U:
		if (val & 1U)
			d->int_stat |= NCD88K_IRQ_SOFT;
		else
			d->int_stat &= (uint8_t) ~NCD88K_IRQ_SOFT;
		if (val & 2U)
			d->int_stat &= (uint8_t) ~NCD88K_IRQ_TIMER;
		if (val & 4U)
			d->int_stat &= (uint8_t) ~NCD88K_IRQ_VSYNC;
		d->ack = val;
		ncd88k_update_irq(d);
		break;
	case 0x01d80002U:
		if (!d->is_mcx && (val & 0x01U)) {
			ncd88k_kbd_ack_tx(&d->kbd);
			ncd88k_update_kbd_irq(d);
		}
		break;
	case 0x01d80003U:
		if (!d->is_mcx && d->machine->display_md.in_use) {
			ncd88k_kbd_host_write(&d->kbd, (uint8_t) (val ^ 1U));
			ncd88k_update_kbd_irq(d);
		}
		break;
	case 0x01e00001U:
		if (!d->is_mcx && (val & 0x01U)) {
			ncd88k_kbd_ack_rx(&d->kbd);
			ncd88k_update_kbd_irq(d);
		}
		break;
	}
}

DEVICE_ACCESS(ncd88k_io)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	uint32_t addr = (uint32_t) (0x01400000ULL + relative_addr);
	uint64_t idata = 0, odata = 0;

	(void) mem;

	/*  0x01400000..0x0140001f: RAMDAC (Bt458 MSB on 19c, Bt477 LSB on MCX)  */
	if (addr >= 0x01400000U && addr < 0x01400020U) {
		unsigned int reg = (addr >> 2) & 7U;
		if (d->is_mcx && (d->vctrl & 0x80) && writeflag == MEM_READ) {
			memset(data, 0xff, len);
			return 1;
		}
		if (writeflag == MEM_WRITE) {
			uint8_t v = d->is_mcx ? data[len - 1] : data[0];
			ncd88k_ramdac_write(d, reg, v);
		} else {
			uint8_t v = ncd88k_ramdac_read(d, reg);
			memset(data, 0, len);
			if (d->is_mcx)
				data[len - 1] = v;
			else
				data[0] = v;
		}
		return 1;
	}

	/*  Byte-addressed board/IRQ/keyboard registers (support 1/2/4-byte BE):  */
	if ((addr >= 0x01440000U && addr < 0x014c0004U) ||
	    (addr >= 0x01d80000U && addr < 0x01d80004U)) {
		size_t i;
		if (writeflag == MEM_WRITE) {
			for (i = 0; i < len; i++)
				ncd88k_io_write8(d, addr + (uint32_t) i,
				    data[i]);
		} else {
			for (i = 0; i < len; i++)
				data[i] = ncd88k_io_read8(d,
				    addr + (uint32_t) i);
		}
		return 1;
	}

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	/*  0x01580001: ICD2061A video clock generator  */
	if (addr == 0x01580001U) {
		if (writeflag == MEM_WRITE)
			d->gclk = (uint8_t) idata;
		goto done;
	}

	/*  0x01800000: keyboard enable  */
	if (addr >= 0x01800000U && addr < 0x01800004U)
		goto done;

	/*  0x01c00000 / 0x01c40000 / 0x01c80000: PixBlt ASIC registers  */
	if (addr == 0x01c00000U) {
		if (writeflag == MEM_WRITE)
			d->blt_pmask = (uint32_t) idata;
		else
			odata = d->blt_pmask;
		goto done;
	}
	if (addr == 0x01c40000U) {
		if (writeflag == MEM_WRITE) {
			d->blt_mode = (uint32_t) idata;
			d->blt_phase = 0;
			d->blt_src_head = d->blt_src_tail = 0;
			d->blt_expand_sub = 0;
			d->blt_dst_head = d->blt_dst_tail = 0;
		} else {
			odata = d->blt_mode;
		}
		goto done;
	}
	if (addr == 0x01c80000U) {
		if (writeflag == MEM_WRITE) {
			d->blt_ctrl = (uint32_t) idata;
			d->blt_phase = 0;
			d->blt_src_head = d->blt_src_tail = 0;
			d->blt_expand_sub = 0;
			d->blt_dst_head = d->blt_dst_tail = 0;
		} else {
			odata = d->blt_ctrl;
		}
		goto done;
	}

	/*  0x01cc0000 / 0x01d00000 / 0x01d40000: video control registers  */
	if (addr == 0x01cc0000U) {
		if (writeflag == MEM_WRITE)
			d->vreg[0] = (uint32_t) idata;
		goto done;
	}
	if (addr == 0x01d00000U) {
		if (writeflag == MEM_WRITE)
			d->vreg[1] = (uint32_t) idata;
		goto done;
	}
	if (addr == 0x01d40000U) {
		if (writeflag == MEM_WRITE) {
			d->vreg[2] = (uint32_t) idata;
			if (d->is_mcx)
				ncd88k_update_mid(d, d->vreg[2]);
		}
		goto done;
	}

	/*  0x01dc0000..0x01dc0003: timer control (+0) & period (+2)  */
	if (addr == 0x01dc0000U && len == 4) {
		if (writeflag == MEM_WRITE) {
			d->tmr_ctrl = (uint16_t) (idata >> 16);
			d->tmr_period = (uint16_t) idata;
			ncd88k_timer_arm(d);
		} else {
			odata = ((uint64_t) d->tmr_ctrl << 16) | d->tmr_period;
		}
		goto done;
	}
	if (addr == 0x01dc0000U && len == 2) {
		if (writeflag == MEM_WRITE) {
			d->tmr_ctrl = (uint16_t) idata;
			ncd88k_timer_arm(d);
		} else {
			odata = d->tmr_ctrl;
		}
		goto done;
	}
	if (addr == 0x01dc0002U && len == 2) {
		if (writeflag == MEM_WRITE) {
			d->tmr_period = (uint16_t) idata;
			ncd88k_timer_arm(d);
		} else {
			odata = d->tmr_period;
		}
		goto done;
	}

	/*  0x01e00000..0x01e00003: 19c kbd RX ack (+0/+1) & timer reload (+2)  */
	if (addr == 0x01e00000U && len == 4) {
		if (writeflag == MEM_WRITE) {
			if (!d->is_mcx && ((idata >> 16) & 0x0001U)) {
				ncd88k_kbd_ack_rx(&d->kbd);
				ncd88k_update_kbd_irq(d);
			}
			ncd88k_timer_arm(d);
		}
		goto done;
	}
	if (!d->is_mcx &&
	    ((addr == 0x01e00000U && len == 2) ||
	     (addr == 0x01e00001U && len == 1))) {
		if (writeflag == MEM_WRITE && (idata & 0x01U)) {
			ncd88k_kbd_ack_rx(&d->kbd);
			ncd88k_update_kbd_irq(d);
		}
		goto done;
	}
	if (addr == 0x01e00002U && len == 2) {
		if (writeflag == MEM_WRITE)
			ncd88k_timer_arm(d);
		goto done;
	}

done:
	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}


/*****************************************************************************
 *  NCD88K PixBlt Graphics Accelerator (0x20000000..0x37ffffff)
 */

static uint32_t ncd88k_blt_read32(struct ncd88k_data *d, uint32_t phys)
{
	uint8_t b[4];

	phys &= ~3U;
	if (phys >= NCD88K_VRAM_BASE && d->fb != NULL &&
	    phys - NCD88K_VRAM_BASE + 4U <= (uint32_t) d->fb->framebuffer_size) {
		memcpy(b, d->fb->framebuffer + (phys - NCD88K_VRAM_BASE), 4);
	} else if (phys >= NCD88K_DATA_BASE && phys < NCD88K_VRAM_BASE) {
		ncd88k_ram_rw(&d->ram, phys, b, 4, MEM_READ);
	} else {
		return 0;
	}
	return ((uint32_t) b[0] << 24) | ((uint32_t) b[1] << 16) |
	    ((uint32_t) b[2] << 8) | (uint32_t) b[3];
}

static void ncd88k_blt_write32(struct ncd88k_data *d, uint32_t phys,
	uint32_t val)
{
	uint8_t b[4];

	phys &= ~3U;
	b[0] = (uint8_t) (val >> 24);
	b[1] = (uint8_t) (val >> 16);
	b[2] = (uint8_t) (val >> 8);
	b[3] = (uint8_t) val;

	if (phys >= NCD88K_VRAM_BASE && d->fb != NULL &&
	    phys - NCD88K_VRAM_BASE + 4U <= (uint32_t) d->fb->framebuffer_size) {
		uint32_t off = phys - NCD88K_VRAM_BASE;
		int y = (int) (off / (uint32_t) d->fb->xsize);
		int x = (int) (off % (uint32_t) d->fb->xsize);
		memcpy(d->fb->framebuffer + off, b, 4);
		if (y < d->fb->visible_ysize && x < d->fb->visible_xsize) {
			int x2 = x + 3;
			if (x2 >= d->fb->visible_xsize)
				x2 = d->fb->visible_xsize - 1;
			if (x < d->fb->update_x1)
				d->fb->update_x1 = x;
			if (x2 > d->fb->update_x2)
				d->fb->update_x2 = x2;
			if (y < d->fb->update_y1)
				d->fb->update_y1 = y;
			if (y > d->fb->update_y2)
				d->fb->update_y2 = y;
		}
	} else if (phys >= NCD88K_DATA_BASE && phys < NCD88K_VRAM_BASE) {
		ncd88k_ram_rw(&d->ram, phys, b, 4, MEM_WRITE);
	}
}

static uint32_t ncd88k_blt_rop(uint32_t rop, uint32_t s, uint32_t dst)
{
	switch (rop & 0x0fU) {
	case 0:  return 0;
	case 1:  return s & dst;
	case 2:  return s & ~dst;
	case 3:  return s;
	case 4:  return ~s & dst;
	case 5:  return dst;
	case 6:  return s ^ dst;
	case 7:  return s | dst;
	case 8:  return ~(s | dst);
	case 9:  return ~(s ^ dst);
	case 10: return ~dst;
	case 11: return s | ~dst;
	case 12: return ~s;
	case 13: return ~s | dst;
	case 14: return ~(s & dst);
	case 15: return 0xffffffffU;
	}
	return s;
}

static uint32_t ncd88k_blt_next_src(struct ncd88k_data *d, uint32_t *pixmask)
{
	unsigned int shift = (d->blt_ctrl >> 16) & 0x1fU;
	uint32_t w0 = 0, w1 = 0, shifted;

	*pixmask = 0xffffffffU;

	if (d->blt_src_tail > 0 && d->blt_src_head >= d->blt_src_tail)
		d->blt_src_head = 0;

	if (d->blt_src_head < d->blt_src_tail)
		w0 = d->blt_src_q[d->blt_src_head & 15];
	if (d->blt_src_head + 1 < d->blt_src_tail)
		w1 = d->blt_src_q[(d->blt_src_head + 1) & 15];
	else if (d->blt_src_tail > 0)
		w1 = d->blt_src_q[0];

	if (shift == 0)
		shifted = w0;
	else
		shifted = (w0 << shift) | (w1 >> (32U - shift));

	if (d->blt_mode & 0x10U) {
		/*  1bpp -> 8bpp color expansion (4 source bits -> 4 pixels):  */
		uint32_t fg = (d->blt_mode >> 16) & 0xffU;
		uint32_t bg = (d->blt_mode >> 8) & 0xffU;
		bool transparent = (d->blt_mode & 0x20U) != 0;
		unsigned int nib = (shifted >> (28U -
		    (unsigned int) d->blt_expand_sub * 4U)) & 0x0fU;
		uint32_t out = 0, pm = 0;
		int p;

		for (p = 0; p < 4; p++) {
			int bit = (int) ((nib >> (3 - p)) & 1U);
			uint32_t sh = (uint32_t) ((3 - p) * 8);
			if (bit) {
				out |= fg << sh;
				pm |= 0xffU << sh;
			} else {
				out |= bg << sh;
				if (!transparent)
					pm |= 0xffU << sh;
			}
		}

		d->blt_expand_sub++;
		if (d->blt_expand_sub >= 8) {
			d->blt_expand_sub = 0;
			if (d->blt_src_head < d->blt_src_tail)
				d->blt_src_head++;
		}
		*pixmask = pm;
		return out;
	}

	if (d->blt_src_head < d->blt_src_tail)
		d->blt_src_head++;
	return shifted;
}

static void ncd88k_blt_exec_write(struct ncd88k_data *d, uint32_t phys)
{
	uint32_t dst_val = 0, edge_mask = 0xffffffffU;
	uint32_t pix_mask, src_val, res, mask;
	uint32_t aligned = phys & ~3U;
	bool found = false;
	int i;

	for (i = d->blt_dst_head; i < d->blt_dst_tail; i++) {
		int slot = i & 15;
		if (d->blt_dst_addr[slot] == aligned) {
			dst_val = d->blt_dst_val[slot];
			edge_mask = d->blt_dst_mask[slot];
			d->blt_dst_addr[slot] = 0;
			if (i == d->blt_dst_head) {
				while (d->blt_dst_head < d->blt_dst_tail &&
				    d->blt_dst_addr[d->blt_dst_head & 15] == 0)
					d->blt_dst_head++;
			}
			found = true;
			break;
		}
	}
	if (!found)
		dst_val = ncd88k_blt_read32(d, aligned);

	src_val = ncd88k_blt_next_src(d, &pix_mask);
	res = ncd88k_blt_rop(d->blt_mode, src_val, dst_val);
	mask = d->blt_pmask & edge_mask & pix_mask;
	ncd88k_blt_write32(d, aligned, (dst_val & ~mask) | (res & mask));
}

DEVICE_ACCESS(ncd88k_blt)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	uint32_t addr = (uint32_t) (0x20000000ULL + relative_addr);
	uint32_t op = (addr >> 27) & 3U;
	uint32_t phys = 0x08000000U | (addr & 0x07ffffffU);

	(void) cpu;
	(void) mem;

	if (writeflag == MEM_READ)
		memset(data, 0, len);

	if (op == 0) {
		/*  0x20000000..0x27ffffff: load source word(s) into SRC FIFO  */
		if (d->blt_phase == 3 || d->blt_phase == 0) {
			d->blt_src_head = d->blt_src_tail = 0;
			d->blt_expand_sub = 0;
		}
		d->blt_phase = 1;
		for (size_t off = 0; off < len; off += 4) {
			uint32_t w = ncd88k_blt_read32(d, phys + (uint32_t) off);
			if (d->blt_src_tail - d->blt_src_head < 16)
				d->blt_src_q[(d->blt_src_tail++) & 15] = w;
		}
	} else if (op == 2) {
		/*  0x30000000..0x37ffffff: latch destination word + edge mask  */
		unsigned int lbit = d->blt_ctrl & 0x1fU;
		unsigned int rbit = (d->blt_ctrl >> 8) & 0x1fU;
		uint32_t lmask = (uint32_t) ((2ULL << lbit) - 1ULL);
		uint32_t rmask = ~((uint32_t) ((1ULL << (31U - rbit)) - 1ULL));
		uint32_t emask = 0xffffffffU;

		if (d->blt_phase != 2) {
			d->blt_phase = 2;
			d->blt_dst_head = d->blt_dst_tail = 0;
		}

		if (len == 2 && (addr & 3U) == 2U)
			emask = lmask & rmask;
		else if (len == 1 && (addr & 3U) == 3U)
			emask = lmask;
		else if (len == 1 && (addr & 3U) == 2U)
			emask = rmask;

		for (size_t off = 0; off < len; off += 4) {
			uint32_t aligned = (phys + (uint32_t) off) & ~3U;
			uint32_t w = ncd88k_blt_read32(d, aligned);
			if (d->blt_dst_tail - d->blt_dst_head < 16) {
				int slot = (d->blt_dst_tail++) & 15;
				d->blt_dst_addr[slot] = aligned;
				d->blt_dst_val[slot] = w;
				d->blt_dst_mask[slot] = emask;
			}
		}
	} else if (op == 1) {
		/*  0x28000000..0x2fffffff: execute ROP + write destination  */
		d->blt_phase = 3;
		for (size_t off = 0; off < len; off += 4)
			ncd88k_blt_exec_write(d, phys + (uint32_t) off);
	}

	return 1;
}

DEVICE_ACCESS(ncd88k_mcx_wmask)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	(void) cpu; (void) mem; (void) relative_addr;

	if (writeflag == MEM_WRITE && len > 0)
		d->mcx_wmask = data[0];
	else if (writeflag == MEM_READ)
		memset(data, d->mcx_wmask, len);
	return 1;
}

DEVICE_ACCESS(ncd88k_mcx_color)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	(void) cpu; (void) mem; (void) relative_addr;

	if (writeflag == MEM_WRITE && len > 0)
		d->mcx_color = data[0];
	else if (writeflag == MEM_READ)
		memset(data, d->mcx_color, len);
	return 1;
}

DEVICE_ACCESS(ncd88k_mcx_blkwr)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	uint32_t base = (uint32_t) (relative_addr & ~15ULL);
	uint8_t wm = d->mcx_wmask;
	uint8_t col = (uint8_t) (d->mcx_color & wm);
	int p;

	(void) cpu;
	(void) mem;

	if (writeflag != MEM_WRITE) {
		memset(data, 0, len);
		return 1;
	}
	if (d->fb == NULL || len < 4 ||
	    base + 16U > (uint32_t) d->fb->framebuffer_size)
		return 1;

	for (p = 0; p < 16; p++) {
		if (data[p & 3] & (1U << (p >> 2))) {
			uint8_t old = d->fb->framebuffer[base + (uint32_t) p];
			d->fb->framebuffer[base + (uint32_t) p] =
			    (uint8_t) ((old & ~wm) | col);
		}
	}

	{
		int y = (int) (base / (uint32_t) d->fb->xsize);
		int x = (int) (base % (uint32_t) d->fb->xsize);
		if (y < d->fb->visible_ysize && x < d->fb->visible_xsize) {
			int x2 = x + 15;
			if (x2 >= d->fb->visible_xsize)
				x2 = d->fb->visible_xsize - 1;
			if (x < d->fb->update_x1)
				d->fb->update_x1 = x;
			if (x2 > d->fb->update_x2)
				d->fb->update_x2 = x2;
			if (y < d->fb->update_y1)
				d->fb->update_y1 = y;
			if (y > d->fb->update_y2)
				d->fb->update_y2 = y;
		}
	}
	return 1;
}

static void ncd88k_kbd_emit_make(struct ncd88k_kbd *k,
	struct ncd88k_key_code kc)
{
	if (k->scancode_set == 3) {
		ncd88k_kbd_push_rx(k, kc.set3);
	} else {
		if (kc.set2_e0)
			ncd88k_kbd_push_rx(k, 0xe0);
		ncd88k_kbd_push_rx(k, kc.set2);
	}
}

static void ncd88k_kbd_emit_break(struct ncd88k_kbd *k,
	struct ncd88k_key_code kc)
{
	if (k->scancode_set == 3) {
		ncd88k_kbd_push_rx(k, 0xf0);
		ncd88k_kbd_push_rx(k, kc.set3);
	} else {
		if (kc.set2_e0)
			ncd88k_kbd_push_rx(k, 0xe0);
		ncd88k_kbd_push_rx(k, 0xf0);
		ncd88k_kbd_push_rx(k, kc.set2);
	}
}

static void ncd88k_kbd_emit_key(struct ncd88k_kbd *k,
	struct ncd88k_key_code kc, int mods)
{
	static const struct {
		int			mod;
		struct ncd88k_key_code	kc;
	} mod_tbl[3] = {
		{ DISPLAY_MOD_CTRL,  { 0x14, false, 0x11 } },
		{ DISPLAY_MOD_ALT,   { 0x11, false, 0x19 } },
		{ DISPLAY_MOD_SHIFT, { 0x12, false, 0x12 } }
	};
	int i;

	for (i = 0; i < 3; i++)
		if (mods & mod_tbl[i].mod)
			ncd88k_kbd_emit_make(k, mod_tbl[i].kc);
	ncd88k_kbd_emit_make(k, kc);

	if (k->hold_next) {
		k->hold_next = false;
		for (i = 2; i >= 0; i--)
			if ((mods & mod_tbl[i].mod) &&
			    k->n_held < NCD88K_KBD_MAX_HELD)
				k->held[k->n_held++] = mod_tbl[i].kc;
		if (k->n_held < NCD88K_KBD_MAX_HELD)
			k->held[k->n_held++] = kc;
		return;
	}

	ncd88k_kbd_emit_break(k, kc);
	for (i = 2; i >= 0; i--)
		if (mods & mod_tbl[i].mod)
			ncd88k_kbd_emit_break(k, mod_tbl[i].kc);
}

static void ncd88k_kbd_emit_char(struct ncd88k_kbd *k, int ch, int mods)
{
	static const struct {
		char	lo;
		char	hi;
		uint8_t	code;
	} map[] = {
		{ 'a', 'A', 0x1c }, { 'b', 'B', 0x32 }, { 'c', 'C', 0x21 },
		{ 'd', 'D', 0x23 }, { 'e', 'E', 0x24 }, { 'f', 'F', 0x2b },
		{ 'g', 'G', 0x34 }, { 'h', 'H', 0x33 }, { 'i', 'I', 0x43 },
		{ 'j', 'J', 0x3b }, { 'k', 'K', 0x42 }, { 'l', 'L', 0x4b },
		{ 'm', 'M', 0x3a }, { 'n', 'N', 0x31 }, { 'o', 'O', 0x44 },
		{ 'p', 'P', 0x4d }, { 'q', 'Q', 0x15 }, { 'r', 'R', 0x2d },
		{ 's', 'S', 0x1b }, { 't', 'T', 0x2c }, { 'u', 'U', 0x3c },
		{ 'v', 'V', 0x2a }, { 'w', 'W', 0x1d }, { 'x', 'X', 0x22 },
		{ 'y', 'Y', 0x35 }, { 'z', 'Z', 0x1a },
		{ '1', '!', 0x16 }, { '2', '@', 0x1e }, { '3', '#', 0x26 },
		{ '4', '$', 0x25 }, { '5', '%', 0x2e }, { '6', '^', 0x36 },
		{ '7', '&', 0x3d }, { '8', '*', 0x3e }, { '9', '(', 0x46 },
		{ '0', ')', 0x45 }, { '-', '_', 0x4e }, { '=', '+', 0x55 },
		{ '[', '{', 0x54 }, { ']', '}', 0x5b }, { '\\', '|', 0x5d },
		{ ';', ':', 0x4c }, { '\'', '"', 0x52 }, { ',', '<', 0x41 },
		{ '.', '>', 0x49 }, { '/', '?', 0x4a }, { '`', '~', 0x0e },
	};
	struct ncd88k_key_code kc;
	size_t i;

	switch (ch) {
	case '\r':
	case '\n':
		kc = (struct ncd88k_key_code){ 0x5a, false, 0x5a };
		ncd88k_kbd_emit_key(k, kc, mods);
		return;
	case ' ':
		kc = (struct ncd88k_key_code){ 0x29, false, 0x29 };
		ncd88k_kbd_emit_key(k, kc, mods);
		return;
	case '\b':
		kc = (struct ncd88k_key_code){ 0x66, false, 0x66 };
		ncd88k_kbd_emit_key(k, kc, mods);
		return;
	case '\t':
		kc = (struct ncd88k_key_code){ 0x0d, false, 0x0d };
		ncd88k_kbd_emit_key(k, kc, mods);
		return;
	case 0x1b:
		kc = (struct ncd88k_key_code){ 0x76, false, 0x08 };
		ncd88k_kbd_emit_key(k, kc, mods);
		return;
	case 0x7f:
		kc = (struct ncd88k_key_code){ 0x66, false, 0x66 };
		ncd88k_kbd_emit_key(k, kc, mods);
		return;
	}

	if (ch > 0 && ch < 32) {
		ch = ch <= 26 ? 'a' + ch - 1 : ch + '@';
		mods |= DISPLAY_MOD_CTRL;
	}

	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if (ch == map[i].lo) {
			kc = (struct ncd88k_key_code){ map[i].code, false,
			    map[i].code };
			ncd88k_kbd_emit_key(k, kc, mods);
			return;
		}
		if (ch == map[i].hi) {
			kc = (struct ncd88k_key_code){ map[i].code, false,
			    map[i].code };
			ncd88k_kbd_emit_key(k, kc, mods | DISPLAY_MOD_SHIFT);
			return;
		}
	}
}

static bool ncd88k_kbd_escape_key(struct ncd88k_kbd *k)
{
	static const struct ncd88k_key_code fkeys[12] = {
		{ 0x05, false, 0x07 },	/*  F1  */
		{ 0x06, false, 0x0f },	/*  F2  */
		{ 0x04, false, 0x17 },	/*  F3  */
		{ 0x0c, false, 0x1f },	/*  F4  */
		{ 0x03, false, 0x27 },	/*  F5  */
		{ 0x0b, false, 0x2f },	/*  F6  */
		{ 0x83, false, 0x37 },	/*  F7  */
		{ 0x0a, false, 0x3f },	/*  F8  */
		{ 0x01, false, 0x47 },	/*  F9  */
		{ 0x09, false, 0x4f },	/*  F10  */
		{ 0x78, false, 0x56 },	/*  F11  */
		{ 0x07, false, 0x5e },	/*  F12  */
	};
	int final = k->esc[k->esc_len - 1];
	int param[3] = { 0, 0, 0 };
	int n = 0, i, mods;
	struct ncd88k_key_code kc = { 0, false, 0 };

	if (k->esc[0] == 'O') {
		if (final < 'P' || final > 'S')
			return false;
		ncd88k_kbd_emit_key(k, fkeys[final - 'P'], 0);
		return true;
	}

	for (i = 1; i < k->esc_len - 1; i++) {
		if (k->esc[i] == ';') {
			if (++n > 2)
				return false;
		} else if (k->esc[i] >= '0' && k->esc[i] <= '9') {
			param[n] = param[n] * 10 + (k->esc[i] - '0');
		} else {
			return false;
		}
	}

	mods = param[1] > 0 ? param[1] - 1 : 0;

	switch (final) {
	case 'A': kc = (struct ncd88k_key_code){ 0x75, true, 0x63 }; break;
	case 'B': kc = (struct ncd88k_key_code){ 0x72, true, 0x60 }; break;
	case 'C': kc = (struct ncd88k_key_code){ 0x74, true, 0x6a }; break;
	case 'D': kc = (struct ncd88k_key_code){ 0x6b, true, 0x61 }; break;
	case 'H': kc = (struct ncd88k_key_code){ 0x6c, true, 0x6e }; break;
	case 'F': kc = (struct ncd88k_key_code){ 0x69, true, 0x65 }; break;
	case 'P':
	case 'Q':
	case 'R':
	case 'S': kc = fkeys[final - 'P']; break;
	case '~':
		if (param[0] == 27) {
			ncd88k_kbd_emit_char(k, param[2], mods);
			return true;
		}
		switch (param[0]) {
		case 2:  kc = (struct ncd88k_key_code){ 0x70, true, 0x67 }; break;
		case 3:  kc = (struct ncd88k_key_code){ 0x71, true, 0x64 }; break;
		case 5:  kc = (struct ncd88k_key_code){ 0x7d, true, 0x6f }; break;
		case 6:  kc = (struct ncd88k_key_code){ 0x7a, true, 0x6d }; break;
		case 11: kc = fkeys[0]; break;
		case 12: kc = fkeys[1]; break;
		case 13: kc = fkeys[2]; break;
		case 14: kc = fkeys[3]; break;
		case 15: kc = fkeys[4]; break;
		case 17: kc = fkeys[5]; break;
		case 18: kc = fkeys[6]; break;
		case 19: kc = fkeys[7]; break;
		case 20: kc = fkeys[8]; break;
		case 21: kc = fkeys[9]; break;
		case 23: kc = fkeys[10]; break;
		case 24: kc = fkeys[11]; break;
		default: break;
		}
		break;
	}

	if (kc.set2 == 0 && kc.set3 == 0)
		return false;

	ncd88k_kbd_emit_key(k, kc, mods);
	return true;
}

void ncd88k_kbd_flush_esc(struct ncd88k_kbd *k)
{
	int i, n = k->esc_len;
	struct ncd88k_key_code esc_kc = { 0x76, false, 0x08 };

	if (n == 0)
		return;
	k->esc_len = 0;
	k->esc_deadline = 0;
	ncd88k_kbd_emit_key(k, esc_kc, 0);
	for (i = 0; i < n; i++)
		ncd88k_kbd_emit_char(k, k->esc[i], 0);
}

void ncd88k_kbd_feed_key(struct ncd88k_kbd *k, int key, uint64_t now,
	uint64_t esc_timeout)
{
	if (key == CONSOLE_KEY_HOLD) {
		k->hold_next = true;
		return;
	}

	if (key == CONSOLE_KEY_UP) {
		while (k->n_held > 0)
			ncd88k_kbd_emit_break(k, k->held[--k->n_held]);
		return;
	}

	if (key < 0 || key > 255)
		return;

	if (k->esc_len < 0) {
		if (key == '[' || key == 'O') {
			k->esc[0] = (unsigned char) key;
			k->esc_len = 1;
			return;
		}
		k->esc_len = 0;
		k->esc_deadline = 0;
		ncd88k_kbd_emit_key(k,
		    (struct ncd88k_key_code){ 0x76, false, 0x08 }, 0);
	} else if (k->esc_len > 0) {
		if (key < 32 || key >= 127 ||
		    k->esc_len >= (int) sizeof(k->esc)) {
			ncd88k_kbd_flush_esc(k);
		} else {
			k->esc[k->esc_len++] = (unsigned char) key;
			if (k->esc[0] == '[' && (key < 0x40 || key > 0x7e))
				return;
			if (ncd88k_kbd_escape_key(k)) {
				k->esc_len = 0;
				k->esc_deadline = 0;
			} else {
				ncd88k_kbd_flush_esc(k);
			}
			return;
		}
	}

	if (key == 0x1b) {
		k->esc_len = -1;
		k->esc_deadline = now + esc_timeout;
		return;
	}

	ncd88k_kbd_emit_char(k, key, 0);
}

void ncd88k_mouse_encode_msc(uint8_t out[5], int dx, int dy, int buttons)
{
	/*  Mouse Systems (MSC) 5-byte serial protocol (9600 8N1):
	    byte 0: 0x80 | (~buttons & 7)  (bit 2=L, bit 1=M, bit 0=R, active-low)
	    byte 1: signed dx1 (right positive)
	    byte 2: signed dy1 (up positive = -dy)
	    byte 3..4: dx2, dy2 (0)  */
	if (dx < -127)
		dx = -127;
	else if (dx > 127)
		dx = 127;
	if (dy < -127)
		dy = -127;
	else if (dy > 127)
		dy = 127;

	out[0] = (uint8_t) (0x80U | ((~buttons) & 7));
	out[1] = (uint8_t) (int8_t) dx;
	out[2] = (uint8_t) (int8_t) (-dy);
	out[3] = 0;
	out[4] = 0;
}

static void ncd88k_mouse_tx(void *extra, uint8_t ch)
{
	(void) extra;
	(void) ch;
}

static void ncd88k_mouse_q_push(struct ncd88k_data *d, uint8_t b)
{
	int cap = (int) sizeof(d->mouse_q);

	if (d->mouse_q_len < cap) {
		int tail = (d->mouse_q_head + d->mouse_q_len) % cap;
		d->mouse_q[tail] = b;
		d->mouse_q_len++;
	}
}

static void ncd88k_mouse_tick(struct ncd88k_data *d)
{
	int cap = (int) sizeof(d->mouse_q);
	int r;

	if (!d->machine->display_md.in_use)
		return;

	/*  Pre-sync Xncd19c's Mouse Systems parser (it discards the first 10
	    bytes on open, then verifies two 5-byte 0x80..0x87 headers).  Wait
	    until DUART channel A receiver is enabled, then send 4 idle
	    packets so the very first user motion/click takes effect.  */
	if (!d->mouse_synced) {
		r = dev_scn2681_receive(d->duart, 0, 0x87);
		if (r > 0) {
			int i;
			d->mouse_synced = true;
			d->mouse_q_head = 0;
			d->mouse_q_len = 0;
			for (i = 0; i < 4; i++)
				ncd88k_mouse_q_push(d, 0x00);
			for (i = 0; i < 3; i++) {
				ncd88k_mouse_q_push(d, 0x87);
				ncd88k_mouse_q_push(d, 0x00);
				ncd88k_mouse_q_push(d, 0x00);
				ncd88k_mouse_q_push(d, 0x00);
				ncd88k_mouse_q_push(d, 0x00);
			}
		}
		return;
	}

	if (d->mouse_q_len == 0) {
		int dx = 0, dy = 0, buttons = 0, fb_nr = 0;
		int cx, cy;

		console_getmouse(&dx, &dy, &buttons, &fb_nr);
		buttons &= 7;
		cx = dx < -127 ? -127 : (dx > 127 ? 127 : dx);
		cy = dy < -127 ? -127 : (dy > 127 ? 127 : dy);
		if (cx != dx || cy != dy)
			console_mouse_coordinate_update(dx - cx, dy - cy,
			    fb_nr);

		if (cx != 0 || cy != 0 || buttons != d->mouse_buttons) {
			uint8_t pkt[5];
			int i;

			d->mouse_buttons = buttons;
			ncd88k_mouse_encode_msc(pkt, cx, cy, buttons);
			for (i = 0; i < 5; i++)
				ncd88k_mouse_q_push(d, pkt[i]);
		}
	}

	if (d->mouse_q_len > 0) {
		r = dev_scn2681_receive(d->duart, 0,
		    d->mouse_q[d->mouse_q_head]);
		if (r > 0) {
			d->mouse_q_head = (d->mouse_q_head + 1) % cap;
			d->mouse_q_len--;
		} else if (r < 0) {
			/*  Receiver disabled (e.g. reset): re-sync on next open  */
			d->mouse_q_len = 0;
			d->mouse_q_head = 0;
			d->mouse_synced = false;
		}
	}
}


/*****************************************************************************
 *  Periodic tick (virtual-time 312.5 kHz timer, 70 Hz VSYNC, keyboard/mouse)
 */

DEVICE_TICK(ncd88k)
{
	struct ncd88k_data *d = (struct ncd88k_data *) extra;
	uint64_t now = ncd88k_cur_instrs(d);
	bool kbd_changed = false;

	(void) cpu;

	/*  93C66 EEPROM self-timed write cycle completion:  */
	if (d->eeprom.busy && now >= d->eeprom_ready_instr) {
		ncd88k_eeprom93c66_finish_write(&d->eeprom);
		d->eeprom_ready_instr = 0;
		if ((d->duart_ip & (1U << 2)) == 0) {
			d->duart_ip |= (1U << 2);
			dev_scn2681_set_input(d->duart, d->duart_ip);
		}
	}

	/*  Hardware timer (IRQ 6):  */
	if (d->tmr_next_instr != 0 && now >= d->tmr_next_instr) {
		uint64_t period = ((uint64_t) d->tmr_period * d->cpu_hz) /
		    NCD88K_TMR_CLK_HZ;
		if (period < 100)
			period = 100;
		d->tmr_next_instr = now + period;
		ncd88k_set_irq(d, NCD88K_IRQ_TIMER, 1);
	}

	/*  70 Hz VSYNC (IRQ 4):  */
	if (now >= d->vsync_next_instr) {
		d->vsync_next_instr = now + (d->cpu_hz / NCD88K_VSYNC_HZ);
		ncd88k_set_irq(d, NCD88K_IRQ_VSYNC, 1);
	}

	/*  Poll SDL2/VNC/console keyboard input into AT keyboard queue:  */
	if (d->kbd_console_handle >= 0) {
		uint64_t esc_timeout = d->cpu_hz / 20U;	/*  50 ms virtual  */

		while (d->kbd.rx_count < NCD88K_KBD_QSIZE / 2 &&
		    console_keyavail(d->kbd_console_handle)) {
			int key = console_readkey(d->kbd_console_handle);
			if (key >= 0) {
				ncd88k_kbd_feed_key(&d->kbd, key, now,
				    esc_timeout);
				kbd_changed = true;
			}
		}

		if (d->kbd.esc_len != 0 &&
		    !console_keyavail(d->kbd_console_handle) &&
		    now >= d->kbd.esc_deadline) {
			ncd88k_kbd_flush_esc(&d->kbd);
			kbd_changed = true;
		}

		if (kbd_changed)
			ncd88k_update_kbd_irq(d);
	}

	/*  Serial Mouse Systems mouse on DUART channel A:  */
	ncd88k_mouse_tick(d);
}


/*****************************************************************************
 *  Public entry points
 */

void dev_ncd88k_set_rom(struct ncd88k_data *d, const unsigned char *image,
	size_t len)
{
	if (len == 0)
		return;
	if (len > NCD88K_PROM_SIZE)
		len = NCD88K_PROM_SIZE;
	memset(d->rom, 0xff, NCD88K_PROM_SIZE);
	memcpy(d->rom, image, len);
}

struct ncd88k_data *dev_ncd88k_init(struct machine *machine)
{
	struct ncd88k_data *d;
	struct memory *mem = machine->memory;
	struct interrupt irq_templ;
	uint32_t slot_sizes[NCD88K_RAM_SLOTS];
	char tmpstr[300];
	bool is_mcx = (machine->machine_subtype == MACHINE_NCD88K_MCX);

	CHECK_ALLOCATION(d = (struct ncd88k_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->is_mcx = is_mcx;
	d->cpu_hz = is_mcx ? NCD88K_MCX_HZ : NCD88K_19C_HZ;
	d->subsys = debugmsg_register_subsystem("ncd88k");
	d->monitor_cfg = 0x62;	/*  1H0H: 1024x768 70Hz default on MCX  */
	d->kbd_console_handle = -1;

	CHECK_ALLOCATION(d->rom = (uint8_t *) malloc(NCD88K_PROM_SIZE));
	memset(d->rom, 0xff, NCD88K_PROM_SIZE);

	/*  Connect MC88100 INT pin:  */
	snprintf(tmpstr, sizeof(tmpstr), "%s", machine->cpus[0]->path);
	INTERRUPT_CONNECT(tmpstr, d->cpu_irq);
	machine->cpus[0]->cd.m88k.immediate_irq = true;

	/*  Configure Code & Data SIMM slots:
	    slots 0..2 = Data (J8/J9/J10 on 19c; J11/J12/onboard on MCX)
	    slots 3..4 = Code (J6/J7 on 19c; J10/onboard on MCX)  */
	memset(slot_sizes, 0, sizeof(slot_sizes));
	if (is_mcx) {
		slot_sizes[0] = 0x00400000U;	/*  J11: 4 MB data  */
		slot_sizes[2] = 0x00400000U;	/*  onboard: 4 MB data  */
		slot_sizes[3] = 0x00400000U;	/*  J10: 4 MB code  */
		slot_sizes[4] = 0x00200000U;	/*  onboard: 2 MB code  */
	} else {
		slot_sizes[0] = 0x00800000U;	/*  J8: 8 MB data  */
		slot_sizes[3] = 0x00400000U;	/*  J6: 4 MB code  */
	}
	ncd88k_ram_init(&d->ram, slot_sizes);

	/*  93C66 serial EEPROM + factory defaults + optional persistence:  */
	ncd88k_eeprom93c66_init(&d->eeprom);
	ncd88k_nvram_init_defaults(d);
	if (machine->nvram_filename != NULL && machine->nvram_filename[0]) {
		CHECK_ALLOCATION(d->nvram_file = strdup(machine->nvram_filename));
		ncd88k_nvram_load(d);
		if (ncd88k_nvram_dev == NULL) {
			ncd88k_nvram_dev = d;
			atexit(ncd88k_nvram_save_atexit);
		}
	}

	/*  PS/2 AT keyboard + input console handle:  */
	ncd88k_kbd_init(&d->kbd);
	d->kbd_console_handle = console_start_slave_inputonly(machine,
	    "ncd88k_kbd", machine->display_md.in_use);
	if (d->kbd_console_handle >= 0)
		console_set_keys_with_modifiers(d->kbd_console_handle);
	if (machine->display_md.in_use)
		machine->main_console_handle = d->kbd_console_handle;

	/*  SCN2681 DUART (0x01000000, IRQ 3):  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.ncd88k_duart", machine->path);
	memset(&irq_templ, 0, sizeof(irq_templ));
	irq_templ.name = tmpstr;
	irq_templ.extra = d;
	irq_templ.interrupt_assert = ncd88k_duart_irq_assert;
	irq_templ.interrupt_deassert = ncd88k_duart_irq_deassert;
	interrupt_handler_register(&irq_templ);

	d->duart = dev_scn2681_init(machine, tmpstr, NULL, 0,
	    "aux", !machine->display_md.in_use);
	dev_scn2681_set_clock(d->duart, NCD88K_DUART_XTAL_HZ, d->cpu_hz);
	dev_scn2681_set_outport_cb(d->duart, ncd88k_duart_outport, d);
	if (machine->display_md.in_use)
		dev_scn2681_connect(d->duart, 0, ncd88k_mouse_tx, d);
	if (!machine->display_md.in_use)
		machine->main_console_handle =
		    dev_scn2681_console_handle(d->duart, 1);

	/*  AMD Am7990 LANCE Ethernet (0x00c00000, IRQ 2, DMA @ 0x08000000):  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.ncd88k_lance", machine->path);
	memset(&irq_templ, 0, sizeof(irq_templ));
	irq_templ.name = tmpstr;
	irq_templ.extra = d;
	irq_templ.interrupt_assert = ncd88k_lance_irq_assert;
	irq_templ.interrupt_deassert = ncd88k_lance_irq_deassert;
	interrupt_handler_register(&irq_templ);

	d->lance = dev_le_mem_init(machine, tmpstr, ncd88k_lance_mem, d);

	/*  Register Boot PROM Bank 0 (0x00000000, 256 KB), Server PROM Bank 1
	    (0x00400000, 1 MB), Server PROM Bank 2 (0x00800000, 1 MB), and
	    open-bus gaps up to LANCE (0x00c00000):  */
	memory_device_register(mem, "ncd88k_rom0", 0x00000000ULL,
	    NCD88K_BANK0_SIZE, dev_ncd88k_rom_b0_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);
	memory_device_register(mem, "ncd88k_gap0", NCD88K_BANK0_SIZE,
	    NCD88K_BANK1_BASE - NCD88K_BANK0_SIZE, dev_ncd88k_openbus_access,
	    d, DM_DEFAULT, NULL);
	memory_device_register(mem, "ncd88k_rom1", NCD88K_BANK1_BASE,
	    NCD88K_BANK1_SIZE, dev_ncd88k_rom_b1_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
	    d->rom + NCD88K_BANK0_SIZE);
	memory_device_register(mem, "ncd88k_gap1",
	    NCD88K_BANK1_BASE + NCD88K_BANK1_SIZE,
	    NCD88K_BANK2_BASE - (NCD88K_BANK1_BASE + NCD88K_BANK1_SIZE),
	    dev_ncd88k_openbus_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "ncd88k_rom2", NCD88K_BANK2_BASE,
	    NCD88K_BANK2_SIZE, dev_ncd88k_rom_b2_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
	    d->rom + NCD88K_BANK0_SIZE + NCD88K_BANK1_SIZE);
	memory_device_register(mem, "ncd88k_gap2",
	    NCD88K_BANK2_BASE + NCD88K_BANK2_SIZE,
	    0x00c00000ULL - (NCD88K_BANK2_BASE + NCD88K_BANK2_SIZE),
	    dev_ncd88k_openbus_access, d, DM_DEFAULT, NULL);

	/*  LANCE (0x00c00000..0x00cfffff):  */
	memory_device_register(mem, "ncd88k_lance", 0x00c00000ULL,
	    0x00100000ULL, dev_ncd88k_lance_access, d, DM_DEFAULT, NULL);

	/*  SCN2681 DUART (0x01000000..0x0100003f):  */
	memory_device_register(mem, "ncd88k_duart", 0x01000000ULL, 0x40ULL,
	    dev_ncd88k_duart_access, d, DM_DEFAULT, NULL);

	/*  Board I/O, RAMDAC, video regs, IRQ, keyboard, timer (0x01400000..0x01efffff):  */
	memory_device_register(mem, "ncd88k_io", 0x01400000ULL,
	    0x00b00000ULL, dev_ncd88k_io_access, d, DM_DEFAULT, NULL);

	/*  NCD88K RAM controller (0x02000000..0x03ffffff):  */
	memory_device_register(mem, "ncd88k_ram_ctrl", 0x02000000ULL,
	    0x02000000ULL, dev_ncd88k_ram_ctrl_access, d, DM_DEFAULT, NULL);

	/*  NCD88K PixBlt graphics accelerator apertures (0x20000000..0x37ffffff):  */
	memory_device_register(mem, "ncd88k_blt", 0x20000000ULL,
	    0x18000000ULL, dev_ncd88k_blt_access, d, DM_DEFAULT, NULL);

	/*  MCX VRAM 16-pixel block-write apertures (0x4e/0x8e/0xce000000):  */
	if (is_mcx) {
		d->mcx_wmask = 0xff;
		memory_device_register(mem, "ncd88k_mcx_wmask", 0x4e000000ULL,
		    0x00400000ULL, dev_ncd88k_mcx_wmask_access, d, DM_DEFAULT,
		    NULL);
		memory_device_register(mem, "ncd88k_mcx_color", 0x8e000000ULL,
		    0x00400000ULL, dev_ncd88k_mcx_color_access, d, DM_DEFAULT,
		    NULL);
		memory_device_register(mem, "ncd88k_mcx_blkwr", 0xce000000ULL,
		    0x00400000ULL, dev_ncd88k_mcx_blkwr_access, d, DM_DEFAULT,
		    NULL);
	}

	/*  Install initial open-bus Code/Data RAM windows (updated on ctrl_w):  */
	ncd88k_ram_sync_memory(d);

	/*  8-bit indexed color framebuffer at 0x0e000000:  */
	if (is_mcx) {
		d->fb = dev_fb_init(machine, mem, NCD88K_VRAM_BASE,
		    VFB_GENERIC, 1024, 768, 1024, 4096, 8, "NCD MCX");
	} else {
		d->fb = dev_fb_init(machine, mem, NCD88K_VRAM_BASE,
		    VFB_GENERIC, 1280, 1024, 2048, 1024, 8, "NCD 19c");
	}

	d->ramdac.read_mask = 0xff;
	d->vsync_next_instr = d->cpu_hz / NCD88K_VSYNC_HZ;

	machine_add_tickfunction(machine, dev_ncd88k_tick, d, 14);
	return d;
}
