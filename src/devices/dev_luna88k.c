/*
 *  Copyright (C) 2018-2021  Anders Gavare.  All rights reserved.
 *  Copyright (C) 2026       Rico Pajarola.  All rights reserved.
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
 *  COMMENT: OMRON LUNA-88K and LUNA-88K2 board devices and control logic
 *
 *  Memory map:
 *	0x00000000..ram_size-1	DRAM (EPROM alias at 0x0 on reset until PROM write)
 *	0x41000000..0x4103ffff	256 KB Boot EPROM
 *	0x43000000..0x430003ff	Fuse ROM (ENADDR on 88K; MNAME=LUNA88K+ on 88K2)
 *	0x45000000..0x45001fff	MK48T02 RTC/NVRAM (88K, stride-4) or
 *				DS1397/DS1287A indexed RTC (88K2, +0 idx, +1 data)
 *	0x47000000..0x470007ff	2 KB banked NVRAM (88K2: 32B window + bank at +0x20)
 *	0x49000000..0x4900000f	PIO-0 (Intel 8255: DIP SW1, DIP SW2, XP/INT ctrl)
 *	0x4d000000..0x4d00000f	PIO-1 (Intel 8255: LCD data, XP INT, LCD/power ctrl)
 *	0x51000000..0x5100000f	SIO (NEC uPD7201A: Ch A RS-232, Ch B kbd/mouse)
 *	0x61000000..0x61000003	OBIO_TAS (hardware test-and-set lock)
 *	0x63000000..0x6300000f	OBIO_CLOCK0..3 (per-CPU 100 Hz timer ack)
 *	0x65000000..0x6500000f	INT_ST_MASK0..3 (per-CPU interrupt status & mask)
 *	0x69000000..0x6900000f	SOFT_INT0..3 (per-CPU software interrupt)
 *	0x6b000000..0x6b00000f	SOFT_INT_FLAG0..3 (software interrupt flag)
 *	0x6d000000..0x6d000013	RESET_CPU0..3 / RESET_CPU_ALL
 *	0x71000000..0x7101ffff	128 KB Tri-Port RAM (shared with LANCE / XP)
 *	0xb1000000..		Framebuffer (via dev_lunafb when display enabled)
 *	0xd0000000		Board check register
 *	0xe1000000		SCSI SPC0 (Fujitsu MB89352), IRQ 3
 *	0xe1000040		SCSI SPC1 (LUNA-88K2 only, Fujitsu MB89352), IRQ 3
 *	0xf1000000		LANCE Am7990 (+0 RDP, +4 RAP, +8 88K2 MAC PROM), IRQ 4
 *	0xfff00000..0xfff07fff	Up to 8 MC88200 CMMUs (I0..D3); unpopulated read 0
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "console.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "guest_time.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/sccreg.h"
#include "thirdparty/luna88k_board.h"
#include "thirdparty/m8820x.h"

#define	TICK_STEPS_SHIFT	14

#define	LUNA88K_TIMER_HZ	100.0
#define	LUNA88K_MAX_CPUS	4
#define	LUNA88K_NVRAM_SIZE	2048
#define	SIO_QUEUE_SIZE		256

#define	BCD(x)			((((x) / 10) << 4) + ((x) % 10))
#define	FROM_BCD(x)		((((x) >> 4) & 0xf) * 10 + ((x) & 0xf))

/*  uPD7201A / i8274 RR0 bits:  */
#define	SIO_RR0_RX_AVAIL	0x01
#define	SIO_RR0_INT_PEND	0x02
#define	SIO_RR0_TX_EMPTY	0x04
#define	SIO_RR0_DCD		0x08
#define	SIO_RR0_CTS		0x20

/*  uPD7201A / i8274 RR1 bits:  */
#define	SIO_RR1_ALL_SENT	0x01

/*  uPD7201A / i8274 WR0 commands (bits 5..3):  */
#define	SIO_CMD_NULL		0x00
#define	SIO_CMD_RESET_EXT	0x10
#define	SIO_CMD_CHAN_RESET	0x18
#define	SIO_CMD_EN_NEXT_RX	0x20
#define	SIO_CMD_RESET_TX_INT	0x28
#define	SIO_CMD_ERR_RESET	0x30
#define	SIO_CMD_EOI		0x38

/*  uPD7201A / i8274 WR1 bits:  */
#define	SIO_WR1_EXT_IE		0x01
#define	SIO_WR1_TX_IE		0x02
#define	SIO_WR1_STATUS_AFFECTS	0x04
#define	SIO_WR1_RX_IE_MASK	0x18

/*  IRQ source bitmasks per level (supports shared interrupts like SPC0/SPC1):  */
#define	IRQ_SRC_SPC0		0x01
#define	IRQ_SRC_SPC1		0x02
#define	IRQ_SRC_LANCE		0x01
#define	IRQ_SRC_SIO		0x01


struct luna88k_irq_hook {
	struct luna88k_data	*d;
	int			level;
	uint8_t			src_bit;
};

struct luna88k_data {
	int			subsys;
	struct machine		*machine;
	bool			is_88k2;
	int			ncpus;

	/*  Boot EPROM and reset overlay at 0x00000000:  */
	uint8_t			*rom;
	uint8_t			*rom_at_0;
	bool			has_rom;
	bool			rom0;

	/*  Interrupt controller:  */
	struct interrupt	cpu_irq[LUNA88K_MAX_CPUS];
	int			irq_active[LUNA88K_MAX_CPUS];
	uint32_t		interrupt_enable[LUNA88K_MAX_CPUS];
	uint8_t			irq_sources[8];		/*  hw sources for levels 1..6  */
	int			clock_irq_pending[LUNA88K_MAX_CPUS];
	uint32_t		softint_pending[LUNA88K_MAX_CPUS];
	struct luna88k_irq_hook	irq_hooks[8];

	/*  100 Hz system timer:  */
	struct timer		*timer;

	/*  Hardware TAS lock (0x61000000):  */
	uint8_t			tas[4];

	/*  Framebuffer flag:  */
	bool			using_framebuffer;

	/*  PIO-0 (0x49000000) and PIO-1 (0x4d000000) 8255 PPIs:  */
	uint8_t			pio0_portc;
	uint8_t			pio0_ctrl;
	uint8_t			pio1_portb;
	uint8_t			pio1_portc;
	uint8_t			pio1_ctrl;
	bool			power_on_seen;

	/*  Front-panel 16x2 LCD on PIO-1:  */
	uint8_t			lcd[40 * 2];
	int			lcd_x;
	int			lcd_y;

	/*  NEC uPD7201A / i8274 SIO (0x51000000):  */
	int			console_handle;
	int			sio_tx_pending[2];
	int			sio_regno[2];
	uint8_t			sio_wr[2][8];
	uint8_t			sio_queue[2][SIO_QUEUE_SIZE];
	int			sio_queue_head[2];
	int			sio_queue_tail[2];
	int			mouse_enable;
	int			mouse_buttons;

	/*  Fuse ROM (0x43000000):  */
	uint32_t		fuse_rom[FUSE_ROM_SPACE / sizeof(uint32_t)];

	/*  NVRAM & RTC:  */
	uint8_t			nvram[LUNA88K_NVRAM_SIZE];
	uint8_t			nvram_page;		/*  88K2 32-byte bank select  */
	uint8_t			mk_ctl;			/*  88K MK48T02 control byte  */
	uint8_t			mk_latch[7];		/*  88K frozen RTC regs  */
	uint8_t			ds_reg_idx;		/*  88K2 DS1397 index  */
	uint8_t			ds_regs[64];		/*  88K2 DS1397 regs/CMOS  */
	time_t			boot_time;
	int64_t			rtc_offset;
	int64_t			rtc_file_offset;
	char			*nvram_file;

	/*  128 KB Tri-Port RAM (0x71000000) & Am7990 LANCE (0xf1000000):  */
	uint8_t			*tri_port_ram;
	struct le_data		*le;
	uint8_t			mac_prom[128];		/*  88K2 82s129.ic18  */
	uint8_t			mac_prom_idx;

	/*  Deferred board reset:  */
	bool			reset_pending;
};

static struct luna88k_data *luna88k_nvram_dev;


/*****************************************************************************
 *  Interrupt controller
 */

static uint32_t luna88k_cpu_pending_bits(struct luna88k_data *d, int cpunr)
{
	uint32_t status = 0;

	/*  Bits 31..26 correspond to levels 6..1.  */
	if (d->clock_irq_pending[cpunr] > 0)
		status |= (1U << 31);	/*  level 6: per-CPU system clock  */
	if (d->irq_sources[5] != 0)
		status |= (1U << 30);	/*  level 5: SIO  */
	if (d->irq_sources[4] != 0)
		status |= (1U << 29);	/*  level 4: LANCE  */
	if (d->irq_sources[3] != 0)
		status |= (1U << 28);	/*  level 3: SCSI (SPC0 / SPC1)  */
	if (d->irq_sources[2] != 0)
		status |= (1U << 27);	/*  level 2: XP / ext  */
	if (d->softint_pending[cpunr] != 0)
		status |= (1U << 26);	/*  level 1: per-CPU softint  */

	return status;
}

static void luna88k_reassert_interrupts(struct luna88k_data *d)
{
	int cpu;

	for (cpu = 0; cpu < d->ncpus; cpu++) {
		uint32_t status = luna88k_cpu_pending_bits(d, cpu);
		uint32_t enable = d->interrupt_enable[cpu];

		if (status & enable) {
			if (!d->irq_active[cpu])
				INTERRUPT_ASSERT(d->cpu_irq[cpu]);
			d->irq_active[cpu] = 1;
		} else {
			if (d->irq_active[cpu])
				INTERRUPT_DEASSERT(d->cpu_irq[cpu]);
			d->irq_active[cpu] = 0;
		}
	}
}

static void luna88k_set_hw_irq(struct luna88k_data *d, int level,
	uint8_t src_bit, int asserted)
{
	if (level < 1 || level > 6)
		return;
	if (asserted)
		d->irq_sources[level] |= src_bit;
	else
		d->irq_sources[level] &= (uint8_t) ~src_bit;
	luna88k_reassert_interrupts(d);
}

static void luna88k_irq_hook_assert(struct interrupt *interrupt)
{
	struct luna88k_irq_hook *h =
	    (struct luna88k_irq_hook *) interrupt->extra;
	luna88k_set_hw_irq(h->d, h->level, h->src_bit, 1);
}

static void luna88k_irq_hook_deassert(struct interrupt *interrupt)
{
	struct luna88k_irq_hook *h =
	    (struct luna88k_irq_hook *) interrupt->extra;
	luna88k_set_hw_irq(h->d, h->level, h->src_bit, 0);
}


/*****************************************************************************
 *  ROM at 0x00000000 overlay and board reset
 */

DEVICE_ACCESS(luna88k_prom);

static void luna88k_invalidate_low_pages(struct luna88k_data *d,
	uint64_t end_addr)
{
	int i;

	for (i = 0; i < d->ncpus; i++) {
		struct cpu *c = d->machine->cpus[i];
		uint64_t a;
		for (a = 0; a < end_addr; a += 0x1000)
			c->invalidate_code_translation(c, a, INVALIDATE_PADDR);
		c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
	}
}

static void luna88k_set_rom0(struct luna88k_data *d, bool on)
{
	struct memory *mem = d->machine->memory;
	int i;

	if (!d->has_rom || on == d->rom0)
		return;
	d->rom0 = on;

	if (on) {
		memory_device_register(mem, "luna88k_rom0", 0,
		    PROM_SPACE, dev_luna88k_prom_access, d,
		    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
		    d->rom_at_0);
	} else {
		/*  On real hardware all CPUs fetch the 3-instruction jump
		    to 0x4100000c simultaneously before CPU 0 unmaps the ROM
		    alias. Because GXemul runs CPUs in chunks, relocate any
		    sibling CPU still sitting inside the 0x0..PROM_SPACE
		    reset alias to its identical address in PROM_ADDR.  */
		for (i = 0; i < d->ncpus; i++) {
			struct cpu *c = d->machine->cpus[i];
			if (c->running && c->pc < PROM_SPACE) {
				c->pc += PROM_ADDR;
				cpu_create_or_reset_tc(c);
			}
		}

		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, "luna88k_rom0") == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
	}

	luna88k_invalidate_low_pages(d, PROM_SPACE);
}

static void luna88k_sio_reset_channel(struct luna88k_data *d, int ch)
{
	memset(d->sio_wr[ch], 0, sizeof(d->sio_wr[ch]));
	d->sio_regno[ch] = 0;
	d->sio_tx_pending[ch] = 0;
}

static void luna88k_do_reset(struct luna88k_data *d)
{
	int i, j;

	memset(d->interrupt_enable, 0, sizeof(d->interrupt_enable));
	memset(d->irq_sources, 0, sizeof(d->irq_sources));
	memset(d->clock_irq_pending, 0, sizeof(d->clock_irq_pending));
	memset(d->softint_pending, 0, sizeof(d->softint_pending));
	memset(d->tas, 0, sizeof(d->tas));
	d->pio0_portc = 0;
	d->pio1_portc = 0;
	d->power_on_seen = false;
	d->nvram_page = 0;
	luna88k_sio_reset_channel(d, 0);
	luna88k_sio_reset_channel(d, 1);
	if (d->le != NULL)
		dev_le_reset(d->le);
	luna88k_reassert_interrupts(d);

	luna88k_set_rom0(d, true);

	for (i = 0; i < d->ncpus; i++) {
		struct cpu *c = d->machine->cpus[i];
		cpu_create_or_reset_tc(c);
		m88k_cpu_reset(c);
		for (j = 0; j < 2; j++) {
			struct m8820x_cmmu *cmmu = c->cd.m88k.cmmu[j];
			if (cmmu != NULL) {
				cmmu->reg[CMMU_IDR] =
				    (M88200_ID << 21) | (9 << 16);
				cmmu->batc[8] = BATC8;
				cmmu->batc[9] = BATC9;
			}
		}
		c->running = true;
	}
}


/*****************************************************************************
 *  SIO (NEC uPD7201A / i8274)
 */

static int sio_queue_nonempty(struct luna88k_data *d, int ch)
{
	return d->sio_queue_head[ch] != d->sio_queue_tail[ch];
}

static int sio_queue_space(struct luna88k_data *d, int ch)
{
	int diff = d->sio_queue_head[ch] - d->sio_queue_tail[ch];
	if (diff <= 0)
		diff += SIO_QUEUE_SIZE;
	return diff;
}

static uint8_t sio_queue_pop(struct luna88k_data *d, int ch)
{
	uint8_t c = d->sio_queue[ch][d->sio_queue_head[ch]++];
	if (d->sio_queue_head[ch] >= SIO_QUEUE_SIZE)
		d->sio_queue_head[ch] = 0;
	return c;
}

static void sio_queue_push(struct luna88k_data *d, int ch, uint8_t c)
{
	d->sio_queue[ch][d->sio_queue_tail[ch]++] = c;
	if (d->sio_queue_tail[ch] >= SIO_QUEUE_SIZE)
		d->sio_queue_tail[ch] = 0;
	if (d->sio_queue_tail[ch] == d->sio_queue_head[ch])
		debugmsg(SUBSYS_DEVICE, "luna88k", VERBOSITY_DEBUG,
		    "sio_queue overrun on channel %d", ch);
}

static int sio_rx_irq_pending(struct luna88k_data *d, int ch)
{
	return ((d->sio_wr[ch][1] & SIO_WR1_RX_IE_MASK) != 0) &&
	    sio_queue_nonempty(d, ch);
}

static int sio_tx_irq_pending(struct luna88k_data *d, int ch)
{
	return ((d->sio_wr[ch][1] & SIO_WR1_TX_IE) != 0) &&
	    d->sio_tx_pending[ch];
}

static void luna88k_update_sio_irq(struct luna88k_data *d)
{
	int assert = sio_rx_irq_pending(d, 0) || sio_tx_irq_pending(d, 0) ||
	    sio_rx_irq_pending(d, 1) || sio_tx_irq_pending(d, 1);

	luna88k_set_hw_irq(d, 5, IRQ_SRC_SIO, assert);
}

static uint8_t luna88k_sio_rr2(struct luna88k_data *d)
{
	uint8_t vec = d->sio_wr[1][2];

	if (!(d->sio_wr[1][1] & SIO_WR1_STATUS_AFFECTS))
		return vec;

	/*  uPD7201A / i8274 vector modification (bits 3..1):  */
	vec &= 0xf1;
	if (sio_rx_irq_pending(d, 0))
		vec |= 0x0c;		/*  Ch A Rx  */
	else if (sio_tx_irq_pending(d, 0))
		vec |= 0x08;		/*  Ch A Tx  */
	else if (sio_rx_irq_pending(d, 1))
		vec |= 0x04;		/*  Ch B Rx  */
	else if (sio_tx_irq_pending(d, 1))
		vec |= 0x00;		/*  Ch B Tx  */
	else
		vec |= 0x06;		/*  No interrupt pending  */

	return vec;
}

DEVICE_ACCESS(luna88k_sio)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int ch = (relative_addr >> 3) & 1;
	int is_cmd = (relative_addr & 4) != 0;
	uint8_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE) {
		if (len == 1)
			idata = data[0];
		else
			idata = (uint8_t) (memory_readmax64(cpu, data, len) >>
			    ((len - 1) * 8));
	}

	if (is_cmd) {
		if (writeflag == MEM_WRITE) {
			int old_tx_ie = d->sio_wr[ch][1] & SIO_WR1_TX_IE;

			if (d->sio_regno[ch] == 0) {
				int regnr = idata & 7;
				int cmd = idata & 0x38;

				switch (cmd) {
				case SIO_CMD_CHAN_RESET:
					luna88k_sio_reset_channel(d, ch);
					regnr = 0;
					break;
				case SIO_CMD_RESET_TX_INT:
					d->sio_tx_pending[ch] = 0;
					break;
				case SIO_CMD_NULL:
				case SIO_CMD_RESET_EXT:
				case SIO_CMD_EN_NEXT_RX:
				case SIO_CMD_ERR_RESET:
				case SIO_CMD_EOI:
				default:
					break;
				}
				d->sio_regno[ch] = regnr;
			} else {
				int regnr = d->sio_regno[ch] & 7;
				d->sio_wr[ch][regnr] = idata;
				d->sio_regno[ch] = 0;
			}

			if ((d->sio_wr[ch][1] & SIO_WR1_TX_IE) && !old_tx_ie)
				d->sio_tx_pending[ch] = 1;

			luna88k_update_sio_irq(d);
		} else {
			int regnr = d->sio_regno[ch] & 7;

			switch (regnr) {
			case 0:
				odata = SIO_RR0_TX_EMPTY | SIO_RR0_DCD |
				    SIO_RR0_CTS;
				if (sio_queue_nonempty(d, ch))
					odata |= SIO_RR0_RX_AVAIL;
				if (ch == 0 && (d->irq_sources[5] & IRQ_SRC_SIO))
					odata |= SIO_RR0_INT_PEND;
				break;
			case 1:
				odata = SIO_RR1_ALL_SENT;
				break;
			case 2:
				odata = (ch == 1) ? luna88k_sio_rr2(d) : 0;
				break;
			default:
				odata = 0;
				break;
			}
			d->sio_regno[ch] = 0;
		}
	} else {
		if (writeflag == MEM_WRITE) {
			if (ch == 0) {
				console_putchar(d->console_handle, idata);
			} else {
				/*  LUNA keyboard / mouse control commands:  */
				if ((idata & 0xe0) == 0x60)
					d->mouse_enable = 1;
				else if ((idata & 0xe0) == 0x20)
					d->mouse_enable = 0;
			}
			d->sio_tx_pending[ch] = 1;
		} else {
			if (sio_queue_nonempty(d, ch))
				odata = sio_queue_pop(d, ch);
			else
				odata = 0;
		}
		luna88k_update_sio_irq(d);
	}

	if (writeflag == MEM_READ) {
		if (len == 1)
			data[0] = odata;
		else
			memory_writemax64(cpu, data, len,
			    ((uint64_t) odata) << ((len - 1) * 8));
	}

	return 1;
}


/*****************************************************************************
 *  PIO-0 (DIP switches / XP control) and PIO-1 (Front LCD / Power)
 */

static uint8_t luna88k_lcd_access(struct luna88k_data *d, int writeflag,
	uint8_t idata)
{
	uint8_t odata = 0;

	/*  PIO-1 Port C: bit 7 = E, bit 6 = RS (1=data, 0=cmd), bit 5 = RW  */
	if (writeflag == MEM_READ) {
		if ((d->pio1_portc & 0x60) == 0x20) {
			/*  Busy flag (bit 7) = 0 (always ready) + address:  */
			odata = (uint8_t) ((d->lcd_y ? 0x40 : 0) |
			    (d->lcd_x & 0x3f));
		} else if ((d->pio1_portc & 0x60) == 0x60) {
			odata = d->lcd[d->lcd_x + 40 * d->lcd_y];
		}
		return odata;
	}

	if (!(d->pio1_portc & 0x80))
		return 0;

	if (d->pio1_portc & 0x40) {
		/*  LCD data write  */
		d->lcd[d->lcd_x + 40 * d->lcd_y] = idata;
		if (++d->lcd_x == 40) {
			d->lcd_x = 0;
			d->lcd_y ^= 1;
		}

		char tmp[64];
		size_t i;
		memcpy(tmp, "LCD: |", 6);
		for (i = 0; i < 16; ++i)
			tmp[6 + i] = (d->lcd[i] >= ' ' && d->lcd[i] < 127) ?
			    (char) d->lcd[i] : ' ';
		for (i = 0; i < 16; ++i)
			tmp[22 + i] = (d->lcd[i + 40] >= ' ' &&
			    d->lcd[i + 40] < 127) ? (char) d->lcd[i + 40] : ' ';
		tmp[38] = '|';
		tmp[39] = '\0';
		debugmsg(SUBSYS_DEVICE, "luna88k", VERBOSITY_INFO, "%s", tmp);
	} else {
		/*  LCD instruction write  */
		if ((idata & 0x80) != 0) {
			d->lcd_x = idata & 0x0f;
			d->lcd_y = (idata & 0x40) ? 1 : 0;
		} else if (idata == 0x01) {
			memset(d->lcd, ' ', sizeof(d->lcd));
			d->lcd_x = 0;
			d->lcd_y = 0;
		} else if (idata == 0x02) {
			d->lcd_x = 0;
			d->lcd_y = 0;
		}
	}

	return 0;
}

static uint8_t luna88k_dipsw1(struct luna88k_data *d)
{
	/*
	 *  DIP SW1 (PIO-0 Port A):
	 *    bit 7 (SW1#1): 1 = Autoboot / Multi-user, 0 = Monitor / Single-user
	 *    bit 6 (SW1#2): 1 = Graphics framebuffer console, 0 = Serial console
	 *    bit 5 (SW1#3): 1 = Don't ask boot filename (OpenBSD)
	 *    bit 4 (SW1#4): 1 = Don't enter UKC (OpenBSD)
	 *    bit 0 (SW1#8): 1 = Normal mode, 0 = Diagnostic mode
	 */
	uint8_t sw1 = 0xb1;
	if (d->using_framebuffer)
		sw1 |= 0x40;
	return sw1;
}

DEVICE_ACCESS(luna88k_pio0)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int reg = (relative_addr >> 2) & 3;
	uint8_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE) {
		if (len == 1)
			idata = data[0];
		else
			idata = (uint8_t) (memory_readmax64(cpu, data, len) >>
			    ((len - 1) * 8));
	}

	switch (reg) {
	case 0:		/*  Port A: DIP SW1  */
		if (writeflag == MEM_READ)
			odata = luna88k_dipsw1(d);
		break;
	case 1:		/*  Port B: DIP SW2  */
		if (writeflag == MEM_READ)
			odata = 0x00;
		break;
	case 2:		/*  Port C: XP reset / INT control  */
		if (writeflag == MEM_WRITE)
			d->pio0_portc = idata;
		else
			odata = d->pio0_portc;
		break;
	case 3:		/*  8255 Control (mode set or Port C BSR)  */
		if (writeflag == MEM_WRITE) {
			if (idata & 0x80) {
				d->pio0_ctrl = idata;
			} else {
				int bit = (idata >> 1) & 7;
				if (idata & 1)
					d->pio0_portc |= (uint8_t) (1U << bit);
				else
					d->pio0_portc &= (uint8_t) ~(1U << bit);
			}
		} else {
			odata = d->pio0_ctrl;
		}
		break;
	}

	if (writeflag == MEM_READ) {
		if (len == 1)
			data[0] = odata;
		else
			memory_writemax64(cpu, data, len,
			    ((uint64_t) odata) << ((len - 1) * 8));
	}

	return 1;
}

DEVICE_ACCESS(luna88k_pio1)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int reg = (relative_addr >> 2) & 3;
	uint8_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE) {
		if (len == 1)
			idata = data[0];
		else
			idata = (uint8_t) (memory_readmax64(cpu, data, len) >>
			    ((len - 1) * 8));
	}

	switch (reg) {
	case 0:		/*  Port A: LCD data  */
		odata = luna88k_lcd_access(d, writeflag, idata);
		break;
	case 1:		/*  Port B: CPU->XP interrupt  */
		if (writeflag == MEM_WRITE)
			d->pio1_portb = idata;
		else
			odata = d->pio1_portb;
		break;
	case 2:		/*  Port C: LCD E/RS/RW, POWER_ON (bit 4), XP_NOREQ (bit 1)  */
		if (writeflag == MEM_WRITE) {
			d->pio1_portc = idata;
		} else {
			odata = (uint8_t) (d->pio1_portc | 0x02);
		}
		break;
	case 3:		/*  8255 Control (mode set or Port C BSR)  */
		if (writeflag == MEM_WRITE) {
			if (idata & 0x80) {
				d->pio1_ctrl = idata;
			} else {
				int bit = (idata >> 1) & 7;
				if (idata & 1) {
					d->pio1_portc |= (uint8_t) (1U << bit);
					if (bit == 4)
						d->power_on_seen = true;
				} else {
					d->pio1_portc &= (uint8_t) ~(1U << bit);
					if (bit == 4 && d->power_on_seen) {
						/*  POWERDOWN requested  */
						int i;
						for (i = 0; i < d->ncpus; i++)
							d->machine->cpus[i]->running = false;
					}
				}
			}
		} else {
			odata = d->pio1_ctrl;
		}
		break;
	}

	if (writeflag == MEM_READ) {
		if (len == 1)
			data[0] = odata;
		else
			memory_writemax64(cpu, data, len,
			    ((uint64_t) odata) << ((len - 1) * 8));
	}

	return 1;
}


/*****************************************************************************
 *  NVRAM and RTC (MK48T02 on LUNA-88K; DS1397 + banked 2 KB NVRAM on LUNA-88K2)
 */

static void luna88k_nvram_save(struct luna88k_data *d)
{
	FILE *f;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "wb");
	if (f == NULL)
		return;
	fwrite(d->nvram, 1, LUNA88K_NVRAM_SIZE, f);
	if (!guest_time_is_set())
		d->rtc_file_offset = d->rtc_offset;
	fprintf(f, "%lld\n", (long long) d->rtc_file_offset);
	fclose(f);
}

static void luna88k_nvram_save_atexit(void)
{
	if (luna88k_nvram_dev != NULL)
		luna88k_nvram_save(luna88k_nvram_dev);
}

static void luna88k_nvram_load(struct luna88k_data *d)
{
	FILE *f;
	long long off;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "rb");
	if (f == NULL)
		return;
	if (fread(d->nvram, 1, LUNA88K_NVRAM_SIZE, f) != LUNA88K_NVRAM_SIZE) {
		memset(d->nvram, 0, LUNA88K_NVRAM_SIZE);
		fclose(f);
		return;
	}
	if (fscanf(f, "%lld", &off) == 1) {
		d->rtc_file_offset = off;
		if (!guest_time_is_set())
			d->rtc_offset = off;
	}
	fclose(f);
}

static void luna88k_seed_prom_nvram(struct luna88k_data *d)
{
	/*  For built-in PROM emulation (no real ROM), seed boot_unit=0 and
	    boot_partition=0 at NVRAM byte offset 0x20 (nv_system[0..1]).  */
	static const char *s[2] = { "boot_unit", "boot_partition" };
	static const char *v[2] = { "0", "0" };
	int si;

	for (si = 0; si < 2; si++) {
		size_t base = 0x20 + (size_t) si * 32;
		memcpy(d->nvram + base, s[si], strlen(s[si]));
		memcpy(d->nvram + base + 16, v[si], strlen(v[si]));
	}
}

static time_t luna88k_rtc_now(struct luna88k_data *d)
{
	time_t now = guest_time_is_set() ? guest_time() : time(NULL);
	return now + (time_t) d->rtc_offset;
}

static void luna88k_mk48t02_latch_now(struct luna88k_data *d)
{
	time_t t = luna88k_rtc_now(d);
	struct tm *tm = gmtime(&t);
	int yr;

	if (tm == NULL)
		return;

	/*  OpenBSD mkclock_get adds 1970 to the BCD year register.  */
	yr = (tm->tm_year + 1900) - 1970;
	if (yr < 0)
		yr = 0;
	yr %= 100;

	d->mk_latch[0] = (uint8_t) BCD(tm->tm_sec);
	d->mk_latch[1] = (uint8_t) BCD(tm->tm_min);
	d->mk_latch[2] = (uint8_t) BCD(tm->tm_hour);
	d->mk_latch[3] = (uint8_t) BCD(tm->tm_wday + 1);
	d->mk_latch[4] = (uint8_t) BCD(tm->tm_mday);
	d->mk_latch[5] = (uint8_t) BCD(tm->tm_mon + 1);
	d->mk_latch[6] = (uint8_t) BCD(yr);
}

static void luna88k_mk48t02_commit(struct luna88k_data *d)
{
	struct tm tm;
	time_t target, now;
	int yr = FROM_BCD(d->mk_latch[6]);

	memset(&tm, 0, sizeof(tm));
	tm.tm_sec = FROM_BCD(d->mk_latch[0] & 0x7f);
	tm.tm_min = FROM_BCD(d->mk_latch[1] & 0x7f);
	tm.tm_hour = FROM_BCD(d->mk_latch[2] & 0x3f);
	tm.tm_mday = FROM_BCD(d->mk_latch[4] & 0x3f);
	tm.tm_mon = FROM_BCD(d->mk_latch[5] & 0x1f) - 1;
	tm.tm_year = yr + 70;

	target = mktime(&tm);
	if (target != (time_t) -1) {
		now = guest_time_is_set() ? guest_time() : time(NULL);
		d->rtc_offset = (int64_t) (target - now);
	}
}

/*
 *  LUNA-88K MK48T02 (0x45000000..0x45001fff, stride-4, big-endian byte 0).
 */
DEVICE_ACCESS(luna88k_mk48t02)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	size_t idx = (size_t) (relative_addr >> 2);
	int lane = (int) (relative_addr & 3);
	uint8_t val = 0;

	if (idx >= LUNA88K_NVRAM_SIZE)
		return 0;

	/*  On 88K, each MK48T02 byte sits in the MSB (byte 0) of a 32-bit word.
	    Allow 1-byte access at lane 0, or 2/4-byte access starting at lane 0.  */
	if (lane != 0) {
		if (writeflag == MEM_READ)
			memset(data, 0, len);
		return 1;
	}

	if (writeflag == MEM_WRITE) {
		if (len == 1)
			val = data[0];
		else
			val = (uint8_t) (memory_readmax64(cpu, data, len) >>
			    ((len - 1) * 8));

		if (idx < 0x7f8) {
			d->nvram[idx] = val;
		} else if (idx == 0x7f8) {
			uint8_t prev = d->mk_ctl;
			d->mk_ctl = val;
			if (!(prev & 0xc0) && (val & 0xc0))
				luna88k_mk48t02_latch_now(d);
			if ((prev & 0x80) && !(val & 0x80))
				luna88k_mk48t02_commit(d);
		} else {
			d->mk_latch[idx - 0x7f9] = val;
		}
		return 1;
	}

	if (idx < 0x7f8) {
		val = d->nvram[idx];
	} else if (idx == 0x7f8) {
		val = d->mk_ctl;
	} else {
		if (!(d->mk_ctl & 0xc0))
			luna88k_mk48t02_latch_now(d);
		val = d->mk_latch[idx - 0x7f9];
	}

	if (len == 1)
		data[0] = val;
	else
		memory_writemax64(cpu, data, len,
		    ((uint64_t) val) << ((len - 1) * 8));

	return 1;
}

/*
 *  LUNA-88K2 DS1397 / DS1287A indexed RTC (0x45000000 index, 0x45000001 data).
 */
static uint8_t luna88k_ds1397_read_reg(struct luna88k_data *d, uint8_t reg)
{
	time_t t;
	struct tm *tm;
	int yr;
	bool binary = (d->ds_regs[0x0b] & 0x04) != 0;

	if (reg >= 64)
		return 0;

	if (reg <= 9 && !(d->ds_regs[0x0b] & 0x80)) {
		t = luna88k_rtc_now(d);
		tm = gmtime(&t);
		if (tm != NULL) {
			/*  OpenBSD dsclock_get adds 1990 to the year register.  */
			yr = (tm->tm_year + 1900) - 1990;
			if (yr < 0)
				yr = 0;
			yr %= 100;

			switch (reg) {
			case 0: return binary ? (uint8_t) tm->tm_sec : (uint8_t) BCD(tm->tm_sec);
			case 2: return binary ? (uint8_t) tm->tm_min : (uint8_t) BCD(tm->tm_min);
			case 4: return binary ? (uint8_t) tm->tm_hour : (uint8_t) BCD(tm->tm_hour);
			case 6: return (uint8_t) (tm->tm_wday + 1);
			case 7: return binary ? (uint8_t) tm->tm_mday : (uint8_t) BCD(tm->tm_mday);
			case 8: return binary ? (uint8_t) (tm->tm_mon + 1) : (uint8_t) BCD(tm->tm_mon + 1);
			case 9: return binary ? (uint8_t) yr : (uint8_t) BCD(yr);
			default: break;
			}
		}
	}

	if (reg == 0x0a)
		return d->ds_regs[0x0a] & 0x7f;		/*  UIP = 0  */
	if (reg == 0x0c) {
		uint8_t v = d->ds_regs[0x0c];
		d->ds_regs[0x0c] = 0;
		return v;
	}
	if (reg == 0x0d)
		return 0x80;				/*  VRT = 1  */

	return d->ds_regs[reg];
}

DEVICE_ACCESS(luna88k_ds1397)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	uint8_t val = 0;

	if (writeflag == MEM_WRITE) {
		val = data[0];
		if ((relative_addr & 1) == 0) {
			d->ds_reg_idx = val & 0x3f;
		} else {
			uint8_t r = d->ds_reg_idx;
			if (r < 64 && r != 0x0c && r != 0x0d) {
				if (r == 0x0a)
					d->ds_regs[r] = val & 0x7f;
				else
					d->ds_regs[r] = val;
			}
		}
		return 1;
	}

	if ((relative_addr & 1) == 0)
		val = d->ds_reg_idx;
	else
		val = luna88k_ds1397_read_reg(d, d->ds_reg_idx);

	data[0] = val;
	if (len > 1)
		memset(data + 1, 0, len - 1);
	return 1;
}

/*
 *  LUNA-88K2 2 KB banked NVRAM (0x47000000..0x4700001f window, 0x47000020 page).
 *  Also allows flat accesses above 0x20 if a guest reads/writes directly.
 */
DEVICE_ACCESS(luna88k_nvram88k2)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;

	if (relative_addr == 0x20 && len == 1) {
		if (writeflag == MEM_WRITE)
			d->nvram_page = data[0] & 0x3f;
		else
			data[0] = d->nvram_page;
		return 1;
	}

	if (relative_addr + len <= 0x20) {
		size_t off = ((size_t) d->nvram_page << 5) +
		    (size_t) relative_addr;
		if (writeflag == MEM_WRITE)
			memcpy(d->nvram + off, data, len);
		else
			memcpy(data, d->nvram + off, len);
		return 1;
	}

	if (relative_addr + len <= LUNA88K_NVRAM_SIZE) {
		if (writeflag == MEM_WRITE)
			memcpy(d->nvram + relative_addr, data, len);
		else
			memcpy(data, d->nvram + relative_addr, len);
		return 1;
	}

	return 0;
}


/*****************************************************************************
 *  PROM, Fuse ROM, TAS, Clock, Interrupt Controller, SoftInt, Reset
 */

DEVICE_ACCESS(luna88k_prom)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;

	if (writeflag == MEM_WRITE) {
		/*  Writing to PROM space switches off the reset ROM alias at 0.  */
		if (d->rom0)
			luna88k_set_rom0(d, false);
		return 1;
	}

	if (d->rom == NULL || relative_addr + len > PROM_SPACE) {
		memset(data, 0, len);
		return 1;
	}

	memcpy(data, d->rom + relative_addr, len);
	return 1;
}

DEVICE_ACCESS(luna88k_fuserom)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	size_t idx = (size_t) (relative_addr >> 2);
	uint32_t word;

	if (idx >= FUSE_ROM_SPACE / sizeof(uint32_t))
		return 0;

	if (writeflag == MEM_WRITE) {
		if (len == 4)
			d->fuse_rom[idx] = (uint32_t) memory_readmax64(cpu, data, len);
		return 1;
	}

	word = d->fuse_rom[idx];
	if (len == 4) {
		memory_writemax64(cpu, data, 4, word);
	} else if (len == 1) {
		int shift = (3 - (int) (relative_addr & 3)) * 8;
		data[0] = (uint8_t) (word >> shift);
	} else {
		memory_writemax64(cpu, data, len, word >> ((4 - len) * 8));
	}
	return 1;
}

DEVICE_ACCESS(luna88k_tas)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;

	if (relative_addr + len > 4)
		return 0;

	if (writeflag == MEM_WRITE)
		memcpy(d->tas + relative_addr, data, len);
	else
		memcpy(data, d->tas + relative_addr, len);
	return 1;
}

DEVICE_ACCESS(luna88k_clock)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int cpunr = (int) ((relative_addr >> 2) & 3);
	uint32_t odata = 0;

	if (d->clock_irq_pending[cpunr] > 0) {
		odata = (1U << OBIO_CLK_INTR);
		d->clock_irq_pending[cpunr]--;
	}
	luna88k_reassert_interrupts(d);

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}

DEVICE_ACCESS(luna88k_intc)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int cpunr = (int) ((relative_addr >> 2) & 3);
	uint32_t odata = 0;

	if (writeflag == MEM_WRITE) {
		uint32_t idata = (uint32_t) memory_readmax64(cpu, data, len);
		d->interrupt_enable[cpunr] = idata & 0xfc000000U;
		luna88k_reassert_interrupts(d);
	} else {
		uint32_t mask = d->interrupt_enable[cpunr];
		uint32_t active = luna88k_cpu_pending_bits(d, cpunr) & mask;
		uint32_t highest = 0;
		int lv;

		for (lv = 1; lv <= 6; lv++) {
			if (active & (1U << (25 + lv)))
				highest = (uint32_t) lv;
		}
		odata = (highest << 29) | ((mask >> 8) & 0x00fc0000U);
		memory_writemax64(cpu, data, len, odata);
	}

	return 1;
}

DEVICE_ACCESS(luna88k_softint)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int cpunr = (int) ((relative_addr >> 2) & 3);

	if (writeflag == MEM_WRITE) {
		uint32_t idata = (uint32_t) memory_readmax64(cpu, data, len);
		d->softint_pending[cpunr] = (idata != 0) ? idata : 1;
	} else {
		/*  Reading SOFT_INT clears the software interrupt for this CPU.  */
		uint32_t odata = d->softint_pending[cpunr];
		d->softint_pending[cpunr] = 0;
		memory_writemax64(cpu, data, len, odata);
	}

	luna88k_reassert_interrupts(d);
	return 1;
}

DEVICE_ACCESS(luna88k_softint_flag)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int cpunr = (relative_addr == 0 && cpu != NULL &&
	    cpu->cpu_id >= 0 && cpu->cpu_id < LUNA88K_MAX_CPUS) ?
	    cpu->cpu_id : (int) ((relative_addr >> 2) & 3);

	if (writeflag == MEM_WRITE) {
		d->softint_pending[cpunr] = 0;
		luna88k_reassert_interrupts(d);
	} else {
		uint32_t odata = d->softint_pending[cpunr] ? 0x80000000U : 0;
		memory_writemax64(cpu, data, len, odata);
	}
	return 1;
}

DEVICE_ACCESS(luna88k_reset)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int reg = (int) (relative_addr >> 2);

	if (writeflag == MEM_READ) {
		memory_writemax64(cpu, data, len, 0);
		return 1;
	}

	if (reg == 4) {
		/*  RESET_CPU_ALL (0x6d000010)  */
		if (d->has_rom) {
			d->reset_pending = true;
		} else {
			int i;
			for (i = 0; i < d->ncpus; i++)
				d->machine->cpus[i]->running = false;
		}
	} else if (reg >= 0 && reg < d->ncpus) {
		/*  RESET_CPU0..3  */
		if (d->has_rom) {
			struct cpu *c = d->machine->cpus[reg];
			m88k_cpu_reset(c);
			c->running = true;
		} else {
			d->machine->cpus[reg]->running = false;
		}
	}

	return 1;
}


/*****************************************************************************
 *  Tri-Port RAM (0x71000000) and Am7990 LANCE (0xf1000000)
 */

static void luna88k_le_mem(void *extra, uint32_t addr,
	unsigned char *buf, size_t len, int writeflag)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	uint32_t mask = (uint32_t) (TRI_PORT_RAM_SPACE - 1);
	size_t i;

	if (writeflag == MEM_READ) {
		for (i = 0; i < len; i++)
			buf[i] = d->tri_port_ram[(addr + i) & mask];
	} else {
		for (i = 0; i < len; i++)
			d->tri_port_ram[(addr + i) & mask] = buf[i];
	}
}

DEVICE_ACCESS(luna88k_tri_port_ram)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;

	if (relative_addr + len > TRI_PORT_RAM_SPACE)
		return 0;

	if (writeflag == MEM_WRITE)
		memcpy(d->tri_port_ram + relative_addr, data, len);
	else
		memcpy(data, d->tri_port_ram + relative_addr, len);
	return 1;
}

DEVICE_ACCESS(luna88k_lance)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	uint32_t off = (uint32_t) relative_addr;

	/*  LUNA-88K2 82s129.ic18 Ethernet MAC PROM at 0xf1000008:  */
	if (off == 8 && d->is_88k2) {
		if (writeflag == MEM_WRITE) {
			uint32_t v = (uint32_t) memory_readmax64(cpu, data, len);
			d->mac_prom_idx = (uint8_t) ((v >> 16) & 0xff);
		} else {
			uint8_t b = d->mac_prom[d->mac_prom_idx >> 1];
			uint8_t nib = (d->mac_prom_idx & 1) ? (b & 0xf) : (b >> 4);
			uint32_t odata = ((uint32_t) nib) << 16;
			memory_writemax64(cpu, data, len, odata);
		}
		return 1;
	}

	if (off != 0 && off != 4)
		return 0;

	int rap = (off == 4);

	if (writeflag == MEM_WRITE) {
		uint64_t raw = memory_readmax64(cpu, data, len);
		uint16_t val = (len == 4) ? (uint16_t) (raw >> 16) : (uint16_t) raw;
		dev_le_reg_access(cpu, d->le, rap, MEM_WRITE, val);
	} else {
		uint16_t val = dev_le_reg_access(cpu, d->le, rap, MEM_READ, 0);
		if (len == 4)
			memory_writemax64(cpu, data, 4, ((uint32_t) val) << 16);
		else
			memory_writemax64(cpu, data, len, val);
	}

	return 1;
}


/*****************************************************************************
 *  Board check register (0xd0000000) & unpopulated CMMU slots
 */

DEVICE_ACCESS(luna88k_board_check)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;

	if (writeflag == MEM_READ) {
		/*  Bits are active-low (1 = board absent):
		    return 0xffffffff when headless, or bit 6 clear?  */
		uint32_t val = d->using_framebuffer ? 0xfffffeffU : 0xffffffffU;
		memory_writemax64(cpu, data, len, val);
	}
	return 1;
}

/*
 *  LUNA-88K2 PC-9801 C-bus expansion space (PC_BASE, 0x90000000..0x91ffffff).
 *  Includes the active-low C-bus interrupt status/clear register at 0x91100000
 *  (0xff = no interrupts pending).  Unpopulated slots read as 0xff.
 */
DEVICE_ACCESS(luna88k_cbus)
{
	(void) extra;
	(void) cpu;
	(void) relative_addr;

	if (writeflag == MEM_READ)
		memset(data, 0xff, len);
	return 1;
}

DEVICE_ACCESS(luna88k_empty_cmmu)
{
	(void) extra;

	/*  Unpopulated CMMU slots read as 0 without raising a bus error,
	    so OpenBSD's m8820x_probe_cmmus() and the OMRON ROM detect the
	    exact CPU count cleanly.  */
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}


/*****************************************************************************
 *  Timer & device tick (console input, keyboard/mouse, deferred reset)
 */

static void luna88k_timer_tick(struct timer *t, void *extra)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;
	int c;

	(void) t;

	for (c = 0; c < d->ncpus; c++) {
		if (!d->machine->cpus[c]->running)
			continue;
		d->clock_irq_pending[c]++;
		if (d->clock_irq_pending[c] > (int) LUNA88K_TIMER_HZ)
			d->clock_irq_pending[c] = 1;
	}
	luna88k_reassert_interrupts(d);
}

DEVICE_TICK(luna88k)
{
	struct luna88k_data *d = (struct luna88k_data *) extra;

	(void) cpu;

	if (d->reset_pending) {
		d->reset_pending = false;
		luna88k_do_reset(d);
		return;
	}

	/*  Serial console input (Ch A):  */
	if (!d->using_framebuffer) {
		while (sio_queue_space(d, 0) > 2 &&
		    console_charavail(d->console_handle)) {
			int c = console_readchar(d->console_handle);
			sio_queue_push(d, 0, (uint8_t) c);
		}
	}

	/*  Keyboard and mouse (Ch B) when framebuffer console is active:  */
	if (d->using_framebuffer) {
		while (sio_queue_space(d, 1) > 7 &&
		    console_charavail(d->console_handle)) {
			int c = console_readchar(d->console_handle);
			int shifted = 0;
			int controlled = 0;
			int sc = 0;

			if (c >= 'A' && c <= 'Z') {
				shifted = 1;
				c += 'a' - 'A';
			}
			if (c >= 1 && c <= 26) {
				controlled = 1;
				c += 'a' - 1;
			}

			switch (c) {
			case 'a':	sc = 0x42;	break;
			case 'b':	sc = 0x56;	break;
			case 'c':	sc = 0x54;	break;
			case 'd':	sc = 0x44;	break;
			case 'e':	sc = 0x34;	break;
			case 'f':	sc = 0x45;	break;
			case 'g':	sc = 0x46;	break;
			case 'h':	sc = 0x47;	break;
			case 'i':	sc = 0x39;	break;
			case 'j':	sc = 0x48;	break;
			case 'k':	sc = 0x49;	break;
			case 'l':	sc = 0x4a;	break;
			case 'm':	sc = 0x58;	break;
			case 'n':	sc = 0x57;	break;
			case 'o':	sc = 0x3a;	break;
			case 'p':	sc = 0x3b;	break;
			case 'q':	sc = 0x32;	break;
			case 'r':	sc = 0x35;	break;
			case 's':	sc = 0x43;	break;
			case 't':	sc = 0x36;	break;
			case 'u':	sc = 0x38;	break;
			case 'v':	sc = 0x55;	break;
			case 'w':	sc = 0x33;	break;
			case 'x':	sc = 0x53;	break;
			case 'y':	sc = 0x37;	break;
			case 'z':	sc = 0x52;	break;
			case '1':	sc = 0x22;	break;
			case '2':	sc = 0x23;	break;
			case '3':	sc = 0x24;	break;
			case '4':	sc = 0x25;	break;
			case '5':	sc = 0x26;	break;
			case '6':	sc = 0x27;	break;
			case '7':	sc = 0x28;	break;
			case '8':	sc = 0x29;	break;
			case '9':	sc = 0x2a;	break;
			case '0':	sc = 0x2b;	break;
			case '-':	sc = 0x2c;	break;
			case '^':	sc = 0x2d;	break;
			case '\\':	sc = 0x2e;	break;
			case '!':	sc = 0x22; shifted = 1;	break;
			case '"':	sc = 0x23; shifted = 1;	break;
			case '#':	sc = 0x24; shifted = 1;	break;
			case '$':	sc = 0x25; shifted = 1;	break;
			case '%':	sc = 0x26; shifted = 1;	break;
			case '&':	sc = 0x27; shifted = 1;	break;
			case '\'':	sc = 0x28; shifted = 1;	break;
			case '(':	sc = 0x29; shifted = 1;	break;
			case ')':	sc = 0x2a; shifted = 1;	break;
			case '=':	sc = 0x2c; shifted = 1;	break;
			case '~':	sc = 0x2d; shifted = 1;	break;
			case '|':	sc = 0x2e; shifted = 1;	break;
			case '@':	sc = 0x3c;	break;
			case '[':	sc = 0x3d;	break;
			case ';':	sc = 0x4b;	break;
			case ':':	sc = 0x4c;	break;
			case ']':	sc = 0x4d;	break;
			case ',':	sc = 0x59;	break;
			case '.':	sc = 0x5a;	break;
			case '/':	sc = 0x5b;	break;
			case '_':	sc = 0x5c;	break;
			case '`':	sc = 0x3c; shifted = 1;	break;
			case '{':	sc = 0x3d; shifted = 1;	break;
			case '+':	sc = 0x4b; shifted = 1;	break;
			case '*':	sc = 0x4c; shifted = 1;	break;
			case '}':	sc = 0x4d; shifted = 1;	break;
			case '<':	sc = 0x59; shifted = 1;	break;
			case '>':	sc = 0x5a; shifted = 1;	break;
			case '?':	sc = 0x5b; shifted = 1;	break;
			case '\t':	sc = 0x09;	break;
			case 27:	sc = 0x10;	break;
			case '\b':	sc = 0x11;	break;
			case '\r':	sc = 0x12;	break;
			case ' ':	sc = 0x14;	break;
			case '\x7f':	sc = 0x15;	break;
			}

			if (sc > 0) {
				if (sc <= 0x15)
					controlled = 0;
				if (shifted)
					sio_queue_push(d, 1, 0x0d);
				if (controlled)
					sio_queue_push(d, 1, 0x0a);
				sio_queue_push(d, 1, (uint8_t) sc);
				sio_queue_push(d, 1, (uint8_t) (sc | 0x80));
				if (controlled)
					sio_queue_push(d, 1, 0x0a | 0x80);
				if (shifted)
					sio_queue_push(d, 1, 0x0d | 0x80);
			}
		}

		if (sio_queue_space(d, 1) > 4 && d->mouse_enable) {
			int mouse_buttons, mouse_fb_nr, xdelta, ydelta;
			const int m = 125;

			console_getmouse(&xdelta, &ydelta, &mouse_buttons,
			    &mouse_fb_nr);
			ydelta = -ydelta;
			if (xdelta > m) xdelta = m;
			if (xdelta < -m) xdelta = -m;
			if (ydelta > m) ydelta = m;
			if (ydelta < -m) ydelta = -m;

			if (xdelta != 0 || ydelta != 0 ||
			    d->mouse_buttons != mouse_buttons) {
				uint8_t b1 = (uint8_t) (0x80 |
				    ((~mouse_buttons) & 7));
				d->mouse_buttons = mouse_buttons;
				sio_queue_push(d, 1, b1);
				sio_queue_push(d, 1, (uint8_t) (int8_t) xdelta);
				sio_queue_push(d, 1, (uint8_t) (int8_t) ydelta);
			}
		}
	}

	luna88k_update_sio_irq(d);
	luna88k_reassert_interrupts(d);
}


/*****************************************************************************
 *  CMMU setup, Fuse ROM encoding, and board initialization
 */

static void luna88k_encode_fuserom(struct luna88k_data *d, const char *str,
	size_t len)
{
	size_t i;
	uint8_t cksum = 0;

	memset(d->fuse_rom, 0, sizeof(d->fuse_rom));
	for (i = 0; i < len && i < 127; i++) {
		uint32_t c = (uint8_t) str[i];
		cksum ^= (uint8_t) c;
		d->fuse_rom[i * 2 + 0] = (c & 0xf0U) << 24;
		d->fuse_rom[i * 2 + 1] = (c & 0x0fU) << 28;
	}
	/*  Byte 127 (nibbles 254..255) is the XOR checksum of bytes 0..126.  */
	d->fuse_rom[127 * 2 + 0] = ((uint32_t) cksum & 0xf0U) << 24;
	d->fuse_rom[127 * 2 + 1] = ((uint32_t) cksum & 0x0fU) << 28;
}

static void luna88k_add_cmmus(struct luna88k_data *d)
{
	static const uint32_t cmmu_i_addr[4] = {
		CMMU_I0, CMMU_I1, CMMU_I2, CMMU_I3
	};
	static const uint32_t cmmu_d_addr[4] = {
		CMMU_D0, CMMU_D1, CMMU_D2, CMMU_D3
	};
	struct machine *machine = d->machine;
	char tmpstr[128];
	int cpunr;

	for (cpunr = 0; cpunr < LUNA88K_MAX_CPUS; cpunr++) {
		if (cpunr < d->ncpus) {
			struct m8820x_cmmu *icmmu, *dcmmu;

			CHECK_ALLOCATION(icmmu = (struct m8820x_cmmu *)
			    calloc(1, sizeof(struct m8820x_cmmu)));
			icmmu->reg[CMMU_IDR] = (M88200_ID << 21) | (9 << 16);
			icmmu->batc[8] = BATC8;
			icmmu->batc[9] = BATC9;
			machine->cpus[cpunr]->cd.m88k.cmmu[0] = icmmu;

			snprintf(tmpstr, sizeof(tmpstr),
			    "m8820x addr=0x%x addr2=%i",
			    cmmu_i_addr[cpunr], 2 * cpunr);
			device_add(machine, tmpstr);

			CHECK_ALLOCATION(dcmmu = (struct m8820x_cmmu *)
			    calloc(1, sizeof(struct m8820x_cmmu)));
			dcmmu->reg[CMMU_IDR] = (M88200_ID << 21) | (9 << 16);
			dcmmu->batc[8] = BATC8;
			dcmmu->batc[9] = BATC9;
			machine->cpus[cpunr]->cd.m88k.cmmu[1] = dcmmu;

			snprintf(tmpstr, sizeof(tmpstr),
			    "m8820x addr=0x%x addr2=%i",
			    cmmu_d_addr[cpunr], 1 + 2 * cpunr);
			device_add(machine, tmpstr);
		} else {
			snprintf(tmpstr, sizeof(tmpstr),
			    "luna88k_empty_cmmu_i%d", cpunr);
			memory_device_register(machine->memory, tmpstr,
			    cmmu_i_addr[cpunr], M8820X_LENGTH,
			    dev_luna88k_empty_cmmu_access, d, DM_DEFAULT, NULL);

			snprintf(tmpstr, sizeof(tmpstr),
			    "luna88k_empty_cmmu_d%d", cpunr);
			memory_device_register(machine->memory, tmpstr,
			    cmmu_d_addr[cpunr], M8820X_LENGTH,
			    dev_luna88k_empty_cmmu_access, d, DM_DEFAULT, NULL);
		}
	}
}

static void luna88k_register_irq_line(struct luna88k_data *d, int slot,
	char *name, int level, uint8_t src_bit)
{
	struct interrupt templ;

	d->irq_hooks[slot].d = d;
	d->irq_hooks[slot].level = level;
	d->irq_hooks[slot].src_bit = src_bit;

	memset(&templ, 0, sizeof(templ));
	templ.line = level;
	templ.name = name;
	templ.extra = &d->irq_hooks[slot];
	templ.interrupt_assert = luna88k_irq_hook_assert;
	templ.interrupt_deassert = luna88k_irq_hook_deassert;
	interrupt_handler_register(&templ);
}

void dev_luna88k_set_rom(struct luna88k_data *d, const unsigned char *image,
	size_t len)
{
	if (d == NULL || image == NULL || len == 0)
		return;
	if (len > PROM_SPACE)
		len = PROM_SPACE;

	if (d->rom == NULL) {
		CHECK_ALLOCATION(d->rom = (uint8_t *) calloc(1, PROM_SPACE));
		CHECK_ALLOCATION(d->rom_at_0 = (uint8_t *) calloc(1, PROM_SPACE));
	}
	memset(d->rom, 0xff, PROM_SPACE);
	memcpy(d->rom, image, len);
	memcpy(d->rom_at_0, d->rom, PROM_SPACE);
	d->has_rom = true;

	/*  Re-register PROM at 0x41000000 with fast read-only dyntrans host ptr:  */
	{
		struct memory *mem = d->machine->memory;
		int i;
		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, "luna88k_prom") == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
		memory_device_register(mem, "luna88k_prom", PROM_ADDR,
		    PROM_SPACE, dev_luna88k_prom_access, d,
		    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);
	}

	luna88k_set_rom0(d, true);
}

int dev_luna88k_console_handle(struct luna88k_data *d)
{
	return d != NULL ? d->console_handle : -1;
}

struct luna88k_data *dev_luna88k_init(struct machine *machine)
{
	struct luna88k_data *d;
	struct memory *mem = machine->memory;
	char n[128];
	const uint8_t *mac;
	int i;

	CHECK_ALLOCATION(d = (struct luna88k_data *) calloc(1, sizeof(*d)));
	d->subsys = debugmsg_register_subsystem("luna88k");
	d->machine = machine;
	d->is_88k2 = (machine->machine_subtype == MACHINE_LUNA_88K2);
	d->ncpus = machine->ncpus;
	d->boot_time = guest_time();
	d->using_framebuffer = machine->display_md.in_use;

	memset(d->lcd, ' ', sizeof(d->lcd));

	/*  DS1397 defaults (24-hour BCD mode, oscillator running):  */
	d->ds_regs[0x0a] = 0x26;
	d->ds_regs[0x0b] = 0x02;
	d->ds_regs[0x0d] = 0x80;

	/*  NVRAM persistence:  */
	if (machine->nvram_filename != NULL &&
	    machine->nvram_filename[0] != '\0') {
		d->nvram_file = strdup(machine->nvram_filename);
		luna88k_nvram_load(d);
		luna88k_nvram_dev = d;
		atexit(luna88k_nvram_save_atexit);
	}
	if (machine->prom_emulation)
		luna88k_seed_prom_nvram(d);

	/*  Connect CPU interrupt lines:  */
	for (i = 0; i < d->ncpus; i++) {
		INTERRUPT_CONNECT(machine->cpus[i]->path, d->cpu_irq[i]);
		machine->cpus[i]->cd.m88k.immediate_irq = true;
	}

	/*  Register named hardware IRQ sinks (levels 3 and 4):  */
	snprintf(n, sizeof(n), "%s.luna88k.spc0", machine->cpus[0]->path);
	luna88k_register_irq_line(d, 0, n, 3, IRQ_SRC_SPC0);
	snprintf(n, sizeof(n), "%s.luna88k.spc1", machine->cpus[0]->path);
	luna88k_register_irq_line(d, 1, n, 3, IRQ_SRC_SPC1);
	snprintf(n, sizeof(n), "%s.luna88k.lance", machine->cpus[0]->path);
	luna88k_register_irq_line(d, 2, n, 4, IRQ_SRC_LANCE);

	/*  PROM at 0x41000000 (256 KB):  */
	memory_device_register(mem, "luna88k_prom", PROM_ADDR, PROM_SPACE,
	    dev_luna88k_prom_access, d, DM_DEFAULT, NULL);

	/*  Fuse ROM at 0x43000000 (1 KB):  */
	memory_device_register(mem, "luna88k_fuserom", FUSE_ROM_ADDR,
	    FUSE_ROM_SPACE, dev_luna88k_fuserom_access, d, DM_DEFAULT, NULL);

	/*  RTC & NVRAM:  */
	if (d->is_88k2) {
		memory_device_register(mem, "luna88k_ds1397", NVRAM_ADDR,
		    0x100, dev_luna88k_ds1397_access, d, DM_DEFAULT, NULL);
		memory_device_register(mem, "luna88k_nvram88k2",
		    NVRAM_ADDR_88K2, LUNA88K_NVRAM_SIZE,
		    dev_luna88k_nvram88k2_access, d, DM_DEFAULT, NULL);
	} else {
		memory_device_register(mem, "luna88k_mk48t02", NVRAM_ADDR,
		    LUNA88K_NVRAM_SIZE * 4, dev_luna88k_mk48t02_access, d,
		    DM_DEFAULT, NULL);
	}

	/*  PIO-0 (0x49000000), PIO-1 (0x4d000000), SIO (0x51000000):  */
	memory_device_register(mem, "luna88k_pio0", OBIO_PIO0_BASE, 0x10,
	    dev_luna88k_pio0_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_pio1", OBIO_PIO1_BASE, 0x10,
	    dev_luna88k_pio1_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_sio", OBIO_SIO, 0x10,
	    dev_luna88k_sio_access, d, DM_DEFAULT, NULL);

	/*  TAS, Clock, INTC, SoftInt, SoftInt Flag, Reset:  */
	memory_device_register(mem, "luna88k_tas", OBIO_TAS, 4,
	    dev_luna88k_tas_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_clock", OBIO_CLOCK0, 0x10,
	    dev_luna88k_clock_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_intc", INT_ST_MASK0, 0x10,
	    dev_luna88k_intc_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_softint", SOFT_INT0, 0x10,
	    dev_luna88k_softint_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_softint_flag", SOFT_INT_FLAG0,
	    0x10, dev_luna88k_softint_flag_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "luna88k_reset", RESET_CPU0, 0x14,
	    dev_luna88k_reset_access, d, DM_DEFAULT, NULL);

	/*  128 KB Tri-Port RAM (0x71000000) & Am7990 LANCE (0xf1000000):  */
	CHECK_ALLOCATION(d->tri_port_ram =
	    (uint8_t *) calloc(1, TRI_PORT_RAM_SPACE));
	memory_device_register(mem, "luna88k_tri_port_ram", TRI_PORT_RAM,
	    TRI_PORT_RAM_SPACE, dev_luna88k_tri_port_ram_access, d,
	    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
	    DM_READS_HAVE_NO_SIDE_EFFECTS, d->tri_port_ram);

	snprintf(n, sizeof(n), "%s.luna88k.lance", machine->cpus[0]->path);
	d->le = dev_le_mem_init(machine, n, luna88k_le_mem, d);
	memory_device_register(mem, "luna88k_lance", LANCE_ADDR, 0x10,
	    dev_luna88k_lance_access, d, DM_DEFAULT, NULL);

	/*  Populate Fuse ROM and 88K2 82s129.ic18 MAC PROM from LANCE MAC:  */
	mac = dev_le_mac(d->le);
	if (d->is_88k2) {
		static const char fuse88k2[] = "MNAME=LUNA88K+\0BDVER=A\0";
		uint8_t ck = 0;
		luna88k_encode_fuserom(d, fuse88k2, sizeof(fuse88k2));
		snprintf((char *) d->mac_prom, sizeof(d->mac_prom),
		    "ETHER0%02X%02X%02X%02X%02X%02XX",
		    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
		for (i = 0; i < 19; i++)
			ck ^= d->mac_prom[i];
		d->mac_prom[19] = ck;
	} else {
		char enaddr[32];
		int len = snprintf(enaddr, sizeof(enaddr),
		    "ENADDR=%02X%02X%02X%02X%02X%02X",
		    mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
		luna88k_encode_fuserom(d, enaddr, (size_t) len + 1);
	}

	/*  Board check register (0xd0000000):  */
	memory_device_register(mem, "luna88k_board_check", BOARD_CHECK_REG, 4,
	    dev_luna88k_board_check_access, d, DM_DEFAULT, NULL);

	/*  LUNA-88K2 PC-9801 C-bus space (0x90000000..0x91ffffff):  */
	if (d->is_88k2) {
		memory_device_register(mem, "luna88k_cbus", PC_BASE, PC_SPACE,
		    dev_luna88k_cbus_access, d, DM_DEFAULT, NULL);
	}

	/*  Serial console on SIO Ch A:  */
	d->console_handle = console_start_slave(machine, "SIO", 1);
	machine->main_console_handle = d->console_handle;

	/*  CMMUs (0xfff00000..0xfff07fff):  */
	luna88k_add_cmmus(d);

	/*  SCSI controllers (Fujitsu MB89352): SPC0 at 0xe1000000, SPC1 at 0xe1000040 (88K2):  */
	snprintf(n, sizeof(n),
	    "mb89352 addr=0x%x irq=%s.luna88k.spc0",
	    SCSI_ADDR, machine->cpus[0]->path);
	device_add(machine, n);
	if (d->is_88k2) {
		snprintf(n, sizeof(n),
		    "mb89352 addr=0x%x addr2=8 irq=%s.luna88k.spc1",
		    SCSI_ADDR + 0x40, machine->cpus[0]->path);
		device_add(machine, n);
	}

	/*  Monochrome framebuffer when -X / display enabled:  */
	if (d->using_framebuffer)
		device_add(machine, "lunafb addr=0xB1000000");

	/*  100 Hz system clock timer and tick function:  */
	d->timer = timer_add(LUNA88K_TIMER_HZ, luna88k_timer_tick, d);
	machine_add_tickfunction(machine, dev_luna88k_tick, d, TICK_STEPS_SHIFT);

	return d;
}
