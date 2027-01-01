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
 *  COMMENT: Tektronix XD88 Compute Engine Module (CEM) and Futurebus I/O
 *
 *  Hardware map derived from the Tektronix XD88 Field Service Manuals
 *  (070-7571-00, 070-7572-00) and v1.4 Boot EPROM:
 *
 *    0x00000000 .. ram_size-1  CE local DRAM (Boot EPROM aliased at 0 until
 *                              CE memory map control bit 7 is set)
 *    0xfd000000 .. 0xfdffffff  Futurebus (FBUS) CSR & geographic slot space
 *      0xfdfff000 .. 0xfdffffff  Local CE board FBUS CSRs & Memory Map RAM
 *        +0x80c  (R)   CE Memory Map address latch mirror
 *        +0x810  (R/W) CE Memory Map 8 MB block index [31:23]
 *        +0x817  (R/W) CE Memory Map RAM byte at selected index
 *        +0x81b  (R/W) CE Memory Config/Control:
 *                        [7,3:0] R/W (bit 7 = enable DRAM mapping)
 *                        [6]     RO  0 = memory OK
 *                        [5:4]   RO  DRAM size straps:
 *                                    0x20=8MB, 0x30=16MB, 0x00=32MB, 0x10=64MB
 *    0xfe000000 .. 0xfe03ffff  256 KB Boot EPROM (4-way interleaved u3930..u4830)
 *    0xfff00000 .. 0xfff03fff  Code MC88200 CMMUs (up to 4; CMMU 0 at 0xfff00000)
 *    0xfff04000 .. 0xfff07fff  Data MC88200 CMMUs (up to 4; CMMU 0 at 0xfff04000)
 *    0xfff10000 .. 0xfff1bfff  CE board local I/O:
 *      0xfff10000  (R/W) CE board control register (bits [7:2] R/W, starts 0)
 *      0xfff10001  (R)   CE boot/master status (bits [7:6] = 0x00 for Master CE)
 *      0xfff10002  (R)   CMMU presence bitmap ([3:0]=Code, [7:4]=Data)
 *      0xfff10003  (R)   8-bit rear-panel configuration DIP switches (active-low)
 *      0xfff12003  (R/W) 7-segment diagnostic LED (active-low)
 *      0xfff14003  (R/W) CE Z85C30 SCC Channel B control
 *      0xfff14007  (R/W) CE Z85C30 SCC Channel B data
 *      0xfff1400b  (R/W) CE Z85C30 SCC Channel A control (CE Console Port 1)
 *      0xfff1400f  (R/W) CE Z85C30 SCC Channel A data
 *      0xfff16003  (R/W) CE interrupt/status register
 *      0xfff18000  (W)   CE diagnostic scope trigger
 *      0xfff1a000  (R/W) CE auxiliary register
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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


#define	XD88_ROM_BASE		0xfe000000ULL
#define	XD88_ROM_SIZE		0x00040000ULL	/*  256 KB  */

#define	XD88_CMMU_D_ADDR	0xfff00000ULL
#define	XD88_CMMU_I_ADDR	0xfff04000ULL
#define	XD88_CE_IO_BASE		0xfff10000ULL
#define	XD88_CE_IO_SIZE		0x0000c000ULL

#define	XD88_FBUS_BASE		0xfd000000ULL
#define	XD88_FBUS_SIZE		0x01000000ULL

#define	XD88_TICK_SHIFT		14
#define	XD88_SCC_FIFO_SIZE	32

/*  Z85C30 SCC channel (0 = Ch B, 1 = Ch A).  */
struct xd88_scc_ch {
	int		console_handle;
	uint8_t		wr[16];
	uint8_t		rr[16];
	uint8_t		reg_ptr;
	uint8_t		rx_fifo[XD88_SCC_FIFO_SIZE];
	int		rx_head;
	int		rx_count;
	int		tx_ip;
	int		stat_ip;
};

struct xd88_scc {
	struct xd88_scc_ch ch[2];	/*  0 = B, 1 = A  */
	void		(*irq_cb)(void *extra, int asserted);
	void		*irq_extra;
	int		irq_asserted;
};

struct xd88_dmac_ch {
	uint32_t	sadr;		/*  +0x00  */
	uint32_t	dadr;		/*  +0x04  */
	uint32_t	badr;		/*  +0x0c  */
	uint32_t	txcnt;		/*  +0x10 (16-bit)  */
	uint32_t	statctl;	/*  +0x20  */
	uint32_t	mode;		/*  +0x24 (mask 0xeae4)  */
	uint32_t	devctl;		/*  +0x28 (mask 0xe7f4)  */
	uint32_t	datbuf[8];	/*  +0x600 + ch*0x80 + i*4  */
	uint8_t		pending[64];	/*  buffered device-DMA bytes  */
	uint32_t	pending_len;
};

struct xd88_dmac {
	struct xd88_dmac_ch ch[4];
	uint32_t	maskr;		/*  +0x410 (4-bit, reset 0xf)  */
};

/*  Xicor X2444 16x16-bit Serial NOVRAM on IOB (+0x1003 ctl, IOB_stat bit 5 DO).  */
enum xd88_nv_state {
	XD88_NV_IDLE = 0,
	XD88_NV_CMD,
	XD88_NV_READ,
	XD88_NV_WRITE
};

struct xd88_x2444 {
	uint8_t		ctl;		/*  last written byte to +0x1003  */
	uint8_t		wren;
	uint8_t		do_bit;		/*  current DO pin (0 or 1)  */
	uint8_t		cmd;
	uint8_t		addr;
	int		bits;
	uint16_t	shift;
	enum xd88_nv_state state;
	uint16_t	ram[16];
	uint16_t	eeprom[16];
	char		*nvram_file;	/*  optional persistence file  */
};

/*  Am7990 LANCE Ethernet controller on IOB (+0x2002 RDP, +0x2006 RAP).  */
#define	LANCE_CSR0_ERR		0x8000U
#define	LANCE_CSR0_BABL		0x4000U
#define	LANCE_CSR0_CERR		0x2000U
#define	LANCE_CSR0_MISS		0x1000U
#define	LANCE_CSR0_MERR		0x0800U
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

#define	LANCE_MODE_PROM		0x8000U
#define	LANCE_MODE_INTL		0x0040U
#define	LANCE_MODE_DRTY		0x0020U
#define	LANCE_MODE_COLL		0x0010U
#define	LANCE_MODE_DTCR		0x0008U
#define	LANCE_MODE_LOOP		0x0004U
#define	LANCE_MODE_DTX		0x0002U
#define	LANCE_MODE_DRX		0x0001U

#define	XD88_LANRAM_SIZE	0x40000U	/*  256 KB  */
#define	XD88_LANRAM_MASK	(XD88_LANRAM_SIZE - 1U)

struct xd88_lance {
	uint16_t	rap;
	uint16_t	csr[4];
	uint16_t	mode;
	uint8_t		padr[6];
	uint8_t		ladrf[8];
	uint32_t	rdra;
	uint32_t	tdra;
	uint32_t	rlen;
	uint32_t	tlen;
	uint32_t	rx_idx;
	uint32_t	tx_idx;
	int		irq_asserted;
	struct nic_data	nic;
};

/*  NCR 53C90 / Emulex ESP SCSI controller (IOB +0x10083..+0x100ab, stride 4).  */
#define	ESP_STAT_INT		0x80U
#define	ESP_STAT_GE		0x40U
#define	ESP_STAT_PE		0x20U
#define	ESP_STAT_TC		0x10U
#define	ESP_STAT_VGC		0x08U
#define	ESP_STAT_PHASE_MASK	0x07U

#define	ESP_PHASE_DATA_OUT	0x00U
#define	ESP_PHASE_DATA_IN	0x01U
#define	ESP_PHASE_CMD		0x02U
#define	ESP_PHASE_STATUS	0x03U
#define	ESP_PHASE_MSG_OUT	0x06U
#define	ESP_PHASE_MSG_IN	0x07U

#define	ESP_INTR_SBR		0x80U
#define	ESP_INTR_IC		0x40U
#define	ESP_INTR_DC		0x20U
#define	ESP_INTR_BS		0x10U
#define	ESP_INTR_FC		0x08U

struct xd88_esp {
	uint16_t	tcnt_load;	/*  regs 0..1 write latch  */
	uint16_t	tcnt;		/*  regs 0..1 read counter  */
	uint8_t		fifo[16];
	int		fifo_head;
	int		fifo_count;
	uint8_t		cmd;		/*  reg 3  */
	uint8_t		stat;		/*  reg 4 R  */
	uint8_t		selid;		/*  reg 4 W  */
	uint8_t		intr;		/*  reg 5 R  */
	uint8_t		timeout;	/*  reg 5 W  */
	uint8_t		seq;		/*  reg 6 R  */
	uint8_t		sync_per;	/*  reg 6 W  */
	uint8_t		sync_off;	/*  reg 7 W  */
	uint8_t		cnfg;		/*  reg 8 R/W  */
	uint8_t		clkconv;	/*  reg 9 W  */
	uint8_t		test;		/*  reg 10 W  */
	int		irq_asserted;
	int		irq_pending;
	uint8_t		pending_stat;
	uint8_t		pending_intr;
	uint8_t		pending_seq;
	int		target_id;
	struct scsi_transfer *xfer;
	size_t		data_pos;
};

/*  National Semiconductor DP8571A Timer Clock Peripheral (IOB +0x0000..0x7f).  */
#define	DP8571_MSR_PS_MASK	0xc0U
#define	DP8571_MSR_T1F		0x20U
#define	DP8571_MSR_T0F		0x10U
#define	DP8571_MSR_ALMF		0x08U
#define	DP8571_MSR_PERF		0x04U
#define	DP8571_MSR_PF		0x02U
#define	DP8571_MSR_INT		0x01U

#define	DP8571_PFR_OSF		0x40U
#define	DP8571_PFR_1KHZ		0x20U
#define	DP8571_PFR_1S		0x04U

#define	DP8571_RTMR_RUN		0x08U
#define	DP8571_ICR0_T0IE	0x40U
#define	DP8571_ICR0_T1IE	0x80U

#define	DP8571_1KHZ_INSTRS	2048ULL
#define	DP8571_T0_BASE_INSTRS	131072ULL

struct xd88_dp8571 {
	uint8_t		msr;		/*  reg 0 (all banks)  */
	uint8_t		t0cr;		/*  bank 0 reg 1  */
	uint8_t		t1cr;		/*  bank 0 reg 2  */
	uint8_t		pfr;		/*  bank 0 reg 3 (periodic flags)  */
	uint8_t		irr;		/*  bank 0 reg 4 (IRQ routing / LB)  */
	uint8_t		tod[10];	/*  bank 0 regs 5..14 (BCD TOD)  */
	uint16_t	t0_reload;	/*  bank 0 regs 15..16  */
	uint16_t	t0_count;
	uint16_t	t1_reload;	/*  bank 0 regs 17..18  */
	uint16_t	t1_count;
	uint8_t		cmp_ram[13];	/*  bank 0 regs 19..31  */

	uint8_t		rtmr;		/*  bank 1 reg 1  */
	uint8_t		omr;		/*  bank 1 reg 2  */
	uint8_t		icr0;		/*  bank 1 reg 3  */
	uint8_t		icr1;		/*  bank 1 reg 4  */
	uint8_t		bank1_ram[27];	/*  bank 1 regs 5..31  */

	uint8_t		ram[31];	/*  bank 2 regs 1..31 (CMOS RAM)  */

	int64_t		tod_offset;	/*  offset from guest_time()  */
	int64_t		last_tod_sec;
	uint64_t	last_1khz_ninstr;
	uint64_t	last_t0_ninstr;
	int		irq_asserted;
};

struct xd88_data {
	int		subsys;
	struct machine	*machine;
	struct cpu	*cpu;
	uint64_t	ram_size;

	struct interrupt cpu_irq;
	int		cpu_irq_asserted;

	uint8_t		*rom;
	uint8_t		*rom_at_0;
	bool		rom0;

	/*  CE local registers (0xfff1xxxx):  */
	uint8_t		ce_ctl;		/*  0xfff10000  */
	uint8_t		ce_status;	/*  0xfff10001  */
	uint8_t		ce_cmmu_mask;	/*  0xfff10002  */
	uint8_t		ce_switches;	/*  0xfff10003  */
	uint8_t		ce_led;		/*  0xfff12003  */
	uint8_t		ce_irq_reg;	/*  0xfff16003  */
	uint32_t	ce_aux_a000;	/*  0xfff1a000  */

	struct xd88_scc	ce_scc;		/*  0xfff14003..0xfff1400f  */

	/*  CE local FBUS CSR & Memory Map RAM (0xfdfffxxx / slot 2):  */
	uint32_t	mem_map_addr;	/*  0xfdfff810 / 0xfdfff80c  */
	uint8_t		mem_map_ram[512]; /*  0xfdfff817 indexed by [31:23]  */
	uint8_t		mem_ctl;	/*  0xfdfff81b bits [7,3:0]  */
	uint8_t		mem_size_bits;	/*  0xfdfff81b bits [5:4] RO  */

	/*  Futurebus boards (slot 1 = IOB, slot 2 = Master CE):  */
	uint8_t		ce_idprom[32];
	uint8_t		ce_fbus_icr;	/*  +0x803  */
	uint8_t		ce_fbus_sr;	/*  +0x807 (bits 7..5; bits 4..0 = slot)  */
	uint8_t		ce_fbus_esr;	/*  +0x80b  */
	uint16_t	ce_intr_sr;	/*  +0x822  */
	uint16_t	ce_intr_msk;	/*  +0x826  */
	uint16_t	ce_intr_2a;	/*  +0x82a  */
	uint8_t		ce_msg_intr_sr;	/*  +0x833  */

	uint8_t		iob_idprom[32];
	uint8_t		iob_fbus_icr;	/*  +0x803  */
	uint8_t		iob_fbus_sr;	/*  +0x807  */
	uint8_t		iob_fbus_esr;	/*  +0x80b  */
	uint32_t	iob_local_bar;	/*  +0x810 (16 MB local window base)  */
	uint32_t	iob_ftv_bar;	/*  +0x818 (FTV VME window base)  */
	uint32_t	iob_ftv_map[64]; /*  IOB_base + 0x3000..0x30ff  */
	uint8_t		iob_stat;	/*  IOB_base + 0xa002  */
	uint8_t		iob_ctl;	/*  IOB_base + 0xa003 (0x80=IRQ EN)  */
	uint8_t		iob_dma_snoop;	/*  IOB_base + 0xd003  */
	uint8_t		iob_badparity;	/*  IOB_base + 0xe003  */
	uint8_t		iob_ser_ctl[2];	/*  IOB_base + 0x1200b / 0x1204b  */
	uint16_t	iob_genint_sr;	/*  +0x822 active-low (0xffff=none)  */
	uint16_t	iob_vmeint_sr;	/*  +0x832 active-low (0xffff=none)  */
	uint16_t	iob_intsent_sr;	/*  +0x83a active-low (0xffff=none)  */
	uint8_t		iob_intr_dest;	/*  +0x837  */
	uint8_t		iob_vme_slotreg; /*  VME slot 12 reg (+0x1ef00081)  */
	struct xd88_scc	iob_scc;	/*  IOB_base + 0x12003..0x12047  */
	struct xd88_dmac dmac_a;	/*  IOB_base + 0x10000  */
	struct xd88_dmac dmac_b;	/*  IOB_base + 0x12000  */
	struct xd88_x2444 iob_nvram;	/*  IOB_base + 0x1003 (X2444)  */
	struct xd88_dp8571 iob_dp8571;	/*  IOB_base + 0x0000..0x007f  */
	struct xd88_lance iob_lance;	/*  IOB_base + 0x2002/2006  */
	struct xd88_esp	iob_esp;	/*  IOB_base + 0x10083..100ab  */
	uint8_t		*iob_lanram;	/*  IOB_base + 0x100000 (256 KB)  */
	uint32_t	iob_regs[0x400];

	uint32_t	fbus_local_regs[0x400];	/*  0xfdfff000..0xfdffffff  */
};

/*  On real XD88 hardware (and assumed by UTekV mvme332xt), the primary IOB
    occupies Futurebus slot 1 (vme_access_slot == 1) and the master CE
    occupies slot 2.  */
#define	XD88_IOB_SLOT		1
#define	XD88_CE_SLOT		2

/*  FBUS Interface Control Register (+0x803):  */
#define	FBUS_ICR_ESR_CLR	0x80U
#define	FBUS_ICR_IM		0x10U
#define	FBUS_ICR_BC		0x02U
#define	FBUS_ICR_EC		0x01U

/*  FBUS Status Register (+0x807):  */
#define	FBUS_SR_IRST		0x80U
#define	FBUS_SR_MSPC		0x40U
#define	FBUS_SR_PON		0x20U

/*  FBUS Error Status Register (+0x80b):  */
#define	FBUS_ESR_OFFBRD		0x40U
#define	FBUS_ESR_BTO		0x20U
#define	FBUS_ESR_ADR		0x10U
#define	FBUS_ESR_SEL		0x04U

static void xd88_build_idprom(uint8_t out[32], const char *id_str)
{
	uint32_t sum = 0;
	int i;
	size_t n = strlen(id_str);

	memset(out, 0, 30);
	if (n > 29)
		n = 29;
	memcpy(out, id_str, n);
	for (i = 29; i >= 0; i--) {
		sum <<= 1;
		if (sum > 0xffffU)
			sum = (sum & 0xffffU) + 1U;
		sum += out[i];
		if (sum > 0xffffU)
			sum &= 0xffffU;
	}
	out[30] = (uint8_t) ((sum >> 8) & 0xffU);
	out[31] = (uint8_t) (sum & 0xffU);
}


/*****************************************************************************
 *  Z85C30 SCC helper (pointer-register interface, stride-4)
 */

static void xd88_scc_update_irq(struct xd88_scc *scc)
{
	uint8_t rr3 = 0;
	int asserted = 0;

	if (scc->ch[1].rx_count > 0 && (scc->ch[1].wr[1] & 0x18) != 0)
		rr3 |= ZSRR3_IP_A_RX;
	if (scc->ch[1].tx_ip && (scc->ch[1].wr[1] & ZSWR1_TIE))
		rr3 |= ZSRR3_IP_A_TX;
	if (scc->ch[1].stat_ip && (scc->ch[1].wr[1] & ZSWR1_SIE))
		rr3 |= ZSRR3_IP_A_STAT;

	if (scc->ch[0].rx_count > 0 && (scc->ch[0].wr[1] & 0x18) != 0)
		rr3 |= ZSRR3_IP_B_RX;
	if (scc->ch[0].tx_ip && (scc->ch[0].wr[1] & ZSWR1_TIE))
		rr3 |= ZSRR3_IP_B_TX;
	if (scc->ch[0].stat_ip && (scc->ch[0].wr[1] & ZSWR1_SIE))
		rr3 |= ZSRR3_IP_B_STAT;

	scc->ch[1].rr[3] = rr3;
	scc->ch[0].rr[3] = 0;

	if ((scc->ch[1].wr[9] & ZSWR9_MASTER_IE) && rr3 != 0)
		asserted = 1;

	if (scc->irq_cb != NULL && asserted != scc->irq_asserted) {
		scc->irq_asserted = asserted;
		scc->irq_cb(scc->irq_extra, asserted);
	}
}

static void xd88_scc_push_rx(struct xd88_scc_ch *c, uint8_t ch)
{
	if (c->rx_count >= XD88_SCC_FIFO_SIZE) {
		c->rr[1] |= ZSRR1_DO;
		return;
	}
	c->rx_fifo[(c->rx_head + c->rx_count) % XD88_SCC_FIFO_SIZE] = ch;
	c->rx_count++;
}

static void xd88_scc_poll_console(struct xd88_scc *scc)
{
	int i;
	for (i = 0; i < 2; i++) {
		struct xd88_scc_ch *c = &scc->ch[i];
		if (c->console_handle < 0)
			continue;
		if (c->wr[14] & 0x10)	/*  local loopback  */
			continue;
		if (c->rx_count == 0 &&
		    console_charavail(c->console_handle)) {
			int x = console_readchar(c->console_handle);
			if (x >= 0)
				xd88_scc_push_rx(c, (uint8_t) x);
		}
	}
	xd88_scc_update_irq(scc);
}

static void xd88_scc_reset_ch(struct xd88_scc_ch *c)
{
	int handle = c->console_handle;
	memset(c, 0, sizeof(*c));
	c->console_handle = handle;
	c->rr[0] = ZSRR0_TX_READY | ZSRR0_DCD | ZSRR0_CTS;
	c->rr[1] = ZSRR1_ALL_SENT;
}

static void xd88_scc_init(struct xd88_scc *scc, struct machine *machine,
	const char *name, int ch_a_in_use,
	void (*irq_cb)(void *extra, int asserted), void *irq_extra)
{
	char tmp[64];

	memset(scc, 0, sizeof(*scc));
	scc->irq_cb = irq_cb;
	scc->irq_extra = irq_extra;

	snprintf(tmp, sizeof(tmp), "%s [ch-b]", name);
	scc->ch[0].console_handle = console_start_slave(machine, tmp, 0);
	snprintf(tmp, sizeof(tmp), "%s [ch-a]", name);
	scc->ch[1].console_handle = console_start_slave(machine, tmp,
	    ch_a_in_use);

	xd88_scc_reset_ch(&scc->ch[0]);
	xd88_scc_reset_ch(&scc->ch[1]);
}

static uint8_t xd88_scc_read(struct xd88_scc *scc, int ch_idx, int is_data)
{
	struct xd88_scc_ch *c = &scc->ch[ch_idx & 1];
	uint8_t val = 0;

	if (is_data) {
		if (c->rx_count > 0) {
			val = c->rx_fifo[c->rx_head];
			c->rx_head = (c->rx_head + 1) % XD88_SCC_FIFO_SIZE;
			c->rx_count--;
		}
		xd88_scc_update_irq(scc);
		return val;
	}

	switch (c->reg_ptr & 0x0f) {
	case 0:
		val = ZSRR0_TX_READY | ZSRR0_DCD | ZSRR0_CTS;
		if (c->rx_count > 0)
			val |= ZSRR0_RX_READY;
		break;
	case 1:
		val = (uint8_t) (c->rr[1] | ZSRR1_ALL_SENT);
		break;
	case 2:
		val = scc->ch[0].wr[2];
		break;
	case 3:
		val = (ch_idx == 1) ? scc->ch[1].rr[3] : 0;
		break;
	case 8:
		if (c->rx_count > 0) {
			val = c->rx_fifo[c->rx_head];
			c->rx_head = (c->rx_head + 1) % XD88_SCC_FIFO_SIZE;
			c->rx_count--;
		}
		break;
	case 10:
		val = 0;
		break;
	case 12:
		val = c->wr[12];
		break;
	case 13:
		val = c->wr[13];
		break;
	case 15:
		val = (uint8_t) (c->wr[15] & 0xfaU);
		break;
	default:
		val = c->rr[c->reg_ptr & 0x0f];
		break;
	}
	c->reg_ptr = 0;
	xd88_scc_update_irq(scc);
	return val;
}

static void xd88_scc_write(struct xd88_scc *scc, int ch_idx, int is_data,
	uint8_t val)
{
	struct xd88_scc_ch *c = &scc->ch[ch_idx & 1];

	if (is_data) {
		if (c->wr[14] & 0x10) {
			/*  Local loopback  */
			xd88_scc_push_rx(c, val);
		} else if (c->console_handle >= 0) {
			console_putchar(c->console_handle, val);
		}
		c->tx_ip = 1;
		xd88_scc_update_irq(scc);
		return;
	}

	if (c->reg_ptr == 0) {
		uint8_t cmd = (uint8_t) (val & 0x38U);
		uint8_t ptr = (uint8_t) (val & 0x07U);

		switch (cmd) {
		case 0x08:	/*  Point High (+8)  */
			ptr |= 0x08U;
			break;
		case 0x10:	/*  Reset Ext/Status Interrupts  */
			c->stat_ip = 0;
			break;
		case 0x28:	/*  Reset TX Interrupt Pending  */
			c->tx_ip = 0;
			break;
		case 0x30:	/*  Error Reset  */
			c->rr[1] &= (uint8_t) ~(ZSRR1_PE | ZSRR1_DO | ZSRR1_FE);
			break;
		case 0x38:	/*  Reset Highest IUS  */
			break;
		default:
			break;
		}
		c->reg_ptr = ptr;
	} else {
		uint8_t reg = c->reg_ptr & 0x0f;
		c->reg_ptr = 0;
		c->wr[reg] = val;

		if (reg == 1) {
			if ((c->wr[15] & 0x02U) && (val & ZSWR1_SIE))
				c->stat_ip = 1;
		} else if (reg == 2) {
			/*  Shared interrupt vector (WR2)  */
			scc->ch[0].wr[2] = val;
			scc->ch[1].wr[2] = val;
		} else if (reg == 8) {
			if (c->wr[14] & 0x10)
				xd88_scc_push_rx(c, val);
			else if (c->console_handle >= 0)
				console_putchar(c->console_handle, val);
			c->tx_ip = 1;
		} else if (reg == 9) {
			uint8_t rst = (uint8_t) (val & 0xc0U);
			scc->ch[0].wr[9] = val;
			scc->ch[1].wr[9] = val;
			if (rst == 0xc0) {
				xd88_scc_reset_ch(&scc->ch[0]);
				xd88_scc_reset_ch(&scc->ch[1]);
			} else if (rst == 0x80) {
				xd88_scc_reset_ch(&scc->ch[1]);
			} else if (rst == 0x40) {
				xd88_scc_reset_ch(&scc->ch[0]);
			}
		} else if (reg == 15) {
			/*  Bits 0 and 2 are always 0 on Z85C30 WR15/RR15.  */
			c->wr[15] = (uint8_t) (val & 0xfaU);
			if ((c->wr[15] & 0x02U) && (c->wr[1] & ZSWR1_SIE))
				c->stat_ip = 1;
		}
	}

	xd88_scc_update_irq(scc);
}


/*****************************************************************************
 *  ROM overlay at 0x00000000
 */

DEVICE_ACCESS(xd88_rom)
{
	struct xd88_data *d = (struct xd88_data *) extra;

	(void) cpu;
	(void) mem;
	if (writeflag == MEM_READ) {
		if (relative_addr + len <= XD88_ROM_SIZE)
			memcpy(data, d->rom + relative_addr, len);
		else
			memset(data, 0xff, len);
	}
	return 1;
}

static void xd88_set_rom0(struct xd88_data *d, bool on)
{
	struct memory *mem = d->machine->memory;
	int i;

	if (on == d->rom0)
		return;
	d->rom0 = on;

	if (on) {
		memory_device_register(mem, "xd88_rom0", 0, XD88_ROM_SIZE,
		    dev_xd88_rom_access, d,
		    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
		    d->rom_at_0);
	} else {
		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, "xd88_rom0") == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
		if (d->cpu != NULL && d->cpu->invalidate_translation_caches != NULL)
			d->cpu->invalidate_translation_caches(d->cpu, 0,
			    INVALIDATE_ALL);
	}
}


/*****************************************************************************
 *  IOB Local Peripheral Window (1 MB at iob_local_bar when IOB MSPC is set)
 */

static void xd88_update_irq(struct xd88_data *d);

static void xd88_iob_set_genint(struct xd88_data *d, uint16_t gen_mask,
	uint16_t sent_mask, uint16_t ce_mask, int asserted)
{
	if (asserted) {
		d->iob_genint_sr &= (uint16_t) ~gen_mask;
		if ((d->iob_ctl & 0x80U) != 0 &&
		    (d->iob_intsent_sr & sent_mask) != 0) {
			d->iob_intsent_sr &= (uint16_t) ~sent_mask;
			d->ce_intr_sr |= ce_mask;
			xd88_update_irq(d);
		}
	} else {
		d->iob_genint_sr |= gen_mask;
	}
}

static void xd88_iob_scc_irq(void *extra, int asserted)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	xd88_iob_set_genint(d, 0x0020U, 0x0020U, 0x0080U, asserted);
}

static void xd88_iob_deliver_pending(struct xd88_data *d)
{
	static const struct {
		uint16_t gen;
		uint16_t sent;
		uint16_t ce;
	} map[] = {
		{ 0x0100U, 0x0080U, 0x0400U },	/*  DP8571A TOD/Timer  */
		{ 0x0080U, 0x0040U, 0x0100U },	/*  ESP SCSI  */
		{ 0x0020U, 0x0020U, 0x0080U },	/*  IOB SCC  */
		{ 0x0010U, 0x0020U, 0x0080U },	/*  DMACB  */
		{ 0x0008U, 0x0010U, 0x0040U },	/*  DMACA  */
		{ 0x0004U, 0x0004U, 0x0010U },	/*  LANCE  */
	};
	size_t i;

	if ((d->iob_ctl & 0x80U) == 0)
		return;
	for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
		if ((d->iob_genint_sr & map[i].gen) == 0 &&
		    (d->iob_intsent_sr & map[i].sent) != 0) {
			d->iob_intsent_sr &= (uint16_t) ~map[i].sent;
			d->ce_intr_sr |= map[i].ce;
		}
	}
	xd88_update_irq(d);
}


/*****************************************************************************
 *  National Semiconductor DP8571A Timer Clock Peripheral (IOB +0x0000..0x7f)
 */

static uint8_t xd88_to_bcd(int v)
{
	if (v < 0)
		v = 0;
	if (v > 99)
		v %= 100;
	return (uint8_t) (((v / 10) << 4) | (v % 10));
}

static int xd88_from_bcd(uint8_t b)
{
	return ((b >> 4) & 0x0f) * 10 + (b & 0x0f);
}

static int xd88_is_leap(int y)
{
	return (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0));
}

static void xd88_dp8571_epoch_to_tod(int64_t sec, uint8_t tod[10])
{
	static const int mdays[12] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
	};
	int64_t days, rem;
	int y = 1970, m = 0, doy, dow;

	if (sec < 0)
		sec = 0;
	days = sec / 86400;
	rem = sec % 86400;

	/*  1970-01-01 was Thursday; DP8571A DOW is 1=Sun..7=Sat (Thu=5).  */
	dow = (int) ((days + 4) % 7) + 1;

	while (1) {
		int yd = xd88_is_leap(y) ? 366 : 365;
		if (days < yd)
			break;
		days -= yd;
		y++;
	}
	doy = (int) days + 1;	/*  1..366  */

	while (m < 11) {
		int md = mdays[m] + (m == 1 && xd88_is_leap(y) ? 1 : 0);
		if (days < md)
			break;
		days -= md;
		m++;
	}

	tod[0] = 0;					/*  1/100 sec  */
	tod[1] = xd88_to_bcd((int) (rem % 60));		/*  sec  */
	tod[2] = xd88_to_bcd((int) ((rem / 60) % 60));	/*  min  */
	tod[3] = xd88_to_bcd((int) (rem / 3600));	/*  hour  */
	tod[4] = xd88_to_bcd((int) days + 1);		/*  day of month  */
	tod[5] = xd88_to_bcd(m + 1);			/*  month  */
	tod[6] = xd88_to_bcd(y % 100);			/*  year (00..99)  */
	tod[7] = xd88_to_bcd(doy % 100);		/*  Julian day low  */
	tod[8] = xd88_to_bcd(doy / 100);		/*  Julian day high  */
	tod[9] = xd88_to_bcd(dow);			/*  day of week  */
}

static int64_t xd88_dp8571_tod_to_epoch(const uint8_t tod[10])
{
	int sec = xd88_from_bcd(tod[1]);
	int min = xd88_from_bcd(tod[2]);
	int hr  = xd88_from_bcd(tod[3]);
	int yr  = xd88_from_bcd(tod[6]);
	int doy = xd88_from_bcd(tod[8]) * 100 + xd88_from_bcd(tod[7]);
	int y, full_y;
	int64_t days = 0;

	full_y = (yr < 70) ? (2000 + yr) : (1900 + yr);
	for (y = 1970; y < full_y; y++)
		days += xd88_is_leap(y) ? 366 : 365;
	if (doy > 0)
		days += doy - 1;
	return days * 86400 + (int64_t) hr * 3600 + (int64_t) min * 60 + sec;
}

static void xd88_dp8571_update_irq(struct xd88_data *d)
{
	struct xd88_dp8571 *dp = &d->iob_dp8571;
	int asserted = 0;

	if ((dp->msr & DP8571_MSR_T0F) != 0 &&
	    (dp->icr0 & DP8571_ICR0_T0IE) != 0)
		asserted = 1;
	if ((dp->msr & DP8571_MSR_T1F) != 0 &&
	    (dp->icr0 & DP8571_ICR0_T1IE) != 0)
		asserted = 1;

	if (asserted)
		dp->msr |= DP8571_MSR_INT;
	else
		dp->msr &= (uint8_t) ~DP8571_MSR_INT;

	if (asserted != dp->irq_asserted) {
		dp->irq_asserted = asserted;
		xd88_iob_set_genint(d, 0x0100U, 0x0080U, 0x0400U, asserted);
	}
}

static void xd88_dp8571_sync_tod(struct xd88_dp8571 *dp)
{
	int64_t now;

	if ((dp->rtmr & DP8571_RTMR_RUN) == 0)
		return;
	now = (int64_t) guest_time() + dp->tod_offset;
	if (now != dp->last_tod_sec) {
		dp->last_tod_sec = now;
		dp->pfr |= DP8571_PFR_1S;
	}
	xd88_dp8571_epoch_to_tod(now, dp->tod);
}

static void xd88_dp8571_poll(struct xd88_data *d, struct cpu *cpu)
{
	struct xd88_dp8571 *dp = &d->iob_dp8571;
	uint64_t ninstrs = (cpu != NULL) ? (uint64_t) cpu->ninstrs : 0;

	if (ninstrs >= dp->last_1khz_ninstr + DP8571_1KHZ_INSTRS) {
		dp->last_1khz_ninstr = ninstrs;
		dp->pfr |= DP8571_PFR_1KHZ;
	}

	if ((dp->t0cr & 0x01U) != 0) {
		uint64_t reload = dp->t0_reload ? dp->t0_reload : 546ULL;
		uint64_t period = (DP8571_T0_BASE_INSTRS * reload) / 546ULL;
		if (period < 16384ULL)
			period = 16384ULL;
		if (ninstrs >= dp->last_t0_ninstr + period) {
			dp->last_t0_ninstr = ninstrs;
			dp->msr |= DP8571_MSR_T0F;
			if ((dp->t0cr & 0x02U) == 0)
				dp->t0cr &= (uint8_t) ~0x01U;
			xd88_dp8571_update_irq(d);
		}
	}
}

static void xd88_dp8571_init(struct xd88_dp8571 *dp)
{
	int64_t now = (int64_t) guest_time();
	uint32_t base32;
	int year;

	memset(dp, 0, sizeof(*dp));
	if (now < 631152000LL)	/*  1990-01-01  */
		now = 631152000LL;
	dp->tod_offset = now - (int64_t) guest_time();
	dp->last_tod_sec = now;
	xd88_dp8571_epoch_to_tod(now, dp->tod);
	year = xd88_from_bcd(dp->tod[6]);
	dp->rtmr = (uint8_t) (DP8571_RTMR_RUN | (year & 3));

	/*  Pre-populate UTekV Bank 2 CMOS RAM header so clock boots valid:
	    reg 1 = 0x5b magic, regs 2..5 = BE baseline epoch,
	    regs 6..13 = IEEE-754 double 1.0 (0x3ff0000000000000).  */
	base32 = (uint32_t) now;
	dp->ram[0] = 0x5bU;
	dp->ram[1] = (uint8_t) (base32 >> 24);
	dp->ram[2] = (uint8_t) (base32 >> 16);
	dp->ram[3] = (uint8_t) (base32 >> 8);
	dp->ram[4] = (uint8_t) base32;
	dp->ram[5] = 0x3fU;
	dp->ram[6] = 0xf0U;
}

static uint8_t xd88_dp8571_read(struct xd88_data *d, struct cpu *cpu,
	unsigned int reg)
{
	struct xd88_dp8571 *dp = &d->iob_dp8571;
	unsigned int bank = (dp->msr >> 6) & 3U;

	xd88_dp8571_poll(d, cpu);

	if (reg == 0)
		return dp->msr;

	if (bank == 2) {
		return (reg >= 1 && reg <= 31) ? dp->ram[reg - 1] : 0;
	}

	if (bank == 1) {
		switch (reg) {
		case 1: return dp->rtmr;
		case 2: return dp->omr;
		case 3: return dp->icr0;
		case 4: return dp->icr1;
		default:
			return (reg >= 5 && reg <= 31) ?
			    dp->bank1_ram[reg - 5] : 0;
		}
	}

	/*  Bank 0:  */
	switch (reg) {
	case 1:
		return dp->t0cr;
	case 2:
		return dp->t1cr;
	case 3: {
		uint8_t v;
		xd88_dp8571_sync_tod(dp);
		v = (uint8_t) (dp->pfr & ~DP8571_PFR_OSF);
		dp->pfr &= (uint8_t) ~0x3fU;	/*  clear periodic flags  */
		return v;
	}
	case 4:
		/*  IRR / status: bit 6 (Low Battery) = 0 -> battery OK  */
		return (uint8_t) (dp->irr & ~0x40U);
	case 5: case 6: case 7: case 8: case 9:
	case 10: case 11: case 12: case 13: case 14:
		xd88_dp8571_sync_tod(dp);
		return dp->tod[reg - 5];
	case 15:
		return (uint8_t) (dp->t0_count & 0xffU);
	case 16:
		return (uint8_t) ((dp->t0_count >> 8) & 0xffU);
	case 17:
		return (uint8_t) (dp->t1_count & 0xffU);
	case 18:
		return (uint8_t) ((dp->t1_count >> 8) & 0xffU);
	default:
		return (reg >= 19 && reg <= 31) ? dp->cmp_ram[reg - 19] : 0;
	}
}

static void xd88_dp8571_write(struct xd88_data *d, struct cpu *cpu,
	unsigned int reg, uint8_t val)
{
	struct xd88_dp8571 *dp = &d->iob_dp8571;
	unsigned int bank = (dp->msr >> 6) & 3U;

	if (reg == 0) {
		/*  MSR: [7:6] = Bank Select, [5:2] = W1C IRQ flags.  */
		dp->msr = (uint8_t) ((dp->msr & 0x3fU) | (val & 0xc0U));
		dp->msr &= (uint8_t) ~(val & 0x3cU);
		xd88_dp8571_update_irq(d);
		return;
	}

	if (bank == 2) {
		if (reg >= 1 && reg <= 31)
			dp->ram[reg - 1] = val;
		return;
	}

	if (bank == 1) {
		switch (reg) {
		case 1: {
			int was_run = (dp->rtmr & DP8571_RTMR_RUN) != 0;
			int now_run = (val & DP8571_RTMR_RUN) != 0;
			dp->rtmr = val;
			if (!was_run && now_run) {
				int64_t t = xd88_dp8571_tod_to_epoch(dp->tod);
				dp->tod_offset = t - (int64_t) guest_time();
				dp->last_tod_sec = t;
			}
			break;
		}
		case 2:
			dp->omr = val;
			break;
		case 3:
			dp->icr0 = val;
			xd88_dp8571_update_irq(d);
			break;
		case 4:
			dp->icr1 = val;
			break;
		default:
			if (reg >= 5 && reg <= 31)
				dp->bank1_ram[reg - 5] = val;
			break;
		}
		return;
	}

	/*  Bank 0:  */
	switch (reg) {
	case 1: {
		int was_en = (dp->t0cr & 0x01U) != 0;
		dp->t0cr = val;
		if (!was_en && (val & 0x01U) != 0) {
			dp->t0_count = dp->t0_reload;
			dp->last_t0_ninstr =
			    (cpu != NULL) ? (uint64_t) cpu->ninstrs : 0;
		}
		break;
	}
	case 2:
		dp->t1cr = val;
		break;
	case 3:
		dp->pfr &= (uint8_t) ~val;
		break;
	case 4:
		dp->irr = val;
		break;
	case 5: case 6: case 7: case 8: case 9:
	case 10: case 11: case 12: case 13: case 14:
		dp->tod[reg - 5] = val;
		if ((dp->rtmr & DP8571_RTMR_RUN) != 0) {
			int64_t t = xd88_dp8571_tod_to_epoch(dp->tod);
			dp->tod_offset = t - (int64_t) guest_time();
			dp->last_tod_sec = t;
		}
		break;
	case 15:
		dp->t0_reload = (uint16_t) ((dp->t0_reload & 0xff00U) | val);
		dp->t0_count = dp->t0_reload;
		break;
	case 16:
		dp->t0_reload = (uint16_t) ((dp->t0_reload & 0x00ffU) |
		    ((uint16_t) val << 8));
		dp->t0_count = dp->t0_reload;
		break;
	case 17:
		dp->t1_reload = (uint16_t) ((dp->t1_reload & 0xff00U) | val);
		dp->t1_count = dp->t1_reload;
		break;
	case 18:
		dp->t1_reload = (uint16_t) ((dp->t1_reload & 0x00ffU) |
		    ((uint16_t) val << 8));
		dp->t1_count = dp->t1_reload;
		break;
	default:
		if (reg >= 19 && reg <= 31)
			dp->cmp_ram[reg - 19] = val;
		break;
	}
}


/*****************************************************************************
 *  Am7990 LANCE Ethernet controller (IOB +0x2002 RDP, +0x2006 RAP)
 */

static uint32_t xd88_crc32(const uint8_t *buf, size_t len)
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

static uint16_t xd88_lance_rd16(const struct xd88_data *d, uint32_t addr)
{
	uint32_t off = addr & XD88_LANRAM_MASK & ~1U;
	if (d->iob_lance.csr[3] & 0x0004U) {
		return (uint16_t) (((uint16_t) d->iob_lanram[off] << 8) |
		    d->iob_lanram[off + 1]);
	}
	return (uint16_t) (((uint16_t) d->iob_lanram[off + 1] << 8) |
	    d->iob_lanram[off]);
}

static void xd88_lance_wr16(struct xd88_data *d, uint32_t addr, uint16_t val)
{
	uint32_t off = addr & XD88_LANRAM_MASK & ~1U;
	if (d->iob_lance.csr[3] & 0x0004U) {
		d->iob_lanram[off]     = (uint8_t) (val >> 8);
		d->iob_lanram[off + 1] = (uint8_t) val;
	} else {
		d->iob_lanram[off]     = (uint8_t) val;
		d->iob_lanram[off + 1] = (uint8_t) (val >> 8);
	}
}

static void xd88_lance_update_irq(struct xd88_data *d)
{
	struct xd88_lance *le = &d->iob_lance;
	uint16_t c0 = le->csr[0];
	int asserted;

	if (c0 & (LANCE_CSR0_BABL | LANCE_CSR0_CERR | LANCE_CSR0_MISS |
	    LANCE_CSR0_MERR))
		c0 |= LANCE_CSR0_ERR;
	else
		c0 &= (uint16_t) ~LANCE_CSR0_ERR;

	if (c0 & (LANCE_CSR0_BABL | LANCE_CSR0_MISS | LANCE_CSR0_MERR |
	    LANCE_CSR0_RINT | LANCE_CSR0_TINT | LANCE_CSR0_IDON))
		c0 |= LANCE_CSR0_INTR;
	else
		c0 &= (uint16_t) ~LANCE_CSR0_INTR;

	le->csr[0] = c0;

	asserted = ((c0 & LANCE_CSR0_INTR) != 0) &&
	    ((c0 & LANCE_CSR0_INEA) != 0);
	if (asserted != le->irq_asserted) {
		le->irq_asserted = asserted;
		xd88_iob_set_genint(d, 0x0004U, 0x0004U, 0x0010U, asserted);
	}
}

static int xd88_lance_rx_deliver(struct xd88_data *d, const uint8_t *pkt,
	size_t pkt_len, int has_fcs)
{
	struct xd88_lance *le = &d->iob_lance;
	uint8_t frame[2048];
	size_t total, pos;
	uint32_t desc_addr, buf_addr;
	uint16_t rmd0, rmd1, rmd2;
	int bad_crc = 0;

	if ((le->csr[0] & LANCE_CSR0_RXON) == 0 || le->rlen == 0)
		return 0;
	if (pkt_len == 0 || pkt_len + 4 > sizeof(frame))
		return 0;

	memcpy(frame, pkt, pkt_len);
	if (!has_fcs) {
		uint32_t crc = xd88_crc32(frame, pkt_len);
		frame[pkt_len + 0] = (uint8_t) (crc & 0xffU);
		frame[pkt_len + 1] = (uint8_t) ((crc >> 8) & 0xffU);
		frame[pkt_len + 2] = (uint8_t) ((crc >> 16) & 0xffU);
		frame[pkt_len + 3] = (uint8_t) ((crc >> 24) & 0xffU);
		total = pkt_len + 4;
	} else {
		total = pkt_len;
		if (total >= 4) {
			uint32_t calc = xd88_crc32(frame, total - 4);
			uint32_t got = (uint32_t) frame[total - 4] |
			    ((uint32_t) frame[total - 3] << 8) |
			    ((uint32_t) frame[total - 2] << 16) |
			    ((uint32_t) frame[total - 1] << 24);
			if (calc != got)
				bad_crc = 1;
		} else {
			bad_crc = 1;
		}
	}

	/*  Address filter (unless promiscuous or loopback):  */
	if ((le->mode & (LANCE_MODE_PROM | LANCE_MODE_LOOP)) == 0 &&
	    total >= 6) {
		int is_bcast = (frame[0] == 0xff && frame[1] == 0xff &&
		    frame[2] == 0xff && frame[3] == 0xff &&
		    frame[4] == 0xff && frame[5] == 0xff);
		int is_mcast = (frame[0] & 0x01U) != 0;
		int is_ours = (memcmp(frame, le->padr, 6) == 0);
		if (!is_bcast && !is_mcast && !is_ours)
			return 0;
	}

	desc_addr = le->rdra + le->rx_idx * 8U;
	rmd0 = xd88_lance_rd16(d, desc_addr + 0);
	rmd1 = xd88_lance_rd16(d, desc_addr + 2);
	rmd2 = xd88_lance_rd16(d, desc_addr + 4);

	if ((rmd1 & 0x8000U) == 0) {	/*  !OWN -> missed packet  */
		le->csr[0] |= LANCE_CSR0_MISS;
		xd88_lance_update_irq(d);
		return 0;
	}

	pos = 0;
	while (pos < total) {
		uint16_t bcnt = (uint16_t) (-(int16_t) (rmd2 | 0xf000U));
		size_t chunk;
		uint16_t flags = 0;

		if (bcnt == 0)
			bcnt = 4096;
		buf_addr = (((uint32_t) (rmd1 & 0x00ffU)) << 16) | rmd0;
		chunk = total - pos;
		if (chunk > bcnt)
			chunk = bcnt;

		if ((buf_addr & XD88_LANRAM_MASK) + chunk <= XD88_LANRAM_SIZE) {
			memcpy(d->iob_lanram + (buf_addr & XD88_LANRAM_MASK),
			    frame + pos, chunk);
		}

		if (pos == 0)
			flags |= 0x0200U;	/*  STP  */
		pos += chunk;
		if (pos >= total) {
			flags |= 0x0100U;	/*  ENP  */
			if (bad_crc) {
				flags |= 0x4000U | 0x0800U;	/*  ERR | CRC  */
				if ((le->mode & (LANCE_MODE_LOOP |
				    LANCE_MODE_INTL | LANCE_MODE_DTCR)) ==
				    (LANCE_MODE_LOOP | LANCE_MODE_INTL |
				    LANCE_MODE_DTCR))
					flags |= 0x2000U;	/*  FRAM  */
			}
			xd88_lance_wr16(d, desc_addr + 6,
			    (uint16_t) (total & 0x0fffU));
		}

		rmd1 = (uint16_t) ((rmd1 & 0x00ffU) | flags);	/*  clear OWN  */
		xd88_lance_wr16(d, desc_addr + 2, rmd1);

		le->rx_idx = (le->rx_idx + 1U) % le->rlen;
		if (pos < total) {
			desc_addr = le->rdra + le->rx_idx * 8U;
			rmd0 = xd88_lance_rd16(d, desc_addr + 0);
			rmd1 = xd88_lance_rd16(d, desc_addr + 2);
			rmd2 = xd88_lance_rd16(d, desc_addr + 4);
			if ((rmd1 & 0x8000U) == 0) {
				le->csr[0] |= LANCE_CSR0_MISS;
				break;
			}
		}
	}

	le->csr[0] |= LANCE_CSR0_RINT;
	xd88_lance_update_irq(d);
	return 1;
}

static void xd88_lance_tx_poll(struct xd88_data *d)
{
	struct xd88_lance *le = &d->iob_lance;
	uint8_t pkt[2048];
	size_t pkt_len = 0;
	int in_pkt = 0, add_fcs = 0;
	uint32_t scanned = 0;

	if ((le->csr[0] & LANCE_CSR0_TXON) == 0 || le->tlen == 0)
		return;

	while (scanned < le->tlen) {
		uint32_t desc_addr = le->tdra + le->tx_idx * 8U;
		uint16_t tmd0 = xd88_lance_rd16(d, desc_addr + 0);
		uint16_t tmd1 = xd88_lance_rd16(d, desc_addr + 2);
		uint16_t tmd2 = xd88_lance_rd16(d, desc_addr + 4);
		uint16_t bcnt;
		uint32_t buf_addr;

		if ((tmd1 & 0x8000U) == 0)	/*  !OWN  */
			break;

		bcnt = (uint16_t) (-(int16_t) (tmd2 | 0xf000U));
		if (bcnt == 0)
			bcnt = 4096;
		buf_addr = (((uint32_t) (tmd1 & 0x00ffU)) << 16) | tmd0;

		if (tmd1 & 0x0200U) {	/*  STP  */
			pkt_len = 0;
			in_pkt = 1;
			add_fcs = ((le->mode & LANCE_MODE_DTCR) == 0) ||
			    ((tmd1 & 0x2000U) != 0);
		}
		if (in_pkt && pkt_len + bcnt <= sizeof(pkt) &&
		    (buf_addr & XD88_LANRAM_MASK) + bcnt <= XD88_LANRAM_SIZE) {
			memcpy(pkt + pkt_len,
			    d->iob_lanram + (buf_addr & XD88_LANRAM_MASK),
			    bcnt);
			pkt_len += bcnt;
		}

		/*  Clear OWN and error bits in TMD1 / TMD3:  */
		tmd1 &= (uint16_t) ~0x8000U;
		xd88_lance_wr16(d, desc_addr + 2, tmd1);
		xd88_lance_wr16(d, desc_addr + 6, 0);

		le->tx_idx = (le->tx_idx + 1U) % le->tlen;
		scanned++;

		if (in_pkt && (tmd1 & 0x0100U)) {	/*  ENP  */
			in_pkt = 0;
			if (le->mode & LANCE_MODE_LOOP) {
				if ((le->mode & LANCE_MODE_COLL) != 0) {
					/*  Forced collision in internal loopback  */
					xd88_lance_wr16(d, desc_addr + 2,
					    (uint16_t) (tmd1 | 0x4000U));
					xd88_lance_wr16(d, desc_addr + 6,
					    0x0400U);	/*  RTRY  */
				} else {
					xd88_lance_rx_deliver(d, pkt, pkt_len,
					    !add_fcs);
				}
			} else if (d->machine->emul != NULL &&
			    d->machine->emul->net != NULL) {
				net_ethernet_tx(d->machine->emul->net,
				    &le->nic, pkt, (int) pkt_len);
			}
			le->csr[0] |= LANCE_CSR0_TINT;
		}
	}

	le->csr[0] &= (uint16_t) ~LANCE_CSR0_TDMD;
	xd88_lance_update_irq(d);
}

static void xd88_lance_do_init(struct xd88_data *d)
{
	struct xd88_lance *le = &d->iob_lance;
	uint32_t iadr = (((uint32_t) (le->csr[2] & 0x00ffU)) << 16) |
	    (le->csr[1] & 0xfffeU);
	uint16_t w;
	int i;

	le->mode = xd88_lance_rd16(d, iadr + 0);
	for (i = 0; i < 3; i++) {
		w = xd88_lance_rd16(d, iadr + 2 + i * 2);
		le->padr[2 * i + 0] = (uint8_t) (w & 0xffU);
		le->padr[2 * i + 1] = (uint8_t) (w >> 8);
	}
	for (i = 0; i < 4; i++) {
		w = xd88_lance_rd16(d, iadr + 8 + i * 2);
		le->ladrf[2 * i + 0] = (uint8_t) (w & 0xffU);
		le->ladrf[2 * i + 1] = (uint8_t) (w >> 8);
	}
	w = xd88_lance_rd16(d, iadr + 18);
	le->rdra = (((uint32_t) (w & 0x00ffU)) << 16) |
	    (xd88_lance_rd16(d, iadr + 16) & 0xfff8U);
	le->rlen = 1U << ((w >> 13) & 7U);

	w = xd88_lance_rd16(d, iadr + 22);
	le->tdra = (((uint32_t) (w & 0x00ffU)) << 16) |
	    (xd88_lance_rd16(d, iadr + 20) & 0xfff8U);
	le->tlen = 1U << ((w >> 13) & 7U);

	le->rx_idx = 0;
	le->tx_idx = 0;
	le->csr[0] &= (uint16_t) ~LANCE_CSR0_STOP;
	le->csr[0] |= LANCE_CSR0_IDON;
	if ((le->mode & LANCE_MODE_DRX) == 0 &&
	    (le->csr[0] & LANCE_CSR0_STRT) != 0)
		le->csr[0] |= LANCE_CSR0_RXON;
	if ((le->mode & LANCE_MODE_DTX) == 0 &&
	    (le->csr[0] & LANCE_CSR0_STRT) != 0)
		le->csr[0] |= LANCE_CSR0_TXON;
}

static uint16_t xd88_lance_read(struct xd88_data *d, int is_rap)
{
	struct xd88_lance *le = &d->iob_lance;
	if (is_rap)
		return le->rap;
	if (le->rap < 4)
		return le->csr[le->rap];
	return 0;
}

static void xd88_lance_write(struct xd88_data *d, int is_rap, uint16_t val)
{
	struct xd88_lance *le = &d->iob_lance;

	if (is_rap) {
		le->rap = val & 3U;
		return;
	}

	if (le->rap == 0) {
		if (val & LANCE_CSR0_STOP) {
			le->csr[0] = LANCE_CSR0_STOP;
			xd88_lance_update_irq(d);
			return;
		}
		/*  W1C status bits:  */
		le->csr[0] &= (uint16_t) ~(val & (LANCE_CSR0_BABL |
		    LANCE_CSR0_CERR | LANCE_CSR0_MISS | LANCE_CSR0_MERR |
		    LANCE_CSR0_RINT | LANCE_CSR0_TINT | LANCE_CSR0_IDON));
		if (val & LANCE_CSR0_INEA)
			le->csr[0] |= LANCE_CSR0_INEA;
		else
			le->csr[0] &= (uint16_t) ~LANCE_CSR0_INEA;

		if ((val & LANCE_CSR0_INIT) &&
		    (le->csr[0] & LANCE_CSR0_STOP) != 0) {
			le->csr[0] |= LANCE_CSR0_INIT;
			if (val & LANCE_CSR0_STRT)
				le->csr[0] |= LANCE_CSR0_STRT;
			xd88_lance_do_init(d);
		}
		if ((val & LANCE_CSR0_STRT) &&
		    (le->csr[0] & LANCE_CSR0_STRT) == 0) {
			le->csr[0] &= (uint16_t) ~LANCE_CSR0_STOP;
			le->csr[0] |= LANCE_CSR0_STRT;
			if ((le->mode & LANCE_MODE_DRX) == 0)
				le->csr[0] |= LANCE_CSR0_RXON;
			if ((le->mode & LANCE_MODE_DTX) == 0)
				le->csr[0] |= LANCE_CSR0_TXON;
		}
		if (val & LANCE_CSR0_TDMD) {
			le->csr[0] |= LANCE_CSR0_TDMD;
			xd88_lance_tx_poll(d);
		}
		xd88_lance_update_irq(d);
	} else if ((le->csr[0] & LANCE_CSR0_STOP) != 0) {
		if (le->rap == 1)
			le->csr[1] = val;
		else if (le->rap == 2)
			le->csr[2] = val & 0x00ffU;
		else if (le->rap == 3)
			le->csr[3] = val & 0x0007U;
	}
}

static void xd88_lance_poll_net(struct xd88_data *d)
{
	struct xd88_lance *le = &d->iob_lance;
	unsigned char *pkt = NULL;
	int pkt_len = 0;

	if (d->machine->emul == NULL || d->machine->emul->net == NULL ||
	    (le->csr[0] & LANCE_CSR0_RXON) == 0 ||
	    (le->mode & LANCE_MODE_LOOP) != 0)
		return;

	while (net_ethernet_rx_avail(d->machine->emul->net, &le->nic)) {
		if (!net_ethernet_rx(d->machine->emul->net, &le->nic,
		    &pkt, &pkt_len))
			break;
		if (pkt != NULL && pkt_len > 0)
			xd88_lance_rx_deliver(d, pkt, (size_t) pkt_len, 0);
		free(pkt);
		pkt = NULL;
	}
}

static void xd88_dmac_init(struct xd88_dmac *dm)
{
	int i;
	memset(dm, 0, sizeof(*dm));
	dm->maskr = 0x0fU;
	for (i = 0; i < 4; i++)
		dm->ch[i].statctl = 0x0001U;
}

static void xd88_x2444_save(const struct xd88_x2444 *nv)
{
	uint8_t bytes[32];
	FILE *f;
	int i;

	if (nv->nvram_file == NULL)
		return;
	for (i = 0; i < 16; i++) {
		bytes[2 * i] = (uint8_t) (nv->eeprom[i] >> 8);
		bytes[2 * i + 1] = (uint8_t) (nv->eeprom[i] & 0xffU);
	}
	f = fopen(nv->nvram_file, "wb");
	if (f == NULL)
		return;
	(void) fwrite(bytes, 1, sizeof(bytes), f);
	fclose(f);
}

static void xd88_x2444_init(struct xd88_x2444 *nv, const uint8_t mac[6],
	const char *nvram_filename)
{
	uint8_t bytes[32];
	uint32_t sum = 0;
	bool loaded = false;
	int i;

	memset(nv, 0, sizeof(*nv));
	memset(bytes, 0, sizeof(bytes));
	if (nvram_filename != NULL && nvram_filename[0] != '\0') {
		FILE *f;
		CHECK_ALLOCATION(nv->nvram_file = strdup(nvram_filename));
		f = fopen(nv->nvram_file, "rb");
		if (f != NULL) {
			if (fread(bytes, 1, sizeof(bytes), f) == sizeof(bytes))
				loaded = true;
			fclose(f);
		}
	}

	if (!loaded) {
		bytes[1] = 0x01;		/*  NVRAM format version 1  */
		memcpy(bytes + 2, mac, 6);	/*  Tektronix Ethernet MAC  */
		bytes[8] = 10;			/*  Default IP 10.0.0.2  */
		bytes[9] = 0;
		bytes[10] = 0;
		bytes[11] = 2;
		bytes[12] = 0x88;		/*  Product serial#  */
		bytes[13] = 0x01;
		bytes[14] = 0x00;
		bytes[15] = 0x01;

		/*  8-bit rotate-left + carry + add checksum over bytes 1..31:  */
		for (i = 1; i < 32; i++) {
			sum <<= 1;
			if (sum & 0x100U)
				sum++;
			sum += bytes[i];
		}
		bytes[0] = (uint8_t) (sum & 0xffU);
	}

	for (i = 0; i < 16; i++) {
		nv->eeprom[i] = (uint16_t) (((uint16_t) bytes[2 * i] << 8) |
		    bytes[2 * i + 1]);
		nv->ram[i] = nv->eeprom[i];
	}
}

static void xd88_x2444_write(struct xd88_x2444 *nv, uint8_t val)
{
	int old_sk = (nv->ctl & 0x02U) != 0;
	int new_sk = (val & 0x02U) != 0;
	int ce = (val & 0x04U) != 0;
	int di = (val & 0x01U) != 0;

	nv->ctl = val;
	if (!ce) {
		nv->state = XD88_NV_IDLE;
		nv->bits = 0;
		return;
	}
	if (!(!old_sk && new_sk))
		return;

	switch (nv->state) {
	case XD88_NV_IDLE:
		if (di) {
			nv->cmd = 1;
			nv->bits = 1;
			nv->state = XD88_NV_CMD;
		}
		break;

	case XD88_NV_CMD:
		nv->cmd = (uint8_t) ((nv->cmd << 1) | (di ? 1 : 0));
		nv->bits++;
		if (nv->bits == 8) {
			uint8_t c = nv->cmd;
			nv->addr = (uint8_t) ((c >> 3) & 0x0fU);
			if (c == 0x84U) {		/*  WREN  */
				nv->wren = 1;
				nv->state = XD88_NV_IDLE;
			} else if (c == 0x80U) {	/*  WRDS  */
				nv->wren = 0;
				nv->state = XD88_NV_IDLE;
			} else if (c == 0x81U) {	/*  STO  */
				if (nv->wren) {
					memcpy(nv->eeprom, nv->ram,
					    sizeof(nv->eeprom));
					xd88_x2444_save(nv);
				}
				nv->state = XD88_NV_IDLE;
			} else if (c == 0x85U) {	/*  RCL  */
				memcpy(nv->ram, nv->eeprom, sizeof(nv->ram));
				nv->state = XD88_NV_IDLE;
			} else if (c == 0x82U) {	/*  SLEEP  */
				nv->state = XD88_NV_IDLE;
			} else if ((c & 0x86U) == 0x86U) {	/*  READ  */
				nv->shift = nv->ram[nv->addr];
				nv->do_bit = (uint8_t) ((nv->shift >> 15) & 1U);
				nv->bits = 0;
				nv->state = XD88_NV_READ;
			} else if ((c & 0x87U) == 0x83U) {	/*  WRITE  */
				nv->shift = 0;
				nv->bits = 0;
				nv->state = XD88_NV_WRITE;
			} else {
				nv->state = XD88_NV_IDLE;
			}
		}
		break;

	case XD88_NV_READ:
		nv->shift <<= 1;
		nv->do_bit = (uint8_t) ((nv->shift >> 15) & 1U);
		nv->bits++;
		if (nv->bits >= 16)
			nv->state = XD88_NV_IDLE;
		break;

	case XD88_NV_WRITE:
		nv->shift = (uint16_t) ((nv->shift << 1) | (di ? 1U : 0U));
		nv->bits++;
		if (nv->bits == 16) {
			if (nv->wren)
				nv->ram[nv->addr] = nv->shift;
			nv->state = XD88_NV_IDLE;
		}
		break;
	}
}

static void xd88_dma_rw(struct cpu *cpu, struct xd88_data *d, uint32_t addr,
	uint8_t *buf, uint32_t len, int writeflag)
{
	if ((d->iob_fbus_sr & FBUS_SR_MSPC) != 0 &&
	    d->iob_local_bar != 0 &&
	    (addr & 0xff000000U) == (d->iob_local_bar & 0xff000000U)) {
		uint32_t off = addr & 0xffffffU;
		if (off >= 0x100000U && off + len <= 0x140000U) {
			if (writeflag == MEM_WRITE)
				memcpy(d->iob_lanram + (off - 0x100000U),
				    buf, len);
			else
				memcpy(buf, d->iob_lanram + (off - 0x100000U),
				    len);
			return;
		}
	}
	while (len > 0) {
		uint32_t page_rem = 4096U - (addr & 4095U);
		uint32_t step = len < page_rem ? len : page_rem;
		cpu->memory_rw(cpu, cpu->mem, addr, buf, step, writeflag,
		    PHYSICAL | NO_EXCEPTIONS);
		addr += step;
		buf += step;
		len -= step;
	}
}

static void xd88_dmac_xfer(struct cpu *cpu, struct xd88_data *d,
	struct xd88_dmac_ch *c)
{
	uint8_t buf[256];
	uint32_t rem = c->txcnt;

	if ((c->mode & 0x6000U) == 0x6000U) {
		/*  Fill destination with 32-bit big-endian datbuf[0].  */
		uint32_t pat = c->datbuf[0];
		uint8_t pbytes[4];
		uint32_t off = 0;

		pbytes[0] = (uint8_t) (pat >> 24);
		pbytes[1] = (uint8_t) (pat >> 16);
		pbytes[2] = (uint8_t) (pat >> 8);
		pbytes[3] = (uint8_t) pat;

		while (rem > 0) {
			uint32_t chunk = rem > sizeof(buf) ? sizeof(buf) : rem;
			uint32_t i;
			for (i = 0; i < chunk; i++)
				buf[i] = pbytes[(off + i) & 3U];
			xd88_dma_rw(cpu, d, c->dadr, buf, chunk, MEM_WRITE);
			c->dadr += chunk;
			off += chunk;
			rem -= chunk;
		}
		c->txcnt = 0;
	} else if (c->sadr != 0 && c->dadr != 0) {
		/*  Memory-to-memory copy.  */
		while (rem > 0) {
			uint32_t chunk = rem > sizeof(buf) ? sizeof(buf) : rem;
			xd88_dma_rw(cpu, d, c->sadr, buf, chunk, MEM_READ);
			xd88_dma_rw(cpu, d, c->dadr, buf, chunk, MEM_WRITE);
			c->sadr += chunk;
			c->dadr += chunk;
			rem -= chunk;
		}
		c->txcnt = 0;
	}
}

static void xd88_dmac_load_desc(struct cpu *cpu, struct xd88_data *d,
	struct xd88_dmac_ch *c)
{
	uint8_t desc[16];
	xd88_dma_rw(cpu, d, c->badr, desc, 16, MEM_READ);
	c->sadr = ((uint32_t) desc[0] << 24) |
	    ((uint32_t) desc[1] << 16) |
	    ((uint32_t) desc[2] << 8) | desc[3];
	c->dadr = ((uint32_t) desc[4] << 24) |
	    ((uint32_t) desc[5] << 16) |
	    ((uint32_t) desc[6] << 8) | desc[7];
	c->txcnt = (((uint32_t) desc[8] << 24) |
	    ((uint32_t) desc[9] << 16) |
	    ((uint32_t) desc[10] << 8) | desc[11]) & 0xffffU;
	c->badr = ((uint32_t) desc[12] << 24) |
	    ((uint32_t) desc[13] << 16) |
	    ((uint32_t) desc[14] << 8) | desc[15];
}

static void xd88_dmac_start(struct cpu *cpu, struct xd88_data *d,
	struct xd88_dmac *dm, unsigned int ch, int is_dmac_a)
{
	struct xd88_dmac_ch *c = &dm->ch[ch];

	if ((dm->maskr & (1U << ch)) != 0)
		return;

	if ((c->mode & 0x6000U) == 0x2000U || (c->mode & 0x6000U) == 0x4000U) {
		/*  Device-driven DMA (SCSI ESP on DMACA ch1, IN=0x2000 or
		    OUT=0x4000): stay active until peripheral supplies/consumes
		    bytes or software flushes the channel.  If chained
		    (statctl & 0x1000), preload first descriptor from badr.  */
		c->pending_len = 0;
		if ((c->statctl & 0x1000U) != 0 && c->badr != 0)
			xd88_dmac_load_desc(cpu, d, c);
		c->statctl = (c->statctl & ~0x0001U) | 0x0100U;
		return;
	}

	if ((c->statctl & 0x1000U) != 0) {
		/*  Chained DMA: descriptors at badr = {sadr, dadr, txcnt, next}.  */
		int limit = 64;
		while (c->badr != 0 && limit-- > 0) {
			xd88_dmac_load_desc(cpu, d, c);
			xd88_dmac_xfer(cpu, d, c);
		}
	} else {
		xd88_dmac_xfer(cpu, d, c);
	}

	c->statctl = (c->statctl & ~0x0900U) | 0x0001U;

	if (is_dmac_a && (c->mode & 0x0004U) != 0)
		xd88_iob_set_genint(d, 0x0008U, 0x0010U, 0x0040U, 1);
}

static int xd88_dmac_access(struct cpu *cpu, struct xd88_data *d,
	struct xd88_dmac *dm, int is_dmac_a, uint32_t off,
	int writeflag, uint64_t idata, uint64_t *odatap)
{
	if (off >= 0x200U && off < 0x400U) {
		unsigned int ch = (off - 0x200U) >> 7;
		unsigned int reg = off & 0x7fU;
		struct xd88_dmac_ch *c = &dm->ch[ch];

		switch (reg) {
		case 0x00:
			if (writeflag == MEM_WRITE)
				c->sadr = (uint32_t) idata;
			else
				*odatap = c->sadr;
			return 1;
		case 0x04:
			if (writeflag == MEM_WRITE)
				c->dadr = (uint32_t) idata;
			else
				*odatap = c->dadr;
			return 1;
		case 0x0c:
			if (writeflag == MEM_WRITE)
				c->badr = (uint32_t) idata;
			else
				*odatap = c->badr;
			return 1;
		case 0x10:
			if (writeflag == MEM_WRITE)
				c->txcnt = (uint32_t) idata & 0xffffU;
			else
				*odatap = c->txcnt;
			return 1;
		case 0x20:
			if (writeflag == MEM_WRITE) {
				int was_active = (c->statctl & 0x0100U) != 0;
				c->statctl = (c->statctl & ~0x1f00U) |
				    ((uint32_t) idata & 0x1f00U);
				if ((idata & 0x0200U) != 0 ||
				    (idata & 0x0800U) == 0) {
					/*  ABORT (0x200) or GO=0 stops channel.  */
					c->statctl = (c->statctl & ~0x0900U) |
					    0x0001U;
				} else if (was_active) {
					c->statctl |= 0x0100U;
				} else {
					xd88_dmac_start(cpu, d, dm, ch,
					    is_dmac_a);
				}
			} else {
				*odatap = c->statctl;
			}
			return 1;
		case 0x24:
			if (writeflag == MEM_WRITE)
				c->mode = (uint32_t) idata & 0xeae4U;
			else
				*odatap = c->mode;
			return 1;
		case 0x28:
			if (writeflag == MEM_WRITE)
				c->devctl = (uint32_t) idata & 0xe7f4U;
			else
				*odatap = c->devctl;
			return 1;
		default:
			return 0;
		}
	}

	if (off == 0x410U) {
		if (writeflag == MEM_WRITE) {
			unsigned int ch;
			dm->maskr = (uint32_t) idata & 0x0fU;
			for (ch = 0; ch < 4; ch++) {
				if ((dm->maskr & (1U << ch)) == 0 &&
				    (dm->ch[ch].statctl & 0x0800U) != 0 &&
				    (dm->ch[ch].statctl & 0x0100U) == 0) {
					xd88_dmac_start(cpu, d, dm, ch,
					    is_dmac_a);
				}
			}
		} else {
			*odatap = dm->maskr;
		}
		return 1;
	}

	if (off >= 0x600U && off < 0x800U) {
		unsigned int ch = (off - 0x600U) >> 7;
		unsigned int idx = (off & 0x7fU) >> 2;
		if (idx < 8) {
			if (writeflag == MEM_WRITE)
				dm->ch[ch].datbuf[idx] = (uint32_t) idata;
			else
				*odatap = dm->ch[ch].datbuf[idx];
			return 1;
		}
	}

	return 0;
}

static void xd88_esp_update_irq(struct xd88_data *d, int asserted)
{
	struct xd88_esp *esp = &d->iob_esp;

	if (asserted)
		esp->stat |= ESP_STAT_INT;
	else
		esp->stat &= (uint8_t) ~ESP_STAT_INT;

	if (asserted != esp->irq_asserted) {
		esp->irq_asserted = asserted;
		xd88_iob_set_genint(d, 0x0080U, 0x0040U, 0x0100U, asserted);
		if (asserted && d->cpu != NULL)
			d->cpu->cd.m88k.irq_just_asserted = 0;
	}
}

static void xd88_esp_reset(struct xd88_data *d)
{
	struct xd88_esp *esp = &d->iob_esp;

	if (esp->xfer != NULL) {
		scsi_transfer_free(esp->xfer);
		esp->xfer = NULL;
	}
	esp->tcnt_load = 0;
	esp->tcnt = 0;
	esp->fifo_head = 0;
	esp->fifo_count = 0;
	esp->cmd = 0;
	esp->stat = 0;
	esp->intr = 0;
	esp->seq = 0;
	esp->cnfg = 0x07U;	/*  default initiator ID 7  */
	esp->test = 0;
	esp->irq_pending = 0;
	esp->target_id = -1;
	esp->data_pos = 0;
	xd88_esp_update_irq(d, 0);
}

static void xd88_esp_schedule_irq(struct xd88_data *d, uint8_t stat,
	uint8_t intr, uint8_t seq)
{
	struct xd88_esp *esp = &d->iob_esp;

	esp->pending_stat = stat;
	esp->pending_intr = intr;
	esp->pending_seq = seq;
	esp->irq_pending = 1;
}

static void xd88_esp_poll(struct xd88_data *d)
{
	struct xd88_esp *esp = &d->iob_esp;

	if (!esp->irq_pending)
		return;
	esp->irq_pending = 0;
	esp->stat = esp->pending_stat;
	esp->intr = esp->pending_intr;
	esp->seq = esp->pending_seq;
	xd88_esp_update_irq(d, 1);
}

static void xd88_esp_fifo_push(struct xd88_esp *esp, uint8_t b)
{
	if (esp->fifo_count >= 16) {
		esp->stat |= ESP_STAT_GE;
		return;
	}
	esp->fifo[(esp->fifo_head + esp->fifo_count) & 15] = b;
	esp->fifo_count++;
}

static uint8_t xd88_esp_fifo_pop(struct xd88_esp *esp)
{
	uint8_t b;
	if (esp->fifo_count <= 0)
		return 0;
	b = esp->fifo[esp->fifo_head];
	esp->fifo_head = (esp->fifo_head + 1) & 15;
	esp->fifo_count--;
	return b;
}

static void xd88_scsi_dma_flush(struct cpu *cpu, struct xd88_data *d)
{
	struct xd88_dmac_ch *c = &d->dmac_a.ch[1];

	if (c->pending_len > 0) {
		xd88_dma_rw(cpu, d, c->dadr, c->pending, c->pending_len,
		    MEM_WRITE);
		c->dadr += c->pending_len;
		c->pending_len = 0;
	}
	if (c->txcnt > 0 && c->txcnt <= 4) {
		/*  Hardware SCSI flush strobe advances dadr by the final
		    dummy flush byte(s) requested in txcnt (e.g., txcnt=1).  */
		c->dadr += c->txcnt;
	}
	c->txcnt = 0;
	c->statctl = (c->statctl & ~0x0900U) | 0x0001U;
	if ((c->mode & 0x0004U) != 0)
		xd88_iob_set_genint(d, 0x0008U, 0x0010U, 0x0040U, 1);
}

static void xd88_esp_finish_select(struct cpu *cpu, struct xd88_data *d,
	int with_atn, int is_dma)
{
	struct xd88_esp *esp = &d->iob_esp;
	int id = esp->selid & 7;
	int lun = 0;
	uint8_t raw[32];
	uint8_t cdb[16];
	int raw_len = 0, pos = 0, cdb_len = 0;

	if (is_dma) {
		struct xd88_dmac_ch *c = &d->dmac_a.ch[1];
		uint32_t want = esp->tcnt ? esp->tcnt : c->txcnt;
		if (want > sizeof(raw))
			want = sizeof(raw);
		if ((c->statctl & 0x0100U) != 0 &&
		    (d->dmac_a.maskr & 0x02U) == 0 && want > 0) {
			if (want > c->txcnt)
				want = c->txcnt;
			xd88_dma_rw(cpu, d, c->sadr, raw, want, MEM_READ);
			c->sadr += want;
			c->txcnt -= want;
			esp->tcnt = (uint16_t) (esp->tcnt >= want ?
			    esp->tcnt - want : 0);
			if (esp->tcnt == 0)
				esp->stat |= ESP_STAT_TC;
			if (c->txcnt == 0) {
				c->statctl = (c->statctl & ~0x0900U) | 0x0001U;
				if ((c->mode & 0x0004U) != 0)
					xd88_iob_set_genint(d, 0x0008U,
					    0x0010U, 0x0040U, 1);
			}
			raw_len = (int) want;
		}
	} else {
		while (esp->fifo_count > 0 && raw_len < (int) sizeof(raw))
			raw[raw_len++] = xd88_esp_fifo_pop(esp);
	}

	if (with_atn && pos < raw_len) {
		uint8_t msg = raw[pos++];	/*  IDENTIFY message  */
		if (msg & 0x80U)
			lun = msg & 7;
	}
	while (pos < raw_len && cdb_len < (int) sizeof(cdb))
		cdb[cdb_len++] = raw[pos++];
	if (!with_atn && cdb_len >= 2)
		lun = (cdb[1] >> 5) & 7;

	if (lun != 0 || !diskimage_exist(d->machine, id, DISKIMAGE_SCSI) ||
	    cdb_len == 0) {
		debugmsg_cpu(cpu, d->subsys, "esp", VERBOSITY_DEBUG,
		    "select id=%d lun=%d cdb_len=%d -> no device",
		    id, lun, cdb_len);
		esp->target_id = -1;
		xd88_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, 0);
		return;
	}
	debugmsg_cpu(cpu, d->subsys, "esp", VERBOSITY_DEBUG,
	    "select id=%d lun=%d cdb[0]=0x%02x cdb_len=%d",
	    id, lun, cdb[0], cdb_len);

	if (esp->xfer != NULL)
		scsi_transfer_free(esp->xfer);
	esp->xfer = scsi_transfer_alloc();
	esp->xfer->cmd = (unsigned char *) malloc((size_t) cdb_len);
	CHECK_ALLOCATION(esp->xfer->cmd);
	memcpy(esp->xfer->cmd, cdb, (size_t) cdb_len);
	esp->xfer->cmd_len = (size_t) cdb_len;
	esp->target_id = id;
	esp->data_pos = 0;

	{
		int scsi_rc = diskimage_scsicommand(d->cpu, id,
		    DISKIMAGE_SCSI, esp->xfer);
		uint8_t next_stat = esp->stat;
		if (scsi_rc == 2 && esp->xfer->data_out_len > 0) {
			if (esp->xfer->data_out == NULL) {
				scsi_transfer_allocbuf(
				    &esp->xfer->data_out_len,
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
		xd88_esp_schedule_irq(d, next_stat,
		    ESP_INTR_FC | ESP_INTR_BS, 4);
	}
}

static void xd88_esp_cmd(struct cpu *cpu, struct xd88_data *d, uint8_t cmd)
{
	struct xd88_esp *esp = &d->iob_esp;
	int is_dma = (cmd & 0x80U) != 0;
	uint8_t op = (uint8_t) (cmd & 0x7fU);

	esp->cmd = cmd;
	debugmsg_cpu(cpu, d->subsys, "esp", VERBOSITY_DEBUG,
	    "cmd=0x%02x stat=0x%02x fifo=%d tcnt=%u",
	    cmd, esp->stat, esp->fifo_count, esp->tcnt_load);
	if (is_dma) {
		esp->tcnt = esp->tcnt_load;
		esp->stat &= (uint8_t) ~ESP_STAT_TC;
	}

	switch (op) {
	case 0x00:	/*  NOP  */
		break;

	case 0x01:	/*  Flush FIFO  */
		esp->fifo_head = 0;
		esp->fifo_count = 0;
		break;

	case 0x02:	/*  Reset Chip  */
		xd88_esp_reset(d);
		break;

	case 0x03:	/*  Reset SCSI Bus  */
		esp->fifo_head = 0;
		esp->fifo_count = 0;
		esp->target_id = -1;
		if ((esp->cnfg & 0x40U) == 0) {
			esp->intr = ESP_INTR_SBR;
			xd88_esp_update_irq(d, 1);
		}
		break;

	case 0x2a:	/*  Test-mode / FIFO DMA transfer (0xaa)  */
		if (is_dma && (esp->test & 0x01U) != 0) {
			struct xd88_dmac_ch *c = &d->dmac_a.ch[1];
			uint32_t want = esp->tcnt ? esp->tcnt : 65536U;
			uint32_t n = (uint32_t) esp->fifo_count;
			uint32_t i;

			if (n > want)
				n = want;
			if ((c->statctl & 0x0100U) != 0 &&
			    (d->dmac_a.maskr & 0x02U) == 0) {
				if (n > c->txcnt)
					n = c->txcnt;
				for (i = 0; i < n; i++) {
					uint8_t b = xd88_esp_fifo_pop(esp);
					if (c->pending_len < sizeof(c->pending))
						c->pending[c->pending_len++] = b;
				}
				esp->tcnt = (uint16_t) (esp->tcnt - n);
				if (esp->tcnt == 0)
					esp->stat |= ESP_STAT_TC;
				c->txcnt -= n;
				if (c->txcnt == 0)
					xd88_scsi_dma_flush(cpu, d);
			}
			break;
		}
		esp->intr = ESP_INTR_IC;
		xd88_esp_update_irq(d, 1);
		break;

	case 0x41:	/*  Select without ATN  */
	case 0x42:	/*  Select with ATN  */
		xd88_esp_finish_select(cpu, d, op == 0x42, is_dma);
		break;

	case 0x44:	/*  Enable Selection/Reselection  */
	case 0x45:	/*  Disable Selection/Reselection  */
	case 0x1a:	/*  Set ATN  */
		break;

	case 0x18:	/*  Transfer Pad  */
		esp->tcnt = 0;
		esp->stat |= ESP_STAT_TC;
		if (esp->xfer != NULL) {
			uint8_t st = (uint8_t) ((esp->stat &
			    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
			xd88_esp_schedule_irq(d, st, ESP_INTR_BS, esp->seq);
		} else {
			xd88_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, 0);
		}
		break;

	case 0x10:	/*  Transfer Info  */
		if (esp->xfer != NULL &&
		    (esp->stat & ESP_STAT_PHASE_MASK) == ESP_PHASE_DATA_IN) {
			size_t rem = esp->xfer->data_in_len - esp->data_pos;
			size_t n = is_dma ? (esp->tcnt ? esp->tcnt : 65536U) : 1;
			if (n > rem)
				n = rem;
			if (is_dma) {
				struct xd88_dmac_ch *c = &d->dmac_a.ch[1];
				if ((c->statctl & 0x0100U) != 0 &&
				    (d->dmac_a.maskr & 0x02U) == 0) {
					size_t left = n;
					while (left > 0 && c->txcnt > 0) {
						size_t step = left;
						if (step > c->txcnt)
							step = c->txcnt;
						xd88_dma_rw(cpu, d, c->dadr,
						    esp->xfer->data_in +
						    esp->data_pos,
						    (uint32_t) step, MEM_WRITE);
						c->dadr += (uint32_t) step;
						c->txcnt -= (uint32_t) step;
						esp->data_pos += step;
						esp->tcnt = (uint16_t)
						    (esp->tcnt - step);
						left -= step;
						if (c->txcnt == 0 &&
						    (c->statctl & 0x1000U) != 0
						    && c->badr != 0)
							xd88_dmac_load_desc(
							    cpu, d, c);
					}
					if (esp->tcnt == 0)
						esp->stat |= ESP_STAT_TC;
					if (c->txcnt == 0) {
						c->statctl = (c->statctl &
						    ~0x0900U) | 0x0001U;
						if ((c->mode & 0x0004U) != 0)
							xd88_iob_set_genint(d,
							    0x0008U, 0x0010U,
							    0x0040U, 1);
					}
				}
			} else if (n > 0) {
				xd88_esp_fifo_push(esp,
				    esp->xfer->data_in[esp->data_pos++]);
			}
			if (esp->data_pos >= esp->xfer->data_in_len) {
				esp->stat = (uint8_t) ((esp->stat &
				    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
			}
			xd88_esp_schedule_irq(d, esp->stat, ESP_INTR_BS,
			    esp->seq);
		} else if (esp->xfer != NULL &&
		    (esp->stat & ESP_STAT_PHASE_MASK) == ESP_PHASE_DATA_OUT) {
			size_t rem = esp->xfer->data_out_len -
			    esp->xfer->data_out_offset;
			size_t n = is_dma ? (esp->tcnt ? esp->tcnt : 65536U) : 1;
			if (n > rem)
				n = rem;
			if (is_dma) {
				struct xd88_dmac_ch *c = &d->dmac_a.ch[1];
				if ((c->statctl & 0x0100U) != 0 &&
				    (d->dmac_a.maskr & 0x02U) == 0) {
					size_t left = n;
					while (left > 0 && c->txcnt > 0) {
						size_t step = left;
						if (step > c->txcnt)
							step = c->txcnt;
						xd88_dma_rw(cpu, d, c->sadr,
						    esp->xfer->data_out +
						    esp->xfer->data_out_offset,
						    (uint32_t) step, MEM_READ);
						c->sadr += (uint32_t) step;
						c->txcnt -= (uint32_t) step;
						esp->xfer->data_out_offset +=
						    step;
						esp->data_pos += step;
						esp->tcnt = (uint16_t)
						    (esp->tcnt - step);
						left -= step;
						if (c->txcnt == 0 &&
						    (c->statctl & 0x1000U) != 0
						    && c->badr != 0)
							xd88_dmac_load_desc(
							    cpu, d, c);
					}
					if (esp->tcnt == 0)
						esp->stat |= ESP_STAT_TC;
					if (c->txcnt == 0) {
						c->statctl = (c->statctl &
						    ~0x0900U) | 0x0001U;
						if ((c->mode & 0x0004U) != 0)
							xd88_iob_set_genint(d,
							    0x0008U, 0x0010U,
							    0x0040U, 1);
					}
				}
			} else if (n > 0 && esp->fifo_count > 0) {
				esp->xfer->data_out[
				    esp->xfer->data_out_offset++] =
				    xd88_esp_fifo_pop(esp);
				esp->data_pos++;
			}
			if (esp->xfer->data_out_offset >=
			    esp->xfer->data_out_len) {
				diskimage_scsicommand(d->cpu, esp->target_id,
				    DISKIMAGE_SCSI, esp->xfer);
				esp->stat = (uint8_t) ((esp->stat &
				    ~ESP_STAT_PHASE_MASK) | ESP_PHASE_STATUS);
			}
			xd88_esp_schedule_irq(d, esp->stat, ESP_INTR_BS,
			    esp->seq);
		} else {
			esp->intr = ESP_INTR_IC;
			xd88_esp_update_irq(d, 1);
		}
		break;

	case 0x11:	/*  Initiator Command Complete  */
		esp->fifo_head = 0;
		esp->fifo_count = 0;
		xd88_esp_fifo_push(esp,
		    (esp->xfer != NULL && esp->xfer->status != NULL &&
		    esp->xfer->status_len > 0) ? esp->xfer->status[0] : 0x00);
		xd88_esp_fifo_push(esp, 0x00);	/*  COMMAND COMPLETE msg  */
		xd88_esp_schedule_irq(d,
		    (uint8_t) ((esp->stat & ~ESP_STAT_PHASE_MASK) |
		    ESP_PHASE_MSG_IN), ESP_INTR_FC, esp->seq);
		break;

	case 0x12:	/*  Message Accepted  */
		if (esp->xfer != NULL) {
			scsi_transfer_free(esp->xfer);
			esp->xfer = NULL;
		}
		esp->target_id = -1;
		xd88_esp_schedule_irq(d, esp->stat, ESP_INTR_DC, esp->seq);
		break;

	default:
		/*  Illegal command -> ESP_INTR_IC (0x40) + IRQ  */
		esp->intr = ESP_INTR_IC;
		xd88_esp_update_irq(d, 1);
		break;
	}
}

static uint8_t xd88_esp_read(struct xd88_data *d, unsigned int reg)
{
	struct xd88_esp *esp = &d->iob_esp;
	uint8_t val = 0;

	switch (reg) {
	case 0:
		val = (uint8_t) (esp->tcnt & 0xffU);
		break;
	case 1:
		val = (uint8_t) ((esp->tcnt >> 8) & 0xffU);
		break;
	case 2:
		val = xd88_esp_fifo_pop(esp);
		break;
	case 3:
		val = esp->cmd;
		break;
	case 4:
		val = esp->stat;
		break;
	case 5:
		val = esp->intr;
		esp->intr = 0;
		esp->stat &= (uint8_t) ~(ESP_STAT_INT | ESP_STAT_GE |
		    ESP_STAT_PE);
		xd88_esp_update_irq(d, 0);
		break;
	case 6:
		val = esp->seq;
		break;
	case 7:
		val = (uint8_t) (esp->fifo_count & 0x1fU);
		break;
	case 8:
		val = esp->cnfg;
		break;
	default:
		break;
	}
	return val;
}

static void xd88_esp_write(struct cpu *cpu, struct xd88_data *d,
	unsigned int reg, uint8_t val)
{
	struct xd88_esp *esp = &d->iob_esp;

	switch (reg) {
	case 0:
		esp->tcnt_load = (uint16_t) ((esp->tcnt_load & 0xff00U) | val);
		esp->tcnt = esp->tcnt_load;
		break;
	case 1:
		esp->tcnt_load = (uint16_t) ((esp->tcnt_load & 0x00ffU) |
		    ((uint16_t) val << 8));
		esp->tcnt = esp->tcnt_load;
		break;
	case 2:
		xd88_esp_fifo_push(esp, val);
		break;
	case 3:
		xd88_esp_cmd(cpu, d, val);
		break;
	case 4:
		esp->selid = val;
		break;
	case 5:
		esp->timeout = val;
		break;
	case 6:
		esp->sync_per = val;
		break;
	case 7:
		esp->sync_off = val;
		break;
	case 8:
		esp->cnfg = val;
		break;
	case 9:
		esp->clkconv = val;
		break;
	case 10:
		esp->test = val;
		break;
	default:
		break;
	}
}

static int xd88_iob_local_access(struct cpu *cpu, struct xd88_data *d,
	uint32_t off, unsigned char *data, size_t len, int writeflag)
{
	uint64_t idata = 0, odata = 0;

	/*  IOB LAN RAM (+0x100000..+0x13ffff, 256 KB):  */
	if (off >= 0x100000U && off + len <= 0x140000U) {
		if (writeflag == MEM_WRITE)
			memcpy(d->iob_lanram + (off - 0x100000U), data, len);
		else
			memcpy(data, d->iob_lanram + (off - 0x100000U), len);
		return 1;
	}

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	/*  Bad-parity injection on IOB_ctl/IOB_stat byte lanes (0xa000..0xa003):  */
	if (writeflag == MEM_READ && d->iob_badparity != 0 &&
	    off >= 0xa000U && off <= 0xa003U)
		return 0;

	/*  DP8571A Timer Clock Peripheral (+0x0000..+0x007f, stride 4):  */
	if (off < 0x80U && (off & 3U) == 3U) {
		unsigned int reg = off >> 2;
		if (writeflag == MEM_WRITE)
			xd88_dp8571_write(d, cpu, reg, (uint8_t) idata);
		else
			memory_writemax64(cpu, data, len,
			    xd88_dp8571_read(d, cpu, reg));
		return 1;
	}

	/*  NCR 53C90 / ESP SCSI (+0x10083..+0x100af, stride 4):  */
	if (off >= 0x10080U && off < 0x100c0U && (off & 3U) == 3U) {
		unsigned int reg = (off - 0x10083U) >> 2;
		if (writeflag == MEM_WRITE)
			xd88_esp_write(cpu, d, reg, (uint8_t) idata);
		else
			memory_writemax64(cpu, data, len,
			    xd88_esp_read(d, reg));
		return 1;
	}

	/*  DMACA (+0x10200..+0x107ff) and DMACB (+0x12200..+0x127ff):  */
	if (off >= 0x10200U && off < 0x10800U &&
	    xd88_dmac_access(cpu, d, &d->dmac_a, 1, off - 0x10000U, writeflag,
	    idata, &odata)) {
		if (writeflag == MEM_READ)
			memory_writemax64(cpu, data, len, odata);
		return 1;
	}
	if (off == 0x11000U) {
		/*  DMACA interrupt acknowledge  */
		if (writeflag == MEM_WRITE)
			xd88_iob_set_genint(d, 0x0008U, 0x0010U, 0x0040U, 0);
		return 1;
	}
	if (off == 0x14000U) {
		/*  SCSI DMA flush  */
		if (writeflag == MEM_WRITE)
			xd88_scsi_dma_flush(cpu, d);
		return 1;
	}
	if (off >= 0x12200U && off < 0x12800U &&
	    xd88_dmac_access(cpu, d, &d->dmac_b, 0, off - 0x12000U, writeflag,
	    idata, &odata)) {
		if (writeflag == MEM_READ)
			memory_writemax64(cpu, data, len, odata);
		return 1;
	}

	/*  FTV map RAM (+0x3000..+0x30ff, 64 x 32-bit words):  */
	if (off >= 0x3000U && off < 0x3100U && len == 4) {
		unsigned int idx = (off - 0x3000U) >> 2;
		if (writeflag == MEM_WRITE)
			d->iob_ftv_map[idx] = (uint32_t) idata;
		else
			memory_writemax64(cpu, data, len, d->iob_ftv_map[idx]);
		return 1;
	}

	switch (off) {
	case 0x1003:	/*  X2444 serial NOVRAM control register (novreg)  */
		if (writeflag == MEM_WRITE)
			xd88_x2444_write(&d->iob_nvram, (uint8_t) idata);
		else
			odata = d->iob_nvram.ctl;
		break;

	case 0x2002:	/*  Am7990 LANCE RDP (16-bit BE)  */
		if (writeflag == MEM_WRITE)
			xd88_lance_write(d, 0, (uint16_t) idata);
		else
			odata = xd88_lance_read(d, 0);
		break;

	case 0x2006:	/*  Am7990 LANCE RAP (16-bit BE)  */
		if (writeflag == MEM_WRITE)
			xd88_lance_write(d, 1, (uint16_t) idata);
		else
			odata = xd88_lance_read(d, 1);
		break;

	case 0xa002:	/*  IOB_stat (PONSW=0, LCA [4:2], X2444 DO bit 5,
			    active-low SCSI_INTR_STAT bit 7)  */
		if (writeflag == MEM_READ) {
			odata = (d->iob_stat & (uint8_t) ~0xa0U) |
			    (d->iob_nvram.do_bit ? 0x20U : 0U) |
			    (d->iob_esp.irq_asserted ? 0U : 0x80U);
		}
		break;

	case 0xa003:	/*  IOB_ctl (bit 7 = IOB IRQ enable)  */
		if (writeflag == MEM_WRITE) {
			d->iob_ctl = (uint8_t) idata;
			xd88_iob_deliver_pending(d);
		} else {
			odata = d->iob_ctl;
		}
		break;

	case 0xd003:	/*  IOB_dma_snoop  */
		if (writeflag == MEM_WRITE)
			d->iob_dma_snoop = (uint8_t) idata;
		else
			odata = d->iob_dma_snoop;
		break;

	case 0xe003:	/*  IOB_badparity  */
		if (writeflag == MEM_WRITE)
			d->iob_badparity = (uint8_t) idata;
		else
			odata = d->iob_badparity;
		break;

	case 0x12003:	/*  IOB Z85C30 SCC Channel B control  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->iob_scc, 0, 0, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->iob_scc, 0, 0);
		break;

	case 0x12007:	/*  IOB Z85C30 SCC Channel B data  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->iob_scc, 0, 1, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->iob_scc, 0, 1);
		break;

	case 0x1200b:	/*  IOB SCC Channel B ser_ctl  */
		if (writeflag == MEM_WRITE)
			d->iob_ser_ctl[0] = (uint8_t) (idata & 0x0fU);
		else
			odata = d->iob_ser_ctl[0];
		break;

	case 0x12043:	/*  IOB Z85C30 SCC Channel A control (IOB Port 1)  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->iob_scc, 1, 0, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->iob_scc, 1, 0);
		break;

	case 0x12047:	/*  IOB Z85C30 SCC Channel A data (IOB Port 1)  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->iob_scc, 1, 1, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->iob_scc, 1, 1);
		break;

	case 0x1204b:	/*  IOB SCC Channel A ser_ctl  */
		if (writeflag == MEM_WRITE)
			d->iob_ser_ctl[1] = (uint8_t) (idata & 0x0fU);
		else
			odata = d->iob_ser_ctl[1];
		break;

	default:
		debugmsg_cpu(cpu, d->subsys, "iob", VERBOSITY_DEBUG,
		    "unhandled IOB local %s +0x%05x (len=%zu val=0x%llx)",
		    writeflag == MEM_WRITE ? "write" : "read",
		    off, len, (unsigned long long) idata);
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}


/*****************************************************************************
 *  Absent CMMU slots & Unmapped Physical Memory (plus dynamic IOB window)
 */

DEVICE_ACCESS(xd88_berr)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint32_t paddr = (uint32_t) (d->ram_size + relative_addr);

	(void) mem;
	if ((d->iob_fbus_sr & FBUS_SR_MSPC) != 0 &&
	    d->iob_local_bar != 0 &&
	    (paddr & 0xff000000U) == (d->iob_local_bar & 0xff000000U)) {
		return xd88_iob_local_access(cpu, d, paddr & 0xffffffU,
		    data, len, writeflag);
	}

	/*  IOB Futurebus-to-VMEbus (FTV) 512 MB window when FTV_ENABLE (bit 6,
	    0x40) in IOB_ctl is set:  */
	if ((d->iob_fbus_sr & FBUS_SR_MSPC) != 0 &&
	    (d->iob_ctl & 0x40U) != 0 &&
	    (paddr & 0xe0000000U) == (d->iob_ftv_bar & 0xe0000000U)) {
		uint32_t voff = paddr & 0x1fffffffU;

		/*  IOB own VME slot 12 status/interrupt register (+0x1ef00081):  */
		if (voff == 0x1ef00081U && len == 1) {
			if (writeflag == MEM_WRITE) {
				uint8_t v = (uint8_t) (data[0] & 0xf7U);
				d->iob_vme_slotreg = v;
				if ((v & 0xf0U) != 0xf0U &&
				    (v & 0x07U) != 0 &&
				    (d->iob_intr_dest & 0x01U) != 0) {
					d->iob_vmeint_sr &= (uint16_t) ~0x0200U;
					if ((d->iob_ctl & 0x80U) != 0) {
						d->iob_intsent_sr &=
						    (uint16_t) ~0x0002U;
						d->ce_intr_sr |= 0x0008U;
						xd88_update_irq(d);
					}
				} else {
					d->iob_vmeint_sr |= 0x0200U;
				}
			} else {
				data[0] = d->iob_vme_slotreg;
			}
			return 1;
		}

		/*  Unmapped VME address -> VME bus error (NO FBUS BTO):  */
		d->ce_fbus_esr = FBUS_ESR_SEL | 0x02U;
		d->iob_vmeint_sr &= (uint16_t) ~0x0800U;
		return 0;
	}

	if (d->mem_map_ram[(paddr >> 23) & 0x1ffU] != 0)
		d->ce_fbus_esr = FBUS_ESR_OFFBRD | FBUS_ESR_BTO;
	else
		d->ce_fbus_esr = FBUS_ESR_ADR;
	return 0;	/*  bus error (TEA -> DACC/CACC)  */
}

DEVICE_ACCESS(xd88_nop)
{
	(void) cpu;
	(void) mem;
	(void) extra;
	(void) relative_addr;
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}


/*****************************************************************************
 *  CE Interrupt Controller
 */

static uint16_t xd88_ce_intr_status(const struct xd88_data *d)
{
	uint16_t sr = d->ce_intr_sr;

	if (d->ce_scc.irq_asserted)
		sr |= 0x0200U;	/*  bit 9 = CE Z85C30 SCC (level-sensitive)  */
	if (d->ce_msg_intr_sr != 0)
		sr |= 0x0800U;	/*  bit 11 = CE message interrupt summary  */
	return (uint16_t) (sr & d->ce_intr_msk);
}

static void xd88_update_irq(struct xd88_data *d)
{
	int asserted = ((d->ce_ctl & 0x08U) != 0) &&
	    ((xd88_ce_intr_status(d) & d->ce_intr_msk) != 0);

	if (asserted && !d->cpu_irq_asserted) {
		d->cpu_irq_asserted = 1;
		INTERRUPT_ASSERT(d->cpu_irq);
	} else if (!asserted && d->cpu_irq_asserted) {
		d->cpu_irq_asserted = 0;
		INTERRUPT_DEASSERT(d->cpu_irq);
	}
}


/*****************************************************************************
 *  CE Board Local I/O (0xfff10000 .. 0xfff1bfff)
 */

static void xd88_ce_scc_irq(void *extra, int asserted)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	(void) asserted;
	xd88_update_irq(d);
}

DEVICE_ACCESS(xd88_ce_io)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint32_t off = (uint32_t) relative_addr;
	uint64_t idata = 0, odata = 0;

	(void) mem;
	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	switch (off) {
	case 0x0000:	/*  CE board control register (+0 byte or +0..+3 BE word)  */
		if (writeflag == MEM_WRITE) {
			uint8_t ctl = (len == 4) ? (uint8_t) (idata >> 24) :
			    (len == 2) ? (uint8_t) (idata >> 8) :
			    (uint8_t) idata;
			d->ce_ctl = (uint8_t) (ctl & 0xfcU);
			xd88_update_irq(d);
		} else {
			if (len == 4) {
				odata = ((uint32_t) d->ce_ctl << 24) |
				    ((uint32_t) d->ce_status << 16) |
				    ((uint32_t) d->ce_cmmu_mask << 8) |
				    (uint32_t) d->ce_switches;
			} else if (len == 2) {
				odata = ((uint32_t) d->ce_ctl << 8) |
				    (uint32_t) d->ce_status;
			} else {
				odata = d->ce_ctl;
			}
		}
		break;

	case 0x0001:	/*  CE boot / master status  */
		if (writeflag == MEM_READ)
			odata = d->ce_status;
		break;

	case 0x0002:	/*  CMMU presence bitmap ([3:0]=I, [7:4]=D)  */
		if (writeflag == MEM_READ)
			odata = d->ce_cmmu_mask;
		break;

	case 0x0003:	/*  Rear-panel 8-bit configuration DIP switches  */
		if (writeflag == MEM_READ)
			odata = d->ce_switches;
		break;

	case 0x2003:	/*  7-segment diagnostic LED (active-low)  */
		if (writeflag == MEM_WRITE) {
			d->ce_led = (uint8_t) idata;
			debugmsg_cpu(cpu, d->subsys, "led", VERBOSITY_DEBUG,
			    "7-seg LED = 0x%02x", d->ce_led);
		} else {
			odata = d->ce_led;
		}
		break;

	case 0x4003:	/*  CE Z85C30 SCC Channel B control  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->ce_scc, 0, 0, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->ce_scc, 0, 0);
		break;

	case 0x4007:	/*  CE Z85C30 SCC Channel B data  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->ce_scc, 0, 1, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->ce_scc, 0, 1);
		break;

	case 0x400b:	/*  CE Z85C30 SCC Channel A control (Port 1 console)  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->ce_scc, 1, 0, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->ce_scc, 1, 0);
		break;

	case 0x400f:	/*  CE Z85C30 SCC Channel A data (Port 1 console)  */
		if (writeflag == MEM_WRITE)
			xd88_scc_write(&d->ce_scc, 1, 1, (uint8_t) idata);
		else
			odata = xd88_scc_read(&d->ce_scc, 1, 1);
		break;

	case 0x6003:	/*  CE interrupt / status  */
		if (writeflag == MEM_WRITE)
			d->ce_irq_reg = (uint8_t) idata;
		else
			odata = d->ce_irq_reg;
		break;

	case 0x8000:	/*  WO_BITBUCKET / hardware reset trigger  */
		if (writeflag == MEM_READ) {
			if ((d->ce_ctl & 0x40U) != 0) {
				/*  CE hardware system reset / power-off:
				    UTekV arms bit 6 (0x40) of ce_ctl
				    (0xfff10000 bit 30) and then reads
				    0xfff18000 via _ser_load().  */
				int j;
				debugmsg_cpu(cpu, d->subsys, "ce",
				    VERBOSITY_INFO,
				    "CE system reset/power-off (iob_ctl=0x%02x)",
				    d->iob_ctl);
				for (j = 0; j < cpu->machine->ncpus; j++)
					cpu->machine->cpus[j]->running = false;
				odata = 0;
				break;
			}
			return 0;
		}
		debugmsg_cpu(cpu, d->subsys, "ce", VERBOSITY_DEBUG,
		    "scope trigger write 0x%08x", (uint32_t) idata);
		break;

	case 0xa000:
		if (writeflag == MEM_WRITE)
			d->ce_aux_a000 = (uint32_t) idata;
		else
			odata = d->ce_aux_a000;
		break;

	default:
		debugmsg_cpu(cpu, d->subsys, "ce", VERBOSITY_DEBUG,
		    "unhandled CE IO %s 0x%08x (len=%zu val=0x%llx)",
		    writeflag == MEM_WRITE ? "write" : "read",
		    (uint32_t) (XD88_CE_IO_BASE + off), len,
		    (unsigned long long) idata);
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}


/*****************************************************************************
 *  Futurebus (FBUS) CSR & Slot Space (0xfd000000 .. 0xfdffffff)
 *
 *  0xfdfe0000 + slot * 0x1000 (32 slots, 4 KB each):
 *    slot  0 (0xfdfe0000): Broadcall / Broadcast
 *    slot  1 (0xfdfe1000): I/O Board (IOB)
 *    slot  2 (0xfdfe2000): Master CE board (aliased at local slot 31)
 *    slot 31 (0xfdfff000): Local CE board CSRs
 */

static int xd88_fbus_board_access(struct cpu *cpu, struct xd88_data *d,
	int slot, uint32_t off, int writeflag, size_t len,
	uint64_t idata, uint64_t *odatap, int is_ce)
{
	uint8_t *idprom = is_ce ? d->ce_idprom : d->iob_idprom;
	uint8_t *icr = is_ce ? &d->ce_fbus_icr : &d->iob_fbus_icr;
	uint8_t *sr  = is_ce ? &d->ce_fbus_sr  : &d->iob_fbus_sr;
	uint8_t *esr = is_ce ? &d->ce_fbus_esr : &d->iob_fbus_esr;
	int trig = (writeflag == MEM_WRITE) || ((*icr & FBUS_ICR_IM) != 0);

	/*  32-byte ID PROM at +0x003, +0x007, ..., +0x07f (stride 4):  */
	if (off < 0x80U && (off & 3U) == 3U) {
		if (writeflag == MEM_READ)
			*odatap = idprom[off >> 2];
		return 1;
	}

	switch (off) {
	case 0x803:	/*  FBUS Interface Control Register (fbus_icr)  */
		if (writeflag == MEM_WRITE) {
			*icr = (uint8_t) idata;
			if (*icr & FBUS_ICR_ESR_CLR)
				*esr = 0;
		} else {
			*odatap = *icr;
		}
		return 1;

	case 0x807:	/*  FBUS Status Register (fbus_sr)  */
		if (writeflag == MEM_READ) {
			if (!is_ce && ((d->ce_fbus_icr & FBUS_ICR_EC) != 0 ||
			    (d->ce_fbus_sr & FBUS_SR_MSPC) == 0)) {
				d->ce_fbus_esr = FBUS_ESR_ADR;
				return 0;
			}
			*odatap = (uint8_t) ((*sr & 0xe0U) | (slot & 0x1f));
		}
		return 1;

	case 0x80b:	/*  FBUS Error Status Register (fbus_esr)  */
		if (writeflag == MEM_READ)
			*odatap = *esr;
		return 1;

	case 0xfd8:	/*  IRST_on_func (Interface Reset assert)  */
		if (trig) {
			*sr |= FBUS_SR_IRST;
			if (!is_ce)
				*icr = 0;
		}
		return 1;

	case 0xfdc:	/*  IRST_off_func (Interface Reset clear)  */
		if (trig)
			*sr &= (uint8_t) ~FBUS_SR_IRST;
		return 1;

	case 0xfe0:	/*  MSPC attach  */
		if (trig)
			*sr |= FBUS_SR_MSPC;
		return 1;

	case 0xfe4:	/*  MSPC detach  */
		if (trig)
			*sr &= (uint8_t) ~FBUS_SR_MSPC;
		return 1;

	case 0xff0:	/*  PAR / PON enable  */
		if (trig)
			*sr |= FBUS_SR_PON;
		return 1;

	case 0xff4:	/*  PAR / PON disable  */
		if (trig)
			*sr &= (uint8_t) ~FBUS_SR_PON;
		return 1;

	case 0xfc0:	/*  CE: HIGHPRIOR_intr_func (bit 13); IOB: IRST  */
		if (is_ce) {
			if (writeflag == MEM_WRITE) {
				d->ce_intr_sr |= 0x2000U;
				xd88_update_irq(d);
			}
		} else if (trig) {
			*sr |= FBUS_SR_IRST;
		}
		return 1;

	case 0xfc4:	/*  Clear IRST  */
		if (trig)
			*sr &= (uint8_t) ~FBUS_SR_IRST;
		return 1;
	}

	/*  CE-only local memory map & interrupt registers:  */
	if (is_ce) {
		if (off >= 0xf00U && off < 0xf20U && (off & 3U) == 0) {
			/*  CE message interrupt trigger [0..7]  */
			if (writeflag == MEM_WRITE) {
				d->ce_msg_intr_sr |=
				    (uint8_t) (1U << ((off - 0xf00U) >> 2));
				xd88_update_irq(d);
			}
			return 1;
		}

		switch (off) {
		case 0x80c:	/*  Memory Map address latch mirror (RO)  */
			if (writeflag == MEM_READ)
				*odatap = d->mem_map_addr & 0xff800000U;
			return 1;

		case 0x810:	/*  Memory Map 8 MB block index [31:23]  */
			if (writeflag == MEM_WRITE)
				d->mem_map_addr =
				    (uint32_t) idata & 0xff800000U;
			else
				*odatap = d->mem_map_addr & 0xff800000U;
			return 1;

		case 0x817: {	/*  Memory Map RAM data byte  */
			unsigned int idx = (d->mem_map_addr >> 23) & 0x1ffU;
			if (writeflag == MEM_WRITE)
				d->mem_map_ram[idx] = (uint8_t) idata;
			else
				*odatap = d->mem_map_ram[idx];
			return 1;
		}

		case 0x81b:	/*  CE Memory Config / Control  */
			if (writeflag == MEM_WRITE) {
				d->mem_ctl = (uint8_t) (idata & 0x8fU);
				if ((d->mem_ctl & 0x80U) != 0 && d->rom0)
					xd88_set_rom0(d, false);
			} else {
				*odatap = (uint8_t) (d->mem_ctl |
				    d->mem_size_bits);
			}
			return 1;

		case 0x822:	/*  CEintr_sr (16-bit R)  */
			if (writeflag == MEM_READ)
				*odatap = xd88_ce_intr_status(d);
			return 1;

		case 0x826:	/*  CEintr_msk (16-bit R/W)  */
			if (writeflag == MEM_WRITE) {
				d->ce_intr_msk = (uint16_t) (idata & 0x3fffU);
				xd88_update_irq(d);
			} else {
				*odatap = d->ce_intr_msk;
			}
			return 1;

		case 0x82a:	/*  CEintr_clr (16-bit W)  */
			if (writeflag == MEM_WRITE) {
				d->ce_intr_sr &= (uint16_t) ~idata;
				xd88_update_irq(d);
			} else {
				*odatap = d->ce_intr_2a;
			}
			return 1;

		case 0x82b:	/*  CE Xilinx LCA bitstream data port  */
			if (writeflag == MEM_WRITE)
				d->ce_status |= 0x07U;
			return 1;

		case 0x82e:	/*  CEintr_set (16-bit W)  */
			if (writeflag == MEM_WRITE) {
				d->ce_intr_sr |= (uint16_t) (idata & 0x3fffU);
				xd88_update_irq(d);
			}
			return 1;

		case 0x833:	/*  CEmsg_intr_sr (8-bit R)  */
			if (writeflag == MEM_READ)
				*odatap = d->ce_msg_intr_sr;
			return 1;

		case 0x83b:	/*  CEmsg_intr_clr (8-bit W)  */
			if (writeflag == MEM_WRITE) {
				d->ce_msg_intr_sr &= (uint8_t) ~idata;
				xd88_update_irq(d);
			}
			return 1;
		}
	} else {
		/*  IOB-specific FBUS CSRs:  */
		if (off >= 0x810U && off <= 0x813U) {
			/*  IOBlocal_bar (32-bit big-endian, byte or word R/W)  */
			if (len == 4 && off == 0x810U) {
				if (writeflag == MEM_WRITE)
					d->iob_local_bar = (uint32_t) idata;
				else
					*odatap = d->iob_local_bar;
			} else if (len == 1) {
				unsigned int shift = (3U - (off & 3U)) * 8U;
				if (writeflag == MEM_WRITE) {
					d->iob_local_bar =
					    (d->iob_local_bar &
					    ~(0xffU << shift)) |
					    (((uint32_t) idata & 0xffU) <<
					    shift);
				} else {
					*odatap = (d->iob_local_bar >> shift) &
					    0xffU;
				}
			}
			return 1;
		}
		if (off >= 0x818U && off <= 0x81bU) {
			/*  IOBftv_bar (32-bit big-endian, byte or word R/W)  */
			if (len == 4 && off == 0x818U) {
				if (writeflag == MEM_WRITE)
					d->iob_ftv_bar = (uint32_t) idata;
				else
					*odatap = d->iob_ftv_bar;
			} else if (len == 1) {
				unsigned int shift = (3U - (off & 3U)) * 8U;
				if (writeflag == MEM_WRITE) {
					d->iob_ftv_bar =
					    (d->iob_ftv_bar &
					    ~(0xffU << shift)) |
					    (((uint32_t) idata & 0xffU) <<
					    shift);
				} else {
					*odatap = (d->iob_ftv_bar >> shift) &
					    0xffU;
				}
			}
			return 1;
		}

		switch (off) {
		case 0x822:	/*  IOBgenint_sr (16-bit R, active-low)  */
			if (writeflag == MEM_READ)
				*odatap = d->iob_genint_sr;
			return 1;

		case 0x82b:	/*  IOB Xilinx LCA data / VME BERR clear  */
			if (writeflag == MEM_WRITE) {
				d->iob_stat |= 0x1cU;
				if ((idata & 0x04U) != 0)
					d->iob_vmeint_sr |= 0x0800U;
			}
			return 1;

		case 0x832:	/*  IOBvmeint_sr (16-bit R, active-low)  */
			if (writeflag == MEM_READ)
				*odatap = d->iob_vmeint_sr;
			return 1;

		case 0x837:	/*  IOBintr_dest (8-bit R/W)  */
			if (writeflag == MEM_WRITE)
				d->iob_intr_dest = (uint8_t) idata;
			else
				*odatap = d->iob_intr_dest;
			return 1;

		case 0x83a:	/*  IOBintsent_sr (16-bit R, active-low)  */
			if (writeflag == MEM_READ)
				*odatap = d->iob_intsent_sr;
			return 1;

		case 0x83e:	/*  IOBintsent_clr (16-bit W)  */
			if (writeflag == MEM_WRITE) {
				d->iob_intsent_sr |= (uint16_t) idata;
				xd88_iob_deliver_pending(d);
			}
			return 1;
		}
	}

	if (writeflag == MEM_WRITE) {
		if (len == 4) {
			if (is_ce)
				d->fbus_local_regs[off >> 2] = (uint32_t) idata;
			else
				d->iob_regs[off >> 2] = (uint32_t) idata;
		}
		debugmsg_cpu(cpu, d->subsys, "fbus", VERBOSITY_DEBUG,
		    "slot%d write +0x%03x (len=%zu) = 0x%llx",
		    slot, off, len, (unsigned long long) idata);
	} else {
		if (len == 4)
			*odatap = is_ce ? d->fbus_local_regs[off >> 2] :
			    d->iob_regs[off >> 2];
		debugmsg_cpu(cpu, d->subsys, "fbus", VERBOSITY_DEBUG,
		    "slot%d read  +0x%03x (len=%zu) -> 0x%llx",
		    slot, off, len, (unsigned long long) *odatap);
	}
	return 1;
}

DEVICE_ACCESS(xd88_fbus)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint32_t addr = (uint32_t) (XD88_FBUS_BASE + relative_addr);
	uint64_t idata = 0, odata = 0;

	(void) mem;
	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	if (addr >= 0xfdfe0000U) {
		int slot = (int) ((addr - 0xfdfe0000U) >> 12);
		uint32_t off = addr & 0xfffU;

		if (slot == 0) {
			/*  Broadcall / Broadcast slot 0:  */
			if (off == 0x80b && writeflag == MEM_READ) {
				odata = (uint8_t) (d->ce_fbus_esr |
				    d->iob_fbus_esr);
			} else if (off == 0xfe4 && writeflag == MEM_WRITE) {
				if ((d->ce_fbus_icr & FBUS_ICR_BC) == 0) {
					d->ce_fbus_esr = FBUS_ESR_ADR;
					return 0;
				}
				d->ce_fbus_sr &= (uint8_t) ~FBUS_SR_MSPC;
				d->iob_fbus_sr &= (uint8_t) ~FBUS_SR_MSPC;
			} else if (off == 0xfe0 && writeflag == MEM_WRITE) {
				if ((d->ce_fbus_icr & FBUS_ICR_BC) == 0) {
					d->ce_fbus_esr = FBUS_ESR_ADR;
					return 0;
				}
				d->ce_fbus_sr |= FBUS_SR_MSPC;
				d->iob_fbus_sr |= FBUS_SR_MSPC;
			} else {
				d->ce_fbus_esr = FBUS_ESR_ADR;
				return 0;
			}
		} else if (slot == 31 || slot == XD88_CE_SLOT) {
			if (!xd88_fbus_board_access(cpu, d, XD88_CE_SLOT, off,
			    writeflag, len, idata, &odata, 1))
				return 0;
		} else if (slot == XD88_IOB_SLOT) {
			if (!xd88_fbus_board_access(cpu, d, XD88_IOB_SLOT, off,
			    writeflag, len, idata, &odata, 0))
				return 0;
		} else {
			/*  Empty FBUS slot: bus error (no OFFBRD|BTO noise
			    during fbus_scan).  */
			d->ce_fbus_esr = FBUS_ESR_ADR;
			return 0;
		}
	} else {
		debugmsg_cpu(cpu, d->subsys, "fbus", VERBOSITY_DEBUG,
		    "unmapped fbus %s 0x%08x (len=%zu val=0x%llx)",
		    writeflag == MEM_WRITE ? "write" : "read",
		    addr, len, (unsigned long long) idata);
		d->ce_fbus_esr = FBUS_ESR_OFFBRD | FBUS_ESR_BTO;
		return 0;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}


/*****************************************************************************
 *  Tick & Public Init
 */

DEVICE_TICK(xd88)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	xd88_dp8571_poll(d, cpu);
	xd88_esp_poll(d);
	xd88_scc_poll_console(&d->ce_scc);
	xd88_lance_poll_net(d);
}

void dev_xd88_set_rom(struct xd88_data *d, const unsigned char *image,
	size_t len)
{
	if (d == NULL || image == NULL || len == 0)
		return;
	if (len > XD88_ROM_SIZE)
		len = XD88_ROM_SIZE;
	memset(d->rom, 0xff, XD88_ROM_SIZE);
	memcpy(d->rom, image, len);
	memcpy(d->rom_at_0, d->rom, XD88_ROM_SIZE);
	xd88_set_rom0(d, true);
}

void dev_xd88_set_switches(struct xd88_data *d, uint8_t sw)
{
	if (d != NULL)
		d->ce_switches = sw;
}

uint8_t dev_xd88_get_switches(struct xd88_data *d)
{
	return d != NULL ? d->ce_switches : (uint8_t) XD88_DEFAULT_SWITCHES;
}

/*  Update live DIP switches and persist to machine.json when loaded from one.  */
static void xd88_apply_runtime_switches(struct machine *m,
	struct xd88_data *d, uint8_t sw)
{
	char *err = NULL;
	bool saved;

	d->ce_switches = sw;
	saved = machine_config_persist_dip_switches(m, (int) sw, &err);

	if (err != NULL) {
		debugmsg(d->subsys, "switches", VERBOSITY_WARNING,
		    "DIP switches set to 0x%02x (could not save: %s)",
		    sw, err);
		if (m->display_md.n_fb_windows > 0)
			display_message(m, "DIP switches: 0x%02x (not saved: %s)",
			    sw, err);
		free(err);
	} else if (saved) {
		debugmsg(d->subsys, "switches", VERBOSITY_INFO,
		    "DIP switches set to 0x%02x (saved to %s; takes effect on reset)",
		    sw, m->config_path);
		if (m->display_md.n_fb_windows > 0)
			display_message(m, "DIP switches: 0x%02x (saved; "
			    "takes effect on Reset)", sw);
	} else {
		debugmsg(d->subsys, "switches", VERBOSITY_INFO,
		    "DIP switches set to 0x%02x (in memory only; takes effect on reset)",
		    sw);
		if (m->display_md.n_fb_windows > 0)
			display_message(m, "DIP switches: 0x%02x (in memory "
			    "only; takes effect on Reset)", sw);
	}
}

static bool xd88_sw_verbose_checked(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	(void) m;
	return (d->ce_switches & XD88_SW_VERBOSE) != 0;
}

static void xd88_sw_verbose_toggle(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint8_t sw = d->ce_switches;

	/*  Avoid landing on an invalid 0xc0 early-diagnostic code:  */
	if ((sw & XD88_SW_MODE_MASK) == XD88_SW_MODE_MASK)
		sw = (uint8_t) ((sw & 0x3fU) | XD88_SW_MODE_MANUAL);
	sw ^= XD88_SW_VERBOSE;
	xd88_apply_runtime_switches(m, d, sw);
}

static bool xd88_sw_autoboot_checked(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	(void) m;
	return (d->ce_switches & XD88_SW_MODE_MASK) == 0;
}

static void xd88_sw_autoboot_toggle(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint8_t sw = d->ce_switches;

	if ((sw & XD88_SW_MODE_MASK) == 0)
		sw = (uint8_t) ((sw & 0x3fU) | XD88_SW_MODE_MANUAL);
	else
		sw = (uint8_t) (sw & 0x3fU);
	xd88_apply_runtime_switches(m, d, sw);
}

static bool xd88_sw_boot_lan_checked(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	(void) m;
	return (d->ce_switches & XD88_SW_MODE_MASK) != XD88_SW_MODE_MASK &&
	    (d->ce_switches & XD88_SW_BOOT_LAN) != 0;
}

static void xd88_sw_boot_lan_toggle(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint8_t sw = d->ce_switches;

	if ((sw & XD88_SW_MODE_MASK) == XD88_SW_MODE_MASK)
		sw = (uint8_t) ((sw & 0x1fU) | XD88_SW_BOOT_LAN);
	else
		sw ^= XD88_SW_BOOT_LAN;
	xd88_apply_runtime_switches(m, d, sw);
}

static bool xd88_sw_setup_menu_checked(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	(void) m;
	return d->ce_switches == XD88_SW_SETUP_MENU;
}

static void xd88_sw_setup_menu_toggle(struct machine *m, void *extra)
{
	struct xd88_data *d = (struct xd88_data *) extra;
	uint8_t sw = (d->ce_switches == XD88_SW_SETUP_MENU) ?
	    (uint8_t) XD88_DEFAULT_SWITCHES : (uint8_t) XD88_SW_SETUP_MENU;

	xd88_apply_runtime_switches(m, d, sw);
}

int dev_xd88_console_handle(struct xd88_data *d)
{
	return d != NULL ? d->ce_scc.ch[1].console_handle : -1;
}

struct xd88_data *dev_xd88_init(struct machine *machine)
{
	struct xd88_data *d;
	struct memory *mem = machine->memory;
	struct m8820x_cmmu *cmmu;
	char tmpstr[128];
	int i;

	CHECK_ALLOCATION(d = (struct xd88_data *) calloc(1, sizeof(*d)));
	d->subsys = debugmsg_register_subsystem("xd88");
	d->machine = machine;
	d->cpu = machine->cpus[0];
	d->ram_size = (uint64_t) machine->physical_ram_in_mb * 1048576ULL;

	CHECK_ALLOCATION(d->rom = (uint8_t *) calloc(1, XD88_ROM_SIZE));
	CHECK_ALLOCATION(d->rom_at_0 = (uint8_t *) calloc(1, XD88_ROM_SIZE));
	CHECK_ALLOCATION(d->iob_lanram = (uint8_t *) calloc(1, 0x40000U));
	memset(d->rom, 0xff, XD88_ROM_SIZE);
	memset(d->rom_at_0, 0xff, XD88_ROM_SIZE);

	/*  CE board defaults: Master CE (bit 7 = 0x80), 1 Code + 1 Data CMMU,
	    verbose serial console on CE board Port 1 (9600 baud).  */
	d->ce_ctl = 0x00;
	d->ce_status = 0x87;		/*  [7:6]=10 Master CE; [2:0]=LCA ready  */
	d->ce_cmmu_mask = 0x11;		/*  Code CMMU 0 + Data CMMU 0  */
	d->ce_switches = (machine->dip_switches >= 0 &&
	    machine->dip_switches <= 0xff) ?
	    (uint8_t) machine->dip_switches : (uint8_t) XD88_DEFAULT_SWITCHES;
	d->ce_led = 0xff;
	d->iob_stat = 0x1c;		/*  PONSW=0, LCA_INIT|LCA_BSY|LCA_DONE  */
	d->iob_genint_sr = 0xffffU;
	d->iob_vmeint_sr = 0xffffU;
	d->iob_intsent_sr = 0xffffU;
	d->iob_vme_slotreg = 0xf7U;

	/*  Tektronix FBUS board ID PROMs (32 bytes with 16-bit checksum):  */
	xd88_build_idprom(d->ce_idprom,  "Tek 6710541-00  XD88 CE");
	xd88_build_idprom(d->iob_idprom, "Tek 6710538-00  XD88 IOB");

	/*  CE DRAM size straps in 0xfdfff81b[5:4]:
	    0x20 = 8 MB, 0x30 = 16 MB, 0x00 = 32 MB, 0x10 = 64 MB.  */
	if (machine->physical_ram_in_mb <= 8)
		d->mem_size_bits = 0x20;
	else if (machine->physical_ram_in_mb <= 16)
		d->mem_size_bits = 0x30;
	else if (machine->physical_ram_in_mb <= 32)
		d->mem_size_bits = 0x00;
	else
		d->mem_size_bits = 0x10;

	INTERRUPT_CONNECT(d->cpu->path, d->cpu_irq);
	d->cpu->cd.m88k.immediate_irq = true;

	/*  Two MC88200 CMMUs: Data CMMU 0 at 0xfff00000 (ID 0, cmmu[1]),
	    Code CMMU 0 at 0xfff04000 (ID 4, cmmu[0]).  */
	for (i = 0; i < 2; i++) {
		uint64_t addr = (i == 0) ? XD88_CMMU_I_ADDR : XD88_CMMU_D_ADDR;
		uint32_t id = (i == 0) ? 0x04U : 0x00U;

		CHECK_ALLOCATION(cmmu = (struct m8820x_cmmu *)
		    calloc(1, sizeof(*cmmu)));
		d->cpu->cd.m88k.cmmu[i] = cmmu;
		cmmu->reg[CMMU_IDR] = (id << 24) | (M88200_ID << 21) | (9 << 16);
		cmmu->reg[CMMU_SAPR] = 0x00000040U;	/*  CI=1 on reset  */
		cmmu->reg[CMMU_UAPR] = 0x00000040U;	/*  CI=1 on reset  */
		cmmu->batc[8] = BATC8;
		cmmu->batc[9] = BATC9;
		snprintf(tmpstr, sizeof(tmpstr), "m8820x addr=0x%llx addr2=%i",
		    (unsigned long long) addr, i);
		device_add(machine, tmpstr);
	}
	memory_device_register(mem, "xd88_cmmu_gap_i", 0xfff01000ULL,
	    0x3000ULL, dev_xd88_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "xd88_cmmu_gap_d", 0xfff05000ULL,
	    0x3000ULL, dev_xd88_nop_access, d, DM_DEFAULT, NULL);

	/*  CE Z85C30 SCC (Port 1 = Channel A as main console) and IOB SCC:  */
	xd88_scc_init(&d->ce_scc, machine, "ce_scc", 1, xd88_ce_scc_irq, d);
	xd88_scc_init(&d->iob_scc, machine, "iob_scc", 0, xd88_iob_scc_irq, d);
	xd88_dmac_init(&d->dmac_a);
	xd88_dmac_init(&d->dmac_b);
	xd88_dp8571_init(&d->iob_dp8571);
	xd88_esp_reset(d);
	d->iob_lance.csr[0] = LANCE_CSR0_STOP;
	net_generate_unique_mac(machine, d->iob_lance.nic.mac_address);
	xd88_x2444_init(&d->iob_nvram, d->iob_lance.nic.mac_address,
	    machine->nvram_filename);
	if (machine->emul != NULL && machine->emul->net != NULL)
		net_add_nic(machine->emul->net, &d->iob_lance.nic);
	machine->main_console_handle = d->ce_scc.ch[1].console_handle;

	/*  Unmapped physical memory above DRAM raises bus error (DACC):  */
	if (d->ram_size < XD88_FBUS_BASE) {
		memory_device_register(mem, "xd88_unmapped", d->ram_size,
		    XD88_FBUS_BASE - d->ram_size, dev_xd88_berr_access, d,
		    DM_DEFAULT, NULL);
	}

	/*  Boot EPROM at 0xfe000000 (256 KB):  */
	memory_device_register(mem, "xd88_rom", XD88_ROM_BASE, XD88_ROM_SIZE,
	    dev_xd88_rom_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);

	/*  CE board local I/O (0xfff10000..0xfff1bfff):  */
	memory_device_register(mem, "xd88_ce_io", XD88_CE_IO_BASE,
	    XD88_CE_IO_SIZE, dev_xd88_ce_io_access, d, DM_DEFAULT, NULL);

	/*  Futurebus CSR & geographic slot space (0xfd000000..0xfdffffff):  */
	memory_device_register(mem, "xd88_fbus", XD88_FBUS_BASE,
	    XD88_FBUS_SIZE, dev_xd88_fbus_access, d, DM_DEFAULT, NULL);

	machine_add_tickfunction(machine, dev_xd88_tick, d, XD88_TICK_SHIFT);

	/*  Expose DIP switches to the debugger settings and runtime menu:  */
	settings_add(machine->settings, "dip_switches", 1,
	    SETTINGS_TYPE_UINT8, SETTINGS_FORMAT_HEX8,
	    (void *) &d->ce_switches);
	machine_add_toggle(machine, "DIP Switches",
	    "Verbose POST & SCSI diagnostics",
	    xd88_sw_verbose_toggle, xd88_sw_verbose_checked, d);
	machine_add_toggle(machine, "DIP Switches",
	    "Auto-boot on power-up",
	    xd88_sw_autoboot_toggle, xd88_sw_autoboot_checked, d);
	machine_add_toggle(machine, "DIP Switches",
	    "Auto-boot from LAN (instead of SCSI)",
	    xd88_sw_boot_lan_toggle, xd88_sw_boot_lan_checked, d);
	machine_add_toggle(machine, "DIP Switches",
	    "Power-up Mode Setup Menu (0xdb)",
	    xd88_sw_setup_menu_toggle, xd88_sw_setup_menu_checked, d);

	return d;
}
