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
 *  Tektronix XD88/10 ("Redwing") single-board MC88100 graphics workstation.
 *
 *  Physical memory map (derived from Redwing UTekV 3.2d kernel & headers):
 *    0x00000000..ram_size-1  Main DRAM (16 MB default; DIAGS_CONFIG at 0x1000)
 *    0x80020000              VideoStatus / VSYNC latch (IRQ 2 @ 60 Hz)
 *    0x80020100              SCN2681 / MC68681 Keyboard & Mouse DUART (IRQ 6)
 *    0x80020300              Keyboard loopback diagnostic register
 *    0x80020500              Brooktree Bt458 8-bit RAMDAC (256-color LUT)
 *    0x80020600, 0x80020700  Dual Brooktree Bt431 64x64 hardware cursor chips
 *    0x80180000..0x801bffff  256 KB Two-Color Mode VRAM (2048x1024x1 bpp)
 *    0x80200000..0x803fffff  2 MB Packed-Pixel Mode VRAM (2048x1024x8 bpp,
 *                            1280x1024 visible)
 *    0xfe000000..0xfe03ffff  Boot EPROM window (zeroed in PROM emulation)
 *    0xfff00000, 0xfff04000  MC88200 Data CMMU 0 (ID 0) & Code CMMU 0 (ID 4)
 *    0xfff10000              32-bit ce_CSR (bottom byte = DIP switches)
 *    0xfff12003              ce_LED
 *    0xfff14000..0xfff1400f  Z85C30 SCC (Ch B +0/+4, Ch A +8/+12, IRQ 1)
 *    0xfff16003              ce_serial_control (DSRA | DSRB)
 *    0xfff18000, 0xfff1a000  WO / RW bit bucket (warm reset when WRSTEN set)
 *    0xfff1c003, 0xfff1c007  Intel 82C59A PIC (poll mode, specific EOI, IMR)
 *    0xfff1e003              Interrupt acknowledge
 *    0xfff20000..0xfff2007f  National Semiconductor DP8571A RTC/Timer (IRQ 0)
 *    0xfff22003              Xicor X2444 16x16-bit serial NOVRAM (DO=CSR[20])
 *    0xfff24000..0xfff24007  Am7990 LANCE Ethernet (RDP +2, RAP +6, IRQ 5)
 *    0xfff30080..0xfff300ab  NCR 53C90 / Emulex ESP SCSI (CSR[12], IRQ 4)
 *    0xfff30103              Hardcopy interface status (bit 7 = no HC IRQ)
 *    0xfff30200..0xfff304ff  WE32104 4-channel DMAC (CSR[13], IRQ 4)
 *    0xfff34000              SCSI DMA flush strobe
 *    0xfff3a000              DMA interrupt acknowledge
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "console.h"
#include "cpu.h"
#include "dev_xd88.h"
#include "device.h"
#include "diskimage.h"
#include "display.h"
#include "emul.h"
#include "guest_time.h"
#include "interrupt.h"
#include "machine.h"
#include "machine_config.h"
#include "memory.h"
#include "misc.h"
#include "net.h"
#include "settings.h"

#include "thirdparty/m8820x.h"
#include "thirdparty/z8530reg.h"


#define	RW_ROM_BASE		0xfe000000ULL
#define	RW_ROM_SIZE		0x00040000ULL

#define	RW_CMMU_D_ADDR		0xfff00000ULL
#define	RW_CMMU_I_ADDR		0xfff04000ULL
#define	RW_IO_BASE		0xfff10000ULL
#define	RW_IO_SIZE		0x00040000ULL

#define	RW_DISP_BASE		0x80000000ULL
#define	RW_DISP_SIZE		0x00400000ULL
#define	RW_FB_WIDTH		1280
#define	RW_FB_HEIGHT		1024
#define	RW_FB_STRIDE		2048
#define	RW_VRAM_SIZE		(RW_FB_STRIDE * RW_FB_HEIGHT)	/*  2 MB  */

#define	RW_TICK_SHIFT		14
#define	RW_SCC_FIFO_SIZE	32
#define	RW_DUART_FIFO_SIZE	256

/*  82C59A IRQ numbers (from redwing.h):  */
#define	RW_IRQ_CLK		0	/*  DP8571A timer clock  */
#define	RW_IRQ_TTY		1	/*  Z85C30 SCC  */
#define	RW_IRQ_VS		2	/*  60 Hz Vertical Sync  */
#define	RW_IRQ_EXTB		3	/*  External bus  */
#define	RW_IRQ_SCSI_DMA_HC	4	/*  ESP SCSI / DMAC / HC  */
#define	RW_IRQ_LAN		5	/*  Am7990 LANCE  */
#define	RW_IRQ_KEY		6	/*  SCN2681 Keyboard & Mouse DUART  */
#define	RW_IRQ_SOFT		7	/*  Software interrupt (CSR bit 28)  */

/*  ce_CSR bits (from redwing.h):  */
#define	RW_CSR_WRSTEN		0x40000000U
#define	RW_CSR_PONCMD		0x20000000U
#define	RW_CSR_SMI		0x10000000U
#define	RW_CSR_DBIENA		0x08000000U
#define	RW_CSR_RAMON		0x04000000U
#define	RW_CSR_UFLTENA		0x02000000U
#define	RW_CSR_HCIENA		0x01000000U
#define	RW_CSR_PONSW		0x00800000U
#define	RW_CSR_NVDATA		0x00100000U
#define	RW_CSR_BANK3		0x00080000U
#define	RW_CSR_BANK2		0x00040000U
#define	RW_CSR_BANK1		0x00020000U
#define	RW_CSR_BANK0		0x00010000U
#define	RW_CSR_DMAINT		0x00002000U
#define	RW_CSR_SCSIINT		0x00001000U
#define	RW_CSR_CMMUC1		0x00000400U
#define	RW_CSR_CMMUD1		0x00000100U

/*  Redwing DIAGS_CONFIG at 0x00001000 (from redwing_config.h):  */
#define	RW_DIAGS_BASE		0x00001000U
#define	RW_DIAGS_MAGIC		0xf1d3b597U
#define	RW_DISPLAY_NONE		0U
#define	RW_DISPLAY_8BIT		2U	/*  DISPLAY_2: Redwing std 8-bit FB  */

/*  LANCE CSR0 bits:  */
#define	LANCE_CSR0_ERR		0x8000U
#define	LANCE_CSR0_MISS		0x1000U
#define	LANCE_CSR0_RINT		0x0400U
#define	LANCE_CSR0_TINT		0x0200U
#define	LANCE_CSR0_IDON		0x0100U
#define	LANCE_CSR0_INTR		0x0080U
#define	LANCE_CSR0_INEA		0x0040U
#define	LANCE_CSR0_RXON		0x0020U
#define	LANCE_CSR0_TXON		0x0010U
#define	LANCE_CSR0_TDMD		0x0008U
#define	LANCE_CSR0_STOP		0x0004U
#define	LANCE_CSR0_STRT		0x0002U
#define	LANCE_CSR0_INIT		0x0001U

/*  ESP bits:  */
#define	ESP_STAT_INT		0x80U
#define	ESP_STAT_GE		0x40U
#define	ESP_STAT_PE		0x20U
#define	ESP_STAT_TC		0x10U
#define	ESP_STAT_PHASE_MASK	0x07U
#define	ESP_PHASE_DATA_OUT	0x00U
#define	ESP_PHASE_DATA_IN	0x01U
#define	ESP_PHASE_STATUS	0x03U
#define	ESP_PHASE_MSG_IN	0x07U
#define	ESP_INTR_SBR		0x80U
#define	ESP_INTR_IC		0x40U
#define	ESP_INTR_DC		0x20U
#define	ESP_INTR_BS		0x10U
#define	ESP_INTR_FC		0x08U

/*  Intel 82C59A PIC (poll-mode capable):  */
struct rw_pic {
	uint8_t		irr;
	uint8_t		imr;
	uint8_t		isr;
	uint8_t		icw_step;
	uint8_t		icw4_expected;
	uint8_t		read_isr;
	uint8_t		poll_next;
};

/*  Z85C30 SCC:  */
struct rw_scc_ch {
	int		console_handle;
	uint8_t		wr[16];
	uint8_t		rr[16];
	uint8_t		reg_ptr;
	uint8_t		rx_fifo[RW_SCC_FIFO_SIZE];
	int		rx_head;
	int		rx_count;
	int		tx_ip;
	int		rx_ip;
	int		ext_ip;
};

struct rw_scc {
	struct rw_scc_ch ch[2];	/*  0 = B, 1 = A  */
};

/*  DP8571A RTC/Timer:  */
struct rw_dp8571 {
	uint8_t		msr;
	uint8_t		rtmr;
	uint8_t		omr;
	uint8_t		icr0;
	uint8_t		icr1;
	uint8_t		t0cr;
	uint8_t		t1cr;
	uint8_t		pfr;
	uint8_t		irr;
	uint16_t	t0_reload;
	uint16_t	t1_reload;
	uint64_t	last_pfr_ninstrs;
	uint64_t	last_sec_ninstrs;
	uint64_t	last_t0_ninstrs;
	uint64_t	last_t1_ninstrs;
	uint8_t		ram[32];
	uint8_t		cmos[32];
};

/*  Xicor X2444 16x16-bit serial NOVRAM:  */
struct rw_x2444 {
	uint16_t	ram[16];
	uint16_t	eeprom[16];
	int		wren;
	uint8_t		prev_ctl;
	int		state;
	uint8_t		cmd;
	uint16_t	shift;
	int		bit_cnt;
	uint8_t		do_bit;
	char		*filename;
};

/*  Am7990 LANCE (DMA in main DRAM):  */
struct rw_lance {
	uint16_t	rap;
	uint16_t	csr[4];
	uint32_t	ib_addr;
	uint32_t	rdra;
	uint32_t	tdra;
	int		rlen;
	int		tlen;
	int		rx_idx;
	int		tx_idx;
	uint16_t	mode;
	int		irq_asserted;
	struct nic_data	nic;
};

/*  WE32104 4-channel DMAC:  */
struct rw_dmac_ch {
	uint32_t	mode;
	uint32_t	statctl;
	uint32_t	srcl;
	uint32_t	dstl;
	uint32_t	txcnt;
	uint32_t	chaddr;
	uint32_t	srch;
	uint32_t	dsth;
	uint32_t	chhigh;
	uint8_t		pending[65536];
	size_t		pending_len;
	int		irq;
};

struct rw_dmac {
	struct rw_dmac_ch ch[4];
	uint32_t	maskr;
	uint32_t	intr;
};

/*  NCR 53C90 ESP:  */
struct rw_esp {
	uint16_t	tcnt_load;
	uint16_t	tcnt;
	uint8_t		fifo[16];
	int		fifo_head;
	int		fifo_count;
	uint8_t		cmd;
	uint8_t		stat;
	uint8_t		selid;
	uint8_t		intr;
	uint8_t		timeout;
	uint8_t		seq;
	uint8_t		sync_per;
	uint8_t		sync_off;
	uint8_t		cnfg;
	uint8_t		clkconv;
	uint8_t		test;
	int		irq_asserted;
	int		irq_pending;
	uint8_t		pending_stat;
	uint8_t		pending_intr;
	uint8_t		pending_seq;
	struct scsi_transfer *xfer;
	int		target_id;
	size_t		data_pos;
};

/*  Bt458 8-bit RAMDAC (0x80020500, stride 4):  */
struct rw_bt458 {
	uint8_t		addr;
	uint8_t		sub;		/*  0=R, 1=G, 2=B  */
	uint8_t		palette[256][3];
	uint8_t		overlay[4][3];
	uint8_t		read_mask;
	uint8_t		blink_mask;
	uint8_t		cmd;
	uint8_t		test;
};

/*  Brooktree Bt431 cursor generator (0x80020600, 0x80020700, stride 4):  */
struct rw_bt431 {
	uint16_t	addr;
	uint8_t		regs[16];	/*  0x0000..0x000c  */
	uint8_t		ram[512];	/*  64x64 1-bit cursor plane  */
};

/*  SCN2681 / MC68681 Keyboard & Mouse DUART (0x80020100, stride 4):  */
struct rw_duart {
	uint8_t		mr[2][2];	/*  ch 0=A, 1=B; MR1/MR2  */
	int		mr_ptr[2];
	uint8_t		sr[2];
	uint8_t		cr[2];
	uint8_t		imr;
	uint8_t		isr;
	uint8_t		acr;
	uint8_t		opcr;
	uint8_t		rx_fifo[RW_DUART_FIFO_SIZE];
	int		rx_head;
	int		rx_count;
};

struct xd88_10_data {
	int		subsys;
	struct machine	*machine;
	struct cpu	*cpu;
	struct interrupt cpu_irq;

	uint64_t	ram_size;
	uint8_t		*rom_stub;

	uint32_t	ce_csr;
	uint8_t		ce_switches;
	uint8_t		ce_led;
	uint8_t		serial_ctl;

	struct rw_pic	pic;
	struct rw_scc	scc;
	struct rw_dp8571 dp8571;
	struct rw_x2444	nvram;
	struct rw_lance	lance;
	struct rw_dmac	dmac;
	struct rw_esp	esp;

	/*  Display subsystem (0x80000000..0x803fffff):  */
	uint8_t		*vram;		/*  2 MB packed-pixel (2048x1024x8)  */
	uint32_t	cdp_regs[16];	/*  0x80040000: CDP regs (+0..+0x14) */
	uint8_t		cdp_mskreg_oneshot; /* +0x10 one-shot MSKREG armed */
	uint8_t		vram_latch[32];	/*  32-pixel block-copy latch (VideoStatus[0]) */
	uint8_t		video_status;
	uint8_t		kbd_loopback;
	struct rw_bt458	ramdac;
	struct rw_bt431	cursor[2];
	struct rw_duart	duart;
	int		kbd_console_handle;
	int		mouse_buttons;
	int		kbd_esc_state;
	struct fb_window *fb_win;
	bool		fb_dirty;
	int		dirty_x1, dirty_y1, dirty_x2, dirty_y2;
	uint64_t	last_vsync_ninstrs;
	int		vsync_enable;
};


/* ========================================================================= */
/*  Intel 82C59A PIC (with Poll Mode)                                        */
/* ========================================================================= */

static void rw_pic_update(struct xd88_10_data *d)
{
	uint8_t pend = (uint8_t) (d->pic.irr & (uint8_t) ~d->pic.imr &
	    (uint8_t) ~d->pic.isr);

	if (pend != 0)
		INTERRUPT_ASSERT(d->cpu_irq);
	else
		INTERRUPT_DEASSERT(d->cpu_irq);
}

static void rw_pic_set_irq(struct xd88_10_data *d, int irq, int assert)
{
	uint8_t bit;

	if (irq < 0 || irq > 7)
		return;
	bit = (uint8_t) (1U << irq);
	if (assert)
		d->pic.irr |= bit;
	else
		d->pic.irr &= (uint8_t) ~bit;
	rw_pic_update(d);
}

static uint8_t rw_pic_read(struct xd88_10_data *d, int port)
{
	if (port == 1)
		return d->pic.imr;

	if (d->pic.poll_next) {
		uint8_t pend = (uint8_t) (d->pic.irr & (uint8_t) ~d->pic.imr &
		    (uint8_t) ~d->pic.isr);
		d->pic.poll_next = 0;
		for (int i = 0; i < 8; i++) {
			if (pend & (1U << i)) {
				d->pic.isr |= (uint8_t) (1U << i);
				rw_pic_update(d);
				return (uint8_t) (0x80U | i);
			}
		}
		return 0x00;
	}
	return d->pic.read_isr ? d->pic.isr : d->pic.irr;
}

static void rw_pic_write(struct xd88_10_data *d, int port, uint8_t val)
{
	if (port == 0) {
		if (val & 0x10U) {
			/*  ICW1  */
			d->pic.icw_step = 1;
			d->pic.icw4_expected = (val & 0x01U) != 0;
			d->pic.isr = 0;
			d->pic.imr = 0;
			d->pic.read_isr = 0;
			d->pic.poll_next = 0;
		} else if (val & 0x08U) {
			/*  OCW3  */
			if (val & 0x04U)
				d->pic.poll_next = 1;
			if (val & 0x02U)
				d->pic.read_isr = (val & 0x01U) != 0;
		} else {
			/*  OCW2  */
			uint8_t cmd = (uint8_t) ((val >> 5) & 7U);
			if (cmd == 3U) {
				/*  Specific EOI  */
				d->pic.isr &= (uint8_t) ~(1U << (val & 7U));
			} else if (cmd == 1U) {
				/*  Non-specific EOI  */
				for (int i = 0; i < 8; i++) {
					if (d->pic.isr & (1U << i)) {
						d->pic.isr &= (uint8_t) ~(1U << i);
						break;
					}
				}
			}
		}
	} else {
		if (d->pic.icw_step == 1) {
			/*  ICW2 (vector base)  */
			d->pic.icw_step = d->pic.icw4_expected ? 2 : 0;
		} else if (d->pic.icw_step == 2) {
			/*  ICW4  */
			d->pic.icw_step = 0;
		} else {
			/*  OCW1 (IMR)  */
			d->pic.imr = val;
		}
	}
	rw_pic_update(d);
}


/* ========================================================================= */
/*  Z85C30 SCC (0xfff14000..0xfff1400f, IRQ 1)                               */
/* ========================================================================= */

static void rw_scc_update_irq(struct xd88_10_data *d)
{
	int mie = (d->scc.ch[1].wr[9] & 0x08U) != 0 ||
	    (d->scc.ch[0].wr[9] & 0x08U) != 0;
	int any = 0;

	if (mie) {
		for (int i = 0; i < 2; i++) {
			struct rw_scc_ch *c = &d->scc.ch[i];
			int rx_en = (c->wr[1] & 0x18U) != 0;
			int tx_en = (c->wr[1] & 0x02U) != 0;
			int ext_en = (c->wr[1] & 0x01U) != 0;
			if ((rx_en && c->rx_ip) || (tx_en && c->tx_ip) ||
			    (ext_en && c->ext_ip))
				any = 1;
		}
	}
	rw_pic_set_irq(d, RW_IRQ_TTY, any);
}

static void rw_scc_push_rx(struct xd88_10_data *d, struct rw_scc_ch *c,
	uint8_t b)
{
	if (c->rx_count < RW_SCC_FIFO_SIZE) {
		int tail = (c->rx_head + c->rx_count) % RW_SCC_FIFO_SIZE;
		c->rx_fifo[tail] = b;
		c->rx_count++;
		c->rx_ip = 1;
		rw_scc_update_irq(d);
	}
}

static void rw_scc_poll(struct xd88_10_data *d)
{
	for (int i = 0; i < 2; i++) {
		struct rw_scc_ch *c = &d->scc.ch[i];
		if (c->console_handle >= 0 && c->rx_count == 0 &&
		    console_charavail(c->console_handle)) {
			int ch = console_readchar(c->console_handle);
			if (ch >= 0)
				rw_scc_push_rx(d, c, (uint8_t) ch);
		}
	}
}

static uint8_t rw_scc_read(struct xd88_10_data *d, int ch_idx, int is_data)
{
	struct rw_scc_ch *c = &d->scc.ch[ch_idx];
	uint8_t val = 0;

	if (is_data) {
		if (c->rx_count > 0) {
			val = c->rx_fifo[c->rx_head];
			c->rx_head = (c->rx_head + 1) % RW_SCC_FIFO_SIZE;
			c->rx_count--;
		}
		c->rx_ip = (c->rx_count > 0);
		rw_scc_update_irq(d);
		return val;
	}

	uint8_t reg = c->reg_ptr;
	c->reg_ptr = 0;
	switch (reg) {
	case 0:
		val = ZSRR0_TX_READY | ZSRR0_DCD | ZSRR0_CTS;
		if (c->rx_count > 0)
			val |= ZSRR0_RX_READY;
		break;
	case 1:
		val = ZSRR1_ALL_SENT;
		break;
	case 2:
		val = d->scc.ch[0].wr[2];
		break;
	case 3:
		if (ch_idx == 1) {
			if (d->scc.ch[1].rx_ip) val |= 0x20U;
			if (d->scc.ch[1].tx_ip) val |= 0x10U;
			if (d->scc.ch[1].ext_ip) val |= 0x08U;
			if (d->scc.ch[0].rx_ip) val |= 0x04U;
			if (d->scc.ch[0].tx_ip) val |= 0x02U;
			if (d->scc.ch[0].ext_ip) val |= 0x01U;
		}
		break;
	case 8:
		val = rw_scc_read(d, ch_idx, 1);
		break;
	case 12:
	case 13:
	case 15:
		val = c->wr[reg];
		break;
	default:
		val = c->rr[reg];
		break;
	}
	return val;
}

static void rw_scc_write(struct xd88_10_data *d, int ch_idx, int is_data,
	uint8_t val)
{
	struct rw_scc_ch *c = &d->scc.ch[ch_idx];

	if (is_data) {
		if ((c->wr[14] & 0x10U) != 0)
			rw_scc_push_rx(d, c, val);
		else if (c->console_handle >= 0)
			console_putchar(c->console_handle, val);
		c->tx_ip = 1;
		rw_scc_update_irq(d);
		return;
	}

	uint8_t reg = c->reg_ptr;
	if (reg == 0) {
		uint8_t cmd = (uint8_t) (val & 0x38U);
		if (cmd == 0x10U)
			c->ext_ip = 0;
		else if (cmd == 0x28U)
			c->tx_ip = 0;
		else if (cmd == 0x38U)
			c->rx_ip = (c->rx_count > 0);
		c->reg_ptr = (uint8_t) (val & 0x07U);
		if ((val & 0x38U) == 0x08U)
			c->reg_ptr |= 0x08U;
		rw_scc_update_irq(d);
		return;
	}
	c->reg_ptr = 0;
	c->wr[reg] = val;
	if (reg == 9) {
		d->scc.ch[0].wr[9] = val;
		d->scc.ch[1].wr[9] = val;
		if ((val & 0xc0U) != 0) {
			for (int i = 0; i < 2; i++) {
				d->scc.ch[i].rx_head = 0;
				d->scc.ch[i].rx_count = 0;
				d->scc.ch[i].tx_ip = 0;
				d->scc.ch[i].rx_ip = 0;
				d->scc.ch[i].ext_ip = 0;
			}
		}
	} else if (reg == 2) {
		d->scc.ch[0].wr[2] = val;
		d->scc.ch[1].wr[2] = val;
	} else if (reg == 8) {
		rw_scc_write(d, ch_idx, 1, val);
		return;
	}
	rw_scc_update_irq(d);
}


/* ========================================================================= */
/*  DP8571A RTC / Timer (0xfff20000..0xfff2007f, stride 4, IRQ 0)            */
/* ========================================================================= */

static uint8_t rw_to_bcd(int v)
{
	return (uint8_t) (((v / 10) << 4) | (v % 10));
}

static int rw_is_leap(int y)
{
	return (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

static void rw_epoch_to_tod(int64_t epoch, uint8_t tod[10])
{
	static const int mdays[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	int64_t days, rem;
	int y = 1970, m = 0, doy, dow;

	if (epoch < 0)
		epoch = 0;
	days = epoch / 86400;
	rem = epoch % 86400;
	dow = (int) ((days + 4) % 7) + 1;	/*  1 = Sunday..7 = Saturday  */

	for (;;) {
		int yd = rw_is_leap(y) ? 366 : 365;
		if (days < yd)
			break;
		days -= yd;
		y++;
	}
	doy = (int) days + 1;

	while (m < 11) {
		int md = mdays[m] + (m == 1 && rw_is_leap(y) ? 1 : 0);
		if (days < md)
			break;
		days -= md;
		m++;
	}

	tod[0] = 0;
	tod[1] = rw_to_bcd((int) (rem % 60));
	tod[2] = rw_to_bcd((int) ((rem / 60) % 60));
	tod[3] = rw_to_bcd((int) (rem / 3600));
	tod[4] = rw_to_bcd((int) days + 1);
	tod[5] = rw_to_bcd(m + 1);
	tod[6] = rw_to_bcd(y % 100);
	tod[7] = rw_to_bcd(doy % 100);
	tod[8] = (uint8_t) (doy / 100);
	tod[9] = (uint8_t) dow;
}

static void rw_dp8571_update_irq(struct xd88_10_data *d)
{
	struct rw_dp8571 *rtc = &d->dp8571;
	int t0_en = (rtc->icr0 & 0x40U) != 0;
	int t1_en = (rtc->icr0 & 0x80U) != 0;
	int p_en = (rtc->icr0 & 0x3fU) != 0;
	int pending = 0;

	if (t0_en && (rtc->msr & 0x10U))
		pending = 1;
	if (t1_en && (rtc->msr & 0x20U))
		pending = 1;
	if (p_en && (rtc->msr & 0x08U))
		pending = 1;
	if (pending)
		rtc->msr |= 0x01U;
	else
		rtc->msr &= (uint8_t) ~0x01U;
	rw_pic_set_irq(d, RW_IRQ_CLK, pending);
}

static void rw_dp8571_tick(struct xd88_10_data *d)
{
	struct rw_dp8571 *rtc = &d->dp8571;
	uint64_t now = d->cpu->ninstrs;

	if (now - rtc->last_pfr_ninstrs >= 20000ULL) {
		rtc->last_pfr_ninstrs = now;
		rtc->pfr |= 0x20U;
	}
	if (now - rtc->last_sec_ninstrs >= 20000000ULL) {
		rtc->last_sec_ninstrs = now;
		rtc->pfr |= 0x04U;
	}
	if ((rtc->t0cr & 0x01U) != 0) {
		uint64_t period = rtc->t0_reload ?
		    (uint64_t) rtc->t0_reload * 300ULL : 100000ULL;
		if (period < 50000ULL)
			period = 50000ULL;
		if (now - rtc->last_t0_ninstrs >= period) {
			rtc->last_t0_ninstrs = now;
			rtc->msr |= 0x10U;
			if ((rtc->t0cr & 0x02U) == 0)
				rtc->t0cr &= (uint8_t) ~0x01U;
			rw_dp8571_update_irq(d);
		}
	}
	if ((rtc->t1cr & 0x01U) != 0) {
		uint64_t period = rtc->t1_reload ?
		    (uint64_t) rtc->t1_reload * 300ULL : 100000ULL;
		if (period < 50000ULL)
			period = 50000ULL;
		if (now - rtc->last_t1_ninstrs >= period) {
			rtc->last_t1_ninstrs = now;
			rtc->msr |= 0x20U;
			if ((rtc->t1cr & 0x02U) == 0)
				rtc->t1cr &= (uint8_t) ~0x01U;
			rw_dp8571_update_irq(d);
		}
	}
}

static uint8_t rw_dp8571_read(struct xd88_10_data *d, unsigned int reg)
{
	struct rw_dp8571 *rtc = &d->dp8571;
	unsigned int bank = (rtc->msr >> 6) & 3U;

	rw_dp8571_tick(d);
	if (reg == 0)
		return rtc->msr;
	if (bank == 2)
		return reg < 32 ? rtc->cmos[reg] : 0;
	if (bank == 1) {
		switch (reg) {
		case 1: return rtc->rtmr;
		case 2: return rtc->omr;
		case 3: return rtc->icr0;
		case 4: return rtc->icr1;
		default: return reg < 32 ? rtc->ram[reg] : 0;
		}
	}
	switch (reg) {
	case 1: return rtc->t0cr;
	case 2: return rtc->t1cr;
	case 3: {
		uint8_t v = (uint8_t) (rtc->pfr & ~0x40U);
		rtc->pfr &= ~0x3fU;
		return v;
	}
	case 4: return (uint8_t) (rtc->irr & ~0x40U);
	case 5: return 0;
	case 6: case 7: case 8: case 9: case 10: case 11: case 12: case 13:
	case 14: {
		uint8_t tod[10];
		rw_epoch_to_tod((int64_t) guest_time(), tod);
		return tod[reg - 5];
	}
	case 15: return (uint8_t) (rtc->t0_reload & 0xffU);
	case 16: return (uint8_t) ((rtc->t0_reload >> 8) & 0xffU);
	case 17: return (uint8_t) (rtc->t1_reload & 0xffU);
	case 18: return (uint8_t) ((rtc->t1_reload >> 8) & 0xffU);
	default:
		return reg < 32 ? rtc->ram[reg] : 0;
	}
	return 0;
}

static void rw_dp8571_write(struct xd88_10_data *d, unsigned int reg,
	uint8_t val)
{
	struct rw_dp8571 *rtc = &d->dp8571;
	unsigned int bank = (rtc->msr >> 6) & 3U;

	if (reg == 0) {
		rtc->msr = (uint8_t) ((rtc->msr & 0x3fU) | (val & 0xc0U));
		if (val & 0x10U) rtc->msr &= (uint8_t) ~0x10U;
		if (val & 0x20U) rtc->msr &= (uint8_t) ~0x20U;
		if (val & 0x08U) rtc->msr &= (uint8_t) ~0x08U;
		rw_dp8571_update_irq(d);
		return;
	}
	if (bank == 2) {
		if (reg < 32)
			rtc->cmos[reg] = val;
		return;
	}
	if (bank == 1) {
		switch (reg) {
		case 1: rtc->rtmr = val; break;
		case 2: rtc->omr = val; break;
		case 3: rtc->icr0 = val; rw_dp8571_update_irq(d); break;
		case 4: rtc->icr1 = val; rw_dp8571_update_irq(d); break;
		default: if (reg < 32) rtc->ram[reg] = val; break;
		}
		return;
	}
	switch (reg) {
	case 1:
		rtc->t0cr = val;
		if (val & 0x01U)
			rtc->last_t0_ninstrs = d->cpu->ninstrs;
		break;
	case 2:
		rtc->t1cr = val;
		if (val & 0x01U)
			rtc->last_t1_ninstrs = d->cpu->ninstrs;
		break;
	case 15:
		rtc->t0_reload = (uint16_t) ((rtc->t0_reload & 0xff00U) | val);
		break;
	case 16:
		rtc->t0_reload = (uint16_t) ((rtc->t0_reload & 0x00ffU) |
		    ((uint16_t) val << 8));
		break;
	case 17:
		rtc->t1_reload = (uint16_t) ((rtc->t1_reload & 0xff00U) | val);
		break;
	case 18:
		rtc->t1_reload = (uint16_t) ((rtc->t1_reload & 0x00ffU) |
		    ((uint16_t) val << 8));
		break;
	default:
		if (reg < 32)
			rtc->ram[reg] = val;
		break;
	}
}


/* ========================================================================= */
/*  Xicor X2444 16x16-bit Serial NOVRAM (0xfff22003, DO = ce_CSR bit 20)     */
/* ========================================================================= */

static void rw_x2444_save(struct rw_x2444 *nv)
{
	FILE *f;
	uint8_t raw[32];

	if (nv->filename == NULL || nv->filename[0] == '\0')
		return;
	for (int i = 0; i < 16; i++) {
		raw[i * 2] = (uint8_t) (nv->eeprom[i] >> 8);
		raw[i * 2 + 1] = (uint8_t) (nv->eeprom[i] & 0xffU);
	}
	f = fopen(nv->filename, "wb");
	if (f != NULL) {
		(void) fwrite(raw, 1, sizeof(raw), f);
		fclose(f);
	}
}

static void rw_x2444_init(struct rw_x2444 *nv, const uint8_t mac[6],
	const char *filename)
{
	uint8_t bytes[32];
	uint8_t sum = 0;

	memset(nv, 0, sizeof(*nv));
	memset(bytes, 0, sizeof(bytes));
	bytes[1] = 0x01;
	memcpy(bytes + 2, mac, 6);
	bytes[8] = 10; bytes[9] = 0; bytes[10] = 0; bytes[11] = 2;
	bytes[12] = 0x88; bytes[13] = 0x10; bytes[14] = 0x00; bytes[15] = 0x01;
	for (int i = 1; i < 32; i++)
		sum = (uint8_t) (sum + bytes[i]);
	bytes[0] = (uint8_t) (0x100U - sum);

	for (int i = 0; i < 16; i++) {
		uint16_t w = (uint16_t) (((uint16_t) bytes[i * 2] << 8) |
		    bytes[i * 2 + 1]);
		nv->ram[i] = w;
		nv->eeprom[i] = w;
	}

	if (filename != NULL && filename[0] != '\0') {
		FILE *f = fopen(filename, "rb");
		CHECK_ALLOCATION(nv->filename = strdup(filename));
		if (f != NULL) {
			uint8_t raw[32];
			if (fread(raw, 1, sizeof(raw), f) == sizeof(raw)) {
				for (int i = 0; i < 16; i++) {
					uint16_t w = (uint16_t) (
					    ((uint16_t) raw[i * 2] << 8) |
					    raw[i * 2 + 1]);
					nv->ram[i] = w;
					nv->eeprom[i] = w;
				}
			}
			fclose(f);
		}
	}
}

static void rw_x2444_write_ctl(struct rw_x2444 *nv, uint8_t ctl)
{
	int ce = (ctl & 0x04U) != 0;
	int sk = (ctl & 0x02U) != 0;
	int prev_sk = (nv->prev_ctl & 0x02U) != 0;
	int di = (ctl & 0x01U) != 0;

	nv->prev_ctl = ctl;
	if (!ce) {
		nv->state = 0;
		nv->bit_cnt = 0;
		nv->do_bit = 0;
		return;
	}
	if (!(!prev_sk && sk))
		return;

	if (nv->state == 0) {
		nv->cmd = (uint8_t) ((nv->cmd << 1) | di);
		nv->bit_cnt++;
		if (nv->bit_cnt == 8) {
			uint8_t op = (uint8_t) (nv->cmd & 0x07U);
			uint8_t addr = (uint8_t) ((nv->cmd >> 3) & 0x0fU);
			nv->bit_cnt = 0;
			switch (op) {
			case 0x00: nv->wren = 0; break;
			case 0x04: nv->wren = 1; break;
			case 0x05:
				memcpy(nv->ram, nv->eeprom, sizeof(nv->ram));
				break;
			case 0x01:
				if (nv->wren) {
					memcpy(nv->eeprom, nv->ram,
					    sizeof(nv->eeprom));
					rw_x2444_save(nv);
				}
				break;
			case 0x06:
				nv->shift = nv->ram[addr];
				nv->do_bit = (uint8_t) ((nv->shift >> 15) & 1U);
				nv->state = 1;
				break;
			case 0x03:
				nv->shift = 0;
				nv->state = 2;
				break;
			default:
				break;
			}
		}
	} else if (nv->state == 1) {
		nv->bit_cnt++;
		if (nv->bit_cnt < 16)
			nv->do_bit = (uint8_t) ((nv->shift >> (15 - nv->bit_cnt)) & 1U);
		else {
			nv->do_bit = 0;
			nv->state = 0;
			nv->bit_cnt = 0;
		}
	} else if (nv->state == 2) {
		nv->shift = (uint16_t) ((nv->shift << 1) | di);
		nv->bit_cnt++;
		if (nv->bit_cnt == 16) {
			uint8_t addr = (uint8_t) ((nv->cmd >> 3) & 0x0fU);
			if (nv->wren)
				nv->ram[addr] = nv->shift;
			nv->state = 0;
			nv->bit_cnt = 0;
		}
	}
}


/* ========================================================================= */
/*  Am7990 LANCE Ethernet (0xfff24000, DMA in main DRAM, IRQ 5)              */
/* ========================================================================= */

static uint16_t rw_dram_rd16(struct xd88_10_data *d, uint32_t addr)
{
	unsigned char b[2] = { 0, 0 };
	d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, b, 2,
	    MEM_READ, CACHE_NONE | PHYSICAL);
	return (uint16_t) (((uint16_t) b[0] << 8) | b[1]);
}

static void rw_dram_wr16(struct xd88_10_data *d, uint32_t addr, uint16_t v)
{
	unsigned char b[2];
	b[0] = (uint8_t) (v >> 8);
	b[1] = (uint8_t) (v & 0xffU);
	d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, b, 2,
	    MEM_WRITE, CACHE_NONE | PHYSICAL);
}

static void rw_lance_update_irq(struct xd88_10_data *d)
{
	struct rw_lance *ln = &d->lance;
	uint16_t c0 = ln->csr[0];

	if (c0 & (LANCE_CSR0_ERR | LANCE_CSR0_MISS | LANCE_CSR0_RINT |
	    LANCE_CSR0_TINT | LANCE_CSR0_IDON))
		c0 |= LANCE_CSR0_INTR;
	else
		c0 &= (uint16_t) ~LANCE_CSR0_INTR;
	ln->csr[0] = c0;

	int want = ((c0 & LANCE_CSR0_INTR) != 0 && (c0 & LANCE_CSR0_INEA) != 0);
	if (want != ln->irq_asserted) {
		ln->irq_asserted = want;
		rw_pic_set_irq(d, RW_IRQ_LAN, want);
	}
}

static void rw_lance_deliver_rx(struct xd88_10_data *d,
	const unsigned char *pkt, size_t len)
{
	struct rw_lance *ln = &d->lance;

	if ((ln->csr[0] & LANCE_CSR0_RXON) == 0 || ln->rlen == 0)
		return;
	if (len > 1518)
		len = 1518;

	uint32_t rmd = ln->rdra + (uint32_t) ln->rx_idx * 8U;
	uint16_t w0 = rw_dram_rd16(d, rmd + 0);
	uint16_t w1 = rw_dram_rd16(d, rmd + 2);
	uint16_t w2 = rw_dram_rd16(d, rmd + 4);
	if ((w1 & 0x8000U) == 0) {
		ln->csr[0] |= LANCE_CSR0_MISS;
		rw_lance_update_irq(d);
		return;
	}

	uint32_t baddr = ((uint32_t) (w1 & 0x00ffU) << 16) | w0;
	uint16_t bcnt = (uint16_t) (-(int16_t) w2);
	size_t n = len;
	if (bcnt > 0 && n > bcnt)
		n = bcnt;
	d->cpu->memory_rw(d->cpu, d->cpu->mem, baddr, (unsigned char *) pkt, n,
	    MEM_WRITE, CACHE_NONE | PHYSICAL);

	w1 = (uint16_t) ((w1 & 0x00ffU) | 0x0300U);	/*  STP|ENP, clear OWN  */
	rw_dram_wr16(d, rmd + 2, w1);
	rw_dram_wr16(d, rmd + 6, (uint16_t) (n + 4));
	ln->rx_idx = (ln->rx_idx + 1) % ln->rlen;
	ln->csr[0] |= LANCE_CSR0_RINT;
	rw_lance_update_irq(d);
}

static void rw_lance_poll_tx(struct xd88_10_data *d)
{
	struct rw_lance *ln = &d->lance;

	if ((ln->csr[0] & LANCE_CSR0_TXON) == 0 || ln->tlen == 0)
		return;

	for (int guard = 0; guard < ln->tlen; guard++) {
		uint32_t tmd = ln->tdra + (uint32_t) ln->tx_idx * 8U;
		uint16_t w0 = rw_dram_rd16(d, tmd + 0);
		uint16_t w1 = rw_dram_rd16(d, tmd + 2);
		uint16_t w2 = rw_dram_rd16(d, tmd + 4);
		if ((w1 & 0x8000U) == 0)
			break;

		uint32_t baddr = ((uint32_t) (w1 & 0x00ffU) << 16) | w0;
		uint16_t len = (uint16_t) (-(int16_t) w2);
		unsigned char frame[2048];
		if (len > sizeof(frame))
			len = sizeof(frame);
		d->cpu->memory_rw(d->cpu, d->cpu->mem, baddr, frame, len,
		    MEM_READ, CACHE_NONE | PHYSICAL);

		if (ln->mode & 0x0004U) {
			rw_lance_deliver_rx(d, frame, len);
		} else if (d->machine->emul != NULL &&
		    d->machine->emul->net != NULL) {
			net_ethernet_tx(d->machine->emul->net, &ln->nic,
			    frame, len);
		}

		rw_dram_wr16(d, tmd + 2, (uint16_t) (w1 & 0x7fffU));
		rw_dram_wr16(d, tmd + 6, 0);
		ln->tx_idx = (ln->tx_idx + 1) % ln->tlen;
		ln->csr[0] |= LANCE_CSR0_TINT;
	}
	ln->csr[0] &= (uint16_t) ~LANCE_CSR0_TDMD;
	rw_lance_update_irq(d);
}

static void rw_lance_poll_rx(struct xd88_10_data *d)
{
	struct rw_lance *ln = &d->lance;

	if ((ln->csr[0] & LANCE_CSR0_RXON) == 0 || ln->rlen == 0)
		return;
	if (d->machine->emul == NULL || d->machine->emul->net == NULL)
		return;
	while (net_ethernet_rx_avail(d->machine->emul->net, &ln->nic)) {
		unsigned char *pkt = NULL;
		int len = 0;
		if (!net_ethernet_rx(d->machine->emul->net, &ln->nic,
		    &pkt, &len))
			break;
		if (pkt != NULL && len > 0)
			rw_lance_deliver_rx(d, pkt, (size_t) len);
		free(pkt);
	}
}

static void rw_lance_init_chip(struct xd88_10_data *d)
{
	struct rw_lance *ln = &d->lance;
	uint32_t ib = (((uint32_t) (ln->csr[2] & 0x00ffU)) << 16) |
	    (ln->csr[1] & 0xfffeU);

	ln->ib_addr = ib;
	ln->mode = rw_dram_rd16(d, ib + 0);
	uint16_t rl0 = rw_dram_rd16(d, ib + 16);
	uint16_t rl1 = rw_dram_rd16(d, ib + 18);
	uint16_t tl0 = rw_dram_rd16(d, ib + 20);
	uint16_t tl1 = rw_dram_rd16(d, ib + 22);
	ln->rdra = (((uint32_t) (rl1 & 0x00ffU)) << 16) | (rl0 & 0xfff8U);
	ln->rlen = 1 << ((rl1 >> 13) & 7U);
	ln->tdra = (((uint32_t) (tl1 & 0x00ffU)) << 16) | (tl0 & 0xfff8U);
	ln->tlen = 1 << ((tl1 >> 13) & 7U);
	ln->rx_idx = 0;
	ln->tx_idx = 0;
	ln->csr[0] |= LANCE_CSR0_IDON;
	ln->csr[0] &= (uint16_t) ~(LANCE_CSR0_STOP | LANCE_CSR0_INIT);
}

static void rw_lance_write_rdp(struct xd88_10_data *d, uint16_t val)
{
	struct rw_lance *ln = &d->lance;

	if (ln->rap == 0) {
		if (val & LANCE_CSR0_STOP) {
			ln->csr[0] = LANCE_CSR0_STOP;
			rw_lance_update_irq(d);
			return;
		}
		ln->csr[0] &= (uint16_t) ~(val & (LANCE_CSR0_MISS |
		    LANCE_CSR0_RINT | LANCE_CSR0_TINT | LANCE_CSR0_IDON));
		if (val & LANCE_CSR0_INEA)
			ln->csr[0] |= LANCE_CSR0_INEA;
		else
			ln->csr[0] &= (uint16_t) ~LANCE_CSR0_INEA;
		if (val & LANCE_CSR0_INIT)
			rw_lance_init_chip(d);
		if (val & LANCE_CSR0_STRT) {
			ln->csr[0] &= (uint16_t) ~LANCE_CSR0_STOP;
			ln->csr[0] |= LANCE_CSR0_STRT | LANCE_CSR0_RXON |
			    LANCE_CSR0_TXON;
		}
		if (val & LANCE_CSR0_TDMD)
			rw_lance_poll_tx(d);
		rw_lance_update_irq(d);
	} else if (ln->rap < 4) {
		ln->csr[ln->rap] = val;
	}
}


/* ========================================================================= */
/*  WE32104 DMAC + NCR 53C90 ESP SCSI (0xfff30000..0xfff3a000, IRQ 4)        */
/* ========================================================================= */

static void rw_update_irq4(struct xd88_10_data *d)
{
	int any = ((d->ce_csr & (RW_CSR_SCSIINT | RW_CSR_DMAINT)) != 0);
	rw_pic_set_irq(d, RW_IRQ_SCSI_DMA_HC, any);
}

static void rw_esp_update_irq(struct xd88_10_data *d, int assert)
{
	if (assert) {
		d->esp.stat |= ESP_STAT_INT;
		d->esp.irq_asserted = 1;
		d->ce_csr |= RW_CSR_SCSIINT;
	} else {
		d->esp.stat &= (uint8_t) ~ESP_STAT_INT;
		d->esp.irq_asserted = 0;
		d->ce_csr &= ~RW_CSR_SCSIINT;
	}
	rw_update_irq4(d);
}

static void rw_dmac_update_irq(struct xd88_10_data *d)
{
	uint32_t intr = 0;
	for (int i = 0; i < 4; i++) {
		if (d->dmac.ch[i].irq)
			intr |= (1U << i);
	}
	d->dmac.intr = intr;
	if (intr != 0)
		d->ce_csr |= RW_CSR_DMAINT;
	else
		d->ce_csr &= ~RW_CSR_DMAINT;
	rw_update_irq4(d);
}

static void rw_dma_mem_rw(struct xd88_10_data *d, uint32_t addr,
	unsigned char *buf, size_t len, int writeflag)
{
	while (len > 0) {
		size_t page_rem = 4096U - (addr & 4095U);
		size_t step = len < page_rem ? len : page_rem;
		d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, buf, step,
		    writeflag, CACHE_NONE | PHYSICAL);
		addr += (uint32_t) step;
		buf += step;
		len -= step;
	}
}

static void rw_dmac_load_chain(struct xd88_10_data *d, int ch_idx)
{
	struct rw_dmac_ch *c = &d->dmac.ch[ch_idx];
	unsigned char desc[16];

	while ((c->statctl & 0x1000U) != 0 && c->chaddr != 0) {
		rw_dma_mem_rw(d, c->chaddr, desc, 16, MEM_READ);
		uint32_t w0 = ((uint32_t) desc[0] << 24) | ((uint32_t) desc[1] << 16) |
		    ((uint32_t) desc[2] << 8) | desc[3];
		uint32_t w1 = ((uint32_t) desc[4] << 24) | ((uint32_t) desc[5] << 16) |
		    ((uint32_t) desc[6] << 8) | desc[7];
		uint32_t w2 = ((uint32_t) desc[8] << 24) | ((uint32_t) desc[9] << 16) |
		    ((uint32_t) desc[10] << 8) | desc[11];
		uint32_t w3 = ((uint32_t) desc[12] << 24) | ((uint32_t) desc[13] << 16) |
		    ((uint32_t) desc[14] << 8) | desc[15];
		c->srcl = w0;
		c->dstl = w1;
		c->txcnt = w2 & 0x0000ffffU;
		c->chaddr = w3;
		if (c->txcnt > 0)
			break;
	}
}

static void rw_scsi_dma_flush(struct xd88_10_data *d)
{
	struct rw_dmac_ch *c = &d->dmac.ch[1];
	size_t pos = 0;

	while (pos < c->pending_len) {
		if (c->txcnt == 0 && (c->statctl & 0x1000U) != 0 &&
		    c->chaddr != 0)
			rw_dmac_load_chain(d, 1);
		if (c->txcnt == 0)
			break;
		size_t step = c->pending_len - pos;
		if (step > c->txcnt)
			step = c->txcnt;
		rw_dma_mem_rw(d, c->dstl, c->pending + pos, step, MEM_WRITE);
		c->dstl += (uint32_t) step;
		c->txcnt -= (uint32_t) step;
		pos += step;
	}
	c->pending_len = 0;
	if (c->txcnt > 0 && c->txcnt <= 4)
		c->dstl += c->txcnt;
	c->txcnt = 0;
	c->statctl = (c->statctl & ~0x0900U) | 0x0001U;
	if ((c->mode & 0x0004U) != 0) {
		c->irq = 1;
		rw_dmac_update_irq(d);
	}
}

static void rw_esp_reset(struct xd88_10_data *d)
{
	struct rw_esp *esp = &d->esp;
	if (esp->xfer != NULL) {
		scsi_transfer_free(esp->xfer);
		esp->xfer = NULL;
	}
	memset(esp, 0, sizeof(*esp));
	esp->cnfg = 0x07U;
	esp->target_id = -1;
	rw_esp_update_irq(d, 0);
}

static void rw_esp_schedule_irq(struct xd88_10_data *d, uint8_t stat,
	uint8_t intr, uint8_t seq)
{
	d->esp.pending_stat = stat;
	d->esp.pending_intr = intr;
	d->esp.pending_seq = seq;
	d->esp.irq_pending = 1;
}

static void rw_esp_deliver_pending(struct xd88_10_data *d)
{
	if (!d->esp.irq_pending)
		return;
	d->esp.irq_pending = 0;
	d->esp.stat = d->esp.pending_stat;
	d->esp.intr = d->esp.pending_intr;
	d->esp.seq = d->esp.pending_seq;
	rw_esp_update_irq(d, 1);
}

static void rw_esp_fifo_push(struct rw_esp *esp, uint8_t b)
{
	if (esp->fifo_count < 16) {
		int tail = (esp->fifo_head + esp->fifo_count) & 15;
		esp->fifo[tail] = b;
		esp->fifo_count++;
	}
}

static uint8_t rw_esp_fifo_pop(struct rw_esp *esp)
{
	if (esp->fifo_count <= 0)
		return 0;
	uint8_t b = esp->fifo[esp->fifo_head];
	esp->fifo_head = (esp->fifo_head + 1) & 15;
	esp->fifo_count--;
	return b;
}

static void rw_esp_finish_select(struct xd88_10_data *d, int with_atn,
	int is_dma)
{
	struct rw_esp *esp = &d->esp;
	uint8_t raw[32], cdb[16];
	int raw_len = 0, cdb_len = 0, pos = 0;
	int id = esp->selid & 7;
	int lun = 0;

	while (esp->fifo_count > 0 && raw_len < (int) sizeof(raw))
		raw[raw_len++] = rw_esp_fifo_pop(esp);

	if (is_dma) {
		struct rw_dmac_ch *c = &d->dmac.ch[1];
		uint32_t want = esp->tcnt ? esp->tcnt : 65536U;
		if ((c->statctl & 0x0100U) != 0 &&
		    (d->dmac.maskr & 0x02U) == 0) {
			uint32_t rem = want;
			while (rem > 0) {
				if (c->txcnt == 0 && (c->statctl & 0x1000U) != 0 &&
				    c->chaddr != 0)
					rw_dmac_load_chain(d, 1);
				if (c->txcnt == 0)
					break;
				uint32_t step = rem < c->txcnt ? rem : c->txcnt;
				if (step > (uint32_t) (sizeof(raw) - raw_len))
					step = (uint32_t) (sizeof(raw) - raw_len);
				if (step == 0)
					break;
				rw_dma_mem_rw(d, c->srcl, raw + raw_len, step,
				    MEM_READ);
				c->srcl += step;
				c->txcnt -= step;
				raw_len += (int) step;
				rem -= step;
			}
			esp->tcnt = (uint16_t) rem;
			if (esp->tcnt == 0)
				esp->stat |= ESP_STAT_TC;
			if (c->txcnt == 0 &&
			    ((c->statctl & 0x1000U) == 0 || c->chaddr == 0))
				c->statctl = (c->statctl & ~0x0900U) | 0x0001U;
		}
	}

	if (with_atn && raw_len > 0) {
		uint8_t msg = raw[pos++];
		if (msg & 0x80U)
			lun = msg & 7;
	}
	while (pos < raw_len && cdb_len < (int) sizeof(cdb))
		cdb[cdb_len++] = raw[pos++];
	if (!with_atn && cdb_len >= 2)
		lun = (cdb[1] >> 5) & 7;

	if (lun != 0 || !diskimage_exist(d->machine, id, DISKIMAGE_SCSI) ||
	    cdb_len == 0) {
		esp->target_id = -1;
		rw_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, 0);
		return;
	}

	if (esp->xfer != NULL)
		scsi_transfer_free(esp->xfer);
	esp->xfer = scsi_transfer_alloc();
	CHECK_ALLOCATION(esp->xfer->cmd = (unsigned char *) malloc((size_t) cdb_len));
	memcpy(esp->xfer->cmd, cdb, (size_t) cdb_len);
	esp->xfer->cmd_len = (size_t) cdb_len;
	esp->target_id = id;
	esp->data_pos = 0;

	int res = diskimage_scsicommand(d->cpu, id, DISKIMAGE_SCSI, esp->xfer);
	if (res == 0) {
		esp->target_id = -1;
		rw_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, 0);
	} else {
		uint8_t next_stat = esp->stat;
		if (res == 2) {
			if (esp->xfer->data_out == NULL &&
			    esp->xfer->data_out_len > 0) {
				scsi_transfer_allocbuf(&esp->xfer->data_out_len,
				    &esp->xfer->data_out,
				    esp->xfer->data_out_len, 1);
				esp->xfer->data_out_offset = 0;
			}
			next_stat = (uint8_t) ((next_stat &
			    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_DATA_OUT);
		} else if (esp->xfer->data_in != NULL &&
		    esp->xfer->data_in_len > 0) {
			next_stat = (uint8_t) ((next_stat &
			    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_DATA_IN);
		} else {
			next_stat = (uint8_t) ((next_stat &
			    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
		}
		rw_esp_schedule_irq(d, next_stat, ESP_INTR_FC | ESP_INTR_BS, 4);
	}
}

static void rw_esp_cmd(struct xd88_10_data *d, uint8_t cmd)
{
	struct rw_esp *esp = &d->esp;
	int is_dma = (cmd & 0x80U) != 0;
	uint8_t op = (uint8_t) (cmd & 0x7fU);

	esp->cmd = cmd;
	if (is_dma) {
		esp->tcnt = esp->tcnt_load;
		esp->stat &= (uint8_t) ~ESP_STAT_TC;
	}

	switch (op) {
	case 0x00: break;
	case 0x01: esp->fifo_head = 0; esp->fifo_count = 0; break;
	case 0x02: rw_esp_reset(d); break;
	case 0x03:
		esp->fifo_head = 0;
		esp->fifo_count = 0;
		esp->target_id = -1;
		if ((esp->cnfg & 0x40U) == 0) {
			esp->intr = ESP_INTR_SBR;
			rw_esp_update_irq(d, 1);
		}
		break;
	case 0x2a:	/*  Test-mode / FIFO DMA transfer (0xaa)  */
		if (is_dma && (esp->test & 0x01U) != 0) {
			struct rw_dmac_ch *c = &d->dmac.ch[1];
			uint32_t want = esp->tcnt ? esp->tcnt : 65536U;
			uint32_t n = (uint32_t) esp->fifo_count;
			if (n > want)
				n = want;
			if ((c->statctl & 0x0100U) != 0 &&
			    (d->dmac.maskr & 0x02U) == 0) {
				if (n > c->txcnt)
					n = c->txcnt;
				for (uint32_t i = 0; i < n; i++) {
					uint8_t b = rw_esp_fifo_pop(esp);
					if (c->pending_len < sizeof(c->pending))
						c->pending[c->pending_len++] = b;
				}
				esp->tcnt = (uint16_t) (esp->tcnt - n);
				if (esp->tcnt == 0)
					esp->stat |= ESP_STAT_TC;
				c->txcnt -= n;
				if (c->txcnt == 0)
					rw_scsi_dma_flush(d);
			}
			break;
		}
		esp->intr = ESP_INTR_IC;
		rw_esp_update_irq(d, 1);
		break;
	case 0x41:
	case 0x42:
		rw_esp_finish_select(d, op == 0x42, is_dma);
		break;
	case 0x44: case 0x45: case 0x1a: break;
	case 0x18:
		esp->tcnt = 0;
		esp->stat |= ESP_STAT_TC;
		if (esp->xfer != NULL) {
			uint8_t st = (uint8_t) ((esp->stat &
			    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
			rw_esp_schedule_irq(d, st, ESP_INTR_BS, esp->seq);
		} else {
			rw_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, 0);
		}
		break;
	case 0x10:
		if (esp->xfer != NULL &&
		    (esp->stat & ESP_STAT_PHASE_MASK) == ESP_PHASE_DATA_IN) {
			size_t rem = esp->xfer->data_in_len - esp->data_pos;
			size_t n = is_dma ? (esp->tcnt ? esp->tcnt : 65536U) : 1;
			if (n > rem) n = rem;
			if (is_dma) {
				struct rw_dmac_ch *c = &d->dmac.ch[1];
				if ((c->statctl & 0x0100U) != 0 &&
				    (d->dmac.maskr & 0x02U) == 0) {
					size_t left = n;
					while (left > 0) {
						if (c->txcnt == 0 &&
						    (c->statctl & 0x1000U) != 0 &&
						    c->chaddr != 0)
							rw_dmac_load_chain(d, 1);
						if (c->txcnt == 0)
							break;
						size_t step = left < c->txcnt ?
						    left : c->txcnt;
						rw_dma_mem_rw(d, c->dstl,
						    esp->xfer->data_in + esp->data_pos,
						    step, MEM_WRITE);
						c->dstl += (uint32_t) step;
						c->txcnt -= (uint32_t) step;
						esp->data_pos += step;
						esp->tcnt = (uint16_t)
						    (esp->tcnt - step);
						left -= step;
					}
					if (esp->tcnt == 0)
						esp->stat |= ESP_STAT_TC;
					if (c->txcnt == 0 &&
					    ((c->statctl & 0x1000U) == 0 ||
					    c->chaddr == 0)) {
						c->statctl = (c->statctl &
						    ~0x0900U) | 0x0001U;
						if (c->mode & 0x0004U) {
							c->irq = 1;
							rw_dmac_update_irq(d);
						}
					}
				}
			} else if (n > 0) {
				rw_esp_fifo_push(esp,
				    esp->xfer->data_in[esp->data_pos++]);
			}
			if (esp->data_pos >= esp->xfer->data_in_len)
				esp->stat = (uint8_t) ((esp->stat &
				    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
			rw_esp_schedule_irq(d, esp->stat, ESP_INTR_BS, esp->seq);
		} else if (esp->xfer != NULL &&
		    (esp->stat & ESP_STAT_PHASE_MASK) == ESP_PHASE_DATA_OUT) {
			size_t rem = esp->xfer->data_out_len -
			    esp->xfer->data_out_offset;
			size_t n = is_dma ? (esp->tcnt ? esp->tcnt : 65536U) : 1;
			if (n > rem) n = rem;
			if (is_dma) {
				struct rw_dmac_ch *c = &d->dmac.ch[1];
				if ((c->statctl & 0x0100U) != 0 &&
				    (d->dmac.maskr & 0x02U) == 0) {
					size_t left = n;
					while (left > 0) {
						if (c->txcnt == 0 &&
						    (c->statctl & 0x1000U) != 0 &&
						    c->chaddr != 0)
							rw_dmac_load_chain(d, 1);
						if (c->txcnt == 0)
							break;
						size_t step = left < c->txcnt ?
						    left : c->txcnt;
						rw_dma_mem_rw(d, c->srcl,
						    esp->xfer->data_out +
						    esp->xfer->data_out_offset,
						    step, MEM_READ);
						c->srcl += (uint32_t) step;
						c->txcnt -= (uint32_t) step;
						esp->xfer->data_out_offset += step;
						esp->data_pos += step;
						esp->tcnt = (uint16_t)
						    (esp->tcnt - step);
						left -= step;
					}
					if (esp->tcnt == 0)
						esp->stat |= ESP_STAT_TC;
					if (c->txcnt == 0 &&
					    ((c->statctl & 0x1000U) == 0 ||
					    c->chaddr == 0)) {
						c->statctl = (c->statctl &
						    ~0x0900U) | 0x0001U;
						if (c->mode & 0x0004U) {
							c->irq = 1;
							rw_dmac_update_irq(d);
						}
					}
				}
			} else if (n > 0 && esp->fifo_count > 0) {
				esp->xfer->data_out[esp->xfer->data_out_offset++] =
				    rw_esp_fifo_pop(esp);
				esp->data_pos++;
			}
			if (esp->xfer->data_out_offset >=
			    esp->xfer->data_out_len) {
				diskimage_scsicommand(d->cpu, esp->target_id,
				    DISKIMAGE_SCSI, esp->xfer);
				esp->stat = (uint8_t) ((esp->stat &
				    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
			}
			rw_esp_schedule_irq(d, esp->stat, ESP_INTR_BS, esp->seq);
		} else {
			esp->intr = ESP_INTR_IC;
			rw_esp_update_irq(d, 1);
		}
		break;
	case 0x11:
		esp->fifo_head = 0;
		esp->fifo_count = 0;
		rw_esp_fifo_push(esp,
		    (esp->xfer != NULL && esp->xfer->status != NULL &&
		    esp->xfer->status_len > 0) ? esp->xfer->status[0] : 0x00);
		rw_esp_fifo_push(esp, 0x00);
		rw_esp_schedule_irq(d,
		    (uint8_t) ((esp->stat & ~ESP_STAT_PHASE_MASK) |
		    ESP_PHASE_MSG_IN), ESP_INTR_FC, esp->seq);
		break;
	case 0x12:
		if (esp->xfer != NULL) {
			scsi_transfer_free(esp->xfer);
			esp->xfer = NULL;
		}
		esp->target_id = -1;
		rw_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, esp->seq);
		break;
	default:
		esp->intr = ESP_INTR_IC;
		rw_esp_update_irq(d, 1);
		break;
	}
}

static uint8_t rw_esp_read(struct xd88_10_data *d, unsigned int reg)
{
	struct rw_esp *esp = &d->esp;
	switch (reg) {
	case 0: return (uint8_t) (esp->tcnt & 0xffU);
	case 1: return (uint8_t) ((esp->tcnt >> 8) & 0xffU);
	case 2: return rw_esp_fifo_pop(esp);
	case 3: return esp->cmd;
	case 4: return esp->stat;
	case 5: {
		uint8_t v = esp->intr;
		esp->intr = 0;
		esp->stat &= (uint8_t) ~(ESP_STAT_INT | ESP_STAT_GE | ESP_STAT_PE);
		rw_esp_update_irq(d, 0);
		return v;
	}
	case 6: return esp->seq;
	case 7: return (uint8_t) (esp->fifo_count & 0x1fU);
	case 8: return esp->cnfg;
	default: return 0;
	}
}

static void rw_esp_write(struct xd88_10_data *d, unsigned int reg, uint8_t val)
{
	struct rw_esp *esp = &d->esp;
	switch (reg) {
	case 0:
		esp->tcnt_load = (uint16_t) ((esp->tcnt_load & 0xff00U) | val);
		break;
	case 1:
		esp->tcnt_load = (uint16_t) ((esp->tcnt_load & 0x00ffU) |
		    ((uint16_t) val << 8));
		break;
	case 2: rw_esp_fifo_push(esp, val); break;
	case 3: rw_esp_cmd(d, val); break;
	case 4: esp->selid = val; break;
	case 5: esp->timeout = val; break;
	case 6: esp->sync_per = val; break;
	case 7: esp->sync_off = val; break;
	case 8: esp->cnfg = val; break;
	case 9: esp->clkconv = val; break;
	case 10: esp->test = val; break;
	default: break;
	}
}

static void rw_dmac_start(struct xd88_10_data *d, int ch_idx)
{
	struct rw_dmac_ch *c = &d->dmac.ch[ch_idx];
	uint32_t tt = c->mode & 0x6000U;

	if ((d->dmac.maskr & (1U << ch_idx)) != 0)
		return;

	if (tt == 0x2000U || tt == 0x4000U) {
		/*  Device-driven DMA (per->mem or mem->per): stay active until
		    ESP transfers data or software flushes channel.  */
		c->pending_len = 0;
		if ((c->statctl & 0x1000U) != 0 && c->chaddr != 0)
			rw_dmac_load_chain(d, ch_idx);
		c->statctl = (c->statctl & ~0x0001U) | 0x0100U;
		return;
	}

	/*  Memory-to-memory (0x0000) or fill (0x6000):  */
	do {
		if ((c->statctl & 0x1000U) != 0 && c->txcnt == 0 &&
		    c->chaddr != 0)
			rw_dmac_load_chain(d, ch_idx);
		if (c->txcnt == 0)
			break;
		uint32_t n = c->txcnt;
		unsigned char tmp[4096];
		while (n > 0) {
			uint32_t step = n < sizeof(tmp) ? n : (uint32_t) sizeof(tmp);
			if (tt == 0x6000U) {
				for (uint32_t k = 0; k < step; k++)
					tmp[k] = (uint8_t) (c->srcl >>
					    (8 * (3 - (k & 3))));
			} else {
				rw_dma_mem_rw(d, c->srcl, tmp, step, MEM_READ);
				c->srcl += step;
			}
			rw_dma_mem_rw(d, c->dstl, tmp, step, MEM_WRITE);
			c->dstl += step;
			n -= step;
		}
		c->txcnt = 0;
	} while ((c->statctl & 0x1000U) != 0 && c->chaddr != 0);

	c->statctl = (c->statctl & ~0x0900U) | 0x0001U;
	if ((c->mode & 0x0004U) != 0) {
		c->irq = 1;
		rw_dmac_update_irq(d);
	}
}


/* ========================================================================= */
/*  Display Subsystem (0x80000000..0x803fffff)                               */
/* ========================================================================= */

static void rw_fb_mark_dirty(struct xd88_10_data *d, int x1, int y1,
	int x2, int y2)
{
	if (x1 < 0) x1 = 0;
	if (y1 < 0) y1 = 0;
	if (x2 >= RW_FB_WIDTH) x2 = RW_FB_WIDTH - 1;
	if (y2 >= RW_FB_HEIGHT) y2 = RW_FB_HEIGHT - 1;
	if (x1 > x2 || y1 > y2)
		return;
	if (!d->fb_dirty) {
		d->fb_dirty = true;
		d->dirty_x1 = x1;
		d->dirty_y1 = y1;
		d->dirty_x2 = x2;
		d->dirty_y2 = y2;
	} else {
		if (x1 < d->dirty_x1) d->dirty_x1 = x1;
		if (y1 < d->dirty_y1) d->dirty_y1 = y1;
		if (x2 > d->dirty_x2) d->dirty_x2 = x2;
		if (y2 > d->dirty_y2) d->dirty_y2 = y2;
	}
}

static void rw_fb_redraw(struct xd88_10_data *d)
{
	struct fb_window *win = d->fb_win;

	if (win == NULL)
		return;

	if (d->fb_dirty) {
		int x1 = d->dirty_x1, y1 = d->dirty_y1;
		int x2 = d->dirty_x2, y2 = d->dirty_y2;
		uint8_t rmask = d->ramdac.read_mask ? d->ramdac.read_mask : 0xffU;

		for (int y = y1; y <= y2; y++) {
			const uint8_t *src = d->vram + (size_t) y * RW_FB_STRIDE;
			uint32_t *dst = win->pixels + (size_t) y * RW_FB_WIDTH;
			for (int x = x1; x <= x2; x++) {
				uint8_t idx = (uint8_t) (src[x] & rmask);
				const uint8_t *rgb = d->ramdac.palette[idx];
				dst[x] = ((uint32_t) rgb[0] << 16) |
				    ((uint32_t) rgb[1] << 8) | rgb[2];
			}
		}
		d->fb_dirty = false;
		display_update(win, x1, y1, x2, y2);
	}
	display_flush(win);
}

static void rw_cursor_update(struct xd88_10_data *d)
{
	struct fb_window *win = d->fb_win;
	if (win == NULL)
		return;

	/*  Bt431: regs[0]=CMD (bit 6 = cursor enable).  In UTekV's
	    _v_localUpdateCursorPosition(), the kernel adds +0x1f + 0x145
	    (= 0x164) to X and +0x1f - 5 (= 0x1a) to Y before writing
	    regs[1..4] (matching Bt431 Window Start X=0x165, Y=0x1a).  */
	int on = ((d->cursor[0].regs[0] & 0x40U) != 0) ||
	    ((d->cursor[1].regs[0] & 0x40U) != 0);
	int x = (int) (d->cursor[0].regs[1] |
	    ((unsigned int) (d->cursor[0].regs[2] & 0x0fU) << 8)) - 0x164;
	int y = (int) (d->cursor[0].regs[3] |
	    ((unsigned int) (d->cursor[0].regs[4] & 0x0fU) << 8)) - 0x1a;

	/*  Toggle non-zero cursor_on value so bitmap-only updates also redraw:  */
	win->cursor_on = on ? (win->shown_cursor_on == 1 ? 2 : 1) : 0;
	win->cursor_x = x;
	win->cursor_y = y;
	win->cursor_xsize = 64;
	win->cursor_ysize = 64;
	for (int row = 0; row < 64; row++) {
		for (int col = 0; col < 64; col++) {
			int bo = row * 8 + (col >> 3);
			int bit = 7 - (col & 7);
			int p0 = (d->cursor[0].ram[bo] >> bit) & 1;
			int p1 = (d->cursor[1].ram[bo] >> bit) & 1;
			int c = (p1 << 1) | p0;
			if (c == 0)
				win->cursor_pixels[row][col] = CURSOR_COLOR_TRANSPARENT;
			else if (c == 1)
				win->cursor_pixels[row][col] = 0;
			else
				win->cursor_pixels[row][col] = N_GRAYCOLORS - 1;
		}
	}
	display_update_cursor(win);
	display_flush(win);
}

static uint8_t rw_bt458_read(struct xd88_10_data *d, unsigned int reg)
{
	struct rw_bt458 *dac = &d->ramdac;
	uint8_t val = 0;

	switch (reg) {
	case 0: val = dac->addr; break;
	case 1:
		val = dac->palette[dac->addr][dac->sub];
		dac->sub++;
		if (dac->sub >= 3) {
			dac->sub = 0;
			dac->addr++;
		}
		break;
	case 2:
		switch (dac->addr) {
		case 4: val = dac->read_mask; break;
		case 5: val = dac->blink_mask; break;
		case 6: val = dac->cmd; break;
		case 7: val = dac->test; break;
		default: val = 0; break;
		}
		break;
	case 3:
		val = dac->overlay[dac->addr & 3U][dac->sub];
		dac->sub++;
		if (dac->sub >= 3) {
			dac->sub = 0;
			dac->addr++;
		}
		break;
	default:
		break;
	}
	return val;
}

static void rw_bt458_write(struct xd88_10_data *d, unsigned int reg,
	uint8_t val)
{
	struct rw_bt458 *dac = &d->ramdac;

	switch (reg) {
	case 0:
		dac->addr = val;
		dac->sub = 0;
		break;
	case 1:
		if (dac->palette[dac->addr][dac->sub] != val) {
			dac->palette[dac->addr][dac->sub] = val;
			rw_fb_mark_dirty(d, 0, 0, RW_FB_WIDTH - 1, RW_FB_HEIGHT - 1);
		}
		dac->sub++;
		if (dac->sub >= 3) {
			dac->sub = 0;
			dac->addr++;
		}
		break;
	case 2:
		switch (dac->addr) {
		case 4:
			if (dac->read_mask != val) {
				dac->read_mask = val;
				rw_fb_mark_dirty(d, 0, 0, RW_FB_WIDTH - 1,
				    RW_FB_HEIGHT - 1);
			}
			break;
		case 5: dac->blink_mask = val; break;
		case 6: dac->cmd = val; break;
		case 7: dac->test = val; break;
		default: break;
		}
		break;
	case 3:
		dac->overlay[dac->addr & 3U][dac->sub] = val;
		dac->sub++;
		if (dac->sub >= 3) {
			dac->sub = 0;
			dac->addr++;
		}
		break;
	default:
		break;
	}
}

static uint8_t rw_bt431_read(struct xd88_10_data *d, int chip, unsigned int reg)
{
	struct rw_bt431 *c = &d->cursor[chip];
	uint8_t val = 0;

	switch (reg) {
	case 0: val = (uint8_t) (c->addr & 0xffU); break;
	case 1: val = (uint8_t) ((c->addr >> 8) & 0x01U); break;
	case 2:
		val = c->ram[c->addr & 0x1ffU];
		c->addr = (uint16_t) ((c->addr + 1U) & 0x1ffU);
		break;
	case 3:
		val = c->regs[c->addr & 0x0fU];
		c->addr = (uint16_t) ((c->addr + 1U) & 0x1ffU);
		break;
	default:
		break;
	}
	return val;
}

static void rw_bt431_write(struct xd88_10_data *d, int chip, unsigned int reg,
	uint8_t val)
{
	struct rw_bt431 *c = &d->cursor[chip];

	switch (reg) {
	case 0:
		c->addr = (uint16_t) ((c->addr & 0x0100U) | val);
		break;
	case 1:
		c->addr = (uint16_t) ((c->addr & 0x00ffU) |
		    (((uint16_t) val & 0x01U) << 8));
		break;
	case 2:
		c->ram[c->addr & 0x1ffU] = val;
		c->addr = (uint16_t) ((c->addr + 1U) & 0x1ffU);
		rw_cursor_update(d);
		break;
	case 3:
		c->regs[c->addr & 0x0fU] = val;
		c->addr = (uint16_t) ((c->addr + 1U) & 0x1ffU);
		rw_cursor_update(d);
		break;
	default:
		break;
	}
}

/*  SCN2681 Keyboard & Mouse DUART (0x80020100, stride 4, IRQ 6):  */
static void rw_duart_update_irq(struct xd88_10_data *d)
{
	struct rw_duart *u = &d->duart;
	if (u->rx_count > 0)
		u->isr |= 0x02U;	/*  RxRDY A  */
	else
		u->isr &= (uint8_t) ~0x02U;
	rw_pic_set_irq(d, RW_IRQ_KEY, (u->isr & u->imr) != 0);
}

static void rw_duart_push_rx(struct xd88_10_data *d, uint8_t b)
{
	struct rw_duart *u = &d->duart;
	if (u->rx_count < RW_DUART_FIFO_SIZE) {
		int tail = (u->rx_head + u->rx_count) % RW_DUART_FIFO_SIZE;
		u->rx_fifo[tail] = b;
		u->rx_count++;
		rw_duart_update_irq(d);
	}
}

static uint8_t rw_duart_read(struct xd88_10_data *d, unsigned int reg)
{
	struct rw_duart *u = &d->duart;
	uint8_t val = 0;

	switch (reg) {
	case 0:
		val = u->mr[0][u->mr_ptr[0]];
		u->mr_ptr[0] = 1;
		break;
	case 1:	/*  SRA  */
		val = 0x0cU | (u->rx_count > 0 ? 0x01U : 0x00U); /* TxEMT|TxRDY */
		break;
	case 3:	/*  RHRA  */
		if (u->rx_count > 0) {
			val = u->rx_fifo[u->rx_head];
			u->rx_head = (u->rx_head + 1) % RW_DUART_FIFO_SIZE;
			u->rx_count--;
			rw_duart_update_irq(d);
		}
		break;
	case 4:	/*  IPCR  */
		val = 0x00;
		break;
	case 5:	/*  ISR  */
		val = u->isr;
		break;
	case 8:
		val = u->mr[1][u->mr_ptr[1]];
		u->mr_ptr[1] = 1;
		break;
	case 9:	/*  SRB  */
		val = 0x0cU;
		break;
	default:
		break;
	}
	return val;
}

static void rw_duart_write(struct xd88_10_data *d, unsigned int reg,
	uint8_t val)
{
	struct rw_duart *u = &d->duart;

	switch (reg) {
	case 0:
		u->mr[0][u->mr_ptr[0]] = val;
		u->mr_ptr[0] = 1;
		break;
	case 2:	/*  CRA  */
		u->cr[0] = val;
		if (((val >> 4) & 7U) == 1U)
			u->mr_ptr[0] = 0;
		else if (((val >> 4) & 7U) == 2U) {
			u->rx_head = 0;
			u->rx_count = 0;
			rw_duart_update_irq(d);
		}
		break;
	case 3:	/*  THRA (host -> keyboard command)  */
		if ((d->kbd_loopback & 0x01U) != 0) {
			rw_duart_push_rx(d, val);
		} else if (val == 0x20U) {
			/*  Identify keyboard -> Tektronix TNT US (0xf1)  */
			rw_duart_push_rx(d, 0xf1U);
		} else if (val == 0x28U) {
			/*  Query TNT mode / mouse revision -> 0x02  */
			rw_duart_push_rx(d, 0x02U);
		}
		break;
	case 4:	/*  ACR  */
		u->acr = val;
		break;
	case 5:	/*  IMR  */
		u->imr = val;
		rw_duart_update_irq(d);
		break;
	case 8:
		u->mr[1][u->mr_ptr[1]] = val;
		u->mr_ptr[1] = 1;
		break;
	case 10: /*  CRB  */
		u->cr[1] = val;
		if (((val >> 4) & 7U) == 1U)
			u->mr_ptr[1] = 0;
		break;
	case 13: /*  OPCR  */
		u->opcr = val;
		break;
	case 15: /*  ROPBC: bit 3 (0x08) releases keyboard reset -> 0xf0 OK  */
		if ((val & 0x08U) != 0)
			rw_duart_push_rx(d, 0xf0U);
		break;
	default:
		break;
	}
}

/*  Tektronix TNT keyboard scancode encoder (from _KbdLowerCaseTable_TNT &
    _KbdShiftTable_TNT in XD88/10 UTekV 3.2d):  */
static bool rw_tnt_ascii_to_scancode(int ch, uint8_t *codep, bool *shiftp,
	bool *ctrlp)
{
	*shiftp = false;
	*ctrlp = false;

	if (ch >= 'a' && ch <= 'z') {
		*codep = (uint8_t) (0x1d + (ch - 'a'));
		return true;
	}
	if (ch >= 'A' && ch <= 'Z') {
		*codep = (uint8_t) (0x1d + (ch - 'A'));
		*shiftp = true;
		return true;
	}
	if (ch >= '0' && ch <= '9') {
		*codep = (uint8_t) (0x11 + (ch - '0'));
		return true;
	}
	switch (ch) {
	case '\b': *codep = 0x06; return true;
	case '\t': *codep = 0x07; return true;
	case '\n':
	case '\r': *codep = 0x09; return true;
	case 0x1b: *codep = 0x0a; return true;
	case ' ':  *codep = 0x0b; return true;
	case '\'': *codep = 0x0c; return true;
	case '"':  *codep = 0x0c; *shiftp = true; return true;
	case ',':  *codep = 0x0d; return true;
	case '-':  *codep = 0x0e; return true;
	case '_':  *codep = 0x0e; *shiftp = true; return true;
	case '.':  *codep = 0x0f; return true;
	case '/':  *codep = 0x10; return true;
	case '?':  *codep = 0x10; *shiftp = true; return true;
	case ')':  *codep = 0x11; *shiftp = true; return true;
	case '!':  *codep = 0x12; *shiftp = true; return true;
	case '@':  *codep = 0x13; *shiftp = true; return true;
	case '#':  *codep = 0x14; *shiftp = true; return true;
	case '$':  *codep = 0x15; *shiftp = true; return true;
	case '%':  *codep = 0x16; *shiftp = true; return true;
	case '^':  *codep = 0x17; *shiftp = true; return true;
	case '&':  *codep = 0x18; *shiftp = true; return true;
	case '*':  *codep = 0x19; *shiftp = true; return true;
	case '(':  *codep = 0x1a; *shiftp = true; return true;
	case ';':  *codep = 0x1b; return true;
	case ':':  *codep = 0x1b; *shiftp = true; return true;
	case '=':  *codep = 0x1c; return true;
	case '+':  *codep = 0x1c; *shiftp = true; return true;
	case '[':  *codep = 0x37; return true;
	case '{':  *codep = 0x37; *shiftp = true; return true;
	case '\\': *codep = 0x38; return true;
	case '|':  *codep = 0x38; *shiftp = true; return true;
	case ']':  *codep = 0x39; return true;
	case '}':  *codep = 0x39; *shiftp = true; return true;
	case '`':  *codep = 0x3a; return true;
	case '~':  *codep = 0x3a; *shiftp = true; return true;
	case 0x7f: *codep = 0x3b; return true;
	case '<':  *codep = 0x6d; return true;
	case '>':  *codep = 0x6d; *shiftp = true; return true;
	default:
		if (ch >= 1 && ch <= 26) {
			*codep = (uint8_t) (0x1d + (ch - 1));
			*ctrlp = true;
			return true;
		}
		return false;
	}
}

static void rw_tnt_emit_key(struct xd88_10_data *d, uint8_t code,
	bool shift, bool ctrl)
{
	/*  Always emit immediate make + break: the XD88/10 DP8571A timer
	    ticks by instruction count without realtime_hz throttling, so
	    holding make until host SDL_KEYUP lets UTekV's software key-repeat
	    fire ~20 times on a single tap.  SDL2 already delivers host-timed
	    repeat events when a key is held down.  */
	if (ctrl)
		rw_duart_push_rx(d, 0x03U);
	if (shift)
		rw_duart_push_rx(d, 0x01U);
	rw_duart_push_rx(d, code);
	rw_duart_push_rx(d, (uint8_t) (code | 0x80U));
	if (shift)
		rw_duart_push_rx(d, 0x81U);
	if (ctrl)
		rw_duart_push_rx(d, 0x83U);
}

void dev_xd88_10_kbd_poll(struct xd88_10_data *d, int handle)
{
	/*  Poll SDL / control-socket keyboard input (paced so kernel's 64-byte
	    _id_Iqueue never overflows during bulk paste/script typing).
	    console_charavail/console_readchar strip CONSOLE_KEY_HOLD and
	    CONSOLE_KEY_UP cleanly.  */
	if (handle >= 0 && d->duart.rx_count == 0 &&
	    console_charavail(handle)) {
		int key = console_readchar(handle);
		if (key >= 0 && key <= 255) {
			bool handled = false;
			if (d->kbd_esc_state == 1) {
				if (key == '[' || key == 'O') {
					d->kbd_esc_state = 2;
					handled = true;
				} else {
					d->kbd_esc_state = 0;
					rw_tnt_emit_key(d, 0x0aU, false, false);
				}
			} else if (d->kbd_esc_state == 2) {
				d->kbd_esc_state = 0;
				if (key == 'A') {
					rw_tnt_emit_key(d, 0x3cU, false, false);
					handled = true;
				} else if (key == 'B') {
					rw_tnt_emit_key(d, 0x3dU, false, false);
					handled = true;
				} else if (key == 'C') {
					rw_tnt_emit_key(d, 0x3fU, false, false);
					handled = true;
				} else if (key == 'D') {
					rw_tnt_emit_key(d, 0x3eU, false, false);
					handled = true;
				} else {
					rw_tnt_emit_key(d, 0x0aU, false, false);
				}
			}

			if (!handled) {
				if (key == 0x1b &&
				    console_charavail(handle)) {
					d->kbd_esc_state = 1;
				} else {
					uint8_t sc = 0;
					bool sh = false, ct = false;
					if (rw_tnt_ascii_to_scancode(key, &sc,
					    &sh, &ct))
						rw_tnt_emit_key(d, sc, sh, ct);
				}
			}
		}
	} else if (handle >= 0 && d->duart.rx_count == 0 &&
	    d->kbd_esc_state == 1 &&
	    !console_charavail(handle)) {
		d->kbd_esc_state = 0;
		rw_tnt_emit_key(d, 0x0aU, false, false);
	}
}

static void rw_kbd_mouse_poll(struct xd88_10_data *d)
{
	if (!d->machine->display_md.in_use)
		return;

	dev_xd88_10_kbd_poll(d, d->kbd_console_handle);

	/*  Poll mouse delta & buttons -> 3-byte Tektronix TNT mouse packet:  */
	if (d->duart.rx_count == 0) {
		int dx = 0, dy = 0, buttons = 0, fb_nr = 0;
		console_getmouse(&dx, &dy, &buttons, &fb_nr);
		buttons &= 7;
		int cx = dx < -63 ? -63 : (dx > 63 ? 63 : dx);
		int cy = dy < -63 ? -63 : (dy > 63 ? 63 : dy);
		if (cx != dx || cy != dy)
			console_mouse_coordinate_update(dx - cx, dy - cy, fb_nr);
		if (cx != 0 || cy != 0 || buttons != d->mouse_buttons) {
			/*  TNT header: 0x70 | (L:1) | (M:2) | (R:4)  */
			uint8_t hdr = (uint8_t) (0x70U |
			    ((buttons & 4) ? 1U : 0U) |
			    ((buttons & 2) ? 2U : 0U) |
			    ((buttons & 1) ? 4U : 0U));
			d->mouse_buttons = buttons;
			rw_duart_push_rx(d, hdr);
			rw_duart_push_rx(d, (uint8_t) (int8_t) cx);
			rw_duart_push_rx(d, (uint8_t) (int8_t) (-cy));
		}
	}
}


/* ========================================================================= */
/*  Memory-Mapped Device Handlers                                            */
/* ========================================================================= */

DEVICE_ACCESS(xd88_10_disp)
{
	struct xd88_10_data *d = (struct xd88_10_data *) extra;
	uint32_t off = (uint32_t) relative_addr;

	(void) cpu;
	(void) mem;

	/*  Packed-pixel 8-bit VRAM: 0x80200000..0x803fffff (2 MB, 2048x1024):  */
	if (off >= 0x00200000U && off + len <= 0x00400000U) {
		uint32_t voff = off - 0x00200000U;
		if (writeflag == MEM_WRITE) {
			uint8_t pmask = (uint8_t) (d->cdp_regs[0] & 0xffU);
			uint32_t msk = d->cdp_regs[4];
			if (pmask == 0xffU && msk == 0xffffffffU) {
				memcpy(d->vram + voff, data, len);
			} else {
				for (size_t i = 0; i < len; i++) {
					uint32_t cur = voff + (uint32_t) i;
					uint8_t lm = (uint8_t) ((msk >>
					    (8U * (3U - (cur & 3U)))) & pmask);
					d->vram[cur] = (uint8_t) (
					    (d->vram[cur] & ~lm) |
					    (data[i] & lm));
				}
			}
			if (d->cdp_mskreg_oneshot != 0) {
				d->cdp_regs[4] = 0xffffffffU;
				d->cdp_regs[5] = 0xffffffffU;
				d->cdp_mskreg_oneshot = 0;
			}
			int y1 = (int) (voff / RW_FB_STRIDE);
			int y2 = (int) ((voff + len - 1) / RW_FB_STRIDE);
			int x1 = (y1 == y2) ? (int) (voff % RW_FB_STRIDE) : 0;
			int x2 = (y1 == y2) ?
			    (int) ((voff + len - 1) % RW_FB_STRIDE) :
			    RW_FB_WIDTH - 1;
			rw_fb_mark_dirty(d, x1, y1, x2, y2);
		} else {
			memcpy(data, d->vram + voff, len);
		}
		return 1;
	}

	/*  One-Color (transparent stipple) 1-bit VRAM: 0x80100000..0x8013ffff  */
	if (off >= 0x00100000U && off + len <= 0x00140000U) {
		uint32_t boff = off - 0x00100000U;
		uint8_t pmask = (uint8_t) (d->cdp_regs[0] & 0xffU);
		uint8_t flt = (uint8_t) (d->cdp_regs[1] & 0xffU);
		uint8_t wr1 = (uint8_t) (d->cdp_regs[3] & 0xffU);
		uint32_t msk = d->cdp_regs[4];
		if ((d->video_status & 0x01U) != 0) {
			/*  VRAM 32-pixel latch / block-copy mode:  */
			if (writeflag == MEM_READ) {
				for (size_t i = 0; i < len; i++) {
					uint32_t cur = boff + (uint32_t) i;
					int y = (int) (cur >> 8);
					int x = (int) ((cur & 0xffU) << 3);
					int lo = (int) ((cur & 3U) << 3);
					memcpy(d->vram_latch + lo,
					    d->vram + (size_t) y * RW_FB_STRIDE + x,
					    8);
					data[i] = 0;
				}
			} else {
				for (size_t i = 0; i < len; i++) {
					uint32_t cur = boff + (uint32_t) i;
					int y = (int) (cur >> 8);
					int x = (int) ((cur & 0xffU) << 3);
					int lo = (int) ((cur & 3U) << 3);
					uint8_t *dst = d->vram +
					    (size_t) y * RW_FB_STRIDE + x;
					if (pmask == 0xffU) {
						memcpy(dst,
						    d->vram_latch + lo, 8);
					} else {
						for (int bit = 0; bit < 8; bit++)
							dst[bit] = (uint8_t) (
							    (dst[bit] & ~pmask) |
							    (d->vram_latch[lo + bit] &
							    pmask));
					}
					rw_fb_mark_dirty(d, x, y, x + 7, y);
				}
			}
			return 1;
		}
		if (writeflag == MEM_WRITE) {
			for (size_t i = 0; i < len; i++) {
				uint32_t cur = boff + (uint32_t) i;
				int y = (int) (cur >> 8);
				int x = (int) ((cur & 0xffU) << 3);
				uint8_t mb = (uint8_t) (msk >>
				    (8U * (3U - (cur & 3U))));
				uint8_t b = (uint8_t) (data[i] & mb);
				if (b == 0)
					continue;
				uint8_t *dst = d->vram +
				    (size_t) y * RW_FB_STRIDE + x;
				for (int bit = 0; bit < 8; bit++) {
					if (((b >> (7 - bit)) & 1U) != 0)
						dst[bit] = (uint8_t) (
						    (dst[bit] & ~pmask) |
						    (wr1 & pmask));
				}
				rw_fb_mark_dirty(d, x, y, x + 7, y);
			}
			if (d->cdp_mskreg_oneshot != 0) {
				d->cdp_regs[4] = 0xffffffffU;
				d->cdp_regs[5] = 0xffffffffU;
				d->cdp_mskreg_oneshot = 0;
			}
		} else {
			for (size_t i = 0; i < len; i++) {
				uint32_t cur = boff + (uint32_t) i;
				int y = (int) (cur >> 8);
				int x = (int) ((cur & 0xffU) << 3);
				const uint8_t *src = d->vram +
				    (size_t) y * RW_FB_STRIDE + x;
				uint8_t b = 0;
				for (int bit = 0; bit < 8; bit++)
					if ((src[bit] & pmask) == (flt & pmask))
						b |= (uint8_t) (1U << (7 - bit));
				data[i] = b;
			}
		}
		return 1;
	}

	/*  Two-Color Mode 1-bit VRAM alias: 0x80180000..0x801bffff (256 KB):  */
	if (off >= 0x00180000U && off + len <= 0x001c0000U) {
		uint32_t boff = off - 0x00180000U;
		uint8_t pmask = (uint8_t) (d->cdp_regs[0] & 0xffU);
		uint8_t flt = (uint8_t) (d->cdp_regs[1] & 0xffU);
		uint8_t wr0 = (uint8_t) (d->cdp_regs[2] & 0xffU);
		uint8_t wr1 = (uint8_t) (d->cdp_regs[3] & 0xffU);
		uint32_t msk = d->cdp_regs[4];
		if ((d->video_status & 0x01U) != 0) {
			/*  VRAM 32-pixel latch / block-copy mode:  */
			if (writeflag == MEM_READ) {
				for (size_t i = 0; i < len; i++) {
					uint32_t cur = boff + (uint32_t) i;
					int y = (int) (cur >> 8);
					int x = (int) ((cur & 0xffU) << 3);
					int lo = (int) ((cur & 3U) << 3);
					memcpy(d->vram_latch + lo,
					    d->vram + (size_t) y * RW_FB_STRIDE + x,
					    8);
					data[i] = 0;
				}
			} else {
				for (size_t i = 0; i < len; i++) {
					uint32_t cur = boff + (uint32_t) i;
					int y = (int) (cur >> 8);
					int x = (int) ((cur & 0xffU) << 3);
					int lo = (int) ((cur & 3U) << 3);
					uint8_t *dst = d->vram +
					    (size_t) y * RW_FB_STRIDE + x;
					if (pmask == 0xffU) {
						memcpy(dst,
						    d->vram_latch + lo, 8);
					} else {
						for (int bit = 0; bit < 8; bit++)
							dst[bit] = (uint8_t) (
							    (dst[bit] & ~pmask) |
							    (d->vram_latch[lo + bit] &
							    pmask));
					}
					rw_fb_mark_dirty(d, x, y, x + 7, y);
				}
			}
			return 1;
		}
		if (writeflag == MEM_WRITE) {
			for (size_t i = 0; i < len; i++) {
				uint32_t cur = boff + (uint32_t) i;
				int y = (int) (cur >> 8);
				int x = (int) ((cur & 0xffU) << 3);
				uint8_t mb = (uint8_t) (msk >>
				    (8U * (3U - (cur & 3U))));
				if (mb == 0)
					continue;
				uint8_t b = data[i];
				uint8_t *dst = d->vram +
				    (size_t) y * RW_FB_STRIDE + x;
				for (int bit = 0; bit < 8; bit++) {
					if (((mb >> (7 - bit)) & 1U) == 0)
						continue;
					uint8_t px = ((b >> (7 - bit)) & 1U) ?
					    wr1 : wr0;
					dst[bit] = (uint8_t) ((dst[bit] &
					    ~pmask) | (px & pmask));
				}
				rw_fb_mark_dirty(d, x, y, x + 7, y);
			}
			if (d->cdp_mskreg_oneshot != 0) {
				d->cdp_regs[4] = 0xffffffffU;
				d->cdp_regs[5] = 0xffffffffU;
				d->cdp_mskreg_oneshot = 0;
			}
		} else {
			for (size_t i = 0; i < len; i++) {
				uint32_t cur = boff + (uint32_t) i;
				int y = (int) (cur >> 8);
				int x = (int) ((cur & 0xffU) << 3);
				const uint8_t *src = d->vram +
				    (size_t) y * RW_FB_STRIDE + x;
				uint8_t b = 0;
				for (int bit = 0; bit < 8; bit++)
					if ((src[bit] & pmask) == (flt & pmask))
						b |= (uint8_t) (1U << (7 - bit));
				data[i] = b;
			}
		}
		return 1;
	}

	/*  Color Display Processor (CDP) registers: 0x80040000..0x8004ffff
	    +0x00: plane_enable (bit 31 on read = MSKREG one-shot armed)
	    +0x04: filter
	    +0x08: wr0 (Two-Color 0-bit pixel)
	    +0x0c: wr1 (Two-Color / One-Color 1-bit pixel)
	    +0x10: mskreg_set (32-bit mask, one-shot: auto-resets after write)
	    +0x14: mskreg_noset (32-bit mask, persistent until changed)  */
	if (off >= 0x00040000U && off < 0x00050000U) {
		unsigned int reg = (off & 0x3fU) >> 2;
		if (writeflag == MEM_WRITE) {
			uint32_t v = 0;
			for (size_t i = 0; i < len; i++)
				v = (v << 8) | data[i];
			d->cdp_regs[reg] = v;
			if (reg == 4U) {
				d->cdp_regs[4] = v;
				d->cdp_regs[5] = v;
				d->cdp_mskreg_oneshot = 1;
			} else if (reg == 5U) {
				d->cdp_regs[4] = v;
				d->cdp_regs[5] = v;
				d->cdp_mskreg_oneshot = 0;
			}
		} else {
			uint32_t v = d->cdp_regs[reg];
			if (reg == 0U)
				v = (v & 0xffU) |
				    (d->cdp_mskreg_oneshot ? 0x80000000U : 0U);
			else if (reg == 4U)
				d->cdp_mskreg_oneshot = 1;
			for (size_t i = 0; i < len; i++)
				data[len - 1 - i] = (uint8_t) (v >> (8 * i));
		}
		return 1;
	}

	/*  Control & peripheral registers under 0x80020000..0x800209ff:  */
	if (off >= 0x00020000U && off < 0x00020a00U) {
		uint32_t page = (off >> 8) & 0x0fU;
		unsigned int reg = (off & 0xffU) >> 2;
		uint8_t val = (writeflag == MEM_WRITE && len > 0) ?
		    data[len - 1] : 0;

		switch (page) {
		case 0:	/*  0x80020000: VideoStatus / VSYNC latch  */
			if (writeflag == MEM_WRITE) {
				d->video_status = val;
				if ((val & 0x80U) == 0)
					rw_pic_set_irq(d, RW_IRQ_VS, 0);
				d->vsync_enable = (val & 0x80U) != 0;
			} else {
				val = d->video_status;
			}
			break;
		case 1:	/*  0x80020100: SCN2681 Keyboard/Mouse DUART  */
			if (writeflag == MEM_WRITE)
				rw_duart_write(d, reg, val);
			else
				val = rw_duart_read(d, reg);
			break;
		case 3:	/*  0x80020300: Keyboard loopback  */
			if (writeflag == MEM_WRITE)
				d->kbd_loopback = val;
			else
				val = d->kbd_loopback;
			break;
		case 5:	/*  0x80020500: Bt458 RAMDAC  */
			if (writeflag == MEM_WRITE)
				rw_bt458_write(d, reg, val);
			else
				val = rw_bt458_read(d, reg);
			break;
		case 6:	/*  0x80020600: Bt431 cursor chip 0  */
			if (writeflag == MEM_WRITE)
				rw_bt431_write(d, 0, reg, val);
			else
				val = rw_bt431_read(d, 0, reg);
			break;
		case 7:	/*  0x80020700: Bt431 cursor chip 1  */
			if (writeflag == MEM_WRITE)
				rw_bt431_write(d, 1, reg, val);
			else
				val = rw_bt431_read(d, 1, reg);
			break;
		default:
			val = 0;
			break;
		}
		if (writeflag == MEM_READ) {
			memset(data, 0, len);
			if (len > 0)
				data[len - 1] = val;
		}
		return 1;
	}

	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}

DEVICE_ACCESS(xd88_10_io)
{
	struct xd88_10_data *d = (struct xd88_10_data *) extra;
	uint32_t off = (uint32_t) relative_addr;

	(void) mem;

	/*  0xfff10000: 32-bit ce_CSR  */
	if (off < 4) {
		uint32_t csr = (d->ce_csr & ~0x001000ffU) |
		    (d->nvram.do_bit ? RW_CSR_NVDATA : 0U) |
		    d->ce_switches;
		if (writeflag == MEM_READ) {
			unsigned char b[4] = {
				(uint8_t) (csr >> 24),
				(uint8_t) (csr >> 16),
				(uint8_t) (csr >> 8),
				(uint8_t) csr
			};
			for (size_t i = 0; i < len && off + i < 4; i++)
				data[i] = b[off + i];
		} else {
			unsigned char b[4] = {
				(uint8_t) (d->ce_csr >> 24),
				(uint8_t) (d->ce_csr >> 16),
				(uint8_t) (d->ce_csr >> 8),
				(uint8_t) d->ce_csr
			};
			for (size_t i = 0; i < len && off + i < 4; i++)
				b[off + i] = data[i];
			uint32_t nw = ((uint32_t) b[0] << 24) |
			    ((uint32_t) b[1] << 16) | ((uint32_t) b[2] << 8) |
			    b[3];
			/*  Preserve read-only status bits:  */
			uint32_t ro = RW_CSR_PONSW | RW_CSR_NVDATA |
			    RW_CSR_BANK3 | RW_CSR_BANK2 | RW_CSR_BANK1 |
			    RW_CSR_BANK0 | RW_CSR_DMAINT | RW_CSR_SCSIINT |
			    RW_CSR_CMMUC1 | RW_CSR_CMMUD1 | 0xffU;
			d->ce_csr = (d->ce_csr & ro) | (nw & ~ro);
			rw_pic_set_irq(d, RW_IRQ_SOFT,
			    (d->ce_csr & RW_CSR_SMI) != 0);
		}
		return 1;
	}

	/*  0xfff12000..0xfff13fff: ce_LED  */
	if (off >= 0x2000 && off < 0x4000) {
		if (writeflag == MEM_WRITE)
			d->ce_led = data[len - 1];
		else {
			memset(data, 0, len);
			data[len - 1] = d->ce_led;
		}
		return 1;
	}

	/*  0xfff14000..0xfff15fff: Z85C30 SCC (Ch B +0/+4, Ch A +8/+12)  */
	if (off >= 0x4000 && off < 0x6000) {
		int ch_idx = ((off & 0x0fU) >= 8) ? 1 : 0;
		int is_data = ((off & 0x07U) >= 4) ? 1 : 0;
		if (writeflag == MEM_WRITE)
			rw_scc_write(d, ch_idx, is_data, data[len - 1]);
		else {
			memset(data, 0, len);
			data[len - 1] = rw_scc_read(d, ch_idx, is_data);
		}
		return 1;
	}

	/*  0xfff16000..0xfff17fff: ce_serial_control  */
	if (off >= 0x6000 && off < 0x8000) {
		if (writeflag == MEM_WRITE)
			d->serial_ctl = data[len - 1];
		else {
			memset(data, 0, len);
			data[len - 1] = d->serial_ctl;
		}
		return 1;
	}

	/*  0xfff18000..0xfff19fff: WO bit bucket / warm reset trigger  */
	if (off >= 0x8000 && off < 0xa000) {
		if ((d->ce_csr & RW_CSR_WRSTEN) != 0) {
			debugmsg(d->subsys, "reset", VERBOSITY_INFO,
			    "XD88/10 hardware reset/power-off triggered; halting");
			cpu->running = false;
			if (writeflag == MEM_READ)
				memset(data, 0, len);
			return 1;
		}
		if (writeflag == MEM_READ)
			memset(data, 0, len);
		return 1;
	}

	/*  0xfff1a000..0xfff1bfff: RW bit bucket  */
	if (off >= 0xa000 && off < 0xc000) {
		if (writeflag == MEM_READ)
			memset(data, 0, len);
		return 1;
	}

	/*  0xfff1c000..0xfff1dfff: Intel 82C59A PIC  */
	if (off >= 0xc000 && off < 0xe000) {
		int port = ((off & 0x07U) >= 4) ? 1 : 0;
		if (writeflag == MEM_WRITE)
			rw_pic_write(d, port, data[len - 1]);
		else {
			memset(data, 0, len);
			data[len - 1] = rw_pic_read(d, port);
		}
		return 1;
	}

	/*  0xfff1e000..0xfff1ffff: Interrupt acknowledge  */
	if (off >= 0xe000 && off < 0x10000) {
		if (writeflag == MEM_READ)
			memset(data, 0, len);
		return 1;
	}

	/*  0xfff20000..0xfff21fff: DP8571A RTC/Timer (stride 4)  */
	if (off >= 0x10000 && off < 0x12000) {
		unsigned int reg = (off - 0x10000U) >> 2;
		if (writeflag == MEM_WRITE)
			rw_dp8571_write(d, reg, data[len - 1]);
		else {
			memset(data, 0, len);
			data[len - 1] = rw_dp8571_read(d, reg);
		}
		return 1;
	}

	/*  0xfff22000..0xfff23fff: X2444 serial NOVRAM  */
	if (off >= 0x12000 && off < 0x14000) {
		if (writeflag == MEM_WRITE)
			rw_x2444_write_ctl(&d->nvram, data[len - 1]);
		else
			memset(data, 0, len);
		return 1;
	}

	/*  0xfff24000..0xfff25fff: Am7990 LANCE (RDP +2, RAP +6)  */
	if (off >= 0x14000 && off < 0x16000) {
		uint32_t loff = off - 0x14000U;
		if (writeflag == MEM_WRITE) {
			uint16_t v = (len >= 2) ?
			    (uint16_t) (((uint16_t) data[0] << 8) | data[1]) :
			    data[0];
			if ((loff & 7U) == 6U || (loff & 7U) == 4U)
				d->lance.rap = v & 3U;
			else
				rw_lance_write_rdp(d, v);
		} else {
			uint16_t v = ((loff & 7U) == 6U || (loff & 7U) == 4U) ?
			    d->lance.rap : d->lance.csr[d->lance.rap & 3U];
			if (len >= 2) {
				data[0] = (uint8_t) (v >> 8);
				data[1] = (uint8_t) (v & 0xffU);
			} else {
				data[0] = (uint8_t) v;
			}
		}
		return 1;
	}

	/*  0xfff30000..0xfff3ffff: ESP (+0x80), HC (+0x103), DMAC (+0x200/+0x400),
	    SCSI flush (+0x4000), DMA intack (+0xa000)  */
	if (off >= 0x20000 && off < 0x30000) {
		uint32_t doff = off - 0x20000U;

		/*  ESP SCSI (+0x80..+0xaf, stride 4):  */
		if (doff >= 0x80U && doff < 0xb0U) {
			unsigned int reg = (doff - 0x80U) >> 2;
			if (writeflag == MEM_WRITE)
				rw_esp_write(d, reg, data[len - 1]);
			else {
				memset(data, 0, len);
				data[len - 1] = rw_esp_read(d, reg);
			}
			return 1;
		}

		/*  Hardcopy status (+0x100..+0x107): bit 7 = 1 (no HC IRQ)  */
		if (doff >= 0x100U && doff < 0x110U) {
			if (writeflag == MEM_READ) {
				memset(data, 0, len);
				data[len - 1] = 0x80U;
			}
			return 1;
		}

		/*  DMAC channels 0..3 (+0x200..+0x3ff, stride 0x80):  */
		if (doff >= 0x200U && doff < 0x400U) {
			int ch_idx = (int) ((doff - 0x200U) >> 7);
			uint32_t reg = doff & 0x7fU;
			struct rw_dmac_ch *c = &d->dmac.ch[ch_idx];
			uint32_t v = 0;

			if (writeflag == MEM_WRITE) {
				for (size_t i = 0; i < len; i++)
					v = (v << 8) | data[i];
				switch (reg) {
				case 0x00: c->srcl = v; break;
				case 0x04: c->dstl = v; break;
				case 0x0c: c->chaddr = v; break;
				case 0x10: c->txcnt = v & 0x0000ffffU; break;
				case 0x18: c->srch = v; break; /* intvec */
				case 0x20: {
					int was_active = (c->statctl & 0x0100U) != 0;
					c->statctl = (c->statctl & ~0x1f00U) |
					    (v & 0x1f00U);
					if ((v & 0x0200U) != 0 ||
					    (v & 0x0800U) == 0) {
						c->statctl = (c->statctl &
						    ~0x0900U) | 0x0001U;
						c->pending_len = 0;
					} else if (was_active) {
						c->statctl |= 0x0100U;
					} else {
						rw_dmac_start(d, ch_idx);
					}
					break;
				}
				case 0x24: c->mode = v & 0xeae4U; break;
				case 0x28: c->dsth = v & 0xe7f4U; break; /* devctl */
				default: break;
				}
			} else {
				switch (reg) {
				case 0x00: v = c->srcl; break;
				case 0x04: v = c->dstl; break;
				case 0x0c: v = c->chaddr; break;
				case 0x10: v = c->txcnt; break;
				case 0x18: v = c->srch; break;
				case 0x20: v = c->statctl; break;
				case 0x24: v = c->mode; break;
				case 0x28: v = c->dsth; break;
				default: v = 0; break;
				}
				for (size_t i = 0; i < len; i++)
					data[len - 1 - i] = (uint8_t) (v >> (8 * i));
			}
			return 1;
		}

		/*  DMAC global regs (+0x400..+0x5ff; maskr at +0x410 / +0x490 / ...):  */
		if (doff >= 0x400U && doff < 0x600U) {
			uint32_t v = 0;
			if (writeflag == MEM_WRITE) {
				for (size_t i = 0; i < len; i++)
					v = (v << 8) | data[i];
				if ((doff & 0x7fU) == 0x10U) {
					d->dmac.maskr = v & 0x0fU;
					for (int ch = 0; ch < 4; ch++) {
						if ((d->dmac.maskr &
						    (1U << ch)) == 0 &&
						    (d->dmac.ch[ch].statctl &
						    0x0800U) != 0 &&
						    (d->dmac.ch[ch].statctl &
						    0x0100U) == 0) {
							rw_dmac_start(d, ch);
						}
					}
				}
			} else {
				if ((doff & 0x7fU) == 0x10U)
					v = d->dmac.maskr;
				else if ((doff & 0x7fU) == 0x04U)
					v = d->dmac.intr;
				for (size_t i = 0; i < len; i++)
					data[len - 1 - i] = (uint8_t) (v >> (8 * i));
			}
			return 1;
		}

		/*  SCSI DMA flush (+0x4000):  */
		if (doff >= 0x4000U && doff < 0x6000U) {
			if (writeflag == MEM_WRITE)
				rw_scsi_dma_flush(d);
			else
				memset(data, 0, len);
			return 1;
		}

		/*  DMA interrupt ack (+0xa000):  */
		if (doff >= 0xa000U && doff < 0xc000U) {
			for (int i = 0; i < 4; i++)
				d->dmac.ch[i].irq = 0;
			rw_dmac_update_irq(d);
			if (writeflag == MEM_READ)
				memset(data, 0, len);
			return 1;
		}
	}

	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}

DEVICE_ACCESS(xd88_10_nop)
{
	(void) cpu;
	(void) mem;
	(void) relative_addr;
	(void) extra;
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}

DEVICE_TICK(xd88_10)
{
	struct xd88_10_data *d = (struct xd88_10_data *) extra;
	(void) cpu;

	rw_esp_deliver_pending(d);
	rw_scc_poll(d);
	rw_kbd_mouse_poll(d);
	rw_dp8571_tick(d);
	rw_lance_poll_rx(d);

	/*  60 Hz Vertical Sync interrupt (IRQ 2) + framebuffer flush:  */
	if (d->cpu->ninstrs - d->last_vsync_ninstrs >= 333333ULL) {
		d->last_vsync_ninstrs = d->cpu->ninstrs;
		if (d->vsync_enable)
			rw_pic_set_irq(d, RW_IRQ_VS, 1);
		rw_fb_redraw(d);
	}
}


/* ========================================================================= */
/*  DIAGS_CONFIG Population & Public API                                     */
/* ========================================================================= */

static void rw_wr32(struct xd88_10_data *d, uint32_t addr, uint32_t v)
{
	unsigned char b[4] = {
		(uint8_t) (v >> 24), (uint8_t) (v >> 16),
		(uint8_t) (v >> 8),  (uint8_t) v
	};
	d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, b, 4,
	    MEM_WRITE, CACHE_NONE | PHYSICAL);
}

static void rw_wr16(struct xd88_10_data *d, uint32_t addr, uint16_t v)
{
	unsigned char b[2] = { (uint8_t) (v >> 8), (uint8_t) v };
	d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, b, 2,
	    MEM_WRITE, CACHE_NONE | PHYSICAL);
}

static void rw_wr8(struct xd88_10_data *d, uint32_t addr, uint8_t v)
{
	d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, &v, 1,
	    MEM_WRITE, CACHE_NONE | PHYSICAL);
}

void dev_xd88_10_populate_diags_config(struct xd88_10_data *d)
{
	unsigned char zeros[0x1000];
	uint32_t base = RW_DIAGS_BASE;

	if (d == NULL)
		return;

	/*  Populate the PROM's 4 KB MC88100 exception vector table at
	    0x00000000..0x00000fff (right before DIAGS_CONFIG_BASE at 0x1000)
	    with 'br 0xfe000000' instructions.  This matches a PROM-booted
	    machine and prevents UTekV 3.2d's _uds_bind() from spinning
	    forever on an all-zero page 0 when autobinding Unix domain
	    sockets (e.g. X11 DISPLAY=unix:0.0, xdm, runx11).  */
	for (uint32_t va = 0; va < RW_DIAGS_BASE; va += 4) {
		uint32_t insn = 0xc0000000U |
		    ((((uint32_t) RW_ROM_BASE - va) >> 2) & 0x03ffffffU);
		rw_wr32(d, va, insn);
	}

	memset(zeros, 0, sizeof(zeros));
	d->cpu->memory_rw(d->cpu, d->cpu->mem, base, zeros, sizeof(zeros),
	    MEM_WRITE, CACHE_NONE | PHYSICAL);

	rw_wr32(d, base + 0x000, RW_DIAGS_MAGIC);
	rw_wr32(d, base + 0x004, 0x00000000U);		/*  ce_health = all OK  */
	rw_wr32(d, base + 0x008, (uint32_t) RW_CMMU_I_ADDR);
	rw_wr32(d, base + 0x00c, (uint32_t) RW_CMMU_D_ADDR);
	rw_wr32(d, base + 0x010, (uint32_t) d->ram_size);
	rw_wr32(d, base + 0x014, 0x00000000U);		/*  SCSI ctrl 0 unit 0  */
	rw_wr32(d, base + 0x018, 0x00000000U);		/*  boot_flags  */
	rw_wr32(d, base + 0x024, 0x0a000002U);		/*  10.0.0.2  */
	d->cpu->memory_rw(d->cpu, d->cpu->mem, base + 0x028,
	    d->lance.nic.mac_address, 6, MEM_WRITE, CACHE_NONE | PHYSICAL);

	/*  scsibus[7][2] at +0x02e:  */
	for (int ctrl = 0; ctrl < 7; ctrl++) {
		uint8_t dt = 8;	/*  SCSI_NODEVICE  */
		if (diskimage_exist(d->machine, ctrl, DISKIMAGE_SCSI)) {
			if (diskimage_is_a_tape(d->machine, ctrl,
			    DISKIMAGE_SCSI))
				dt = 3;	/*  SCSI_TAPE  */
			else
				dt = 2;	/*  SCSI_EMBEDDED  */
		}
		rw_wr8(d, base + 0x02e + (uint32_t) (ctrl * 2), dt);
		rw_wr8(d, base + 0x02e + (uint32_t) (ctrl * 2 + 1), 8);
	}

	rw_wr16(d, base + 0x03c, 4);			/*  rom_ver_low  */
	rw_wr16(d, base + 0x03e, 1);			/*  rom_ver_high  */
	rw_wr8(d,  base + 0x040, d->ce_switches);	/*  switch_image  */
	rw_wr8(d,  base + 0x041, 0x11U);		/*  DATA0 | CODE0  */
	rw_wr16(d, base + 0x042, 35);			/*  dinex_ver_low  */
	rw_wr16(d, base + 0x044, 1);			/*  dinex_ver_high  */

	/*  disp_config at +0x29c / +0x2a0:  */
	rw_wr32(d, base + 0x29c, 0);
	rw_wr32(d, base + 0x2a0, d->machine->display_md.in_use ?
	    RW_DISPLAY_8BIT : RW_DISPLAY_NONE);
}

void dev_xd88_10_set_switches(struct xd88_10_data *d, uint8_t sw)
{
	if (d != NULL)
		d->ce_switches = sw;
}

uint8_t dev_xd88_10_get_switches(struct xd88_10_data *d)
{
	return d != NULL ? d->ce_switches : (uint8_t) XD88_DEFAULT_SWITCHES;
}

int dev_xd88_10_console_handle(struct xd88_10_data *d)
{
	return d != NULL ? d->scc.ch[1].console_handle : -1;
}

struct xd88_10_data *dev_xd88_10_init(struct machine *machine)
{
	struct xd88_10_data *d;
	struct memory *mem = machine->memory;
	struct m8820x_cmmu *cmmu;
	char tmpstr[128];

	CHECK_ALLOCATION(d = (struct xd88_10_data *) calloc(1, sizeof(*d)));
	d->subsys = debugmsg_register_subsystem("xd88_10");
	d->machine = machine;
	d->cpu = machine->cpus[0];
	d->ram_size = (uint64_t) machine->physical_ram_in_mb * 1048576ULL;

	CHECK_ALLOCATION(d->rom_stub = (uint8_t *) calloc(1, RW_ROM_SIZE));
	CHECK_ALLOCATION(d->vram = (uint8_t *) calloc(1, RW_VRAM_SIZE));

	/*  Default switches: 0x80 (display console) when display is enabled,
	    0x8b (CE Port A @ 9600) for serial-only.  */
	if (machine->dip_switches >= 0 && machine->dip_switches <= 0xff)
		d->ce_switches = (uint8_t) machine->dip_switches;
	else
		d->ce_switches = machine->display_md.in_use ? 0x80U : 0x8bU;

	d->ce_csr = RW_CSR_PONCMD | RW_CSR_RAMON | RW_CSR_PONSW |
	    RW_CSR_BANK0 | RW_CSR_BANK1 | RW_CSR_CMMUC1 | RW_CSR_CMMUD1;
	if (machine->physical_ram_in_mb >= 32)
		d->ce_csr |= RW_CSR_BANK2 | RW_CSR_BANK3;
	d->ce_led = 0xffU;
	d->serial_ctl = 0x05U;
	d->pic.imr = 0xffU;

	/*  Default CDP registers (plane_enable=0xff, filter=0, wr0=0, wr1=1,
	    mskreg=0xffffffff):  */
	d->cdp_regs[0] = 0xffU;
	d->cdp_regs[1] = 0x00U;
	d->cdp_regs[2] = 0x00U;
	d->cdp_regs[3] = 0x01U;
	d->cdp_regs[4] = 0xffffffffU;
	d->cdp_regs[5] = 0xffffffffU;

	/*  Default linear grayscale palette until kernel initializes Bt458:  */
	d->ramdac.read_mask = 0xffU;
	for (int i = 0; i < 256; i++) {
		d->ramdac.palette[i][0] = (uint8_t) i;
		d->ramdac.palette[i][1] = (uint8_t) i;
		d->ramdac.palette[i][2] = (uint8_t) i;
	}

	INTERRUPT_CONNECT(d->cpu->path, d->cpu_irq);
	d->cpu->cd.m88k.immediate_irq = true;

	/*  MC88200 Data CMMU 0 (0xfff00000, ID 0) & Code CMMU 0 (0xfff04000, ID 4):  */
	for (int i = 0; i < 2; i++) {
		uint64_t addr = (i == 0) ? RW_CMMU_I_ADDR : RW_CMMU_D_ADDR;
		uint32_t id = (i == 0) ? 0x04U : 0x00U;
		CHECK_ALLOCATION(cmmu = (struct m8820x_cmmu *)
		    calloc(1, sizeof(*cmmu)));
		d->cpu->cd.m88k.cmmu[i] = cmmu;
		cmmu->reg[CMMU_IDR] = (id << 24) | (M88200_ID << 21) | (9 << 16);
		cmmu->reg[CMMU_SAPR] = 0x00000040U;
		cmmu->reg[CMMU_UAPR] = 0x00000040U;
		cmmu->batc[8] = BATC8;
		cmmu->batc[9] = BATC9;
		snprintf(tmpstr, sizeof(tmpstr), "m8820x addr=0x%llx addr2=%i",
		    (unsigned long long) addr, i);
		device_add(machine, tmpstr);
	}
	memory_device_register(mem, "xd88_10_cmmu_gap_i", 0xfff01000ULL,
	    0x3000ULL, dev_xd88_10_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "xd88_10_cmmu_gap_d", 0xfff05000ULL,
	    0x3000ULL, dev_xd88_10_nop_access, d, DM_DEFAULT, NULL);

	/*  Z85C30 SCC (Ch A = main serial console, Ch B = aux) + TNT keyboard:  */
	d->scc.ch[0].console_handle = -1;
	d->scc.ch[1].console_handle = console_start_slave(machine, "ce_scc_a", 1);
	d->kbd_console_handle = -1;
	if (machine->display_md.in_use) {
		d->kbd_console_handle = console_start_slave_inputonly(machine,
		    "xd88_10_kbd", 1);
		machine->main_console_handle = d->kbd_console_handle;
	} else {
		machine->main_console_handle = d->scc.ch[1].console_handle;
	}

	/*  DP8571A RTC/Timer: clock running + Bank 2 CMOS valid-TOD header:  */
	{
		int64_t now = (int64_t) guest_time();
		uint8_t tod[10];
		uint32_t base32;
		int yr;
		if (now < 631152000LL)
			now = 631152000LL;
		rw_epoch_to_tod(now, tod);
		yr = ((tod[6] >> 4) * 10) + (tod[6] & 0x0f);
		d->dp8571.rtmr = (uint8_t) (0x08U | (yr & 3));
		base32 = (uint32_t) now;
		d->dp8571.cmos[1] = 0x5bU;
		d->dp8571.cmos[2] = (uint8_t) (base32 >> 24);
		d->dp8571.cmos[3] = (uint8_t) (base32 >> 16);
		d->dp8571.cmos[4] = (uint8_t) (base32 >> 8);
		d->dp8571.cmos[5] = (uint8_t) base32;
		d->dp8571.cmos[6] = 0x3fU;
		d->dp8571.cmos[7] = 0xf0U;
	}

	d->dmac.maskr = 0x0fU;
	for (int i = 0; i < 4; i++)
		d->dmac.ch[i].statctl = 0x0001U;

	/*  Am7990 LANCE + X2444 NOVRAM:  */
	d->lance.csr[0] = LANCE_CSR0_STOP;
	net_generate_unique_mac(machine, d->lance.nic.mac_address);
	rw_x2444_init(&d->nvram, d->lance.nic.mac_address,
	    machine->nvram_filename);
	if (machine->emul != NULL && machine->emul->net != NULL)
		net_add_nic(machine->emul->net, &d->lance.nic);

	rw_esp_reset(d);

	/*  Framebuffer window (1280x1024) when display is enabled:  */
	if (machine->display_md.in_use) {
		d->fb_win = display_fb_init(RW_FB_WIDTH, RW_FB_HEIGHT,
		    "Tektronix XD88/10", machine->display_md.scaledown,
		    machine);
		rw_fb_mark_dirty(d, 0, 0, RW_FB_WIDTH - 1, RW_FB_HEIGHT - 1);
	}

	/*  Register memory regions:  */
	memory_device_register(mem, "xd88_10_disp", RW_DISP_BASE, RW_DISP_SIZE,
	    dev_xd88_10_disp_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "xd88_10_rom", RW_ROM_BASE, RW_ROM_SIZE,
	    dev_xd88_10_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "xd88_10_io", RW_IO_BASE, RW_IO_SIZE,
	    dev_xd88_10_io_access, d, DM_DEFAULT, NULL);

	settings_add(machine->settings, "dip_switches", 1,
	    SETTINGS_TYPE_UINT8, SETTINGS_FORMAT_HEX8,
	    (void *) &d->ce_switches);

	machine_add_tickfunction(machine, dev_xd88_10_tick, d, RW_TICK_SHIFT);

	return d;
}
