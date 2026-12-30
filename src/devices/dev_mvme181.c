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
 *  COMMENT: Motorola MVME181 board logic (OBIO, SSR/SCR, CMMUs, VMEbus glue)
 *
 *  References: Motorola MVME181 ("AngelFire-2") RISC Single Board Computer
 *  memory map, OpenBSD/mvme88k mvme181.h, and 181Bug EPROM disassembly.
 *
 *  Memory map:
 *	0x00000000		Onboard DRAM (8 MB default; EPROM alias at reset
 *				until M181_SCR bit 2 is set)
 *	0xff800000..0xff87ffff	512 KB EPROM (181Bug)
 *	0xffe10000		System Status Register (M181_SSR, R)
 *	0xffe20000		System Control Register (M181_SCR, R/W)
 *	0xffe30000		Clear Parity Error Interrupt (M181_CPEI, R)
 *	0xffe40000..0xffe4003f	MC68681 DUART (stride-4)
 *	0xffe80000..0xffe8000f	VMEbus Interrupt Acknowledge (M181_VMEVEC)
 *	0xffee0000		Clear Abort Interrupt (M181_CLRABRT, R)
 *	0xfff00000..0xfff7ffff	MC88200 CMMUs (Code 0xfff7e000, Data 0xfff7f000)
 *	0xffff0000..0xffffffff	VMEbus A16 Short I/O (MVME327A, MVME376)
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_mvme181.h"
#include "dev_mvme327.h"
#include "dev_mvme376.h"
#include "device.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/m8820x.h"


#define	MVME181_CPU_HZ		20000000U
#define	MVME181_DUART_XTAL_HZ	3686400U


struct mvme181_data {
	struct machine		*machine;
	int			subsys;

	uint8_t			*rom;
	uint8_t			*rom_at_0;
	bool			rom0;

	/*  Onboard control/status registers:  */
	uint32_t		ssr;		/*  0xffe10000 (R)  */
	uint32_t		scr;		/*  0xffe20000 (R/W)  */

	/*  CPU interrupt line:  */
	struct interrupt	cpu_irq;
	bool			irq_asserted;

	/*  MC68681 DUART:  */
	struct scn2681_data	*duart;

	/*  VMEbus peripherals:  */
	struct mvme327_data	*mvme327;
	struct mvme376_data	*mvme376;
	uint8_t			vme_irq_src[8];	/*  bit 0=327, bit 1=376  */

	/*  Two MC88200 CMMUs (0=Code, 1=Data):  */
	struct m8820x_data	*cmmu_dev[2];
};


/*****************************************************************************
 *  Interrupt routing
 */

static void mvme181_update_irq(struct mvme181_data *d)
{
	uint32_t pending = (d->ssr & d->scr & M181_IRQ_MASK) |
	    (d->ssr & M181_SSR_ACFAIL);
	bool want = (pending != 0);

	if (want == d->irq_asserted)
		return;
	d->irq_asserted = want;
	if (want)
		INTERRUPT_ASSERT(d->cpu_irq);
	else
		INTERRUPT_DEASSERT(d->cpu_irq);
}

static void mvme181_set_ssr_bit(struct mvme181_data *d, uint32_t bit,
	int asserted)
{
	if (asserted)
		d->ssr |= bit;
	else
		d->ssr &= ~bit;
	mvme181_update_irq(d);
}

static void mvme181_duart_irq_assert(struct interrupt *irq)
{
	mvme181_set_ssr_bit((struct mvme181_data *) irq->extra,
	    M181_IRQ_DUART, 1);
}

static void mvme181_duart_irq_deassert(struct interrupt *irq)
{
	mvme181_set_ssr_bit((struct mvme181_data *) irq->extra,
	    M181_IRQ_DUART, 0);
}

static void mvme181_duart_ct_irq(void *extra, int asserted)
{
	(void) extra;
	(void) asserted;
	/*  Counter/timer interrupts are combined inside scn2681 into its
	    single IRQ output, which drives M181_IRQ_DUART via the interrupt
	    endpoint above.  */
}

static void mvme181_set_vme_irq(struct mvme181_data *d, uint8_t src_bit,
	int level, int asserted)
{
	if (level < 1 || level > 7)
		return;
	if (asserted)
		d->vme_irq_src[level] |= src_bit;
	else
		d->vme_irq_src[level] &= (uint8_t) ~src_bit;
	mvme181_set_ssr_bit(d, M181_IRQ_VME(level),
	    d->vme_irq_src[level] != 0);
}

static void mvme181_vme327_irq(void *extra, int level, int asserted)
{
	mvme181_set_vme_irq((struct mvme181_data *) extra, 0x01, level,
	    asserted);
}

static void mvme181_vme376_irq(void *extra, int level, int asserted)
{
	mvme181_set_vme_irq((struct mvme181_data *) extra, 0x02, level,
	    asserted);
}


/*****************************************************************************
 *  ROM at 0 overlay and board reset
 */

DEVICE_ACCESS(mvme181_rom);

static void invalidate_low_pages(struct mvme181_data *d, uint64_t end_addr)
{
	struct cpu *c = d->machine->cpus[0];
	uint64_t a;

	for (a = 0; a < end_addr; a += 0x1000)
		c->invalidate_code_translation(c, a, INVALIDATE_PADDR);
	c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
}

static void set_rom0(struct mvme181_data *d, bool on)
{
	struct memory *mem = d->machine->memory;
	int i;

	if (on == d->rom0)
		return;
	d->rom0 = on;

	if (on) {
		memory_device_register(mem, "mvme181_rom0", 0,
		    MVME181_ROM_SIZE, dev_mvme181_rom_access, d,
		    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
		    d->rom_at_0);
	} else {
		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, "mvme181_rom0") == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
	}

	invalidate_low_pages(d, MVME181_ROM_SIZE);
}

static void mvme181_board_reset(struct mvme181_data *d)
{
	/*
	 *  S3-1 (SYSCON) closed -> MVME181 is VMEbus system controller so
	 *  181Bug probes VME I/O boards (MVME327A, etc.).
	 *  DRAM base strap bits [4:3] = 0 -> onboard 8 MB DRAM at 0x00000000.
	 *  S3-6 (BOARDMODE) = 1 -> Bug direct mode (drops cleanly to 181-Bug>
	 *  without attempting unsolicited autoboot).
	 */
	d->ssr = M181_SSR_SYSCON | M181_SSR_BOARDMODE;
	d->scr = 0;
	memset(d->vme_irq_src, 0, sizeof(d->vme_irq_src));

	if (d->duart != NULL)
		dev_scn2681_reset(d->duart);
	if (d->mvme327 != NULL)
		dev_mvme327_reset(d->mvme327);
	if (d->mvme376 != NULL)
		dev_mvme376_reset(d->mvme376);

	mvme181_update_irq(d);
}


/*****************************************************************************
 *  Memory-mapped device handlers
 */

DEVICE_ACCESS(mvme181_rom)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;

	(void) cpu;
	(void) mem;
	if (writeflag == MEM_READ)
		memcpy(data, d->rom + (relative_addr & (MVME181_ROM_SIZE - 1)),
		    len);
	return 1;
}

DEVICE_ACCESS(mvme181_ssr)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;

	(void) mem;
	(void) relative_addr;
	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, d->ssr);
	return 1;
}

DEVICE_ACCESS(mvme181_scr)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;

	(void) mem;
	(void) relative_addr;
	if (writeflag == MEM_WRITE) {
		uint32_t val = (uint32_t) memory_readmax64(cpu, data, len);
		d->scr = val & M181_SCR_VALID_MASK;
		set_rom0(d, (d->scr & M181_SCR_ROM0_DIS) == 0);
		mvme181_update_irq(d);
	} else {
		memory_writemax64(cpu, data, len, d->scr);
	}
	return 1;
}

DEVICE_ACCESS(mvme181_cpei)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;

	(void) mem;
	(void) relative_addr;
	/*  Reading 0xffe30000 clears the latched parity error interrupt.  */
	if (writeflag == MEM_READ) {
		mvme181_set_ssr_bit(d, M181_IRQ_PARITY, 0);
		memory_writemax64(cpu, data, len, 0);
	}
	return 1;
}

DEVICE_ACCESS(mvme181_clrabrt)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;

	(void) mem;
	(void) relative_addr;
	/*  Reading 0xffee0000 clears the latched abort switch interrupt.  */
	if (writeflag == MEM_READ) {
		mvme181_set_ssr_bit(d, M181_IRQ_ABORT, 0);
		memory_writemax64(cpu, data, len, 0);
	}
	return 1;
}

DEVICE_ACCESS(mvme181_duart)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;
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

DEVICE_ACCESS(mvme181_vmevec)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;
	int level = (int) ((relative_addr >> 1) & 7U);
	uint32_t odata = 0xffU;

	(void) mem;
	if (writeflag == MEM_READ) {
		if (level >= 1 && level <= 7) {
			int vec = -1;
			if (d->mvme327 != NULL)
				vec = dev_mvme327_vme_iack(d->mvme327, level);
			if (vec < 0 && d->mvme376 != NULL)
				vec = dev_mvme376_vme_iack(d->mvme376, level);
			if (vec >= 0)
				odata = (uint32_t) vec & 0xffU;
		}
		memory_writemax64(cpu, data, len, odata);
	}
	return 1;
}

DEVICE_ACCESS(mvme181_vme_a16)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;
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

	/*  Unmapped VME A16 short I/O terminates with TEA (bus error).  */
	return 0;
}

DEVICE_ACCESS(mvme181_cmmus)
{
	struct mvme181_data *d = (struct mvme181_data *) extra;
	uint32_t page_id = (uint32_t) ((relative_addr >> 12) & 0xff);
	uint64_t reg_off = relative_addr & 0xfff;
	int i, matched = 0;

	for (i = 0; i < 2; i++) {
		struct m8820x_cmmu *cmmu = d->machine->cpus[0]->cd.m88k.cmmu[i];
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


/*****************************************************************************
 *  Public entry points
 */

void dev_mvme181_set_rom(struct mvme181_data *d, const unsigned char *image,
	size_t len)
{
	size_t i;

	if (len == 0)
		return;
	if (len > MVME181_ROM_SIZE)
		len = MVME181_ROM_SIZE;
	for (i = 0; i < MVME181_ROM_SIZE; i += len)
		memcpy(d->rom + i, image,
		    MVME181_ROM_SIZE - i < len ? MVME181_ROM_SIZE - i : len);
	memcpy(d->rom_at_0, d->rom, MVME181_ROM_SIZE);
	set_rom0(d, true);
}

int dev_mvme181_console_handle(struct mvme181_data *d)
{
	return dev_scn2681_console_handle(d->duart, 0);
}

void dev_mvme181_set_abort(struct mvme181_data *d, int asserted)
{
	mvme181_set_ssr_bit(d, M181_IRQ_ABORT, asserted);
}

void dev_mvme181_set_parity_error(struct mvme181_data *d, int asserted)
{
	mvme181_set_ssr_bit(d, M181_IRQ_PARITY, asserted);
}

struct mvme181_data *dev_mvme181_init(struct machine *machine)
{
	static const uint32_t cmmu_ids[2] = {
		MVME181_CMMU_CODE_ID, MVME181_CMMU_DATA_ID
	};
	struct mvme181_data *d;
	struct memory *mem = machine->memory;
	struct interrupt duart_irq_templ;
	char tmpstr[300];
	int j;

	if (machine->ncpus != 1)
		fatal_error(SUBSYS_MACHINE, "mvme181",
		    "MVME181 supports 1 CPU (got %i)", machine->ncpus);

	CHECK_ALLOCATION(d = (struct mvme181_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->subsys = debugmsg_register_subsystem("mvme181");

	CHECK_ALLOCATION(d->rom = (uint8_t *) malloc(MVME181_ROM_SIZE));
	memset(d->rom, 0xff, MVME181_ROM_SIZE);
	CHECK_ALLOCATION(d->rom_at_0 = (uint8_t *) malloc(MVME181_ROM_SIZE));
	memset(d->rom_at_0, 0xff, MVME181_ROM_SIZE);

	/*  Connect CPU 0's INT pin and enable immediate IRQ delivery:  */
	snprintf(tmpstr, sizeof(tmpstr), "%s", machine->cpus[0]->path);
	INTERRUPT_CONNECT(tmpstr, d->cpu_irq);
	machine->cpus[0]->cd.m88k.immediate_irq = true;

	/*  MC68681 DUART interrupt endpoint -> M181_IRQ_DUART:  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.mvme181_duart", machine->path);
	memset(&duart_irq_templ, 0, sizeof(duart_irq_templ));
	duart_irq_templ.name = tmpstr;
	duart_irq_templ.extra = d;
	duart_irq_templ.interrupt_assert = mvme181_duart_irq_assert;
	duart_irq_templ.interrupt_deassert = mvme181_duart_irq_deassert;
	interrupt_handler_register(&duart_irq_templ);

	d->duart = dev_scn2681_init(machine, tmpstr, "tty0", 1, "tty1", 0);
	dev_scn2681_set_clock(d->duart, MVME181_DUART_XTAL_HZ, MVME181_CPU_HZ);
	dev_scn2681_set_ct_irq(d->duart, mvme181_duart_ct_irq, d);

	/*  MVME327A SCSI IPC controller at VME A16 0xffffa600 (ID 7):  */
	{
		struct mvme327_callbacks m327_cb;
		memset(&m327_cb, 0, sizeof(m327_cb));
		m327_cb.extra = d;
		m327_cb.vme_irq_cb = mvme181_vme327_irq;
		d->mvme327 = dev_mvme327_create(machine,
		    MVME327_DEFAULT_HOST_ID, &m327_cb);
	}

	/*  MVME376 Ethernet (Am7990 LANCE) at VME A16 0xffff1200 + 256 KB
	    dual-ported SRAM at 0xfd6c0000:  */
	{
		struct mvme376_callbacks m376_cb;
		memset(&m376_cb, 0, sizeof(m376_cb));
		m376_cb.extra = d;
		m376_cb.vme_irq_cb = mvme181_vme376_irq;
		d->mvme376 = dev_mvme376_create(machine, &m376_cb);
	}

	mvme181_board_reset(d);

	/*  512 KB EPROM at 0xff800000..0xff87ffff:  */
	memory_device_register(mem, "mvme181_rom", MVME181_ROM_BASE,
	    MVME181_ROM_SIZE, dev_mvme181_rom_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);

	/*  OBIO control/status registers and DUART:  */
	memory_device_register(mem, "mvme181_ssr", MVME181_SSR_BASE,
	    0x10, dev_mvme181_ssr_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme181_scr", MVME181_SCR_BASE,
	    0x10, dev_mvme181_scr_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme181_cpei", MVME181_CPEI_BASE,
	    0x10, dev_mvme181_cpei_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme181_duart", MVME181_DUART_BASE,
	    0x40, dev_mvme181_duart_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme181_vmevec", MVME181_VMEVEC_BASE,
	    0x10, dev_mvme181_vmevec_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "mvme181_clrabrt", MVME181_CLRABRT_BASE,
	    0x10, dev_mvme181_clrabrt_access, d, DM_DEFAULT, NULL);

	/*  MVME376 dual-ported SRAM (0xfd6c0000, 256 KB):  */
	memory_device_register(mem, "mvme376_sram", MVME376_SRAM_BASE0,
	    MVME376_SRAM_SIZE, dev_mvme376_sram_access, d->mvme376,
	    DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK |
	    DM_READS_HAVE_NO_SIDE_EFFECTS, dev_mvme376_sram(d->mvme376));

	/*  VMEbus A16 Short I/O (MVME327A, MVME376; rest TEA):  */
	memory_device_register(mem, "mvme181_vme_a16", MVME181_VMEA16_BASE,
	    0x10000, dev_mvme181_vme_a16_access, d, DM_DEFAULT, NULL);

	/*  Two MC88200 CMMUs (rev 9) with dynamic IDR[31:24] decoding across
	    0xfff00000..0xfff7ffff (default Code 0xfff7e000, Data 0xfff7f000):  */
	for (j = 0; j < 2; j++) {
		struct m8820x_cmmu *cmmu;

		CHECK_ALLOCATION(cmmu = (struct m8820x_cmmu *)
		    calloc(1, sizeof(*cmmu)));
		machine->cpus[0]->cd.m88k.cmmu[j] = cmmu;
		cmmu->reg[CMMU_IDR] = (cmmu_ids[j] << 24) |
		    (M88200_ID << 21) | (9 << 16);
		cmmu->batc[8] = BATC8;
		cmmu->batc[9] = BATC9;
		d->cmmu_dev[j] = dev_m8820x_create(0, j);
	}
	memory_device_register(mem, "mvme181_cmmus", MVME181_CMMU_BASE,
	    0x80000ULL, dev_mvme181_cmmus_access, d, DM_DEFAULT, NULL);

	return d;
}
