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
 *  COMMENT: DEC 3000 (TURBOchannel Alpha) I/O space
 *
 *  The whole TURBOchannel I/O space of a DEC 3000/400 (physical 1.0000.0000
 *  to 1.FFFF.FFFF): CPU accesses through dense and sparse space are turned
 *  into longword TURBOchannel accesses (with a byte mask) to the slots:
 *
 *	slots 3..5	TURBOchannel options 0..2 (none yet: bus timeout)
 *	slot 6		dual SCSI ASIC (TCDS) with two 53C94s, TURBOchannel
 *			ASIC CSRs
 *	slot 7		IOCTL ASIC: system FEPROM, IOCTL registers, Ethernet
 *			address ROM, LANCE (TODO), 2 x SCC, DS1287 RTC,
 *			79C30A (TODO)
 *
 *  The SCCs and the RTC are the DECstation devices (dev_scc, dev_mc146818),
 *  registered in a memory object of their own at their IOCTL offsets; the
 *  53C94s are dev_asc, each in a memory object of its own. SCSI bus A
 *  has the disk images with IDs 0..7, bus B those with IDs 8..15.
 *
 *  Interrupts: the IOCTL's SIR (masked by SIMR) is TURBOchannel interrupt
 *  line 7, the TCDS's CIR (masked by IMER) line 6; the TURBOchannel lines (masked by IMR for the option slots) go
 *  to the CPU's irq_h[3]; uncorrectable errors in the IR to irq_h[4]. The
 *  RTC is connected to irq_h[1] by the machine.
 *
 *  Reference: DEC 3000 300/400/500/600/700/800/900 AXP Models System
 *  Programmer's Manual (EK-D3SYS-PM.B01), chapters 2, 3, 4, 7, 8, 9,
 *  appendix A.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


#define	DEC3000_IO_BASE		0x100000000ULL
#define	DEC3000_IO_LENGTH	0x100000000ULL

#define	ROM_SIZE		(256 * 1024)

/*  TURBOchannel interrupt lines (IOSLOT/IR bit numbers):  */
#define	TC_LINE_SCSI		6
#define	TC_FIRST_OPTION_SLOT	3	/*  TC0..TC2 are slots 3..5 (400)  */
#define	N_OPTION_SLOTS		3
#define	TC_LINE_IOCTL		7

/*  IR error bits:  */
#define	IR_TIMEOUT		0x08000000
#define	IR_ERRORS		0xfff80000
#define	IR_CORRECTED		0x02000000

/*  Offsets in the IOCTL (slot 7):  */
#define	IOCTL_ROM		0x000000
#define	IOCTL_REGS		0x040000
#define	IOCTL_ESAR		0x080000
#define	IOCTL_LANCE		0x0c0000
#define	IOCTL_SCC0		0x100000
#define	IOCTL_SCC1		0x180000
#define	IOCTL_RTC		0x200000
#define	IOCTL_ISDN		0x240000

/*  IOCTL registers (offset >> 4):  */
#define	IOCTL_LDP		(0x020 >> 4)	/*  LANCE DMA pointer  */
#define	IOCTL_COMM_TX		(0x030 >> 4)	/*  SCC DMA pointers  */
#define	IOCTL_COMM_RX		(0x040 >> 4)
#define	IOCTL_PRT_TX		(0x050 >> 4)
#define	IOCTL_PRT_RX		(0x060 >> 4)
#define	IOCTL_ISDN_TX		(0x080 >> 4)	/*  ISDN DMA pointers  */
#define	IOCTL_ISDN_TX_NEXT	(0x090 >> 4)
#define	IOCTL_ISDN_RX		(0x0a0 >> 4)
#define	IOCTL_ISDN_RX_NEXT	(0x0b0 >> 4)
#define	IOCTL_SSR		(0x100 >> 4)
#define	IOCTL_SIR		(0x110 >> 4)
#define	IOCTL_SIMR		(0x120 >> 4)
#define	IOCTL_SAR		(0x130 >> 4)
#define	IOCTL_ISDN_TX_DATA	(0x140 >> 4)
#define	IOCTL_ISDN_RX_DATA	(0x150 >> 4)
#define	N_IOCTL_REGS		32

#define	SSR_ROM_SINGLE		(1 << 26)
#define	SSR_ROM_SELECT		(1 << 9)	/*  TODO: and <7>?  */
#define	SSR_LANCE_DMA		(1 << 16)
#define	SSR_ISDN_TX_DMA		(1 << 20)
#define	SSR_ISDN_RX_DMA		(1 << 19)
#define	SIR_ISDN_TX_LOAD	(1 << 22)
#define	SIR_ISDN_RX_LOAD	(1 << 21)
#define	SIR_ISDN_OVERRUN	(1 << 20)
#define	SIR_ALT_CONSOLE		(1 << 3)
#define	SIR_ISDN		13		/*  79C30A INT  */

/*  79C30A D channel FIFOs: transmit, as in the chip; receive, a whole
    packet (the chip's has 8 bytes, emptied while the packet comes in).  */
#define	ISDN_DTX_SIZE		8
#define	ISDN_DRX_SIZE		300

/*
 *  SCC DMA, for channel B of SCC 0 (communication port) and of SCC 1
 *  (printer port): enables in SSR, events in SIR.
 */
static const struct {
	int		tx_ptr, rx_ptr;
	uint32_t	tx_en, rx_en;
	uint32_t	tx_end, rx_half, rx_overrun;
} scc_dma_bits[2] = {
	{ IOCTL_COMM_TX, IOCTL_COMM_RX, 1U << 31, 1 << 30,
	  1U << 31, 1 << 29, 1 << 28 },
	{ IOCTL_PRT_TX, IOCTL_PRT_RX, 1 << 29, 1 << 28,
	  1 << 27, 1 << 25, 1 << 24 }
};


struct dec3000_data {
	struct machine		*machine;

	/*  Devices behind the IOCTL, at their IOCTL offsets:  */
	struct memory		*ioctl_mem;

	unsigned char		sysrom[ROM_SIZE];
	unsigned char		iorom[ROM_SIZE];
	int			have_sysrom, have_iorom;
	int			n_banks;	/*  32 MB each  */

	/*  TURBOchannel ASIC:  */
	uint32_t		ioslot;
	uint32_t		tcconfig;
	uint32_t		fadr, tcereg;
	int			err_locked;
	uint32_t		imr;		/*  <5:0>, 1 = disabled  */
	uint32_t		ir_errors;	/*  <31:19>  */
	uint32_t		tc_lines;	/*  <8:0>  */
	int64_t			tcreset_end;	/*  in instructions  */
	uint32_t		mcr[8];
	uint32_t		sgmap[32768];
	struct interrupt	irq_io;		/*  cpu irq_h[3]  */
	struct interrupt	irq_err;	/*  cpu irq_h[4]  */
	struct interrupt	irq_corr;	/*  cpu irq_h[2]  */
	int			irq_io_on, irq_err_on, irq_corr_on;

	/*  IOCTL:  */
	uint32_t		ioctl_reg[N_IOCTL_REGS];
	uint32_t		sir_dev;	/*  SIR<15:0>, from devices  */
	int			isdn_next_valid[2];	/*  TX, RX  */
	int			isdn_dma_wait[2];
	unsigned char		esar[32];
	void			*scc[2];
	struct cpu		*cpu;		/*  for DMA  */

	/*  TURBOchannel option cards (TC0..TC2), at TC address 0 of their
	    own address spaces (NULL for an empty slot):  */
	struct memory		*slot_mem[N_OPTION_SLOTS];

	/*  TCDS:  */
	struct memory		*scsi_mem[2];
	void			*asc[2];
	int			asc_irq[2];
	uint32_t		tcds_cir;
	uint32_t		tcds_imer;
	uint32_t		tcds_sda[2], tcds_dic[2];
	uint32_t		tcds_dud0[2], tcds_dud1[2];
	uint32_t		tcds_buf[2][32];

	/*  AMD 79C30A (ISDN/audio):  */
	uint8_t			isdn_cr;		/*  indirect address  */
	int			isdn_idx;
	uint8_t			isdn_ind[256][16];
	uint8_t			isdn_brx[2];		/*  BBRB, BCRB  */
	uint8_t			isdn_ir;		/*  interrupt register  */
	uint8_t			isdn_dsr1, isdn_dsr2, isdn_der;
	uint8_t			isdn_dtx[ISDN_DTX_SIZE];	/*  DCTB  */
	int			isdn_dtx_n;
	uint8_t			isdn_drx[ISDN_DRX_SIZE];	/*  DCRB  */
	int			isdn_drx_n;
	int			isdn_drx_end;	/*  bytes up to a packet's end  */

};


/*****************************************************************************
 *
 *  Interrupts
 */

static void update_cpu_irqs(struct dec3000_data *d)
{
	uint32_t lines = d->tc_lines & ~(d->imr & 0x3f) & 0x1ff;
	int io = lines != 0;
	int err = (d->ir_errors & IR_ERRORS & ~IR_CORRECTED) != 0;
	int corr = (d->ir_errors & IR_CORRECTED) != 0;

	if (io != d->irq_io_on) {
		if (io)
			INTERRUPT_ASSERT(d->irq_io);
		else
			INTERRUPT_DEASSERT(d->irq_io);
		d->irq_io_on = io;
	}
	if (err != d->irq_err_on) {
		if (err)
			INTERRUPT_ASSERT(d->irq_err);
		else
			INTERRUPT_DEASSERT(d->irq_err);
		d->irq_err_on = err;
	}
	if (corr != d->irq_corr_on) {
		if (corr)
			INTERRUPT_ASSERT(d->irq_corr);
		else
			INTERRUPT_DEASSERT(d->irq_corr);
		d->irq_corr_on = corr;
	}
}

static void set_tc_line(struct dec3000_data *d, int line, int on)
{
	if (on)
		d->tc_lines |= 1 << line;
	else
		d->tc_lines &= ~(1 << line);
	update_cpu_irqs(d);
}

/*  The IOCTL interrupts the TURBOchannel ASIC if SIR & SIMR:  */
static void update_ioctl_irq(struct dec3000_data *d)
{
	uint32_t sir = (d->ioctl_reg[IOCTL_SIR] & 0xffff0000) | d->sir_dev;

	set_tc_line(d, TC_LINE_IOCTL, (sir & d->ioctl_reg[IOCTL_SIMR]) != 0);
}

/*  Device interrupts into SIR<15:0>: "<machine>.dec3000.<bit>"  */
static void ioctl_irq_assert(struct interrupt *interrupt)
{
	struct dec3000_data *d = (struct dec3000_data *) interrupt->extra;
	if (!(d->sir_dev & (1 << interrupt->line))) {
		d->sir_dev |= 1 << interrupt->line;
		update_ioctl_irq(d);
	}
}
static void ioctl_irq_deassert(struct interrupt *interrupt)
{
	struct dec3000_data *d = (struct dec3000_data *) interrupt->extra;
	if (d->sir_dev & (1 << interrupt->line)) {
		d->sir_dev &= ~(1 << interrupt->line);
		update_ioctl_irq(d);
	}
}


/*  A TURBOchannel timeout (nothing in a slot, or a register that doesn't
    respond): latched in IR and the error registers.  */
static void tc_timeout(struct dec3000_data *d, uint32_t tc_addr, int slot,
	int writeflag)
{
	d->ir_errors |= IR_TIMEOUT;
	if (!d->err_locked) {
		d->fadr = tc_addr & 0x07ffffff;
		d->tcereg = (slot & 0xf) | 0x80 | (writeflag? 0x40000000 : 0);
		d->err_locked = 1;
	}
	update_cpu_irqs(d);
}


/*****************************************************************************
 *
 *  Devices behind the IOCTL (registered in d->ioctl_mem)
 */

static int sub_access(struct memory *mem, struct cpu *cpu,
	uint64_t addr, unsigned char *data, size_t len, int writeflag)
{
	int i;

	for (i = 0; i < mem->n_mmapped_devices; i++) {
		struct memory_device *dev = &mem->devices[i];
		if (addr >= dev->baseaddr && addr + len <= dev->endaddr)
			return dev->f(cpu, mem, addr - dev->baseaddr, data,
			    len, writeflag, dev->extra);
	}
	return 0;
}

/*  An 8-bit device on byte lane 'lane' of a bus:  */
static void byte_device(struct memory *mem, struct cpu *cpu,
	uint32_t off, int lane, uint32_t *val, int bytemask, int writeflag)
{
	unsigned char b;

	if (writeflag) {
		if (!(bytemask & (1 << lane)))
			return;
		b = *val >> (8 * lane);
		sub_access(mem, cpu, off + lane, &b, 1, MEM_WRITE);
	} else {
		b = 0;
		sub_access(mem, cpu, off + lane, &b, 1, MEM_READ);
		*val = (uint32_t)b << (8 * lane);
	}
}


static void rom_access(struct dec3000_data *d, uint32_t off, uint32_t *val,
	int writeflag)
{
	unsigned char *rom = (d->ioctl_reg[IOCTL_SSR] & SSR_ROM_SELECT)?
	    d->iorom : d->sysrom;
	int i;

	off &= ROM_SIZE - 1;

	if (writeflag) {
		/*  TODO: flash programming (28F020 commands).  */
		debugmsg(SUBSYS_DEVICE, "dec3000", VERBOSITY_INFO,
		    "FEPROM write 0x%08x to offset 0x%05x ignored",
		    *val, off);
		return;
	}

	if (d->ioctl_reg[IOCTL_SSR] & SSR_ROM_SINGLE) {
		*val = rom[off];
		return;
	}

	/*  Four byte reads, packed into a longword:  */
	*val = 0;
	for (i = 3; i >= 0; i--)
		*val = (*val << 8) | rom[(off & ~3) + i];
}


/*
 *  IOCTL DMA pointers hold physical address <28:2> in bits <31:5> and
 *  <33:29> in bits <4:0>.
 */
static uint64_t dma_ptr_to_addr(uint32_t ptr)
{
	return ((ptr >> 3) & 0x1ffffffc) | ((uint64_t)(ptr & 0x1f) << 29);
}

static uint32_t dma_addr_to_ptr(uint64_t addr)
{
	return ((addr & 0x1ffffffc) << 3) | ((addr >> 29) & 0x1f);
}


/*
 *  SCC DMA: one character per longword, in byte 1. Transmit DMA sends
 *  from the pointer to the end of its 4 KB page, then sets the page end
 *  interrupt, which also stops it until software clears it. Receive DMA
 *  stores each received character, sets the half page interrupt when the
 *  pointer gets to the middle of a page, and stops with an overrun at the
 *  end of the page, until software clears that. Characters are sent at
 *  once (a loopback receiver gets them at once too), so transmit DMA ends
 *  as soon as it is enabled. Other received characters (typed ones) come
 *  one per tick, as from a serial line: OSF/1 switches receive buffers
 *  at the half page interrupt, and loses characters that come too fast.
 *  max is the most characters to receive now (-1 for any number).
 */
static void scc_dma_rx(struct dec3000_data *d, int i, int max)
{
	uint32_t *sir = &d->ioctl_reg[IOCTL_SIR];
	uint32_t *ptr = &d->ioctl_reg[scc_dma_bits[i].rx_ptr];
	unsigned char word[4];
	uint64_t addr;
	int ch;

	if (!(d->ioctl_reg[IOCTL_SSR] & scc_dma_bits[i].rx_en) ||
	    (*sir & scc_dma_bits[i].rx_overrun))
		return;

	addr = dma_ptr_to_addr(*ptr);
	while (max-- != 0 && (ch = dev_scc_dma_rx(d->scc[i])) >= 0) {
		memset(word, 0, sizeof(word));
		word[1] = ch;
		d->cpu->memory_rw(d->cpu, d->cpu->mem, addr, word,
		    sizeof(word), MEM_WRITE, NO_EXCEPTIONS | PHYSICAL);
		addr += sizeof(word);
		if ((addr & 0xfff) == 0x800)
			*sir |= scc_dma_bits[i].rx_half;
		if ((addr & 0xfff) == 0) {
			*sir |= scc_dma_bits[i].rx_overrun |
			    scc_dma_bits[i].rx_half;
			break;
		}
	}
	*ptr = dma_addr_to_ptr(addr);
}

static void scc_dma(struct dec3000_data *d, int rx_max)
{
	uint32_t *sir = &d->ioctl_reg[IOCTL_SIR];
	unsigned char word[4];
	uint64_t addr;
	int i;

	for (i = 0; i < 2; i++) {
		uint32_t *ptr = &d->ioctl_reg[scc_dma_bits[i].tx_ptr];

		if (d->scc[i] == NULL || d->cpu == NULL)
			continue;

		if (d->ioctl_reg[IOCTL_SSR] & scc_dma_bits[i].tx_en &&
		    !(*sir & scc_dma_bits[i].tx_end)) {
			addr = dma_ptr_to_addr(*ptr);
			do {
				d->cpu->memory_rw(d->cpu, d->cpu->mem, addr,
				    word, sizeof(word), MEM_READ,
				    NO_EXCEPTIONS | PHYSICAL);
				dev_scc_dma_tx(d->scc[i], word[1]);
				addr += sizeof(word);
				scc_dma_rx(d, i, -1);
			} while (addr & 0xfff);
			*ptr = dma_addr_to_ptr(addr);
			*sir |= scc_dma_bits[i].tx_end;
		}

		scc_dma_rx(d, i, rx_max);
	}

	update_ioctl_irq(d);
}


static void isdn_dma_frame(struct dec3000_data *d);

DEVICE_TICK(dec3000)
{
	struct dec3000_data *d = (struct dec3000_data *) extra;

	if (d->ioctl_reg[IOCTL_SSR] & (scc_dma_bits[0].rx_en |
	    scc_dma_bits[1].rx_en))
		scc_dma(d, 1);

	/*  One 125 us ISDN frame per tick (16K instructions).  */
	if (d->ioctl_reg[IOCTL_SSR] & (SSR_ISDN_TX_DMA | SSR_ISDN_RX_DMA))
		isdn_dma_frame(d);
}


/*  The base of the LANCE's 128 KB of memory: LDP<31:20,4:0>.  */
static uint64_t lance_dma_base(void *extra)
{
	struct dec3000_data *d = (struct dec3000_data *) extra;

	return dma_ptr_to_addr(d->ioctl_reg[IOCTL_LDP]) & ~(uint64_t)0x1ffff;
}

static void lance_access(struct dec3000_data *d, struct cpu *cpu,
	uint32_t off, uint32_t *val, int bytemask, int writeflag)
{
	unsigned char w[2];

	off = IOCTL_LANCE | (off & 4);
	if (writeflag) {
		if ((bytemask & 3) != 3)
			return;
		w[0] = *val; w[1] = *val >> 8;
		sub_access(d->ioctl_mem, cpu, off, w, 2, MEM_WRITE);
	} else {
		w[0] = w[1] = 0;
		sub_access(d->ioctl_mem, cpu, off, w, 2, MEM_READ);
		*val = w[0] | (w[1] << 8);
	}
}


static void ioctl_regs_access(struct dec3000_data *d, uint32_t off,
	uint32_t *val, int writeflag)
{
	int r = (off >> 4) & (N_IOCTL_REGS - 1);

	if (!writeflag) {
		switch (r) {
		case IOCTL_SIR:
			*val = (d->ioctl_reg[IOCTL_SIR] & 0xffff0000) |
			    d->sir_dev;
			break;
		default:*val = d->ioctl_reg[r];
		}
		return;
	}

	switch (r) {
	case IOCTL_SIR:
		/*  <31:16> are cleared by writing 0; <15:0> are read-only.  */
		d->ioctl_reg[IOCTL_SIR] &= *val | 0xffff;
		break;
	case IOCTL_SAR:
		break;
	case IOCTL_ISDN_TX_NEXT:
	case IOCTL_ISDN_RX_NEXT:
		d->ioctl_reg[r] = *val;
		d->isdn_next_valid[r == IOCTL_ISDN_RX_NEXT] = 1;
		break;
	case IOCTL_ISDN_TX:
	case IOCTL_ISDN_RX:
		d->ioctl_reg[r] = *val;
		d->isdn_dma_wait[r == IOCTL_ISDN_RX] = 0;
		break;
	default:
		d->ioctl_reg[r] = *val;
	}

	if (r == IOCTL_SSR)
		debugmsg(SUBSYS_DEVICE, "dec3000", VERBOSITY_DEBUG,
		    "SSR = 0x%08x", *val);

	/*  Enables, pointers and cleared SIR events may start DMA.  */
	scc_dma(d, 0);
}


/*
 *  The 79C30A's indirect registers and their sizes in bytes (Am79C30A/32A
 *  data sheet, "Microprocessor Access Guide for Indirect Registers"), and
 *  the "perform operations n-m" commands, which go through a range of
 *  them in turn. Unknown commands are taken as 16 bytes.
 */
static const struct {
	uint8_t		cmd, len;
} isdn_regs[] = {
	{ 0x20, 1 }, { 0x21, 1 },			/*  INIT2, INIT  */
	{ 0x41, 1 }, { 0x42, 1 }, { 0x43, 1 }, { 0x44, 1 }, /*  MCR1-4  */
	{ 0x61, 16 }, { 0x62, 16 },			/*  X, R coeff.  */
	{ 0x63, 2 }, { 0x64, 2 }, { 0x65, 2 }, { 0x66, 2 }, /*  GX..STG  */
	{ 0x67, 2 }, { 0x68, 2 },			/*  FTGR, ATGR  */
	{ 0x69, 1 }, { 0x6a, 1 },			/*  MMR1, MMR2  */
	{ 0x6c, 1 }, { 0x6d, 1 }, { 0x6e, 1 },		/*  MMR3, STRA, STRF  */
	{ 0x70, 2 }, { 0x71, 2 },			/*  PEAKX, PEAKR  */
	{ 0x81, 3 }, { 0x82, 3 },			/*  FRAR1-3, SRAR1-3  */
	{ 0x83, 2 }, { 0x84, 2 }, { 0x85, 2 },		/*  TAR, DRLR, DTCR  */
	{ 0x86, 1 }, { 0x87, 1 },			/*  DMR1, DMR2  */
	{ 0x89, 2 },					/*  DRCR  */
	{ 0x8a, 1 }, { 0x8b, 1 },			/*  RNGR1, RNGR2  */
	{ 0x8c, 1 }, { 0x8d, 1 },			/*  FRAR4, SRAR4  */
	{ 0x8e, 1 }, { 0x8f, 1 },			/*  DMR3, DMR4  */
	{ 0x91, 1 }, { 0x92, 1 },			/*  ASR, EFCR  */
	{ 0xa1, 1 }, { 0xa2, 1 }, { 0xa3, 1 }, { 0xa4, 1 }, /*  LSR..LMR2  */
	{ 0xa6, 1 }, { 0xa7, 1 }, { 0xa8, 1 }		/*  MF, MFSB, MFQB  */
};
static const struct {
	uint8_t		cmd, first, last;
} isdn_groups[] = {
	{ 0x45, 0x41, 0x44 },	/*  MCR1-4  */
	{ 0x6b, 0x61, 0x6a },	/*  MAP 1-10  */
	{ 0x88, 0x81, 0x87 },	/*  DLC 1-7  */
	{ 0x90, 0x8c, 0x8f },	/*  DLC 12-15  */
	{ 0xa5, 0xa2, 0xa4 }	/*  LIU 2-4  */
};

static int isdn_reg_len(int cmd)
{
	size_t i;

	for (i = 0; i < sizeof(isdn_regs) / sizeof(isdn_regs[0]); i++)
		if (isdn_regs[i].cmd == cmd)
			return isdn_regs[i].len;
	return 16;
}

/*
 *  The byte that DR reaches as byte idx after CR = cmd, and the number of
 *  bytes of the command. After the last byte, DR goes on with the first
 *  again: the console's register test writes a one-byte register through
 *  DR and reads it back without loading CR again.
 */
static uint8_t *isdn_byte(struct dec3000_data *d, int cmd, int idx,
	int *total)
{
	size_t g;
	int c;

	for (g = 0; g < sizeof(isdn_groups) / sizeof(isdn_groups[0]); g++)
		if (isdn_groups[g].cmd == cmd)
			break;

	if (g == sizeof(isdn_groups) / sizeof(isdn_groups[0])) {
		*total = isdn_reg_len(cmd);
		return &d->isdn_ind[cmd][idx % *total];
	}

	*total = 0;
	for (c = isdn_groups[g].first; c <= isdn_groups[g].last; c++)
		*total += isdn_reg_len(c);
	idx %= *total;
	for (c = isdn_groups[g].first; idx >= isdn_reg_len(c); c++)
		idx -= isdn_reg_len(c);
	return &d->isdn_ind[c][idx];
}


/*
 *  Whether a byte written to the Bb (chan 4) or Bc (5) transmit buffer
 *  comes back in its receive buffer through the MAP's analog loopback:
 *  the chip is active (INIT), MMR3<2> is set, and one of MCR1-3 connects
 *  the channel with the MAP's channel Ba (3). This is what the console's
 *  ANALOG_LOOP test sets up (MMR3 = 04, sidetone off, GX/GR/GER/X/R
 *  bypassed (0 dB, flat), high pass filter and ADC auto-zero off, MCR1 =
 *  43); it then writes the u-law codes 10, 20 and 30 and accepts a code
 *  from 2 below to 10 above. With all gains at 0 dB, the code comes back
 *  as it was. Without the loopback, nothing is received (the receive
 *  buffer keeps its value).
 */
static int isdn_map_loop(struct dec3000_data *d, int chan)
{
	int i;

	if (!(d->isdn_ind[0x21][0] & 3) || !(d->isdn_ind[0x6c][0] & 0x04))
		return 0;

	for (i = 0x41; i <= 0x43; i++) {
		int p1 = d->isdn_ind[i][0] >> 4, p2 = d->isdn_ind[i][0] & 15;
		if ((p1 == 3 && p2 == chan) || (p1 == chan && p2 == 3))
			return 1;
	}
	return 0;
}


/*
 *  The 79C30A's D channel data link controller (DLC), as far as the
 *  console's D channel loopback test needs it, and its interrupts.
 *
 *  Indirect registers used: INIT (0x21), LMR2 (0xa4), DMR1-4 (0x86, 0x87,
 *  0x8e, 0x8f), TAR (0x83), DTCR (0x85), FRAR/SRAR (0x81, 0x82, 0x8c,
 *  0x8d), DRCR (0x89, read only) and ASR (0x91, read only).
 *
 *  Loading the MSB of DTCR sends a packet at once: the TAR bytes (if
 *  DMR1<2>), then DTCR bytes from the transmit FIFO (DCTB). Nothing is
 *  on the S interface, so the packet is only received again in one of
 *  the D channel loopbacks (LMR2<1:0>); it is then taken if its address
 *  matches an enabled FRAR/SRAR pair (DMR1<7:4>, compared as DMR4<7:5>
 *  says) or if none is enabled, and its bytes (with the FCS if DMR3<7>)
 *  go into the receive FIFO (DCRB) at once.
 *
 *  IR bits are set by events whose interrupts are enabled, and cleared
 *  by reading IR; INT (IOCTL SIR<13>) is IR != 0 unless INIT<2>. The
 *  receive threshold interrupt (IR<1>, DMR1<1>) is set again after a
 *  read from DCRB which leaves the threshold (DMR4<1:0>) or more bytes:
 *  the console takes one interrupt per received byte.
 */
static void isdn_update_irq(struct dec3000_data *d)
{
	int on = d->isdn_ir != 0 && !(d->isdn_ind[0x21][0] & 0x04);

	if (on == !!(d->sir_dev & (1 << SIR_ISDN)))
		return;
	if (on)
		d->sir_dev |= 1 << SIR_ISDN;
	else
		d->sir_dev &= ~(1 << SIR_ISDN);
	update_ioctl_irq(d);
}

/*  DSR1 and DSR2 events, which set IR<2> and IR<6> if enabled:  */
static void isdn_dsr1_event(struct dec3000_data *d, uint8_t bits)
{
	uint8_t dmr1 = d->isdn_ind[0x86][0], dmr3 = d->isdn_ind[0x8e][0];

	d->isdn_dsr1 |= bits;
	if (((bits & 0x01) && (dmr3 & 0x01)) ||
	    ((bits & 0x02) && (dmr1 & 0x08)) ||
	    ((bits & 0x40) && (dmr3 & 0x02)))
		d->isdn_ir |= 0x04;
}

static void isdn_dsr2_event(struct dec3000_data *d, uint8_t bits)
{
	static const uint8_t enable[8] = { 0x04, 0x08, 0x40, 0x10, 0x20 };
	uint8_t dmr3 = d->isdn_ind[0x8e][0];
	int i;

	d->isdn_dsr2 |= bits;
	for (i = 0; i < 5; i++)
		if ((bits & (1 << i)) && (dmr3 & enable[i]))
			d->isdn_ir |= 0x40;
}

/*  Receive threshold reached: DSR2<1> and IR<1>.  */
static void isdn_drx_check(struct dec3000_data *d)
{
	int threshold = 1 << (d->isdn_ind[0x8f][0] & 3);

	if (d->isdn_drx_n == 0)
		return;
	isdn_dsr2_event(d, 0x02);
	if (d->isdn_drx_n >= threshold && (d->isdn_ind[0x86][0] & 0x02))
		d->isdn_ir |= 0x02;
}

/*  The HDLC frame check sequence (CRC-16 of X.25), sent LSB first.  */
static uint16_t isdn_fcs(const uint8_t *buf, int len)
{
	uint16_t fcs = 0xffff;
	int i, bit;

	for (i = 0; i < len; i++) {
		fcs ^= buf[i];
		for (bit = 0; bit < 8; bit++)
			fcs = (fcs & 1)? (fcs >> 1) ^ 0x8408 : fcs >> 1;
	}
	return fcs ^ 0xffff;
}

static void isdn_d_receive(struct dec3000_data *d, const uint8_t *buf,
	int len)
{
	uint8_t dmr1 = d->isdn_ind[0x86][0], dmr4 = d->isdn_ind[0x8f][0];
	uint8_t asr = 0;
	uint16_t fcs;
	int n, i;

	if (len < 2)
		return;

	/*  Address recognition: FRARn/SRARn, enabled by DMR1<4+n-1>.  */
	if (dmr1 & 0xf0) {
		for (n = 0; n < 4; n++) {
			uint8_t frar = n < 3? d->isdn_ind[0x81][n] :
			    d->isdn_ind[0x8c][0];
			uint8_t srar = n < 3? d->isdn_ind[0x82][n] :
			    d->isdn_ind[0x8d][0];
			uint8_t mask = (dmr4 & 0x40)? 0xff : 0xfd;
			int first = ((buf[0] ^ frar) & mask) == 0;
			int second = buf[1] == srar;

			if (!(dmr1 & (0x10 << n)))
				continue;
			if (!(dmr4 & 0x20)? (first && second) :
			    (dmr4 & 0x80)? second : first)
				asr |= 1 << n;
		}
		if (asr == 0)
			return;
	}

	n = len + ((d->isdn_ind[0x8e][0] & 0x80)? 2 : 0);
	if (d->isdn_drx_n + n > ISDN_DRX_SIZE) {
		isdn_dsr2_event(d, 0x04);	/*  packet lost  */
		return;
	}
	for (i = 0; i < len; i++)
		d->isdn_drx[d->isdn_drx_n++] = buf[i];
	if (n > len) {
		fcs = isdn_fcs(buf, len);
		d->isdn_drx[d->isdn_drx_n++] = fcs;
		d->isdn_drx[d->isdn_drx_n++] = fcs >> 8;
	}
	d->isdn_drx_end = d->isdn_drx_n;

	d->isdn_ind[0x91][0] = asr;
	d->isdn_ind[0x89][0] = n;
	d->isdn_ind[0x89][1] = n >> 8;
	isdn_dsr1_event(d, 0x01 | 0x02);	/*  valid address, end  */
	isdn_drx_check(d);
}

/*  DTCR's MSB was loaded: send the packet.  */
static void isdn_d_transmit(struct dec3000_data *d)
{
	uint8_t pkt[2 + ISDN_DTX_SIZE];
	int count = d->isdn_ind[0x85][0] | (d->isdn_ind[0x85][1] << 8);
	int len = 0, i;

	if (!(d->isdn_ind[0x21][0] & 3))
		return;

	if (d->isdn_ind[0x86][0] & 0x04) {
		pkt[len++] = d->isdn_ind[0x83][0];
		pkt[len++] = d->isdn_ind[0x83][1];
	}
	if (count > d->isdn_dtx_n)
		count = d->isdn_dtx_n;
	for (i = 0; i < count; i++)
		pkt[len++] = d->isdn_dtx[i];
	memmove(d->isdn_dtx, d->isdn_dtx + count, d->isdn_dtx_n - count);
	d->isdn_dtx_n -= count;
	d->isdn_ind[0x85][0] = d->isdn_ind[0x85][1] = 0;

	d->isdn_dsr1 &= ~0xc0;
	isdn_dsr2_event(d, 0x08 | 0x10);	/*  last byte sent, room  */
	isdn_dsr1_event(d, 0x40);		/*  end of packet sent  */
	if (d->isdn_ind[0x86][0] & 0x01)
		d->isdn_ir |= 0x01;		/*  transmit threshold  */

	if (d->isdn_ind[0xa4][0] & 0x03)
		isdn_d_receive(d, pkt, len);
}

/*  INIT was written: idle mode resets the DLC.  */
static void isdn_init_written(struct dec3000_data *d)
{
	if (d->isdn_ind[0x21][0] & 3)
		return;
	d->isdn_dtx_n = d->isdn_drx_n = d->isdn_drx_end = 0;
	d->isdn_dsr1 = d->isdn_dsr2 = d->isdn_der = 0;
	d->isdn_ir = 0;
}


/*
 *  What the MUX sends out on serial port channel chan (6 Bd, 7 Be, 8 Bf),
 *  given the bytes in[] that came in on Bd, Be and Bf. A channel gets
 *  its data from the highest MCR that names it (MCR3 first); a channel
 *  named in both halves of an MCR is looped back. Only connections
 *  between serial port channels are modelled: others send ff (idle).
 */
static uint8_t isdn_sp_out(struct dec3000_data *d, int chan,
	const uint8_t *in)
{
	int i, src;

	if (!(d->isdn_ind[0x21][0] & 3))
		return 0xff;
	for (i = 0x43; i >= 0x41; i--) {
		int p1 = d->isdn_ind[i][0] >> 4, p2 = d->isdn_ind[i][0] & 15;
		if (p1 == chan)
			src = p2;
		else if (p2 == chan)
			src = p1;
		else
			continue;
		return (src >= 6 && src <= 8)? in[src - 6] : 0xff;
	}
	return 0xff;
}

/*
 *  ISDN DMA in the IOCTL: the 79C30A's serial port (Bd, Be, Bf) to and
 *  from memory, one longword each way per 125 us frame, Bd in <23:16>,
 *  Be in <15:8>, Bf in <7:0>. Each direction (SSR<20> transmit, SSR<19>
 *  receive) has a pointer and a next pointer. At the end of a 4 KB page
 *  the next pointer is loaded and SIR<22> (transmit) or SIR<21> (receive)
 *  is set, asking for a new next pointer. If none was written since the
 *  last load, SIR<20> (overrun) is set and that direction waits, losing
 *  frames, until software writes its pointer or next pointer.
 */
static int isdn_dma_step(struct dec3000_data *d, int rx)
{
	uint32_t *ptr = &d->ioctl_reg[rx? IOCTL_ISDN_RX : IOCTL_ISDN_TX];
	uint32_t next = d->ioctl_reg[rx? IOCTL_ISDN_RX_NEXT :
	    IOCTL_ISDN_TX_NEXT];
	uint32_t load = rx? SIR_ISDN_RX_LOAD : SIR_ISDN_TX_LOAD;

	if (!d->isdn_dma_wait[rx])
		return 1;
	if (!d->isdn_next_valid[rx])
		return 0;
	*ptr = next;
	d->isdn_next_valid[rx] = 0;
	d->isdn_dma_wait[rx] = 0;
	d->ioctl_reg[IOCTL_SIR] |= load;
	return 1;
}

static void isdn_dma_advance(struct dec3000_data *d, int rx)
{
	uint32_t *ptr = &d->ioctl_reg[rx? IOCTL_ISDN_RX : IOCTL_ISDN_TX];
	uint64_t addr = dma_ptr_to_addr(*ptr) + 4;

	*ptr = dma_addr_to_ptr(addr);
	if ((addr & 0xfff) != 0)
		return;
	d->isdn_dma_wait[rx] = 1;
	if (!isdn_dma_step(d, rx))
		d->ioctl_reg[IOCTL_SIR] |= SIR_ISDN_OVERRUN;
}

static void isdn_dma_frame(struct dec3000_data *d)
{
	uint32_t ssr = d->ioctl_reg[IOCTL_SSR], w;
	unsigned char word[4];
	uint8_t in[3];
	int i;

	if (d->cpu == NULL)
		return;

	if ((ssr & SSR_ISDN_TX_DMA) && isdn_dma_step(d, 0)) {
		d->cpu->memory_rw(d->cpu, d->cpu->mem,
		    dma_ptr_to_addr(d->ioctl_reg[IOCTL_ISDN_TX]), word,
		    sizeof(word), MEM_READ, NO_EXCEPTIONS | PHYSICAL);
		d->ioctl_reg[IOCTL_ISDN_TX_DATA] = word[0] | (word[1] << 8) |
		    (word[2] << 16) | ((uint32_t)word[3] << 24);
		isdn_dma_advance(d, 0);
	}

	w = d->ioctl_reg[IOCTL_ISDN_TX_DATA];
	for (i = 0; i < 3; i++)
		in[i] = w >> (16 - 8 * i);
	w = 0;
	for (i = 0; i < 3; i++)
		w |= isdn_sp_out(d, 6 + i, in) << (16 - 8 * i);
	d->ioctl_reg[IOCTL_ISDN_RX_DATA] = w;

	if ((ssr & SSR_ISDN_RX_DMA) && isdn_dma_step(d, 1)) {
		word[0] = w; word[1] = w >> 8; word[2] = w >> 16; word[3] = 0;
		d->cpu->memory_rw(d->cpu, d->cpu->mem,
		    dma_ptr_to_addr(d->ioctl_reg[IOCTL_ISDN_RX]), word,
		    sizeof(word), MEM_WRITE, NO_EXCEPTIONS | PHYSICAL);
		isdn_dma_advance(d, 1);
	}

	update_ioctl_irq(d);
}


/*
 *  The AMD 79C30A's registers: direct registers 0..7 at 4-byte steps; CR
 *  (0) selects an indirect register, whose bytes are then read and
 *  written through DR (1). The data is on byte lane 1 (IOBUS HI), but
 *  reads give it on lanes 0 and 1, and a write with nothing on lane 1
 *  takes lane 0. TODO: the codec, the LIU, the B channels' timing.
 */
static void isdn_access(struct dec3000_data *d, uint32_t off, uint32_t *val,
	int writeflag)
{
	int reg = (off >> 2) & 7, total;
	uint8_t b = 0, *p;

	if (writeflag)
		b = (*val & 0xff00)? (*val >> 8) : *val;

	switch (reg) {
	case 0:	/*  W: CR, R: IR (interrupt register)  */
		if (writeflag) {
			d->isdn_cr = b;
			d->isdn_idx = 0;
		} else {
			b = d->isdn_ir;
			d->isdn_ir = 0;
		}
		break;
	case 1:	/*  DR  */
		p = isdn_byte(d, d->isdn_cr, d->isdn_idx, &total);
		d->isdn_idx = (d->isdn_idx + 1) % total;
		if (!writeflag) {
			b = *p;
			break;
		}
		if (p == &d->isdn_ind[0x89][0] || p == &d->isdn_ind[0x89][1] ||
		    p == &d->isdn_ind[0x91][0] || p == &d->isdn_ind[0xa1][0])
			break;		/*  read only  */
		*p = b;
		if (p == &d->isdn_ind[0x85][1])
			isdn_d_transmit(d);
		if (p == &d->isdn_ind[0x21][0])
			isdn_init_written(d);
		break;
	case 2:	/*  R: DSR1  */
		if (!writeflag) {
			uint8_t lmr2 = d->isdn_ind[0xa4][0];
			b = d->isdn_dsr1 | ((lmr2 & 7) << 3);
			d->isdn_dsr1 &= ~0xc3;
		}
		break;
	case 3:	/*  R: DER  */
		if (!writeflag) {
			b = d->isdn_der;
			d->isdn_der = 0;
		}
		break;
	case 4:	/*  W: DCTB, R: DCRB  */
		if (writeflag) {
			if (d->isdn_dtx_n < ISDN_DTX_SIZE)
				d->isdn_dtx[d->isdn_dtx_n++] = b;
			if (d->isdn_dtx_n == ISDN_DTX_SIZE)
				d->isdn_dsr2 &= ~0x10;
			break;
		}
		if (d->isdn_drx_n == 0)
			break;
		b = d->isdn_drx[0];
		memmove(d->isdn_drx, d->isdn_drx + 1, --d->isdn_drx_n);
		if (d->isdn_drx_end > 0 && --d->isdn_drx_end == 0)
			isdn_dsr2_event(d, 0x01);	/*  last byte  */
		if (d->isdn_drx_n == 0)
			d->isdn_dsr2 &= ~0x02;
		else
			isdn_drx_check(d);
		break;
	case 5:	/*  W: BBTB, R: BBRB  */
	case 6:	/*  W: BCTB, R: BCRB  */
		if (writeflag) {
			if (isdn_map_loop(d, reg - 1))
				d->isdn_brx[reg - 5] = b;
		} else
			b = d->isdn_brx[reg - 5];
		break;
	case 7:	/*  R: DSR2  */
		if (!writeflag) {
			b = d->isdn_dsr2 | (d->isdn_drx_n? 0x02 : 0) |
			    (d->isdn_dtx_n < ISDN_DTX_SIZE? 0x10 : 0);
			d->isdn_dsr2 &= ~0x0d;
		}
		break;
	}

	isdn_update_irq(d);

	if (!writeflag)
		*val = b | (b << 8);
}


static int ioctl_access(struct dec3000_data *d, struct cpu *cpu,
	uint32_t off, uint32_t *val, int bytemask, int writeflag)
{
	switch (off & ~0x3ffff) {
	case IOCTL_ROM:
		rom_access(d, off, val, writeflag);
		return 1;
	case IOCTL_REGS:
		ioctl_regs_access(d, off, val, writeflag);
		return 1;
	case IOCTL_ESAR:
		if (!writeflag)
			*val = d->esar[(off >> 2) & 31];
		return 1;
	case IOCTL_LANCE:
		/*  RDP at 0, RAP at 4, 16 bits on byte lanes 0 and 1.  */
		lance_access(d, cpu, off, val, bytemask, writeflag);
		return 1;
	case IOCTL_SCC0:
	case IOCTL_SCC1:
		/*  RAP and data of channels B and A, at 0, 4, 8, c; the data
		    is on byte lane 1 (IOBUS HI).  */
		byte_device(d->ioctl_mem, cpu, (off & ~0x3ffff) | (off & 0xc),
		    1, val, bytemask, writeflag);
		return 1;
	case IOCTL_RTC:
		/*  Register n at n * 4, data on byte lane 0 (IOBUS LO).  */
		byte_device(d->ioctl_mem, cpu, IOCTL_RTC | (off & 0xffc), 0,
		    val, bytemask, writeflag);
		return 1;
	case IOCTL_ISDN:
		isdn_access(d, off, val, writeflag);
		return 1;
	}
	return 0;
}


/*****************************************************************************
 *
 *  TURBOchannel dual SCSI ASIC (TCDS, slot 6, offsets below 0x2000000)
 */

/*  The 53C94s' command latency (see dev_asc_set_irq_latency()):  */
#define	ASC_IRQ_LATENCY		100000		/*  instructions  */
#define	SCC_TX_DELAY		20000		/*  instructions  */

#define	TCDS_CIR_DMA_EN(ch)	(0x100 << (ch))
#define	TCDS_CIR_GPI		0xf0
/*
 *  The 53C94 interrupts are CIR<19:18> (enabled by IMER<3:2>), as in the
 *  SPM and in OSF/1's pdmaflam.h. <21:20> are "reserved" in the SPM, but
 *  the console enables them (IMER<5:4>) and takes 53C94 interrupts that
 *  way, with the chip's registers latched in DIC (see tcds_latch()).
 *  They are also set by a DMA read prefetch.
 */
#define	TCDS_CIR_SCSI_INT(ch)	(0x40000 << (ch))
#define	TCDS_IMER_SCSI_INT(ch)	(0x4 << (ch))
#define	TCDS_DIC_WRITE		0x80	/*  DMA to memory  */
#define	TCDS_DIC_PREFETCH	0x40
#define	TCDS_CIR_PREFETCH(ch)	(0x100000 << (ch))

struct tcds_chan {
	struct dec3000_data	*d;
	int			ch;
};

static void update_tcds_irq(struct dec3000_data *d)
{
	int ch;

	/*  The 53C94 interrupts are levels; with their enable bits, they
	    (re)set their CIR bits.  */
	for (ch = 0; ch < 2; ch++) {
		if (!d->asc_irq[ch])
			continue;
		if (d->tcds_imer & TCDS_IMER_SCSI_INT(ch))
			d->tcds_cir |= TCDS_CIR_SCSI_INT(ch);
	}

	set_tc_line(d, TC_LINE_SCSI,
	    (d->tcds_cir & d->tcds_imer & 0xffff0000) != 0);
}

/*
 *  The other way of taking 53C94 interrupts, which the console uses
 *  (enabled by IMER<5:4>, with CIR<21:20> "reserved" in the SPM): the
 *  TCDS reads the chip's STAT, STEP, FFLAG and INTR registers, which
 *  acknowledges the interrupt, and latches them in DIC<31:8> (INTR in
 *  <31:24>, STEP in <23:21>, FFLAG in <20:16>, STAT in <15:8>; "reserved"
 *  in the SPM too), then sets CIR<20+ch>. The console then reads them
 *  from DIC instead of from the 53C94.
 */
static void tcds_latch(struct dec3000_data *d, int ch)
{
	struct cpu *cpu = d->cpu;
	unsigned char stat = 0, step = 0, fflag = 0, intr = 0;

	sub_access(d->scsi_mem[ch], cpu, 4 * 4, &stat, 1, MEM_READ);
	sub_access(d->scsi_mem[ch], cpu, 6 * 4, &step, 1, MEM_READ);
	sub_access(d->scsi_mem[ch], cpu, 7 * 4, &fflag, 1, MEM_READ);
	sub_access(d->scsi_mem[ch], cpu, 5 * 4, &intr, 1, MEM_READ);

	d->tcds_dic[ch] = (d->tcds_dic[ch] & 0xff) | ((uint32_t)intr << 24) |
	    ((uint32_t)(step & 7) << 21) | ((uint32_t)(fflag & 0x1f) << 16) |
	    ((uint32_t)stat << 8);
	d->tcds_cir |= TCDS_CIR_PREFETCH(ch);
}

static void scsi_irq_assert(struct interrupt *interrupt)
{
	struct dec3000_data *d = (struct dec3000_data *) interrupt->extra;
	int ch = interrupt->line;

	d->asc_irq[ch] = 1;
	if (d->tcds_imer & (0x10 << ch))
		tcds_latch(d, ch);
	update_tcds_irq(d);
}
static void scsi_irq_deassert(struct interrupt *interrupt)
{
	struct dec3000_data *d = (struct dec3000_data *) interrupt->extra;
	d->asc_irq[interrupt->line] = 0;
	update_tcds_irq(d);
}


/*  A TURBOchannel DMA address to a physical address (through the
    scatter/gather map if it is enabled for the slot). Returns 0 if the
    map entry isn't valid.  */
static int tc_dma_addr(struct dec3000_data *d, int slot, uint64_t addr,
	uint64_t *paddr)
{
	/*  IOSLOT: 3 bits per slot (P, B, S); the SCSI's are <20:18>.  */
	int sbit = slot == 6? 18 : slot == 7? 21 : (slot - 3) * 3 + 9;

	if (d->ioslot & (1 << sbit)) {
		uint32_t e = d->sgmap[(addr >> 13) & 32767];
		if (!(e & 0x800000))
			return 0;
		*paddr = (((uint64_t)(e >> 4) & 0x1ffff) << 13) |
		    (addr & 0x1fff);
	} else
		*paddr = addr & 0x3fffffff;
	return 1;
}


/*
 *  tcds_dma():
 *
 *  The DMA engine of one SCSI channel, called by dev_asc to move data:
 *  writeflag is non-zero for data from the SCSI bus to memory. The address
 *  is SDA (longwords) with DIC<1:0>. At the end, SDA is where the
 *  remaining partial longword is, and DUD0/DUD1 have the partial first and
 *  last longwords of a transfer to memory (which is also written to
 *  memory directly, so that the driver merging them again does no harm).
 */
static size_t tcds_dma(void *extra, unsigned char *data, size_t len,
	int writeflag)
{
	struct tcds_chan *c = (struct tcds_chan *) extra;
	struct dec3000_data *d = c->d;
	struct cpu *cpu = d->machine->cpus[d->machine->bootstrap_cpu];
	int ch = c->ch;
	uint64_t addr, end;
	size_t done = 0;
	int i;

	if (!(d->tcds_cir & TCDS_CIR_DMA_EN(ch))) {
		debugmsg(SUBSYS_DEVICE, "dec3000", VERBOSITY_WARNING,
		    "SCSI[%i] DMA of %i bytes, but DMA is not enabled", ch,
		    (int) len);
		return 0;
	}
	if (((d->tcds_dic[ch] & TCDS_DIC_WRITE) != 0) != (writeflag != 0))
		debugmsg(SUBSYS_DEVICE, "dec3000", VERBOSITY_WARNING,
		    "SCSI[%i] DMA %s memory, but DIC says otherwise", ch,
		    writeflag? "to" : "from");

	addr = ((uint64_t) d->tcds_sda[ch] << 2) | (d->tcds_dic[ch] & 3);
	end = addr + len;

	while (done < len) {
		uint64_t paddr;
		size_t n = 0x2000 - ((addr + done) & 0x1fff);
		if (n > len - done)
			n = len - done;
		if (!tc_dma_addr(d, 6, addr + done, &paddr)) {
			/*  Scatter/gather entry not valid  */
			d->ir_errors |= 0x40000000;
			d->tcds_cir |= 0x400000 << ch;
			d->tcds_cir &= ~TCDS_CIR_DMA_EN(ch);
			update_cpu_irqs(d);
			update_tcds_irq(d);
			break;
		}
		cpu->memory_rw(cpu, cpu->mem, paddr, data + done, n,
		    writeflag? MEM_WRITE : MEM_READ, PHYSICAL | NO_EXCEPTIONS);
		done += n;
	}

	if (writeflag) {
		/*
		 *  Partial first longword: byte i at bits <8i+7:8i>, valid
		 *  if bit i is set (bit 0 is always clear). That is what the
		 *  SPM's text says and what the console uses; its bit table
		 *  (bit 0 for byte 1, etc.) is wrong.
		 */
		d->tcds_dud0[ch] = 0;
		if (addr & 3) {
			for (i = addr & 3; i < 4 && (size_t)(i - (addr & 3))
			    < len; i++)
				d->tcds_dud0[ch] |= ((uint32_t)
				    data[i - (addr & 3)] << (8 * i)) |
				    (1 << i);
		}
		/*  Partial last longword:  */
		d->tcds_dud1[ch] = 0;
		if ((end & 3) && (end & ~3ULL) > (addr & ~3ULL)) {
			int n = end & 3;
			for (i = 0; i < n; i++)
				d->tcds_dud1[ch] |= ((uint32_t)
				    data[len - n + i] << (8 * i)) |
				    (1 << (24 + i));
		}
	}

	d->tcds_sda[ch] = (end >> 2) & 0xffffffff;
	d->tcds_dic[ch] = (d->tcds_dic[ch] & ~3) | (end & 3);

	return done;
}


/*
 *  DMA read prefetch: with DMA enabled towards the SCSI bus and prefetch
 *  on, the ASIC fills its DMA buffer from memory and then says so in
 *  CIR<21:20> (see TCDS_CIR_SCSI_INT).
 */
static void tcds_prefetch(struct dec3000_data *d, int ch)
{
	struct cpu *cpu = d->machine->cpus[d->machine->bootstrap_cpu];
	uint64_t addr, paddr;
	unsigned char buf[128];
	int i;

	if (!(d->tcds_cir & TCDS_CIR_DMA_EN(ch)) ||
	    (d->tcds_dic[ch] & (TCDS_DIC_WRITE | TCDS_DIC_PREFETCH)) !=
	    TCDS_DIC_PREFETCH)
		return;

	addr = ((uint64_t) d->tcds_sda[ch] << 2) & ~(uint64_t)3;
	if (!tc_dma_addr(d, 6, addr, &paddr))
		return;
	cpu->memory_rw(cpu, cpu->mem, paddr, buf, sizeof(buf), MEM_READ,
	    PHYSICAL | NO_EXCEPTIONS);
	for (i = 0; i < 32; i++)
		d->tcds_buf[ch][i] = buf[4*i] | (buf[4*i+1] << 8) |
		    (buf[4*i+2] << 16) | ((uint32_t)buf[4*i+3] << 24);

	/*  (Only if enabled, as for every CIR bit: OSF/1 doesn't.)  */
	if (d->tcds_imer & (0x10 << ch))
		d->tcds_cir |= TCDS_CIR_PREFETCH(ch);
	update_tcds_irq(d);
}


static int tcds_access(struct dec3000_data *d, struct cpu *cpu,
	uint32_t off, uint32_t *val, int writeflag)
{
	int ch;

	switch (off & 0x3c0000) {
	case 0x000000:
		/*  FEPROM: none on the built-in TCDS.  */
		if (!writeflag)
			*val = 0xffffffff;
		return 1;

	case 0x040000:
		if ((off & 0xffff) < 0x1000) {
			if ((off & 0xffc) == 0) {
				/*  CIR  */
				if (writeflag) {
					d->tcds_cir = (d->tcds_cir &
					    (*val | 0xffff) & 0xffff0000) |
					    (*val & 0xff0f);
					update_tcds_irq(d);
					tcds_prefetch(d, 0);
					tcds_prefetch(d, 1);
				} else
					*val = d->tcds_cir | TCDS_CIR_GPI;
			} else if ((off & 0xffc) == 4) {
				/*  IMER  */
				if (writeflag) {
					d->tcds_imer = *val;
					for (ch = 0; ch < 2; ch++)
						if (d->asc_irq[ch] &&
						    d->tcds_imer & (0x10 << ch))
							tcds_latch(d, ch);
					update_tcds_irq(d);
				} else
					*val = d->tcds_imer;
			} else if (!writeflag)
				*val = 0;
			return 1;
		}
		ch = (off >> 8) & 1;
		switch (off & 0xfc) {
		case 0x00:
			if (writeflag)
				d->tcds_sda[ch] = *val;
			else
				*val = d->tcds_sda[ch];
			break;
		case 0x04:
			if (writeflag) {
				d->tcds_dic[ch] = *val & 0xc3;
				tcds_prefetch(d, ch);
			} else
				*val = d->tcds_dic[ch];
			break;
		case 0x08:
			if (!writeflag)
				*val = d->tcds_dud0[ch];
			break;
		case 0x0c:
			if (!writeflag)
				*val = d->tcds_dud1[ch];
			break;
		default:if (!writeflag)
				*val = 0;
		}
		return 1;

	case 0x080000:
		/*  53C94 registers, at 4-byte steps, on byte lane 0.  */
		ch = (off >> 8) & 1;
		byte_device(d->scsi_mem[ch], cpu, off & 0xfc, 0, val, 0xf,
		    writeflag);
		return 1;

	case 0x0c0000:
		ch = (off >> 8) & 1;
		if (writeflag)
			d->tcds_buf[ch][(off >> 2) & 31] = *val;
		else
			*val = d->tcds_buf[ch][(off >> 2) & 31];
		return 1;
	}

	return 0;
}


/*****************************************************************************
 *
 *  TURBOchannel ASIC CSRs (slot 6, offsets 0x2000000 and up)
 */

#define	IR_RESET		0x00400000

/*  Emulated time, in CPU cycles (as the cycle counter):  */
static int64_t now(struct dec3000_data *d)
{
	return ev4_cycles(d->machine->cpus[d->machine->bootstrap_cpu]);
}

static uint32_t read_ir(struct dec3000_data *d)
{
	uint32_t ir = (d->ir_errors & IR_ERRORS) | (d->tc_lines & 0x1ff);

	/*  A TURBOchannel reset takes 250 ms.  */
	if (now(d) < d->tcreset_end)
		ir |= IR_RESET;
	return ir;
}

static int tc_csr_access(struct dec3000_data *d, uint32_t off,
	uint32_t *val, int writeflag, int sparse)
{
	off &= 0x1ffffff;

	if (off < 0x200000) {
		switch (off & 0x38) {
		case 0x00:
		case 0x20:
			/*  The PBS bits <26:0> are written at 0x00, the byte
			    mask and valid bits <31:27> at 0x20 (the
			    "alternate address"); both read the whole.  */
			if (writeflag) {
				if ((off & 0x38) == 0)
					d->ioslot = (d->ioslot & 0xf8000000) |
					    (*val & 0x07ffffff);
				else
					d->ioslot = (d->ioslot & 0x07ffffff) |
					    (*val & 0xf8000000);
			} else
				*val = d->ioslot;
			return 1;
		case 0x08:
			if (writeflag)
				d->tcconfig = *val;	/*  (all bits read back)  */
			else
				*val = d->tcconfig;
			return 1;
		case 0x10:
		case 0x18:
			if (writeflag) {
				/*  A write to either one unlocks both (and,
				    as the console's test expects, they read
				    back what was written, without the lock
				    bit).  */
				if ((off & 0x38) == 0x10)
					d->fadr = *val;
				else
					d->tcereg = *val & ~0x80;
				d->tcereg &= ~0x80;
				d->err_locked = 0;
				return 1;
			}
			*val = (off & 0x38) == 0x10? d->fadr : d->tcereg;
			return 1;
		}
		if (!writeflag)
			*val = 0;
		return 1;
	}

	if (off < 0x400000) {
		/*  Memory configuration registers (the data is in the
		    address), and the victim address registers.  */
		int n = (off >> 16) & 7;
		if (off & 0x80000) {
			if (!writeflag)
				*val = 0;
			return 1;
		}
		if (writeflag)
			d->mcr[n] = off & 0xffe0;
		else
			*val = d->mcr[n];
		return 1;
	}

	if (off < 0x800000) {
		/*  Dense: IMR (and at 0x600000 clear IR). Sparse: IR (and at
		    0x600000 clear IR).  */
		if (writeflag)
			return 1;
		if (sparse)
			*val = read_ir(d);
		else
			*val = (d->ir_errors & IR_ERRORS) | (d->imr & 0x3f);
		if (off >= 0x600000) {
			d->ir_errors = 0;
			update_cpu_irqs(d);
		}
		return 1;
	}

	if (off < 0x820000) {
		/*  Scatter/gather map (sparse writes), IMR (dense writes)  */
		int i = (off >> 2) & 32767;
		if (writeflag) {
			if (sparse) {
				uint32_t x = *val & 0xdffff0;
				int bit, parity = 1;
				for (bit = 0; bit < 24; bit++)
					parity ^= (x >> bit) & 1;
				/*  Odd parity in bit 21:  */
				d->sgmap[i] = x | (parity << 21);
			} else {
				d->imr = *val & 0x3f;
				update_cpu_irqs(d);
			}
		} else
			*val = d->sgmap[i];
		return 1;
	}

	if (off >= 0xa00000 && off < 0xa20000) {
		/*  TCRESET: doesn't respond to reads.  */
		if (!writeflag)
			return 0;
		debugmsg(SUBSYS_DEVICE, "dec3000", VERBOSITY_INFO,
		    "TURBOchannel reset");
		d->tcreset_end = now(d) + d->machine->emulated_hz / 4;
		return 1;
	}

	if (!writeflag)
		*val = 0;
	return 1;
}


/*****************************************************************************
 *
 *  TURBOchannel slots
 */

/*
 *  An access to an option card: a longword, or (sparse writes) the bytes
 *  that the byte mask enables. Real cards decode their slot coarsely and
 *  answer everywhere in it, so where gxemul's model of the card has
 *  nothing, reads give 0 and writes are ignored.
 *
 *  The cards were made for the 4 MB slots of the first TURBOchannel
 *  machines and decode 22 address bits, so they repeat every 4 MB in the
 *  DEC 3000's larger slots. OSF/1's X server for the HX relies on this:
 *  it writes the VRAM through eight such
 *  aliases in turn, so that the CPU's write buffer never merges two
 *  successive writes to the same address.
 */
#define	OPTION_DECODE_MASK	0x3fffff

static int option_access(struct memory *mem, struct cpu *cpu, uint32_t off,
	uint32_t *val, int bytemask, int writeflag)
{
	unsigned char buf[4];
	int i;

	off &= OPTION_DECODE_MASK & ~3;
	if (!writeflag) {
		memset(buf, 0, sizeof(buf));
		if (!sub_access(mem, cpu, off, buf, 4, MEM_READ))
			memset(buf, 0, sizeof(buf));
		*val = buf[0] | (buf[1] << 8) | (buf[2] << 16) |
		    ((uint32_t)buf[3] << 24);
		return 1;
	}

	for (i = 0; i < 4; i++)
		buf[i] = *val >> (8 * i);
	if ((bytemask & 0xf) == 0xf) {
		sub_access(mem, cpu, off, buf, 4, MEM_WRITE);
		return 1;
	}
	for (i = 0; i < 4; i++)
		if (bytemask & (1 << i))
			sub_access(mem, cpu, off + i, buf + i, 1, MEM_WRITE);
	return 1;
}

static void option_irq_assert(struct interrupt *interrupt)
{
	struct dec3000_data *d = (struct dec3000_data *) interrupt->extra;
	set_tc_line(d, interrupt->line, 1);
}
static void option_irq_deassert(struct interrupt *interrupt)
{
	struct dec3000_data *d = (struct dec3000_data *) interrupt->extra;
	set_tc_line(d, interrupt->line, 0);
}


/*
 *  A longword access on the TURBOchannel. bytemask: bit n set = byte n is
 *  written. Returns 0 if nothing responds (timeout).
 */
static int tc_access(struct dec3000_data *d, struct cpu *cpu, int slot,
	uint32_t off, uint32_t *val, int bytemask, int writeflag, int sparse)
{
	switch (slot) {
	case 6:
		if (off & 0x2000000)
			return tc_csr_access(d, off, val, writeflag, sparse);
		return tcds_access(d, cpu, off, val, writeflag);
	case 7:
		if (off & 0x2000000)
			return 0;		/*  CXTurbo: 500 models only  */
		return ioctl_access(d, cpu, off, val, bytemask, writeflag);
	}

	/*  Option slots 3..5 (TC0..TC2); slots 0..2 are on 500 models only.  */
	if (slot >= TC_FIRST_OPTION_SLOT &&
	    slot < TC_FIRST_OPTION_SLOT + N_OPTION_SLOTS &&
	    d->slot_mem[slot - TC_FIRST_OPTION_SLOT] != NULL)
		return option_access(d->slot_mem[slot - TC_FIRST_OPTION_SLOT],
		    cpu, off, val, bytemask, writeflag);

	return 0;
}


static uint32_t le32(unsigned char *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(unsigned char *p, uint32_t x)
{
	p[0] = x; p[1] = x >> 8; p[2] = x >> 16; p[3] = x >> 24;
}


DEVICE_ACCESS(dec3000_io)
{
	struct dec3000_data *d = (struct dec3000_data *) extra;
	uint64_t pa = DEC3000_IO_BASE + relative_addr;
	int slot = (pa >> 29) & 7, sparse = (pa >> 28) & 1;
	uint32_t off = pa & 0x0fffffff, tc, val;
	int ok = 1;

	/*
	 *  The 21064 has no lock flag of its own: LDx_L and STx_C go to the
	 *  system, which keeps the lock flag and address and decides whether
	 *  a STx_C succeeds. On the DEC 3000, a CPU write to I/O space
	 *  clears the lock: the console's memory test (LLSC) expects a STx_C
	 *  to fail after a write to the IOCTL's SSR between LDx_L and STx_C,
	 *  and to succeed after a load or store to another memory block.
	 */
	if (writeflag == MEM_WRITE && cpu != NULL)
		cpu->cd.alpha.ll_flag = 0;

	if (sparse) {
		/*  Even longwords: data, at the dense offset * 2. Odd
		    longwords: byte masks (written with STQ).  */
		tc = (off >> 1) & ~3;
		if (writeflag == MEM_READ) {
			if (off & 4)
				val = 0;
			else
				ok = tc_access(d, cpu, slot, tc, &val, 0xf,
				    MEM_READ, 1);
			/*
			 *  A quadword read has the data in the low
			 *  longword and zero (no byte mask) in the high
			 *  one: Tru64 5.x writes the RTC with LDQ_U/STQ_U,
			 *  and the mask it then writes back must mean
			 *  "all bytes".
			 */
			put_le32(data, val);
			if (len == 8)
				put_le32(data + 4, 0);
		} else {
			int mask = 0xf;
			if (off & 4)
				return 1;
			if (len == 8) {
				mask = data[4] & 0xf;
				if (mask == 0)
					mask = 0xf;
			}
			val = le32(data);
			ok = tc_access(d, cpu, slot, tc, &val, mask,
			    MEM_WRITE, 1);
		}
	} else {
		/*  Dense: longwords, or two of them for a quadword.  */
		int i;
		tc = off & ~3;
		for (i = 0; i < (len == 8? 2 : 1) && ok; i++) {
			if (writeflag == MEM_WRITE) {
				val = le32(data + 4 * i);
				ok = tc_access(d, cpu, slot, tc + 4 * i, &val,
				    0xf, MEM_WRITE, 0);
			} else {
				val = 0;
				ok = tc_access(d, cpu, slot, tc + 4 * i, &val,
				    0xf, MEM_READ, 0);
				put_le32(data + 4 * i, val);
			}
		}
	}

	/*
	 *  A timeout is not a bus error for the CPU: the TURBOchannel ASIC
	 *  latches it (FADR, TCEREG, IR) and raises the error interrupt,
	 *  which the PALcode turns into a system machine check, with the
	 *  cause from IR and TCEREG (OSF/1's badaddr() probes expect
	 *  TC_TIMEOUT_RD that way, not the processor machine check that a
	 *  BIU hard error gives). It is taken right after the access.
	 */
	if (!ok) {
		tc_timeout(d, tc, slot, writeflag);
		if (writeflag == MEM_READ)
			memset(data, 0xff, len);
		cpu->cd.alpha.irq_now = 1;
	}
	return 1;
}


/*****************************************************************************
 *
 *  Main memory beyond the installed RAM, and the non-cacheable alias
 */

DEVICE_ACCESS(dec3000_nomem)
{
	/*  Nonexistent memory reads UNPREDICTABLE data (no error).  */
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}


/*****************************************************************************
 *
 *  Setup
 */

/*  The Ethernet address ROM, with its checksum and test patterns.  */
static void make_esar(struct dec3000_data *d, const unsigned char *a)
{
	uint32_t sum = 0;
	int i;

	for (i = 0; i < 3; i++) {
		sum <<= 1;
		if (sum > 0xffff)
			sum -= 0xffff;
		sum += (a[2*i] << 8) | a[2*i + 1];
		if (sum > 0xffff)
			sum -= 0xffff;
	}
	if (sum == 0xffff)
		sum = 0;

	for (i = 0; i < 6; i++) {
		d->esar[i] = a[i];
		d->esar[15 - i] = a[i];
		d->esar[16 + i] = a[i];
	}
	d->esar[6] = d->esar[9] = d->esar[22] = sum >> 8;
	d->esar[7] = d->esar[8] = d->esar[23] = sum & 0xff;
	for (i = 0; i < 8; i++)
		d->esar[24 + i] = "\xff\x00\x55\xaa"[i & 3];
}


static void add_ioctl_irq_line(struct dec3000_data *d, int bit)
{
	struct interrupt templ;
	char name[300];

	snprintf(name, sizeof(name), "%s.dec3000.%i", d->machine->path, bit);
	memset(&templ, 0, sizeof(templ));
	templ.line = bit;
	templ.name = name;
	templ.extra = d;
	templ.interrupt_assert = ioctl_irq_assert;
	templ.interrupt_deassert = ioctl_irq_deassert;
	interrupt_handler_register(&templ);
}


/*
 *  dev_dec3000_init():
 *
 *  ram_size is the installed memory, in 32 MB banks (MCRs are set as the
 *  serial ROM would leave them). cpu_irq is the path of the CPU's
 *  interrupt pins ("machine[0].cpu[0]").
 */
struct dec3000_data *dev_dec3000_init(struct machine *machine,
	struct memory *mem, uint64_t ram_size, const char *cpu_irq)
{
	struct dec3000_data *d;
	char tmp[300];
	int i, banks;

	CHECK_ALLOCATION(d = (struct dec3000_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->ioctl_mem = memory_new(0);
	d->tcconfig = 0x14;		/*  as left by the serial ROM  */
	d->imr = 0x3f;

	snprintf(tmp, sizeof(tmp), "%s.2", cpu_irq);
	INTERRUPT_CONNECT(tmp, d->irq_corr);
	snprintf(tmp, sizeof(tmp), "%s.3", cpu_irq);
	INTERRUPT_CONNECT(tmp, d->irq_io);
	snprintf(tmp, sizeof(tmp), "%s.4", cpu_irq);
	INTERRUPT_CONNECT(tmp, d->irq_err);

	/*  Memory: 32 MB banks from 0; the others mapped out.  */
	banks = (ram_size + (32 << 20) - 1) / (32 << 20);
	d->n_banks = banks;
	for (i = 0; i < 8; i++) {
		if (i < banks && i < 4)
			d->mcr[i] = ((i * 4) << 9) | (0x3 << 5);
		else
			d->mcr[i] = 0x70 << 9;
	}
	if (ram_size < 0x40000000ULL)
		memory_device_register(mem, "dec3000_nomem", ram_size,
		    0x100000000ULL - ram_size, dev_dec3000_nomem_access, d,
		    DM_DEFAULT, NULL);

	memory_device_register(mem, "dec3000_io", DEC3000_IO_BASE,
	    DEC3000_IO_LENGTH, dev_dec3000_io_access, d, DM_DEFAULT, NULL);

	/*  IOCTL devices:  */
	for (i = 0; i < 16; i++)
		add_ioctl_irq_line(d, i);

	d->cpu = machine->cpus[0];

	/*  Without graphics, the serial line is the "alternate console".  */
	if (!machine->display_md.in_use)
		d->sir_dev |= SIR_ALT_CONSOLE;

	snprintf(tmp, sizeof(tmp), "%s.dec3000.6", machine->path);
	d->scc[0] = dev_scc_init(machine, d->ioctl_mem, IOCTL_SCC0, tmp,
	    machine->display_md.in_use, 0, 1);
	snprintf(tmp, sizeof(tmp), "%s.dec3000.7", machine->path);
	d->scc[1] = dev_scc_init(machine, d->ioctl_mem, IOCTL_SCC1, tmp,
	    machine->display_md.in_use, 1, 1);
	dev_scc_kbd_present(d->scc[1]);
	dev_scc_serial_console(d->scc[1], machine);
	/*  Characters take time to send (OpenVMS's console driver needs
	    the transmit interrupt to come after the character is sent):  */
	dev_scc_set_tx_delay(d->scc[0], SCC_TX_DELAY);
	dev_scc_set_tx_delay(d->scc[1], SCC_TX_DELAY);
	machine_add_tickfunction(machine, dev_dec3000_tick, d, 14);

	snprintf(tmp, sizeof(tmp), "%s.dec3000.8", machine->path);
	make_esar(d, dev_le_dma_init(machine, d->ioctl_mem, IOCTL_LANCE, tmp,
	    d->cpu, lance_dma_base, d));

	snprintf(tmp, sizeof(tmp), "%s.1", cpu_irq);
	dev_mc146818_init(machine, d->ioctl_mem, IOCTL_RTC, tmp,
	    MC146818_DEC, 1);

	/*
	 *  Option cards: a graphics card in the first slots when there is a
	 *  display, and a card in each slot that has an option ROM image
	 *  (whose header says which card it is). The default graphics card
	 *  is the HX (PMAGB-BA): the console firmware has a driver for it,
	 *  and OSF/1 on Alpha has none for the older PMAG-BA (CFB).
	 */
	for (i = 0; i < N_OPTION_SLOTS; i++) {
		struct interrupt templ;
		char name[300];
		int phys = TC_FIRST_OPTION_SLOT + i;

		if (!(machine->display_md.in_use && i < machine->n_gfx_cards) &&
		    machine->tc_rom_filename[i] == NULL)
			continue;

		snprintf(name, sizeof(name), "%s.dec3000.tc%i",
		    machine->path, i);
		memset(&templ, 0, sizeof(templ));
		templ.line = phys;
		templ.name = name;
		templ.extra = d;
		templ.interrupt_assert = option_irq_assert;
		templ.interrupt_deassert = option_irq_deassert;
		interrupt_handler_register(&templ);

		d->slot_mem[i] = memory_new(0);
		dev_turbochannel_init(machine, d->slot_mem[i], i, 0,
		    0x7ffffff, "PMAGB-BA", name);
	}

	/*  The dual SCSI ASIC's 53C94s:  */
	for (i = 0; i < 2; i++) {
		struct interrupt templ;
		struct tcds_chan *c;
		char name[300];

		snprintf(name, sizeof(name), "%s.dec3000.scsi.%i",
		    machine->path, i);
		memset(&templ, 0, sizeof(templ));
		templ.line = i;
		templ.name = name;
		templ.extra = d;
		templ.interrupt_assert = scsi_irq_assert;
		templ.interrupt_deassert = scsi_irq_deassert;
		interrupt_handler_register(&templ);

		CHECK_ALLOCATION(c = (struct tcds_chan *) malloc(sizeof(*c)));
		c->d = d;
		c->ch = i;
		d->scsi_mem[i] = memory_new(0);
		d->asc[i] = dev_asc_init(machine, d->scsi_mem[i], 0, name,
		    NULL, DEV_ASC_DEC, tcds_dma, c);
		dev_asc_set_target_offset(d->asc[i], 8 * i);
		dev_asc_set_real_sel_timeout(d->asc[i], 25);
		/*  OSF/1's CAM layer reuses a command's CCB too early if the
		    command completes (almost) at once.  */
		dev_asc_set_irq_latency(d->asc[i], ASC_IRQ_LATENCY);
		dev_asc_set_live_phase(d->asc[i]);
	}


	return d;
}


/*
 *  dev_dec3000_set_rom():
 *
 *  Load the system (sys != 0) or I/O ROM image.
 */
void dev_dec3000_set_rom(struct dec3000_data *d, int sys,
	const unsigned char *image, size_t len)
{
	unsigned char *rom = sys? d->sysrom : d->iorom;

	memset(rom, 0xff, ROM_SIZE);
	memcpy(rom, image, len > ROM_SIZE? ROM_SIZE : len);
	if (sys)
		d->have_sysrom = 1;
	else
		d->have_iorom = 1;
}


/*
 *  dev_dec3000_srom():
 *
 *  What the serial ROM does after memory sizing and tests: copy the
 *  contents of the system ROM (after its 0x40-byte header, the
 *  "manufacturing data") to 0x4000, and those of the I/O ROM to 0x44000;
 *  the decompressor at the start of the system ROM expects them there.
 *  Returns the entry point.
 */
#define	ROM_HEADER_SIZE		0x40

/*  ra's serial ROM version encoding (see below), as ASCII "0X0Y".  */
static uint64_t srom_version(int major, int minor)
{
	int x = '0' + major + 4, y = '0' + minor + (major == 1? 3 : 0);

	return 0x30 | (x << 8) | (0x30 << 16) | ((uint64_t)y << 24);
}

uint64_t dev_dec3000_srom(struct dec3000_data *d, struct cpu *cpu)
{
	uint64_t banks = 0;
	int i;

	/*
	 *  The serial ROM's results, in registers. Its PALcode reset entry
	 *  saves them at 0x5a000 (t10 at +0x00, at +0x08, a4 +0x10, a5
	 *  +0x18, t6 +0x20, t7 +0x28, s1 +0x30, s2 +0x38, s0 +0x48 if it
	 *  is 0x70000, ra +0x50, a3 +0x58, a2 +0x60, a1 +0x68; +0x40, +0x70
	 *  and +0x78 come from BIU_STAT, PAL_TEMP18 and DC_STAT), and the
	 *  console copies some of them into its data (found from the V3.3
	 *  console code):
	 *
	 *	at	memory banks: byte n for bank n, size code in bits
	 *		<7:6> (1 = 8 MB, 2 = 32 MB, 3 = 128 MB, 0 = none)
	 *	a4	memory size in MB
	 *	ra	the serial ROM version, "sVM.m" on the CPU line: ASCII
	 *		digits in bytes 1 and 3, encoded (on the 400) as
	 *		M + 4 and, for M = 1 only, m + 3. The console falls
	 *		back to "0?0?" (shown as "sV;.?") if byte 1 is not a
	 *		digit. The real 400's value isn't known; V2.0 is used.
	 *	t10	memory error information: its lowest set bit number
	 *		(mod 8) shows up in the MEM status when a memory test
	 *		fails (probably banks the serial ROM found bad); 0.
	 *	a1..a3	copied into the console's data next to a4 and ra;
	 *		no effect seen. t6, t7, s1, s2, a5: no effect seen.
	 *		All 0.
	 */
	for (i = 0; i < d->n_banks && i < 8; i++)
		banks |= (uint64_t)0x80 << (8 * i);
	cpu->cd.alpha.r[ALPHA_AT] = banks;
	cpu->cd.alpha.r[ALPHA_A4] = d->n_banks * 32;
	cpu->cd.alpha.r[ALPHA_RA] = srom_version(2, 0);

	/*  (Called after each ROM file is loaded.)  */
	if (d->have_sysrom)
		cpu->memory_rw(cpu, cpu->mem, 0x4000,
		    d->sysrom + ROM_HEADER_SIZE, ROM_SIZE - ROM_HEADER_SIZE,
		    MEM_WRITE, PHYSICAL | NO_EXCEPTIONS);
	if (d->have_iorom)
		cpu->memory_rw(cpu, cpu->mem, 0x44000,
		    d->iorom + ROM_HEADER_SIZE, ROM_SIZE - ROM_HEADER_SIZE,
		    MEM_WRITE, PHYSICAL | NO_EXCEPTIONS);

	return 0x4000;
}
