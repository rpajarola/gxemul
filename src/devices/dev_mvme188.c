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
 *  COMMENT: Motorola MVME188 board logic (SYSCON, HYPERmodule, VMEbus glue)
 *
 *  References: MVME188/MVME188A User's Manual, OpenBSD/mvme88k mvme188.h,
 *  and 188Bug 5.2 EPROM.
 *
 *  Memory map:
 *	0x00000000		DRAM (also EPROM alias after reset until WMAD)
 *	0xffc00000..0xffc7ffff	512 KB EPROM (188Bug)
 *	0xffe00000..0xffe1ffff	128 KB SRAM
 *	0xfff00000..0xfff7ffff	HYPERmodule MC88200 CMMUs (up to 8)
 *	0xfff80000..0xfff81fff	MK48T02 RTC/NVRAM (2 KB, stride-4)
 *	0xfff82000..0xfff8203f	MC68681 DUART (stride-4)
 *	0xfff83000..0xfff8300f	Zilog Z8536 CIO (stride-4)
 *	0xfff84000..0xfff840ff	SYSCON Interrupt Controller (IEN0..3, IST, SWI)
 *	0xfff85000..0xfff850ff	VMEbus Interrupt Acknowledge (VIRQLV, VIACK1..7)
 *	0xfff86000..0xfff860ff	Global CSRs (GLOBAL0/1, BRDID, CGCSR0..4)
 *	0xfff87000..0xfff870ff	UCSR, BASAD, GLBRES
 *	0xfff88000..0xfff880ff	CCSR, ERROR, PCNFA/B, EXTAD/M, WHOAMI,
 *				WMAD/RMAD, WVAD/RVAD
 *	0xffff0000..0xffffffff	VMEbus A16 Short I/O
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "dev_mvme327.h"
#include "dev_mvme374.h"
#include "dev_mvme376.h"
#include "dev_z8036.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "guest_time.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/m8820x.h"


#define	MVME188_MAX_CPUS	4
#define	MVME188_ROM_BASE	0xffc00000ULL
#define	MVME188_ROM_SIZE	0x00080000ULL
#define	MVME188_SRAM_BASE	0xffe00000ULL
#define	MVME188_SRAM_SIZE	0x00020000ULL

#define	MVME188_NVRAM_BASE	0xfff80000ULL
#define	MVME188_NVRAM_SIZE	0x00000800	/*  2 KB MK48T02  */
#define	MVME188_NVRAM_WINDOW	0x00002000ULL	/*  stride-4  */
#define	MVME188_DUART_BASE	0xfff82000ULL
#define	MVME188_CIO_BASE	0xfff83000ULL
#define	MVME188_INTC_BASE	0xfff84000ULL
#define	MVME188_VIACK_BASE	0xfff85000ULL
#define	MVME188_GCSR_BASE	0xfff86000ULL
#define	MVME188_UCSR_BASE	0xfff87000ULL
#define	MVME188_CCSR_BASE	0xfff88000ULL
#define	MVME188_VMEA16_BASE	0xffff0000ULL

/*  IST / IEN interrupt bits (MVME188 User's Manual Table 4.3):  */
#define	IRQ_ABORT		0x80000000U
#define	IRQ_ACF			0x40000000U
#define	IRQ_ARBTO		0x20000000U
#define	IRQ_DTI			0x10000000U
#define	IRQ_SWI7		0x08000000U
#define	IRQ_SWI6		0x04000000U
#define	IRQ_SWI5		0x02000000U
#define	IRQ_SWI4		0x01000000U
#define	IRQ_VME7		0x00800000U
#define	IRQ_CIOI		0x00200000U
#define	IRQ_SF			0x00100000U
#define	IRQ_VME6		0x00080000U
#define	IRQ_DI			0x00020000U
#define	IRQ_SIGHPI		0x00010000U
#define	IRQ_VME5		0x00004000U
#define	IRQ_VME4		0x00001000U
#define	IRQ_VME3		0x00000400U
#define	IRQ_LMI			0x00000100U
#define	IRQ_SIGLPI		0x00000080U
#define	IRQ_VME2		0x00000040U
#define	IRQ_VME1		0x00000010U
#define	IRQ_SWI3		0x00000008U
#define	IRQ_SWI2		0x00000004U
#define	IRQ_SWI1		0x00000002U
#define	IRQ_SWI0		0x00000001U

#define	IEN_VALID_MASK		0xffbb55dfU

#define	UCSR_PWRUPBIT		0x00004000U
#define	UCSR_DRVSFBIT		0x00002000U

#define	M188_LRST		0x80
#define	M188_SYSCON		0x40

#define	MVME188_CPU_HZ		20000000U
#define	MVME188_CIO_PCLK_HZ	4000000U
#define	MVME188_DUART_XTAL_HZ	3686400U

#define	BCD(x)			((((x) / 10) << 4) + ((x) % 10))
#define	FROM_BCD(x)		((((x) >> 4) & 0xf) * 10 + ((x) & 0xf))

/*  HYPERmodule CMMU base addresses (I0, D0, I1, D1, I2, D2, I3, D3):  */
static const uint32_t mvme188_cmmu_addr[8] = {
	0xfff7e000, 0xfff6f000,
	0xfff7d000, 0xfff5f000,
	0xfff7b000, 0xfff3f000,
	0xfff77000, 0xfff7f000,
};

struct mvme188_data {
	int			subsys;
	struct machine		*machine;
	int			ncpus;
	uint64_t		ram_size;

	struct interrupt	cpu_irq[MVME188_MAX_CPUS];
	int			irq_asserted[MVME188_MAX_CPUS];

	/*  EPROM and SRAM:  */
	uint8_t			*rom;
	uint8_t			*rom_at_0;
	bool			rom0;
	uint8_t			seg_overlay[64];	/* 0=RAM 1=openbus 2=TEA */
	uint8_t			*sram;

	/*  SYSCON interrupt controller:  */
	uint32_t		ien[MVME188_MAX_CPUS];
	uint32_t		ist;
	uint32_t		istate;

	/*  VME / global / utility / board control registers:  */
	uint32_t		virqlv;
	uint32_t		virqv;
	uint8_t			gcsr[0x10];
	uint32_t		ucsr;
	uint32_t		basad;
	uint32_t		ccsr;
	uint32_t		error_reg;
	uint32_t		pcnfa;
	uint32_t		pcnfb;
	uint32_t		extad;
	uint32_t		extam;

	/*  1024 x 4 MB MBus & VMEbus address decoders:  */
	uint8_t			mbus_dec[1024];
	uint8_t			vme_dec[1024];
	uint32_t		rmad_latch;
	uint32_t		rvad_latch;

	/*  On-board peripherals:  */
	struct scn2681_data	*duart;
	struct z8036_data	*cio;
	struct m8820x_data	*cmmu_dev[8];

	/*  VMEbus boards (MVME327A SCSI, MVME376 & MVME374 Ethernet):  */
	struct mvme327_data	*mvme327;
	struct mvme376_data	*mvme376;
	struct mvme374_data	*mvme374;
	uint8_t			vme_irq_src[8];	/*  per-IPL board bitmask  */

	/*  MK48T02 RTC/NVRAM:  */
	uint8_t			nvram[MVME188_NVRAM_SIZE];
	time_t			boot_time;
	int64_t			rtc_offset;
	int64_t			rtc_file_offset;
	char			*nvram_file;

	/*  Deferred reset trigger (handled cleanly between instructions):  */
	bool			reset_pending;
};

static struct mvme188_data *mvme188_nvram_dev;


/*****************************************************************************
 *  Interrupt controller
 */

static void mvme188_update_irqs(struct mvme188_data *d)
{
	int i;

	for (i = 0; i < d->ncpus; i++) {
		int active = (d->ist & d->ien[i]) != 0;
		if (active && !d->irq_asserted[i])
			INTERRUPT_ASSERT(d->cpu_irq[i]);
		else if (!active && d->irq_asserted[i])
			INTERRUPT_DEASSERT(d->cpu_irq[i]);
		d->irq_asserted[i] = active;
	}
}

static void mvme188_set_ist(struct mvme188_data *d, uint32_t bit, int asserted)
{
	if (asserted)
		d->ist |= bit;
	else
		d->ist &= ~bit;
	mvme188_update_irqs(d);
}

static void mvme188_duart_irq_assert(struct interrupt *interrupt)
{
	mvme188_set_ist((struct mvme188_data *) interrupt->extra, IRQ_DI, 1);
}

static void mvme188_duart_irq_deassert(struct interrupt *interrupt)
{
	mvme188_set_ist((struct mvme188_data *) interrupt->extra, IRQ_DI, 0);
}

static void mvme188_duart_ct_irq(void *extra, int asserted)
{
	mvme188_set_ist((struct mvme188_data *) extra, IRQ_DTI, asserted);
}

static uint32_t mvme188_vme_irq_bit(unsigned int level)
{
	static const uint32_t bits[8] = {
		0, IRQ_VME1, IRQ_VME2, IRQ_VME3,
		IRQ_VME4, IRQ_VME5, IRQ_VME6, IRQ_VME7
	};
	return level < 8 ? bits[level] : 0;
}

static void mvme188_update_vme_irqs(struct mvme188_data *d)
{
	unsigned int lvl;
	uint32_t vme_bits = 0;

	for (lvl = 1; lvl <= 7; lvl++) {
		if ((d->virqlv & 7U) == lvl || d->vme_irq_src[lvl] != 0)
			vme_bits |= mvme188_vme_irq_bit(lvl);
	}
	d->ist = (d->ist & ~(IRQ_VME1 | IRQ_VME2 | IRQ_VME3 | IRQ_VME4 |
	    IRQ_VME5 | IRQ_VME6 | IRQ_VME7)) | vme_bits;
	mvme188_update_irqs(d);
}

static void mvme188_set_vme_irq(struct mvme188_data *d, uint8_t src_bit,
	int level, int asserted)
{
	if (level < 1 || level > 7)
		return;
	if (asserted)
		d->vme_irq_src[level] |= src_bit;
	else
		d->vme_irq_src[level] &= (uint8_t) ~src_bit;
	mvme188_update_vme_irqs(d);
}

static void mvme188_vme327_irq(void *extra, int level, int asserted)
{
	mvme188_set_vme_irq((struct mvme188_data *) extra, 0x01, level,
	    asserted);
}

static void mvme188_vme376_irq(void *extra, int level, int asserted)
{
	mvme188_set_vme_irq((struct mvme188_data *) extra, 0x02, level,
	    asserted);
}

static void mvme188_cio_irq(void *extra, int asserted)
{
	mvme188_set_ist((struct mvme188_data *) extra, IRQ_CIOI, asserted);
}


/*****************************************************************************
 *  ROM at 0, RAM visibility during memory-board probe, and reset
 */

DEVICE_ACCESS(mvme188_rom);
DEVICE_ACCESS(mvme188_nodev);
DEVICE_ACCESS(mvme188_openbus);
DEVICE_ACCESS(mvme188_mem_high);

static void invalidate_low_pages(struct mvme188_data *d, uint64_t end_addr)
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

static void set_rom0(struct mvme188_data *d, bool on)
{
	struct memory *mem = d->machine->memory;
	int i;

	if (on == d->rom0)
		return;
	d->rom0 = on;

	if (on) {
		memory_device_register(mem, "mvme188_rom0", 0,
		    MVME188_ROM_SIZE, dev_mvme188_rom_access, d,
		    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
		    d->rom_at_0);
	} else {
		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, "mvme188_rom0") == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
	}

	invalidate_low_pages(d, MVME188_ROM_SIZE);
}

static void set_seg_overlay(struct mvme188_data *d, uint32_t seg, uint8_t kind)
{
	struct memory *mem = d->machine->memory;
	uint64_t ram_segs = d->ram_size >> 22;
	char name[32];
	int i;

	if (seg >= ram_segs || seg >= 64)
		return;
	if (kind == d->seg_overlay[seg])
		return;

	snprintf(name, sizeof(name), "mvme188_seg_%u", seg);
	if (d->seg_overlay[seg] != 0) {
		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, name) == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
	}

	d->seg_overlay[seg] = kind;
	if (kind != 0) {
		memory_device_register(mem, name, (uint64_t) seg << 22,
		    0x00400000ULL,
		    kind == 1 ? dev_mvme188_openbus_access :
		    dev_mvme188_nodev_access, d, DM_DEFAULT, NULL);
	}

	for (i = 0; i < d->ncpus; i++) {
		struct cpu *c = d->machine->cpus[i];
		c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
	}
}

static void clear_all_seg_overlays(struct mvme188_data *d)
{
	uint32_t seg;

	for (seg = 0; seg < 64; seg++)
		set_seg_overlay(d, seg, 0);
}

static void mvme188_init_decoders(struct mvme188_data *d)
{
	uint64_t ram_segs = d->ram_size >> 22;
	int i;

	for (i = 0; i < 1024; i++) {
		if ((uint64_t) i < ram_segs)
			d->mbus_dec[i] = 0;	/*  Memory board 0  */
		else
			d->mbus_dec[i] = 4;	/*  VMEbus  */
		d->vme_dec[i] = 6;
	}
	d->mbus_dec[1023] = 7;			/*  0xffc00000: local ROM/IO  */
	d->rmad_latch = 0;
	d->rvad_latch = 0;
}

static void mvme188_board_reset(struct mvme188_data *d, bool power_up)
{
	int i;

	for (i = 0; i < MVME188_MAX_CPUS; i++)
		d->ien[i] = 0;
	d->ist = 0;
	d->istate = 0;

	d->virqlv = 0;
	d->virqv = 0;
	memset(d->gcsr, 0, sizeof(d->gcsr));
	d->gcsr[0x03] = M188_SYSCON;		/*  GLOBAL1: we are SYSCON  */
	d->gcsr[0x05] = 0x88;			/*  BRDID  */

	d->ucsr = power_up ? UCSR_PWRUPBIT : 0;
	d->basad = 0;
	d->ccsr = 0;
	d->error_reg = 0;
	d->pcnfa = 0;
	d->pcnfb = 0;
	d->extad = 0;
	d->extam = 0;

	mvme188_init_decoders(d);
	clear_all_seg_overlays(d);

	if (d->duart != NULL)
		dev_scn2681_reset(d->duart);
	if (d->cio != NULL)
		dev_z8036_reset(d->cio);
	if (d->mvme327 != NULL)
		dev_mvme327_reset(d->mvme327);
	if (d->mvme376 != NULL)
		dev_mvme376_reset(d->mvme376);
	if (d->mvme374 != NULL)
		dev_mvme374_reset(d->mvme374);
	memset(d->vme_irq_src, 0, sizeof(d->vme_irq_src));

	mvme188_update_irqs(d);
}

static void mvme188_do_reset(struct mvme188_data *d)
{
	int i, j;

	mvme188_board_reset(d, false);
	set_rom0(d, true);

	for (i = 0; i < d->ncpus; i++) {
		cpu_create_or_reset_tc(d->machine->cpus[i]);
		m88k_cpu_reset(d->machine->cpus[i]);
		for (j = 0; j < 2; j++) {
			struct m8820x_cmmu *cmmu =
			    d->machine->cpus[i]->cd.m88k.cmmu[j];
			uint32_t strap_id =
			    (mvme188_cmmu_addr[i * 2 + j] >> 12) & 0xff;
			cmmu->reg[CMMU_IDR] = (strap_id << 24) |
			    (M88200_ID << 21) | (9 << 16);
		}
		d->machine->cpus[i]->running = true;
	}
}


/*****************************************************************************
 *  MK48T02 RTC and 2 KB NVRAM (stride-4 at 0xfff80000..0xfff81fff)
 */

static void mvme188_nvram_save(struct mvme188_data *d)
{
	FILE *f;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "wb");
	if (f == NULL)
		return;
	fwrite(d->nvram, 1, MVME188_NVRAM_SIZE, f);
	if (!guest_time_is_set())
		d->rtc_file_offset = d->rtc_offset;
	fprintf(f, "%lld\n", (long long) d->rtc_file_offset);
	fclose(f);
}

static void mvme188_nvram_save_atexit(void)
{
	if (mvme188_nvram_dev != NULL)
		mvme188_nvram_save(mvme188_nvram_dev);
}

static void mvme188_nvram_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) (v >> 24);
	p[1] = (uint8_t) (v >> 16);
	p[2] = (uint8_t) (v >> 8);
	p[3] = (uint8_t) v;
}

static uint8_t mvme188_nvram_eac8(const uint8_t *p, size_t len)
{
	unsigned int sum = 0;
	size_t i;

	for (i = 0; i < len; i++) {
		sum += p[i];
		if (sum > 0xffU)
			sum = (sum + 1U) & 0xffU;
	}
	return (uint8_t) sum;
}

/*
 *  Populate clean factory defaults in blank MK48T02 NVRAM (ENV directory +
 *  SPCF/GNRL blocks in Bug mode with I/O controller probing enabled, plus
 *  BRDI board configuration with 20 MHz clock) so 188Bug cold-boots cleanly
 *  with MVME327A discovered and OpenBSD reads the board speed without warning.
 */
static void mvme188_nvram_defaults(struct mvme188_data *d)
{
	static const struct {
		uint16_t	off;
		uint8_t		len;
		const char	*bytes;
	} env_init[] = {
		/*  ENV directory (0x4f8..0x557, stride-4 addresses):  */
		{ 0x4f8, 8, "PRVT\xff\xf8\x15\x60" },
		{ 0x505, 11, "\x08\x00\x00SPCF\xff\xf8\x15\x80" },
		{ 0x515, 11, "\x34\x00\x00GNRL\xff\xf8\x16\x50" },
		{ 0x524, 12, "\x01\x18\x06\x00" "FREE\xff\xf8\x1a\xb0" },
		{ 0x535, 11, "\x4c\x00\x00" "BRDI\xff\xf8\x1b\xe0" },
		{ 0x544, 8, "\x01\x00\x02\x00" "NCNF" },
		/*  SPCF (0x560..0x593):  */
		{ 0x57c, 16, "\x01\x00\x00\x00\xff\xc0\x00\x00\xc0\x00\x00\x00"
		    "\x00\x00\x06\x10" },
		{ 0x58d, 4, "YYYE" },
		{ 0x594, 4, "\xff\xff\xff\xff" },
		/*  GNRL (0x594..0x6ab):  */
		{ 0x5e8, 4, "\xff\xff\xff\xff" },
		{ 0x640, 8, "\x00\x00\x00\x14\xff\xc7\xff\xfc" },
		{ 0x65c, 25, "\x00\x01\x00\x00\xff\xff\xc8\x07" "NYNYNNY\x00"
		    "BNBY\x00\x00\x0f" "NN" },
		{ 0x687, 3, "NY\x05" },
		{ 0x6aa, 1, "Y" },
	};
	uint32_t ram = (uint32_t) d->ram_size;
	size_t i;
	bool brdi_blank = true;

	/*  If ENV directory is absent, install Bug-mode defaults:  */
	if (memcmp(d->nvram + 0x4f8, "PRVT", 4) != 0 ||
	    memcmp(d->nvram + 0x508, "SPCF", 4) != 0 ||
	    memcmp(d->nvram + 0x518, "GNRL", 4) != 0) {
		memset(d->nvram + 0x4f0, 0, 0x6f8 - 0x4f0);
		for (i = 0; i < sizeof(env_init) / sizeof(env_init[0]); i++)
			memcpy(d->nvram + env_init[i].off, env_init[i].bytes,
			    env_init[i].len);
		/*  Fill configured RAM size in SPCF and GNRL:  */
		mvme188_nvram_be32(d->nvram + 0x564, ram);
		mvme188_nvram_be32(d->nvram + 0x578, ram);
		mvme188_nvram_be32(d->nvram + 0x650, ram);
		mvme188_nvram_be32(d->nvram + 0x658, ram);
		d->nvram[0x517] = mvme188_nvram_eac8(d->nvram + 0x560, 0x34);
		d->nvram[0x527] = mvme188_nvram_eac8(d->nvram + 0x594, 0x118);
	}

	/*  If BRDI block (0x6f8..0x7f7) is blank, populate MVME188 20 MHz:  */
	for (i = 0x6f8; i < 0x730; i++) {
		if (d->nvram[i] != 0x00 && d->nvram[i] != 0xff) {
			brdi_blank = false;
			break;
		}
	}
	if (brdi_blank) {
		uint8_t *b = d->nvram + 0x6f8;
		memset(b, 0, 0x100);
		memcpy(b + 0x00, "0100", 4);
		memcpy(b + 0x04, "000000000001", 12);
		memcpy(b + 0x10, "MVME188         ", 16);
		memcpy(b + 0x20, "01-W3627B01A    ", 16);
		snprintf((char *) b + 0x30, 5, "%02u00",
		    MVME188_CPU_HZ / 1000000U);
		b[0xff] = mvme188_nvram_eac8(b, 0xff);
	}
}

static void mvme188_nvram_load(struct mvme188_data *d)
{
	FILE *f;
	long long off;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "rb");
	if (f == NULL)
		return;
	if (fread(d->nvram, 1, MVME188_NVRAM_SIZE, f) == MVME188_NVRAM_SIZE &&
	    fscanf(f, "%lld", &off) == 1) {
		d->rtc_file_offset = off;
		if (!guest_time_is_set())
			d->rtc_offset = off;
	}
	fclose(f);
}

static uint64_t mvme188_time_us(struct mvme188_data *d)
{
	struct cpu *c = d->machine->cpus[d->machine->bootstrap_cpu];
	uint64_t instrs = (uint64_t) (c->ninstrs + c->n_translated_instrs);

	/*  Uncached ROM + MK48T02 polling on a 20 MHz MVME188 runs at
	    ~3 MIPS (188Bug's RTC/CLK test polls 500k iterations ~4.5M
	    instructions waiting for a 1-second tick).  */
	return instrs / 3ULL;
}

static time_t mvme188_clock_now(struct mvme188_data *d)
{
	return d->boot_time + (time_t) (mvme188_time_us(d) / 1000000ULL) +
	    d->rtc_offset;
}

static void mvme188_rtc_update_regs(struct mvme188_data *d)
{
	time_t t = mvme188_clock_now(d);
	struct tm *tm = gmtime(&t);
	uint8_t *r = &d->nvram[0x7f8];

	if (tm == NULL)
		return;

	r[1] = (uint8_t) ((r[1] & 0x80) | BCD(tm->tm_sec));
	r[2] = (uint8_t) BCD(tm->tm_min);
	r[3] = (uint8_t) BCD(tm->tm_hour);
	r[4] = (uint8_t) BCD(tm->tm_wday + 1);
	r[5] = (uint8_t) BCD(tm->tm_mday);
	r[6] = (uint8_t) BCD(tm->tm_mon + 1);
	r[7] = (uint8_t) BCD(tm->tm_year % 100);
}

static void mvme188_rtc_set_time(struct mvme188_data *d)
{
	struct tm tm;
	uint8_t *r = &d->nvram[0x7f8];
	int yr;
	time_t t;

	memset(&tm, 0, sizeof(tm));
	tm.tm_sec = FROM_BCD(r[1] & 0x7f);
	tm.tm_min = FROM_BCD(r[2] & 0x7f);
	tm.tm_hour = FROM_BCD(r[3] & 0x3f);
	tm.tm_mday = FROM_BCD(r[5] & 0x3f);
	tm.tm_mon = FROM_BCD(r[6] & 0x1f) - 1;
	yr = FROM_BCD(r[7]);
	tm.tm_year = yr < 70 ? yr + 100 : yr;
	t = timegm(&tm);
	if (t != (time_t) -1)
		d->rtc_offset = (int64_t) t -
		    (int64_t) (d->boot_time +
		    (time_t) (mvme188_time_us(d) / 1000000ULL));
	mvme188_nvram_save(d);
}

DEVICE_ACCESS(mvme188_nvram)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t idx = (uint32_t) ((relative_addr >> 2) & 0x7ff);
	uint8_t odata;

	(void) mem;

	if (writeflag == MEM_READ) {
		if (idx >= 0x7f8 && !(d->nvram[0x7f8] & 0xc0))
			mvme188_rtc_update_regs(d);
		odata = d->nvram[idx];
		memory_writemax64(cpu, data, len, odata);
	} else {
		uint8_t val = (uint8_t) (memory_readmax64(cpu, data, len) & 0xff);
		uint8_t old = d->nvram[idx];
		d->nvram[idx] = val;
		if (idx == 0x7f8) {
			if ((val & 0x40) && !(old & 0x40))
				mvme188_rtc_update_regs(d);
			if ((old & 0x80) && !(val & 0x80))
				mvme188_rtc_set_time(d);
		}
	}

	return 1;
}


/*****************************************************************************
 *  Memory-mapped device handlers
 */

DEVICE_ACCESS(mvme188_nodev)
{
	(void) cpu; (void) mem; (void) relative_addr;
	(void) data; (void) len; (void) writeflag; (void) extra;
	return 0;
}

DEVICE_ACCESS(mvme188_openbus)
{
	(void) cpu; (void) mem; (void) relative_addr; (void) extra;
	if (writeflag == MEM_READ)
		memset(data, 0xff, len);
	return 1;
}

DEVICE_ACCESS(mvme188_mem_high)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint64_t paddr = d->ram_size + relative_addr;
	uint32_t seg = (uint32_t) (paddr >> 22) & 0x3ff;
	uint8_t dest = d->mbus_dec[seg];

	if (dest == 0) {
		/*  Board 0 wraps modulo physical RAM size during 188Bug
		    memory-board alias sizing (4/16/32/64/128 MB).  */
		uint64_t wrapped = paddr & (d->ram_size - 1);
		return cpu->memory_rw(cpu, mem, wrapped, data, len,
		    writeflag, NO_EXCEPTIONS | PHYSICAL);
	}
	if (dest <= 3) {
		if (writeflag == MEM_READ)
			memset(data, 0xff, len);
		return 1;
	}
	return 0;
}

DEVICE_ACCESS(mvme188_rom)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;

	(void) cpu; (void) mem;
	if (writeflag == MEM_READ)
		memcpy(data, d->rom + (relative_addr & (MVME188_ROM_SIZE - 1)),
		    len);
	return 1;
}

DEVICE_ACCESS(mvme188_sram)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint64_t off = relative_addr & (MVME188_SRAM_SIZE - 1);

	(void) cpu; (void) mem;
	if (writeflag == MEM_READ)
		memcpy(data, d->sram + off, len);
	else
		memcpy(d->sram + off, data, len);
	return 1;
}

DEVICE_ACCESS(mvme188_duart)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	int reg = (int) ((relative_addr >> 2) & 0x0f);

	(void) mem;
	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		dev_scn2681_write(d->duart, reg, (uint8_t) (idata & 0xff));
	} else {
		uint8_t odata = dev_scn2681_read(d->duart, reg);
		memory_writemax64(cpu, data, len, odata);
	}
	return 1;
}

DEVICE_ACCESS(mvme188_intc)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t idata = 0, odata = 0;
	int i;

	(void) mem;

	if (writeflag == MEM_WRITE)
		idata = (uint32_t) memory_readmax64(cpu, data, len);

	if (off < 0x40) {
		uint32_t cpu_mask = (off >> 2) & 0x0f;
		if (writeflag == MEM_WRITE) {
			for (i = 0; i < MVME188_MAX_CPUS; i++)
				if (cpu_mask & (1U << i))
					d->ien[i] = idata;
			mvme188_update_irqs(d);
		} else {
			for (i = 0; i < MVME188_MAX_CPUS; i++)
				if (cpu_mask & (1U << i))
					odata |= d->ien[i];
		}
	} else {
		switch (off & ~3U) {
		case 0x40:	/*  IST  */
			odata = d->ist;
			break;
		case 0x80:	/*  SETSWI  */
			if (writeflag == MEM_WRITE) {
				d->ist |= (idata & 0x0f) |
				    (((idata >> 4) & 0x0f) << 24);
				mvme188_update_irqs(d);
			}
			break;
		case 0x84:	/*  CLRSWI  */
			if (writeflag == MEM_WRITE) {
				d->ist &= ~((idata & 0x0f) |
				    (((idata >> 4) & 0x0f) << 24));
				mvme188_update_irqs(d);
			}
			break;
		case 0x88:	/*  ISTATE  */
			odata = d->istate;
			break;
		case 0x8c:	/*  CLRINT  */
			if (writeflag == MEM_WRITE) {
				if (idata & 0x04) {
					d->istate &= ~0x04U;
					d->ist &= ~IRQ_ABORT;
				}
				if (idata & 0x02) {
					d->istate &= ~0x02U;
					d->ist &= ~IRQ_ACF;
				}
				if (idata & 0x01) {
					d->istate &= ~0x01U;
					d->ist &= ~IRQ_SF;
				}
				if (idata & 0x08)
					d->ist &= ~IRQ_ARBTO;
				mvme188_update_irqs(d);
			}
			break;
		default:
			debugmsg(d->subsys, "intc", VERBOSITY_DEBUG,
			    "unhandled %s offset 0x%x",
			    writeflag == MEM_WRITE ? "write" : "read", off);
			break;
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(mvme188_viack)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t odata = 0;

	(void) mem;

	switch (off & ~3U) {
	case 0x00:	/*  VIRQLV: VME interrupter level (1..7, 0=none)  */
		if (writeflag == MEM_WRITE) {
			d->virqlv = (uint32_t) memory_readmax64(cpu,
			    data, len) & 7U;
			mvme188_update_vme_irqs(d);
		} else {
			odata = d->virqlv;
		}
		break;
	case 0x04: case 0x08: case 0x0c: case 0x10:
	case 0x14: case 0x18: case 0x1c: {
		uint32_t lvl = (off >> 2) & 7U;
		if (writeflag == MEM_READ) {
			if ((d->virqlv & 7U) == lvl) {
				d->virqlv = 0;
				mvme188_update_vme_irqs(d);
				odata = d->virqv & 0xffU;
				break;
			}
			if (d->mvme327 != NULL) {
				int vec = dev_mvme327_vme_iack(d->mvme327,
				    (int) lvl);
				if (vec >= 0) {
					odata = (uint32_t) vec & 0xffU;
					break;
				}
			}
			if (d->mvme376 != NULL) {
				int vec = dev_mvme376_vme_iack(d->mvme376,
				    (int) lvl);
				if (vec >= 0) {
					odata = (uint32_t) vec & 0xffU;
					break;
				}
			}
		}
		/*  No VME interrupter active at this level: MVME188 SYSCON
		    sets bit 8 (0x100) rather than asserting TEA.  */
		odata = 0x100U;
		break;
	}
	case 0x20:	/*  VIRQV  */
		if (writeflag == MEM_WRITE)
			d->virqv = (uint32_t) memory_readmax64(cpu, data, len);
		else
			odata = d->virqv;
		break;
	default:
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(mvme188_vme_a16)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t a16 = (uint32_t) (relative_addr & 0xffffU);

	if (d->mvme327 != NULL &&
	    a16 >= MVME327_A16_ADDR0 &&
	    a16 + len <= MVME327_A16_ADDR0 + MVME327_CSR_SIZE) {
		return dev_mvme327_csr_access(cpu, mem,
		    a16 - MVME327_A16_ADDR0, data, len, writeflag, d->mvme327);
	}
	if (d->mvme376 != NULL &&
	    a16 >= MVME376_A16_ADDR0 &&
	    a16 + len <= MVME376_A16_ADDR0 + MVME376_CSR_SIZE) {
		return dev_mvme376_csr_access(cpu, mem,
		    a16 - MVME376_A16_ADDR0, data, len, writeflag, d->mvme376);
	}

	/*  Unmapped VME A16 short I/O ends with TEA (bus error).  */
	return 0;
}

DEVICE_ACCESS(mvme188_mvme374)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;

	/*  Only route 0xff000000 to VMEbus when MBus decoder selects VME (4);
	    otherwise (e.g. 188Bug ADT/NELA test), assert TEA.  */
	if (d->mbus_dec[MVME374_BASE0 >> 22] != 4)
		return 0;

	return dev_mvme374_access(cpu, mem, relative_addr, data, len,
	    writeflag, d->mvme374);
}

DEVICE_ACCESS(mvme188_gcsr)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0x0f);

	(void) mem;

	if (writeflag == MEM_WRITE) {
		uint8_t val = (uint8_t) (memory_readmax64(cpu, data, len) & 0xff);
		if (off == 0x03) {
			/*  GLOBAL1: SYSCON bit is read-only; LRST resets.  */
			d->gcsr[off] = (uint8_t) ((val & ~M188_SYSCON) |
			    M188_SYSCON);
			if (val & M188_LRST)
				d->reset_pending = true;
		} else if (off != 0x05) {
			d->gcsr[off] = val;
		}
	} else {
		memory_writemax64(cpu, data, len, d->gcsr[off]);
	}
	return 1;
}

DEVICE_ACCESS(mvme188_ucsr)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t idata = 0, odata = 0;

	(void) mem;

	if (writeflag == MEM_WRITE)
		idata = (uint32_t) memory_readmax64(cpu, data, len);

	switch (off & ~3U) {
	case 0x00:	/*  UCSR  */
		if (writeflag == MEM_WRITE) {
			/*  Writing 1 to PWRUPBIT clears it.  */
			uint32_t pwrup = d->ucsr & UCSR_PWRUPBIT;
			if (idata & UCSR_PWRUPBIT)
				pwrup = 0;
			d->ucsr = (idata & ~UCSR_PWRUPBIT) | pwrup;
		} else {
			odata = d->ucsr;
		}
		break;
	case 0x04:	/*  BASAD  */
		if (writeflag == MEM_WRITE)
			d->basad = idata;
		else
			odata = d->basad;
		break;
	case 0x0c:	/*  GLBRES: any write triggers global reset  */
		if (writeflag == MEM_WRITE)
			d->reset_pending = true;
		break;
	default:
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(mvme188_ccsr)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t idata = 0, odata = 0;

	(void) mem;

	if (writeflag == MEM_WRITE)
		idata = (uint32_t) memory_readmax64(cpu, data, len);

	switch (off & ~3U) {
	case 0x00:	/*  CCSR  */
		if (writeflag == MEM_WRITE)
			d->ccsr = idata;
		else
			odata = d->ccsr;
		break;
	case 0x04:	/*  ERROR  */
		if (writeflag == MEM_WRITE)
			d->error_reg = idata;
		else
			odata = d->error_reg;
		break;
	case 0x08:	/*  PCNFA  */
		if (writeflag == MEM_WRITE)
			d->pcnfa = idata;
		else
			odata = d->pcnfa;
		break;
	case 0x0c:	/*  PCNFB  */
		if (writeflag == MEM_WRITE)
			d->pcnfb = idata;
		else
			odata = d->pcnfb;
		break;
	case 0x10:	/*  EXTAD  */
		if (writeflag == MEM_WRITE)
			d->extad = idata;
		else
			odata = d->extad;
		break;
	case 0x14:	/*  EXTAM  */
		if (writeflag == MEM_WRITE)
			d->extam = idata;
		else
			odata = d->extam;
		break;
	case 0x18: {	/*  WHOAMI: bits 7:4 = HYPERmodule cfg, bits 3:0 = 1<<cpu  */
		uint32_t cfg = (d->ncpus == 4) ? 0x0U :
		    (d->ncpus == 2) ? 0x5U : 0xaU;
		odata = (cfg << 4) | (1U << (cpu->cpu_id & 3));
		break;
	}
	case 0x20:	/*  WMAD: Write MBus Address Decoder  */
		if (writeflag == MEM_WRITE) {
			uint32_t seg = (idata >> 22) & 0x3ff;
			uint8_t dest = (uint8_t) (idata & 0x07);
			d->mbus_dec[seg] = dest;
			d->rmad_latch = (seg << 22) | dest;
			if (seg == 0 && dest != 7)
				set_rom0(d, false);
			set_seg_overlay(d, seg,
			    dest == 0 ? 0 : (dest <= 3 ? 1 : 2));
		}
		break;
	case 0x24:	/*  RMAD: Read MBus Address Decoder  */
		if (writeflag == MEM_WRITE) {
			uint32_t seg = (idata >> 22) & 0x3ff;
			d->rmad_latch = (seg << 22) | d->mbus_dec[seg];
		} else {
			odata = d->rmad_latch;
		}
		break;
	case 0x28:	/*  WVAD: Write VMEbus Address Decoder  */
		if (writeflag == MEM_WRITE) {
			uint32_t seg = (idata >> 22) & 0x3ff;
			uint8_t dest = (uint8_t) (idata & 0x07);
			d->vme_dec[seg] = dest;
			d->rvad_latch = (seg << 22) | dest;
		}
		break;
	case 0x2c:	/*  RVAD: Read VMEbus Address Decoder  */
		if (writeflag == MEM_WRITE) {
			uint32_t seg = (idata >> 22) & 0x3ff;
			d->rvad_latch = (seg << 22) | d->vme_dec[seg];
		} else {
			odata = d->rvad_latch;
		}
		break;
	default:
		debugmsg(d->subsys, "ccsr", VERBOSITY_DEBUG,
		    "unhandled %s offset 0x%x",
		    writeflag == MEM_WRITE ? "write" : "read", off);
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(mvme188_cmmus)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;
	uint32_t page_id = (uint32_t) ((relative_addr >> 12) & 0xff);
	uint64_t reg_off = relative_addr & 0xfff;
	int i, matched = 0;

	for (i = 0; i < d->ncpus * 2; i++) {
		struct m8820x_cmmu *cmmu =
		    d->machine->cpus[i >> 1]->cd.m88k.cmmu[i & 1];
		if ((cmmu->reg[CMMU_IDR] >> 24) == page_id) {
			if (!dev_m8820x_access_reg(cpu, mem, reg_off, data,
			    len, writeflag, d->cmmu_dev[i]))
				return 0;
			matched = 1;
			if (writeflag == MEM_READ)
				break;
		}
	}
	return matched ? 1 : (writeflag == MEM_WRITE ? 1 : 0);
}

DEVICE_TICK(mvme188)
{
	struct mvme188_data *d = (struct mvme188_data *) extra;

	(void) cpu;
	if (d->reset_pending) {
		d->reset_pending = false;
		mvme188_do_reset(d);
	}
}


/*****************************************************************************
 *  Public entry points
 */

void dev_mvme188_set_rom(struct mvme188_data *d, const unsigned char *image,
	size_t len)
{
	size_t i;

	if (len == 0)
		return;
	if (len > MVME188_ROM_SIZE)
		len = MVME188_ROM_SIZE;
	for (i = 0; i < MVME188_ROM_SIZE; i += len)
		memcpy(d->rom + i, image,
		    MVME188_ROM_SIZE - i < len ? MVME188_ROM_SIZE - i : len);
	memcpy(d->rom_at_0, d->rom, MVME188_ROM_SIZE);
	set_rom0(d, true);
}

int dev_mvme188_console_handle(struct mvme188_data *d)
{
	return dev_scn2681_console_handle(d->duart, 0);
}

struct mvme188_data *dev_mvme188_init(struct machine *machine)
{
	struct mvme188_data *d;
	struct memory *mem = machine->memory;
	struct z8036_callbacks cio_cb;
	struct interrupt duart_irq_templ;
	char tmpstr[300];
	int i, j;

	if (machine->ncpus != 1 && machine->ncpus != 2 && machine->ncpus != 4)
		fatal_error(SUBSYS_MACHINE, "mvme188",
		    "MVME188 supports 1, 2, or 4 CPUs (got %i)",
		    machine->ncpus);

	CHECK_ALLOCATION(d = (struct mvme188_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->ncpus = machine->ncpus;
	d->ram_size = (uint64_t) machine->physical_ram_in_mb << 20;
	d->boot_time = guest_time();
	d->subsys = debugmsg_register_subsystem("mvme188");

	CHECK_ALLOCATION(d->rom = (uint8_t *) malloc(MVME188_ROM_SIZE));
	memset(d->rom, 0xff, MVME188_ROM_SIZE);
	CHECK_ALLOCATION(d->rom_at_0 = (uint8_t *) malloc(MVME188_ROM_SIZE));
	memset(d->rom_at_0, 0xff, MVME188_ROM_SIZE);
	CHECK_ALLOCATION(d->sram = (uint8_t *) calloc(1, MVME188_SRAM_SIZE));

	/*  Connect each CPU's INT pin and enable synchronous M-bus IRQ
	    delivery (SYSCON sits directly on the M-bus):  */
	for (i = 0; i < d->ncpus; i++) {
		snprintf(tmpstr, sizeof(tmpstr), "%s", machine->cpus[i]->path);
		INTERRUPT_CONNECT(tmpstr, d->cpu_irq[i]);
		machine->cpus[i]->cd.m88k.immediate_irq = true;
	}

	/*  DUART interrupt endpoint -> IRQ_DI:  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.mvme188_duart", machine->path);
	memset(&duart_irq_templ, 0, sizeof(duart_irq_templ));
	duart_irq_templ.name = tmpstr;
	duart_irq_templ.extra = d;
	duart_irq_templ.interrupt_assert = mvme188_duart_irq_assert;
	duart_irq_templ.interrupt_deassert = mvme188_duart_irq_deassert;
	interrupt_handler_register(&duart_irq_templ);

	d->duart = dev_scn2681_init(machine, tmpstr, "tty0", 1, "tty1", 0);
	dev_scn2681_set_clock(d->duart, MVME188_DUART_XTAL_HZ, MVME188_CPU_HZ);
	dev_scn2681_set_ct_irq(d->duart, mvme188_duart_ct_irq, d);

	/*  Zilog Z8536 CIO at 0xfff83000 (stride 4, 4 MHz PCLK; ~10 MIPS
	    effective rate for uncached local-bus I/O loops):  */
	memset(&cio_cb, 0, sizeof(cio_cb));
	cio_cb.extra = d;
	cio_cb.irq_cb = mvme188_cio_irq;
	d->cio = dev_z8536_init(machine, "mvme188_cio", MVME188_CIO_BASE, 4,
	    MVME188_CIO_PCLK_HZ, MVME188_CPU_HZ / 2, &cio_cb);

	/*  MVME327A SCSI IPC controller at VME A16 0xffffa600 (ID 7):  */
	{
		struct mvme327_callbacks m327_cb;
		memset(&m327_cb, 0, sizeof(m327_cb));
		m327_cb.extra = d;
		m327_cb.vme_irq_cb = mvme188_vme327_irq;
		d->mvme327 = dev_mvme327_create(machine,
		    MVME327_DEFAULT_HOST_ID, &m327_cb);
	}

	/*  MVME376 Ethernet (Am7990 LANCE) at VME A16 0xffff1200 + 256 KB
	    dual-ported SRAM at 0xfd6c0000:  */
	{
		struct mvme376_callbacks m376_cb;
		memset(&m376_cb, 0, sizeof(m376_cb));
		m376_cb.extra = d;
		m376_cb.vme_irq_cb = mvme188_vme376_irq;
		d->mvme376 = dev_mvme376_create(machine, &m376_cb);
	}

	/*  MVME374 Ethernet IPC controller at VME 0xff000000 (1 MB):  */
	d->mvme374 = dev_mvme374_create(machine, NULL);

	/*  NVRAM persistence and factory defaults:  */
	if (machine->nvram_filename != NULL && machine->nvram_filename[0]) {
		CHECK_ALLOCATION(d->nvram_file = strdup(machine->nvram_filename));
		mvme188_nvram_load(d);
		if (mvme188_nvram_dev == NULL) {
			mvme188_nvram_dev = d;
			atexit(mvme188_nvram_save_atexit);
		}
	}
	mvme188_nvram_defaults(d);

	mvme188_board_reset(d, true);

	/*  Memory board 0 alias window (ram_size..128 MB) for 188Bug
	    memory-board sizing probe:  */
	if (d->ram_size < 0x08000000ULL) {
		memory_device_register(mem, "mvme188_mem_high", d->ram_size,
		    0x08000000ULL - d->ram_size, dev_mvme188_mem_high_access,
		    d, DM_DEFAULT, NULL);
	}

	/*  EPROM (0xffc00000) and SRAM (0xffe00000):  */
	memory_device_register(mem, "mvme188_rom", MVME188_ROM_BASE,
	    MVME188_ROM_SIZE, dev_mvme188_rom_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);
	memory_device_register(mem, "mvme188_sram", MVME188_SRAM_BASE,
	    MVME188_SRAM_SIZE, dev_mvme188_sram_access, d,
	    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
	    DM_READS_HAVE_NO_SIDE_EFFECTS, d->sram);

	/*  Unmapped gaps around ROM/SRAM -> TEA bus error:  */
	memory_device_register(mem, "mvme188_gap0",
	    MVME188_ROM_BASE + MVME188_ROM_SIZE,
	    MVME188_SRAM_BASE - (MVME188_ROM_BASE + MVME188_ROM_SIZE),
	    dev_mvme188_nodev_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_gap1",
	    MVME188_SRAM_BASE + MVME188_SRAM_SIZE,
	    0xfff00000ULL - (MVME188_SRAM_BASE + MVME188_SRAM_SIZE),
	    dev_mvme188_nodev_access, d, DM_DEFAULT, NULL);

	/*  SYSCON I/O space (0xfff80000..0xfff88fff):  */
	memory_device_register(mem, "mvme188_nvram", MVME188_NVRAM_BASE,
	    MVME188_NVRAM_WINDOW, dev_mvme188_nvram_access, d,
	    DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_duart", MVME188_DUART_BASE,
	    0x40, dev_mvme188_duart_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_intc", MVME188_INTC_BASE,
	    0x100, dev_mvme188_intc_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_viack", MVME188_VIACK_BASE,
	    0x100, dev_mvme188_viack_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_gcsr", MVME188_GCSR_BASE,
	    0x100, dev_mvme188_gcsr_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_ucsr", MVME188_UCSR_BASE,
	    0x100, dev_mvme188_ucsr_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme188_ccsr", MVME188_CCSR_BASE,
	    0x100, dev_mvme188_ccsr_access, d, DM_DEFAULT, NULL);

	/*  VMEbus board memory windows: MVME376 SRAM (0xfd6c0000, 256 KB)
	    and MVME374 shared RAM/IPC (0xff000000, 1 MB):  */
	memory_device_register(mem, "mvme376_sram", MVME376_SRAM_BASE0,
	    MVME376_SRAM_SIZE, dev_mvme376_sram_access, d->mvme376,
	    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
	    DM_READS_HAVE_NO_SIDE_EFFECTS, dev_mvme376_sram(d->mvme376));
	memory_device_register(mem, "mvme374", MVME374_BASE0,
	    MVME374_RAM_SIZE, dev_mvme188_mvme374_access, d,
	    DM_DEFAULT, NULL);

	/*  VME A16 short I/O space (MVME327A, MVME376; rest TEA):  */
	memory_device_register(mem, "mvme188_vme_a16", MVME188_VMEA16_BASE,
	    0x10000, dev_mvme188_vme_a16_access, d, DM_DEFAULT, NULL);

	/*  HYPERmodule MC88200 CMMUs (2 per active CPU, rev 9) with dynamic
	    IDR[31:24] address decoding across 0xfff00000..0xfff7ffff:  */
	for (i = 0; i < d->ncpus; i++) {
		for (j = 0; j < 2; j++) {
			struct m8820x_cmmu *cmmu;
			int idx = i * 2 + j;
			uint32_t strap_id = (mvme188_cmmu_addr[idx] >> 12) & 0xff;

			CHECK_ALLOCATION(cmmu = (struct m8820x_cmmu *)
			    calloc(1, sizeof(*cmmu)));
			machine->cpus[i]->cd.m88k.cmmu[j] = cmmu;
			cmmu->reg[CMMU_IDR] = (strap_id << 24) |
			    (M88200_ID << 21) | (9 << 16);
			cmmu->batc[8] = BATC8;
			cmmu->batc[9] = BATC9;
			d->cmmu_dev[idx] = dev_m8820x_create(i, j);
		}
	}
	memory_device_register(mem, "mvme188_cmmus", 0xfff00000ULL,
	    0x80000ULL, dev_mvme188_cmmus_access, d, DM_DEFAULT, NULL);

	machine_add_tickfunction(machine, dev_mvme188_tick, d, 14);

	return d;
}
