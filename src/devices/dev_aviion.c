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
 *  ANY EXPRESS OR IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 *  PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR
 *  CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 *  EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 *  PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 *  OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 *  WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *  OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 *  ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 *
 *  COMMENT: Data General AViiON 4600 board logic (SYSCON, DUARTs, RTC/NVRAM)
 *
 *  Memory map (AViiON 4600 / AV530 family, derived from AV4600 SCM ROM):
 *	0x00000000		DRAM (also EPROM alias after reset until mapped)
 *	0xffc00000..0xffc7ffff	512 KB SCM EPROM
 *	0xfff00000..0xfff7ffff	MC88200 CMMUs (dynamic IDR[31:24] decode;
 *				power-on D0=0xfff78000, I0=0xfff79000, ...)
 *	0xfff80000..0xfff81fff	MK48T02 RTC/NVRAM (2 KB, stride-4)
 *	0xfff82000..0xfff8203f	MC68681 / SCC2692 DUART 0 (console, stride-4)
 *	0xfff82040..0xfff8207f	MC68681 / SCC2692 DUART 1 (modem/aux, stride-4)
 *	0xfff82800..0xfff828ff	Auxiliary controller / parallel port
 *	0xfff83000..0xfff83fff	Board status / LED / timer registers
 *	0xfff84000..0xfff840ff	SYSCON Interrupt Controller (IEN0..3, IST, SWI)
 *	0xfff85000..0xfff850ff	VMEbus Interrupt Acknowledge (VIRQLV, VIACK1..7)
 *	0xfff86000..0xfff860ff	VMEbus Global CSRs
 *	0xfff87000..0xfff870ff	UCSR, BASAD, GLBRES
 *	0xfff88000..0xfff880ff	CCSR, ERROR, WHOAMI, address decoders
 *	0xfff8d000..0xfff8ffff	AV4600 system / extended INTC / memory config
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "dev_aviion.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "guest_time.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "net.h"

#include "thirdparty/m8820x.h"

#define	AVIION_MAX_CPUS		4
#define	AVIION_ROM_BASE		0xffc00000ULL
#define	AVIION_ROM_SIZE		0x00080000ULL

#define	AVIION_NVRAM_BASE	0xfff80000ULL
#define	AVIION_NVRAM_SIZE	0x00000800	/*  2 KB MK48T02  */
#define	AVIION_NVRAM_WINDOW	0x00002000ULL	/*  stride-4  */
#define	AVIION_DUART0_BASE	0xfff82000ULL
#define	AVIION_DUART1_BASE	0xfff82040ULL
#define	AVIION_AUX_BASE		0xfff82800ULL
#define	AVIION_LED_BASE		0xfff83000ULL
#define	AVIION_INTC_BASE	0xfff84000ULL
#define	AVIION_VIACK_BASE	0xfff85000ULL
#define	AVIION_GCSR_BASE	0xfff86000ULL
#define	AVIION_UCSR_BASE	0xfff87000ULL
#define	AVIION_CCSR_BASE	0xfff88000ULL
#define	AVIION_SYS_BASE		0xfff8d000ULL
#define	AVIION_SYS_SIZE		0x00003000ULL	/*  0xfff8d000..0xfff8ffff  */

#define	IRQ_DTI			0x10000000U
#define	IRQ_DI			0x00020000U
#define	IRQ_ABORT		0x80000000U
#define	IRQ_ACF			0x40000000U
#define	IRQ_ARBTO		0x20000000U
#define	IRQ_SF			0x00100000U

/*  Extended INTC (0xfff8e000) interrupt bits:  */
#define	EXT_IRQ_DUART1		(1U << 13)	/*  DG/UX EXT_IEN mask 0x2000  */
#define	EXT_IRQ_SCSI0		(1U << 17)	/*  DG/UX EXT_IEN mask 0x20000  */
#define	EXT_IRQ_LAN0		(1U << 19)	/*  ROM 0xffc06fb0 (0x00010013)  */

#define	UCSR_PWRUPBIT		0x00004000U

#define	AVIION_CPU_HZ		33000000U
#define	AVIION_DUART_XTAL_HZ	3686400U

#define	BCD(x)			((((x) / 10) << 4) + ((x) % 10))
#define	FROM_BCD(x)		((((x) >> 4) & 0xf) * 10 + ((x) & 0xf))

struct aviion_data {
	int			subsys;
	struct machine		*machine;
	int			ncpus;
	uint64_t		ram_size;

	struct interrupt	cpu_irq[AVIION_MAX_CPUS];
	int			irq_asserted[AVIION_MAX_CPUS];

	/*  EPROM:  */
	uint8_t			*rom;
	uint8_t			*rom_at_0;
	bool			rom0;

	/*  SYSCON interrupt controller:  */
	uint32_t		ien[AVIION_MAX_CPUS];
	uint32_t		ist;
	uint32_t		istate;

	/*  Extended AV4600 interrupt controller (0xfff8e000):  */
	uint32_t		ext_ien[AVIION_MAX_CPUS];
	uint32_t		ext_ist;

	/*  AV4600 timers (0xfff8f000): 4 per-CPU + 1 system timer:  */
	struct {
		uint32_t	val;
		uint32_t	ctrl;
		uint64_t	base_ninstrs;
	} cpu_tmr[AVIION_MAX_CPUS], sys_tmr;

	/*  Board control registers:  */
	uint32_t		virqlv;
	uint8_t			gcsr[0x10];
	uint32_t		ucsr;
	uint32_t		basad;
	uint32_t		ccsr;
	uint32_t		error_reg;
	uint32_t		memcfg;		/*  0xfff8ff00  */
	uint32_t		memctl;		/*  0xfff8fffc  */
	uint32_t		df04;		/*  0xfff8df04  */
	uint32_t		led_reg;	/*  0xfff83100  */
	uint32_t		aux_regs[64];

	/*  On-board peripherals:  */
	struct scn2681_data	*duart0;
	struct scn2681_data	*duart1;
	struct le_data		*lan0;
	uint32_t		ilacc_rap;
	uint32_t		ilacc_csr_hi[4];
	struct m8820x_data	*cmmu_dev[AVIION_MAX_CPUS * 2];

	/*  MK48T02 RTC/NVRAM:  */
	uint8_t			nvram[AVIION_NVRAM_SIZE];
	time_t			boot_time;
	int64_t			rtc_offset;
	int64_t			rtc_file_offset;
	char			*nvram_file;

	/*  On-board Ethernet MAC PROM (0xfffb0110..0xfffb0127, stride-4):  */
	uint8_t			mac[6];

	bool			reset_pending;
};

static struct aviion_data *aviion_nvram_dev;


/*****************************************************************************
 *  Interrupt controller
 */

static void aviion_update_irqs(struct aviion_data *d)
{
	int i;

	for (i = 0; i < d->ncpus; i++) {
		int active = ((d->ist & d->ien[i]) != 0) ||
		    ((d->ext_ist & d->ext_ien[i]) != 0);
		if (active && !d->irq_asserted[i])
			INTERRUPT_ASSERT(d->cpu_irq[i]);
		else if (!active && d->irq_asserted[i])
			INTERRUPT_DEASSERT(d->cpu_irq[i]);
		d->irq_asserted[i] = active;
	}
}

static void aviion_set_ist(struct aviion_data *d, uint32_t bit, int asserted)
{
	if (asserted)
		d->ist |= bit;
	else
		d->ist &= ~bit;
	aviion_update_irqs(d);
}

static void aviion_duart0_irq_assert(struct interrupt *interrupt)
{
	aviion_set_ist((struct aviion_data *) interrupt->extra, IRQ_DI, 1);
}

static void aviion_duart0_irq_deassert(struct interrupt *interrupt)
{
	aviion_set_ist((struct aviion_data *) interrupt->extra, IRQ_DI, 0);
}

static void aviion_duart0_ct_irq(void *extra, int asserted)
{
	aviion_set_ist((struct aviion_data *) extra, IRQ_DTI, asserted);
}

static void aviion_set_ext_ist(struct aviion_data *d, uint32_t bit, int asserted)
{
	if (asserted)
		d->ext_ist |= bit;
	else
		d->ext_ist &= ~bit;
	aviion_update_irqs(d);
}

static void aviion_duart1_irq_assert(struct interrupt *interrupt)
{
	aviion_set_ext_ist((struct aviion_data *) interrupt->extra,
	    EXT_IRQ_DUART1, 1);
}

static void aviion_duart1_irq_deassert(struct interrupt *interrupt)
{
	aviion_set_ext_ist((struct aviion_data *) interrupt->extra,
	    EXT_IRQ_DUART1, 0);
}

static void aviion_scsi0_irq_assert(struct interrupt *interrupt)
{
	struct aviion_data *d = (struct aviion_data *) interrupt->extra;
	debugmsg(d->subsys, "irq", VERBOSITY_DEBUG,
	    "scsi0 IRQ assert (ien0=0x%08x ext_ien0=0x%08x)",
	    d->ien[0], d->ext_ien[0]);
	aviion_set_ext_ist(d, EXT_IRQ_SCSI0, 1);
}

static void aviion_scsi0_irq_deassert(struct interrupt *interrupt)
{
	aviion_set_ext_ist((struct aviion_data *) interrupt->extra,
	    EXT_IRQ_SCSI0, 0);
}

static void aviion_lan0_irq_assert(struct interrupt *interrupt)
{
	aviion_set_ext_ist((struct aviion_data *) interrupt->extra,
	    EXT_IRQ_LAN0, 1);
}

static void aviion_lan0_irq_deassert(struct interrupt *interrupt)
{
	aviion_set_ext_ist((struct aviion_data *) interrupt->extra,
	    EXT_IRQ_LAN0, 0);
}

static void aviion_lan0_mem_access(void *extra, uint32_t addr,
	unsigned char *buf, size_t len, int writeflag)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	struct cpu *c = d->machine->cpus[0];

	c->memory_rw(c, c->mem, addr, buf, len, writeflag,
	    PHYSICAL | NO_EXCEPTIONS);
}


/*****************************************************************************
 *  ROM at 0 overlay and reset
 */

DEVICE_ACCESS(aviion_rom);

static void aviion_invalidate_low_pages(struct aviion_data *d, uint64_t end)
{
	int i;

	for (i = 0; i < d->ncpus; i++) {
		struct cpu *c = d->machine->cpus[i];
		uint64_t a;
		for (a = 0; a < end; a += 0x1000)
			c->invalidate_code_translation(c, a, INVALIDATE_PADDR);
		c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
	}
}

static void aviion_set_rom0(struct aviion_data *d, bool on)
{
	struct memory *mem = d->machine->memory;
	int i;

	if (on == d->rom0)
		return;
	d->rom0 = on;

	if (on) {
		memory_device_register(mem, "aviion_rom0", 0,
		    AVIION_ROM_SIZE, dev_aviion_rom_access, d,
		    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS,
		    d->rom_at_0);
	} else {
		for (i = 0; i < mem->n_mmapped_devices; i++) {
			if (strcmp(mem->devices[i].name, "aviion_rom0") == 0) {
				memory_device_remove(mem, i);
				break;
			}
		}
		for (i = 0; i < d->ncpus; i++) {
			struct cpu *c = d->machine->cpus[i];
			if (c->running && c->pc < AVIION_ROM_SIZE) {
				c->pc += AVIION_ROM_BASE;
				cpu_create_or_reset_tc(c);
			}
		}
	}

	aviion_invalidate_low_pages(d, AVIION_ROM_SIZE);
}

static uint32_t aviion_memcfg_simm_bits(struct aviion_data *d)
{
	uint64_t mb = d->ram_size >> 20;
	uint32_t n16;

	/*
	 *  AV4600 SCM ROM memory sizer (0xffc07ab4):
	 *    n16 = 8 - ((memcfg >> 13) & 7);
	 *    if (n16 == 1) n16 = 0;
	 *  Each unit of n16 is one 16 MB SIMM slot (probed in pairs of 32 MB);
	 *  any remaining memory up to 32 MB is probed in 8 MB pairs.
	 */
	if (mb >= 32 && (mb % 32) == 0 && mb <= 128)
		n16 = (uint32_t) (mb / 16);
	else if (mb > 32 && mb <= 128)
		n16 = (uint32_t) ((mb / 32) * 2);
	else
		n16 = 0;

	return ((n16 == 0 ? 7U : (8U - n16)) & 7U) << 13;
}

static uint64_t aviion_now_ninstrs(struct aviion_data *d)
{
	struct cpu *c0 = d->machine->cpus[0];
	return (uint64_t) (c0->ninstrs + c0->n_translated_instrs);
}

static uint32_t aviion_tmr_advance(struct aviion_data *d,
	uint32_t *val, uint64_t *base_ninstrs, bool enabled, uint32_t irq_bit)
{
	uint64_t now = aviion_now_ninstrs(d);

	if (!enabled) {
		*base_ninstrs = now;
		return *val;
	}

	uint64_t delta = (now > *base_ninstrs) ? ((now - *base_ninstrs) >> 1) : 0;
	if (delta > 0) {
		uint64_t sum = (uint64_t) (*val) + delta;
		if (sum >= 0x100000000ULL)
			d->ext_ist |= irq_bit;
		*val = (uint32_t) sum;
		*base_ninstrs += delta << 1;
	}
	return *val;
}

static void aviion_timers_update(struct aviion_data *d)
{
	uint32_t old_ist = d->ext_ist;
	int i;

	for (i = 0; i < AVIION_MAX_CPUS; i++) {
		aviion_tmr_advance(d, &d->cpu_tmr[i].val,
		    &d->cpu_tmr[i].base_ninstrs,
		    (d->cpu_tmr[i].ctrl & 0x08U) != 0,
		    1U << (27 + i));
	}
	aviion_tmr_advance(d, &d->sys_tmr.val,
	    &d->sys_tmr.base_ninstrs,
	    (d->sys_tmr.ctrl & 0x01U) != 0,
	    1U << 31);

	if (d->ext_ist != old_ist)
		aviion_update_irqs(d);
}

static void aviion_board_reset(struct aviion_data *d, bool power_up)
{
	int i;

	for (i = 0; i < AVIION_MAX_CPUS; i++) {
		d->ien[i] = 0;
		d->ext_ien[i] = 0;
		d->cpu_tmr[i].val = 0;
		d->cpu_tmr[i].ctrl = 0;
		d->cpu_tmr[i].base_ninstrs = aviion_now_ninstrs(d);
	}
	d->ist = 0;
	d->istate = 0;
	d->ext_ist = 0;
	d->sys_tmr.val = 0;
	d->sys_tmr.ctrl = 0;
	d->sys_tmr.base_ninstrs = aviion_now_ninstrs(d);

	d->virqlv = 0;
	memset(d->gcsr, 0, sizeof(d->gcsr));
	d->gcsr[0x03] = 0x40;		/*  SYSCON  */
	d->ucsr = power_up ? 0 : UCSR_PWRUPBIT;
	d->basad = 0;
	d->ccsr = 0;
	d->error_reg = 0;
	d->memcfg = aviion_memcfg_simm_bits(d);
	d->memctl = 0;
	d->df04 = 0;
	d->led_reg = 0;

	if (d->duart0 != NULL)
		dev_scn2681_reset(d->duart0);
	if (d->duart1 != NULL)
		dev_scn2681_reset(d->duart1);
	if (d->lan0 != NULL)
		dev_le_reset(d->lan0);
	d->ilacc_rap = 0;
	memset(d->ilacc_csr_hi, 0, sizeof(d->ilacc_csr_hi));

	aviion_update_irqs(d);
}

static void aviion_do_reset(struct aviion_data *d)
{
	int i, j;

	aviion_board_reset(d, false);
	aviion_set_rom0(d, true);

	for (i = 0; i < d->ncpus; i++) {
		cpu_create_or_reset_tc(d->machine->cpus[i]);
		m88k_cpu_reset(d->machine->cpus[i]);
		for (j = 0; j < 2; j++) {
			struct m8820x_cmmu *cmmu =
			    d->machine->cpus[i]->cd.m88k.cmmu[j];
			/*  j=0 is I-CMMU (0xfff79000+2i), j=1 is D-CMMU (0xfff78000+2i)  */
			uint32_t id = (uint32_t) (0x78 + (i << 1) + (j == 0 ? 1 : 0));
			cmmu->reg[CMMU_IDR] = (id << 24) |
			    (M88200_ID << 21) | (9 << 16);
		}
		d->machine->cpus[i]->running = true;
	}
}


/*****************************************************************************
 *  MK48T02 RTC and 2 KB NVRAM (stride-4 at 0xfff80000..0xfff81fff)
 */

static void aviion_nvram_save(struct aviion_data *d)
{
	FILE *f;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "wb");
	if (f == NULL)
		return;
	fwrite(d->nvram, 1, AVIION_NVRAM_SIZE, f);
	if (!guest_time_is_set())
		d->rtc_file_offset = d->rtc_offset;
	fprintf(f, "%lld\n", (long long) d->rtc_file_offset);
	fclose(f);
}

static void aviion_nvram_save_atexit(void)
{
	if (aviion_nvram_dev != NULL)
		aviion_nvram_save(aviion_nvram_dev);
}

static void aviion_nvram_load(struct aviion_data *d)
{
	FILE *f;
	long long off;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "rb");
	if (f == NULL)
		return;
	if (fread(d->nvram, 1, AVIION_NVRAM_SIZE, f) != AVIION_NVRAM_SIZE) {
		memset(d->nvram, 0, AVIION_NVRAM_SIZE);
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

static uint64_t aviion_time_us(struct aviion_data *d)
{
	return (uint64_t) (d->machine->cpus[0]->ninstrs * 1000000ULL /
	    AVIION_CPU_HZ);
}

static void aviion_rtc_update_regs(struct aviion_data *d)
{
	time_t now = d->boot_time +
	    (time_t) (aviion_time_us(d) / 1000000ULL) +
	    (time_t) d->rtc_offset;
	struct tm *tm = gmtime(&now);
	uint8_t *r = &d->nvram[0x7f8];

	if (tm == NULL)
		return;

	r[1] = (uint8_t) ((r[1] & 0x80) | BCD(tm->tm_sec));
	r[2] = (uint8_t) BCD(tm->tm_min);
	r[3] = (uint8_t) BCD(tm->tm_hour);
	r[4] = (uint8_t) ((r[4] & 0x40) | (tm->tm_wday + 1));
	r[5] = (uint8_t) BCD(tm->tm_mday);
	r[6] = (uint8_t) BCD(tm->tm_mon + 1);
	r[7] = (uint8_t) BCD(tm->tm_year % 100);
}

static void aviion_rtc_set_time(struct aviion_data *d)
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
		    (time_t) (aviion_time_us(d) / 1000000ULL));
	aviion_nvram_save(d);
}

DEVICE_ACCESS(aviion_nvram)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t idx = (uint32_t) ((relative_addr >> 2) & 0x7ff);

	(void) mem;

	if (writeflag == MEM_READ) {
		if (idx >= 0x7f8 && !(d->nvram[0x7f8] & 0xc0))
			aviion_rtc_update_regs(d);
		memory_writemax64(cpu, data, len, d->nvram[idx]);
	} else {
		uint8_t val = (uint8_t) (memory_readmax64(cpu, data, len) & 0xff);
		uint8_t old = d->nvram[idx];
		d->nvram[idx] = val;
		if (idx == 0x7f8) {
			if ((val & 0x40) && !(old & 0x40))
				aviion_rtc_update_regs(d);
			if ((old & 0x80) && !(val & 0x80))
				aviion_rtc_set_time(d);
		} else if (idx == 0x2da && d->ncpus > 1 && cpu != NULL &&
		    cpu->dyntrans_chunk > cpu->n_translated_instrs + 1) {
			/*
			 *  AV4600 SCM ROM early SMP rendezvous (0xffc01a00)
			 *  sets (1 << cpuid) in NVRAM[0x2da] (0xfff80b68) and
			 *  spins only 0x100 iterations before checking that
			 *  all CPUs checked in.  Yield the current dyntrans
			 *  slice so sibling CPUs can run and join the barrier.
			 */
			cpu->dyntrans_chunk = cpu->n_translated_instrs + 1;
		}
	}

	return 1;
}


/*****************************************************************************
 *  Memory-mapped device handlers
 */

DEVICE_ACCESS(aviion_cmmu)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t page_id = (uint32_t) ((relative_addr >> 12) & 0xffU);
	int i, j;

	for (i = 0; i < d->ncpus; i++) {
		for (j = 0; j < 2; j++) {
			struct m8820x_cmmu *cmmu =
			    d->machine->cpus[i]->cd.m88k.cmmu[j];
			if ((cmmu->reg[CMMU_IDR] >> 24) == page_id) {
				return dev_m8820x_access_reg(cpu, mem,
				    relative_addr & 0xfffULL, data, len,
				    writeflag, d->cmmu_dev[i * 2 + j]);
			}
		}
	}

	return 0;
}

DEVICE_ACCESS(aviion_mem_high)
{
	struct aviion_data *d = (struct aviion_data *) extra;

	(void) cpu; (void) mem; (void) relative_addr;
	/*
	 *  During memory sizing (0xffc07aa0), the ROM writes 0x18 to
	 *  0xfff8ff00 before probing unpopulated SIMM addresses and checks
	 *  for readback mismatch (0x12345678).  Outside sizing mode
	 *  (0xfff8ff00 = 0x02), unpopulated DRAM raises a bus error.
	 */
	if (d->memcfg & 0x18) {
		if (writeflag == MEM_READ)
			memset(data, 0xff, len);
		return 1;
	}
	return 0;
}

DEVICE_ACCESS(aviion_rom)
{
	struct aviion_data *d = (struct aviion_data *) extra;

	(void) cpu; (void) mem;
	if (writeflag == MEM_READ)
		memcpy(data, d->rom + (relative_addr & (AVIION_ROM_SIZE - 1)),
		    len);
	return 1;
}

DEVICE_ACCESS(aviion_duart0)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	int reg = (int) ((relative_addr >> 2) & 0x0f);

	(void) mem;
	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		if (reg != 3 && reg != 11)
			debugmsg_cpu(cpu, d->subsys, "duart0", VERBOSITY_DEBUG,
			    "write reg %d = 0x%02x", reg,
			    (unsigned) (idata & 0xff));
		dev_scn2681_write(d->duart0, reg, (uint8_t) (idata & 0xff));
	} else {
		uint8_t odata = dev_scn2681_read(d->duart0, reg);
		if (reg == 4 || reg == 5 || reg == 13)
			debugmsg_cpu(cpu, d->subsys, "duart0", VERBOSITY_DEBUG,
			    "read reg %d -> 0x%02x", reg, odata);
		memory_writemax64(cpu, data, len, odata);
	}
	return 1;
}

DEVICE_ACCESS(aviion_duart1)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	int reg = (int) ((relative_addr >> 2) & 0x0f);

	(void) mem;
	if (writeflag == MEM_WRITE) {
		uint64_t idata = memory_readmax64(cpu, data, len);
		dev_scn2681_write(d->duart1, reg, (uint8_t) (idata & 0xff));
	} else {
		uint8_t odata = dev_scn2681_read(d->duart1, reg);
		memory_writemax64(cpu, data, len, odata);
	}
	return 1;
}

DEVICE_ACCESS(aviion_aux)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t idx = (uint32_t) ((relative_addr >> 2) & 63);
	uint32_t idata = 0;

	(void) mem;
	if (writeflag == MEM_WRITE) {
		idata = (uint32_t) memory_readmax64(cpu, data, len);
		d->aux_regs[idx] = idata;
		debugmsg_cpu(cpu, d->subsys, "aux", VERBOSITY_DEBUG,
		    "write 0xfff828%02x = 0x%x", (unsigned) relative_addr,
		    idata);
	} else {
		memory_writemax64(cpu, data, len, d->aux_regs[idx]);
		debugmsg_cpu(cpu, d->subsys, "aux", VERBOSITY_DEBUG,
		    "read 0xfff828%02x -> 0x%x", (unsigned) relative_addr,
		    d->aux_regs[idx]);
	}
	return 1;
}

DEVICE_ACCESS(aviion_led)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) relative_addr;

	(void) mem;
	if (writeflag == MEM_WRITE) {
		uint32_t idata = (uint32_t) memory_readmax64(cpu, data, len);
		if (off == 0x100)
			d->led_reg = idata;
		debugmsg_cpu(cpu, d->subsys, "led", VERBOSITY_DEBUG,
		    "write 0xfff83%03x = 0x%x", off, idata);
	} else {
		uint32_t odata = (off == 0x100) ? d->led_reg : 0;
		memory_writemax64(cpu, data, len, odata);
		debugmsg_cpu(cpu, d->subsys, "led", VERBOSITY_DEBUG,
		    "read 0xfff83%03x -> 0x%x", off, odata);
	}
	return 1;
}

DEVICE_ACCESS(aviion_intc)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t idata = 0, odata = 0;
	int i;

	(void) mem;
	if (writeflag == MEM_WRITE)
		idata = (uint32_t) memory_readmax64(cpu, data, len);

	if (off < 0x40) {
		uint32_t cpu_mask = (off >> 2) & 0x0f;
		if (writeflag == MEM_WRITE) {
			for (i = 0; i < AVIION_MAX_CPUS; i++)
				if (cpu_mask & (1U << i))
					d->ien[i] = idata;
			debugmsg_cpu(cpu, d->subsys, "intc", VERBOSITY_DEBUG,
			    "IEN[mask=0x%x] = 0x%08x (ist=0x%08x)",
			    cpu_mask, idata, d->ist);
			aviion_update_irqs(d);
		} else {
			for (i = 0; i < AVIION_MAX_CPUS; i++)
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
				aviion_update_irqs(d);
			}
			break;
		case 0x84:	/*  CLRSWI  */
			if (writeflag == MEM_WRITE) {
				d->ist &= ~((idata & 0x0f) |
				    (((idata >> 4) & 0x0f) << 24));
				aviion_update_irqs(d);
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
				aviion_update_irqs(d);
			}
			break;
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(aviion_viack)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t odata = 0;

	(void) mem;
	if ((off & ~3U) == 0) {
		if (writeflag == MEM_WRITE)
			d->virqlv = (uint32_t) memory_readmax64(cpu, data, len) & 7U;
		else
			odata = d->virqlv;
	}
	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(aviion_gcsr)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0x0f);

	(void) mem;
	if (writeflag == MEM_WRITE)
		d->gcsr[off] = (uint8_t) (memory_readmax64(cpu, data, len) & 0xff);
	else
		memory_writemax64(cpu, data, len, d->gcsr[off]);
	return 1;
}

DEVICE_ACCESS(aviion_ucsr)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t odata = 0;

	(void) mem;
	switch (off & ~3U) {
	case 0x00:	/*  UCSR  */
		if (writeflag == MEM_WRITE)
			d->ucsr = (uint32_t) memory_readmax64(cpu, data, len);
		else
			odata = d->ucsr;
		break;
	case 0x04:	/*  BASAD  */
		if (writeflag == MEM_WRITE)
			d->basad = (uint32_t) memory_readmax64(cpu, data, len);
		else
			odata = d->basad;
		break;
	case 0x08:
	case 0x0c:	/*  GLBRES  */
		if (writeflag == MEM_WRITE)
			d->reset_pending = true;
		break;
	}
	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(aviion_ccsr)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 0xff);
	uint32_t odata = 0;

	(void) mem;
	switch (off & ~3U) {
	case 0x00:	/*  CCSR  */
		if (writeflag == MEM_WRITE)
			d->ccsr = (uint32_t) memory_readmax64(cpu, data, len);
		else
			odata = d->ccsr;
		break;
	case 0x04:	/*  ERROR  */
		if (writeflag == MEM_WRITE)
			d->error_reg = 0;
		else
			odata = d->error_reg;
		break;
	case 0x18: {	/*  WHOAMI: bits 3..0 = 1<<cpuid, bits 7..4 = cfg  */
		uint32_t cfg;
		int id = (cpu != NULL && cpu->cpu_id >= 0 &&
		    cpu->cpu_id < AVIION_MAX_CPUS) ? cpu->cpu_id : 0;
		if (d->ncpus == 4)
			cfg = 0x00;	/*  4 CPUs, 2 CMMUs/CPU (1D + 1I)  */
		else if (d->ncpus == 3)
			cfg = 0x40;	/*  3 CPUs, 2 CMMUs/CPU (1D + 1I)  */
		else if (d->ncpus == 2)
			cfg = 0x50;	/*  2 CPUs, 2 CMMUs/CPU (1D + 1I)  */
		else
			cfg = 0xa0;	/*  1 CPU,  2 CMMUs/CPU (1D + 1I)  */
		odata = cfg | (1U << id);
		break;
	}
	default:
		debugmsg_cpu(cpu, d->subsys, "ccsr", VERBOSITY_DEBUG,
		    "unhandled %s 0xfff880%02x",
		    writeflag == MEM_WRITE ? "write" : "read", off);
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_ACCESS(aviion_openbus)
{
	(void) cpu; (void) mem; (void) relative_addr; (void) extra;
	if (writeflag == MEM_READ)
		memset(data, 0xff, len);
	return 1;
}

DEVICE_ACCESS(aviion_iostat)
{
	uint32_t word = 0x03000000U;
	size_t i;

	(void) cpu; (void) mem; (void) extra;
	/*
	 *  0xfffb0040: System board integrated I/O fuse & SCSI type register.
	 *  Byte 0 (0xfffb0040, ld.bu): bit 0 = Integrated SCSI fuse OK,
	 *    bit 1 = Integrated LAN fuse OK.
	 *  32-bit word (0xfffb0040, ld): bit 1 = differential SCSI (0 = SE).
	 */
	if (writeflag == MEM_READ) {
		for (i = 0; i < len; i++) {
			uint32_t off = (uint32_t) ((relative_addr + i) & 3);
			data[i] = (uint8_t) (word >> (24 - off * 8));
		}
	}
	return 1;
}

DEVICE_ACCESS(aviion_ilacc)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t off = (uint32_t) (relative_addr & 7U);
	uint32_t val = 0;

	(void) mem;
	if (writeflag == MEM_WRITE) {
		val = (uint32_t) memory_readmax64(cpu, data, len);
		if (off >= 4) {
			d->ilacc_rap = val & 7U;
			if (d->ilacc_rap < 4)
				dev_le_reg_access(cpu, d->lan0, 1, MEM_WRITE,
				    (uint16_t) d->ilacc_rap);
		} else {
			if (d->ilacc_rap < 4)
				dev_le_reg_access(cpu, d->lan0, 0, MEM_WRITE,
				    (uint16_t) (val & 0xffffU));
			else
				d->ilacc_csr_hi[d->ilacc_rap - 4] = val & 0xffffU;
		}
	} else {
		if (off >= 4) {
			val = d->ilacc_rap;
		} else {
			if (d->ilacc_rap < 4)
				val = dev_le_reg_access(cpu, d->lan0, 0,
				    MEM_READ, 0);
			else
				val = d->ilacc_csr_hi[d->ilacc_rap - 4];
		}
		memory_writemax64(cpu, data, len, val);
	}
	return 1;
}

DEVICE_ACCESS(aviion_macprom)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t idx = (uint32_t) (relative_addr >> 2);

	(void) mem;
	if (idx >= 6)
		return 0;
	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, d->mac[idx]);
	return 1;
}

DEVICE_ACCESS(aviion_sys)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	uint32_t addr = (uint32_t) (AVIION_SYS_BASE + relative_addr);
	uint32_t idata = 0, odata = 0;
	int i;

	(void) mem;
	if (writeflag == MEM_WRITE)
		idata = (uint32_t) memory_readmax64(cpu, data, len);

	if (addr >= 0xfff8e000U && addr < 0xfff8e100U) {
		uint32_t off = addr & 0xffU;
		aviion_timers_update(d);
		if (off < 0x40) {
			uint32_t mask = (off >> 2) & 0x0fU;
			if (writeflag == MEM_WRITE) {
				for (i = 0; i < AVIION_MAX_CPUS; i++)
					if (mask & (1U << i))
						d->ext_ien[i] = idata;
				debugmsg_cpu(cpu, d->subsys, "ext_intc",
				    VERBOSITY_DEBUG,
				    "EXT_IEN[mask=0x%x] = 0x%08x (ext_ist=0x%08x)",
				    mask, idata, d->ext_ist);
				aviion_update_irqs(d);
			} else {
				for (i = 0; i < AVIION_MAX_CPUS; i++)
					if (mask & (1U << i))
						odata |= d->ext_ien[i];
			}
		} else if ((off & ~3U) == 0x40) {
			odata = d->ext_ist;
		}
	} else if (addr >= 0xfff8f000U && addr < 0xfff8f100U) {
		uint32_t off = (addr & 0xffU) & ~3U;
		int idx = -1;

		if (off == 0x04 || off == 0x44)
			idx = 0;
		else if (off == 0x08 || off == 0x48)
			idx = 1;
		else if (off == 0x10 || off == 0x50)
			idx = 2;
		else if (off == 0x20 || off == 0x60)
			idx = 3;

		if (idx >= 0 && off < 0x40) {
			uint32_t cur = aviion_tmr_advance(d,
			    &d->cpu_tmr[idx].val,
			    &d->cpu_tmr[idx].base_ninstrs,
			    (d->cpu_tmr[idx].ctrl & 0x08U) != 0,
			    1U << (27 + idx));
			if (writeflag == MEM_WRITE) {
				debugmsg_cpu(cpu, d->subsys, "tmr",
				    VERBOSITY_DEBUG,
				    "cpu_tmr[%d].val = 0x%08x", idx, idata);
				d->cpu_tmr[idx].val = idata;
				d->cpu_tmr[idx].base_ninstrs =
				    aviion_now_ninstrs(d);
			} else {
				odata = cur;
			}
		} else if (idx >= 0 && off >= 0x40) {
			aviion_tmr_advance(d, &d->cpu_tmr[idx].val,
			    &d->cpu_tmr[idx].base_ninstrs,
			    (d->cpu_tmr[idx].ctrl & 0x08U) != 0,
			    1U << (27 + idx));
			if (writeflag == MEM_WRITE) {
				debugmsg_cpu(cpu, d->subsys, "tmr",
				    VERBOSITY_DEBUG,
				    "cpu_tmr[%d].ctrl = 0x%08x (was 0x%x)",
				    idx, idata, d->cpu_tmr[idx].ctrl);
				d->cpu_tmr[idx].ctrl = idata;
				if (idata & 0x03U)
					d->ext_ist &= ~(1U << (27 + idx));
				d->cpu_tmr[idx].base_ninstrs =
				    aviion_now_ninstrs(d);
				aviion_update_irqs(d);
			} else {
				odata = d->cpu_tmr[idx].ctrl;
			}
		} else if (off == 0x84) {
			uint32_t cur = aviion_tmr_advance(d,
			    &d->sys_tmr.val, &d->sys_tmr.base_ninstrs,
			    (d->sys_tmr.ctrl & 0x01U) != 0, 1U << 31);
			if (writeflag == MEM_WRITE) {
				debugmsg_cpu(cpu, d->subsys, "tmr",
				    VERBOSITY_DEBUG,
				    "sys_tmr.val = 0x%08x", idata);
				d->sys_tmr.val = idata;
				d->sys_tmr.base_ninstrs = aviion_now_ninstrs(d);
			} else {
				odata = cur;
			}
		} else if (off == 0x88) {
			aviion_tmr_advance(d, &d->sys_tmr.val,
			    &d->sys_tmr.base_ninstrs,
			    (d->sys_tmr.ctrl & 0x01U) != 0, 1U << 31);
			if (writeflag == MEM_WRITE) {
				debugmsg_cpu(cpu, d->subsys, "tmr",
				    VERBOSITY_DEBUG,
				    "sys_tmr.ctrl = 0x%08x (was 0x%x)",
				    idata, d->sys_tmr.ctrl);
				if (idata & 0x02U)
					d->ext_ist &= ~(1U << 31);
				/*
				 *  Bit 1 (0x02) clears the pending interrupt
				 *  without stopping the free-running system
				 *  timer (DG/UX writes 0x02 in its 1 Hz ISR).
				 */
				if (idata == 0)
					d->sys_tmr.ctrl = 0;
				else
					d->sys_tmr.ctrl =
					    (d->sys_tmr.ctrl & 0x01U) |
					    (idata & ~0x02U);
				d->sys_tmr.base_ninstrs = aviion_now_ninstrs(d);
				aviion_update_irqs(d);
			} else {
				odata = d->sys_tmr.ctrl;
			}
		}
	} else if (addr == 0xfff8df04U) {
		if (writeflag == MEM_WRITE)
			d->df04 = idata;
		else
			odata = d->df04;
	} else if (addr == 0xfff8ff00U) {
		/*
		 *  0xfff8ff00: System / memory configuration register.
		 *  Bits 15..13: 16 MB SIMM count (8 - n16).
		 *  Bit 6 (0x40): APEX_TEST2 manufacturing jumper (1 = out/normal).
		 */
		if (writeflag == MEM_WRITE) {
			d->memcfg = (idata & ~(7U << 13)) |
			    aviion_memcfg_simm_bits(d) | 0x40U;
			if (d->rom0)
				aviion_set_rom0(d, false);
		} else {
			odata = d->memcfg | aviion_memcfg_simm_bits(d) | 0x40U;
		}
	} else if (addr == 0xfff8fffcU) {
		if (writeflag == MEM_WRITE) {
			d->memctl = idata;
			if (d->rom0)
				aviion_set_rom0(d, false);
		} else {
			odata = d->memctl;
		}
	} else {
		debugmsg_cpu(cpu, d->subsys, "sys", VERBOSITY_DEBUG,
		    "unhandled %s 0x%08x (val=0x%x)",
		    writeflag == MEM_WRITE ? "write" : "read", addr, idata);
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);
	return 1;
}

DEVICE_TICK(aviion)
{
	struct aviion_data *d = (struct aviion_data *) extra;
	(void) cpu;
	aviion_timers_update(d);
	if (d->reset_pending) {
		d->reset_pending = false;
		aviion_do_reset(d);
	}
}


/*****************************************************************************
 *  Public setup
 */

void dev_aviion_set_rom(struct aviion_data *d, const unsigned char *image,
	size_t len)
{
	if (d == NULL || image == NULL || len == 0)
		return;
	if (len > AVIION_ROM_SIZE)
		len = AVIION_ROM_SIZE;
	memset(d->rom, 0xff, AVIION_ROM_SIZE);
	memcpy(d->rom, image, len);
	memcpy(d->rom_at_0, d->rom, AVIION_ROM_SIZE);
	aviion_set_rom0(d, true);
}

int dev_aviion_console_handle(struct aviion_data *d)
{
	return d != NULL && d->duart0 != NULL ?
	    dev_scn2681_console_handle(d->duart0, 0) : -1;
}

struct aviion_data *dev_aviion_init(struct machine *machine)
{
	struct aviion_data *d;
	struct memory *mem = machine->memory;
	struct interrupt templ;
	char tmpstr[128];
	int i, j;

	CHECK_ALLOCATION(d = (struct aviion_data *) calloc(1, sizeof(*d)));
	d->subsys = debugmsg_register_subsystem("aviion");
	d->machine = machine;
	d->ncpus = machine->ncpus;
	d->ram_size = (uint64_t) machine->physical_ram_in_mb * 1048576ULL;
	d->boot_time = guest_time();

	CHECK_ALLOCATION(d->rom = (uint8_t *) calloc(1, AVIION_ROM_SIZE));
	CHECK_ALLOCATION(d->rom_at_0 = (uint8_t *) calloc(1, AVIION_ROM_SIZE));
	memset(d->rom, 0xff, AVIION_ROM_SIZE);
	memset(d->rom_at_0, 0xff, AVIION_ROM_SIZE);

	/*  Connect CPU interrupt lines:  */
	for (i = 0; i < d->ncpus; i++) {
		INTERRUPT_CONNECT(machine->cpus[i]->path, d->cpu_irq[i]);
		machine->cpus[i]->cd.m88k.immediate_irq = true;
	}

	/*  Register named interrupt sinks for DUART 0 and DUART 1:  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.aviion.duart0",
	    machine->cpus[0]->path);
	memset(&templ, 0, sizeof(templ));
	templ.line = 1;
	templ.name = tmpstr;
	templ.extra = d;
	templ.interrupt_assert = aviion_duart0_irq_assert;
	templ.interrupt_deassert = aviion_duart0_irq_deassert;
	interrupt_handler_register(&templ);

	d->duart0 = dev_scn2681_init(machine, tmpstr, "tty0", 1, "tty1", 0);
	dev_scn2681_set_clock(d->duart0, AVIION_DUART_XTAL_HZ, AVIION_CPU_HZ);
	dev_scn2681_set_ct_irq(d->duart0, aviion_duart0_ct_irq, d);
	dev_scn2681_set_rx_pacing(d->duart0, true);
	machine->main_console_handle = dev_scn2681_console_handle(d->duart0, 0);

	snprintf(tmpstr, sizeof(tmpstr), "%s.aviion.duart1",
	    machine->cpus[0]->path);
	memset(&templ, 0, sizeof(templ));
	templ.line = 2;
	templ.name = tmpstr;
	templ.extra = d;
	templ.interrupt_assert = aviion_duart1_irq_assert;
	templ.interrupt_deassert = aviion_duart1_irq_deassert;
	interrupt_handler_register(&templ);

	d->duart1 = dev_scn2681_init(machine, tmpstr, "tty2", 0, "tty3", 0);
	dev_scn2681_set_clock(d->duart1, AVIION_DUART_XTAL_HZ, AVIION_CPU_HZ);

	/*  NVRAM persistence:  */
	if (machine->nvram_filename != NULL &&
	    machine->nvram_filename[0] != '\0') {
		d->nvram_file = strdup(machine->nvram_filename);
		aviion_nvram_load(d);
		aviion_nvram_dev = d;
		atexit(aviion_nvram_save_atexit);
	}

	/*
	 *  MC88200 CMMUs live in 0xfff00000..0xfff7ffff, decoded dynamically
	 *  by each CMMU's IDR[31:24].  Power-on straps place CPU i's D-CMMU
	 *  at 0xfff78000 + (i << 13) and I-CMMU at 0xfff79000 + (i << 13);
	 *  the SCM ROM remaps them to 0xfff00000 + (i << 13) and 0xfff01000+.
	 */
	for (i = 0; i < d->ncpus; i++) {
		for (j = 0; j < 2; j++) {
			struct m8820x_cmmu *cmmu;
			uint32_t id = (uint32_t) (0x78 + (i << 1) +
			    (j == 0 ? 1 : 0));

			CHECK_ALLOCATION(cmmu = (struct m8820x_cmmu *)
			    calloc(1, sizeof(*cmmu)));
			cmmu->reg[CMMU_IDR] = (id << 24) |
			    (M88200_ID << 21) | (9 << 16);
			cmmu->batc[8] = 0xffe00000U | 0x0000ffc0U | 0x00000001U;
			cmmu->batc[9] = 0xffe80000U | 0x0000ffc0U | 0x00000001U;
			machine->cpus[i]->cd.m88k.cmmu[j] = cmmu;

			d->cmmu_dev[i * 2 + j] = dev_m8820x_create(i, j);
		}
	}
	memory_device_register(mem, "aviion_cmmu", 0xfff00000ULL,
	    0x00080000ULL, dev_aviion_cmmu_access, d, DM_DEFAULT, NULL);

	/*  Unpopulated DRAM window (ram_size..256 MB) for memory sizer:  */
	if (d->ram_size < 0x10000000ULL) {
		memory_device_register(mem, "aviion_mem_high", d->ram_size,
		    0x10000000ULL - d->ram_size, dev_aviion_mem_high_access,
		    d, DM_DEFAULT, NULL);
	}

	/*  512 KB SCM EPROM at 0xffc00000:  */
	memory_device_register(mem, "aviion_rom", AVIION_ROM_BASE,
	    AVIION_ROM_SIZE, dev_aviion_rom_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);

	/*  Board I/O devices (0xfff80000..0xfff8ffff):  */
	memory_device_register(mem, "aviion_nvram", AVIION_NVRAM_BASE,
	    AVIION_NVRAM_WINDOW, dev_aviion_nvram_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_duart0", AVIION_DUART0_BASE,
	    0x40, dev_aviion_duart0_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_duart1", AVIION_DUART1_BASE,
	    0x40, dev_aviion_duart1_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_aux", AVIION_AUX_BASE,
	    0x100, dev_aviion_aux_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_led", AVIION_LED_BASE,
	    0x1000, dev_aviion_led_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_intc", AVIION_INTC_BASE,
	    0x100, dev_aviion_intc_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_viack", AVIION_VIACK_BASE,
	    0x100, dev_aviion_viack_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_gcsr", AVIION_GCSR_BASE,
	    0x100, dev_aviion_gcsr_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_ucsr", AVIION_UCSR_BASE,
	    0x100, dev_aviion_ucsr_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_ccsr", AVIION_CCSR_BASE,
	    0x100, dev_aviion_ccsr_access, d, DM_DEFAULT, NULL);
	/*  Graphics option slot (0xfff89000..0xfff89fff): open bus when absent  */
	memory_device_register(mem, "aviion_gfx_absent", 0xfff89000ULL,
	    0x1000ULL, dev_aviion_openbus_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "aviion_sys", AVIION_SYS_BASE,
	    AVIION_SYS_SIZE, dev_aviion_sys_access, d, DM_DEFAULT, NULL);

	/*  On-board integrated NCR 53C710 SCSI at 0xfffb0000 (little-endian):  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.aviion.scsi0",
	    machine->cpus[0]->path);
	memset(&templ, 0, sizeof(templ));
	templ.line = 3;
	templ.name = tmpstr;
	templ.extra = d;
	templ.interrupt_assert = aviion_scsi0_irq_assert;
	templ.interrupt_deassert = aviion_scsi0_irq_deassert;
	interrupt_handler_register(&templ);

	dev_osiop_init_le(machine, "aviion_ncsc0", 0xfffb0000ULL, tmpstr);

	/*  On-board I/O fuse/config register at 0xfffb0040:  */
	memory_device_register(mem, "aviion_iostat", 0xfffb0040ULL,
	    0x04ULL, dev_aviion_iostat_access, d, DM_DEFAULT, NULL);

	/*  On-board integrated AMD Am79C900 ILACC Ethernet at 0xfffb0100:  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.aviion.lan0",
	    machine->cpus[0]->path);
	memset(&templ, 0, sizeof(templ));
	templ.line = 4;
	templ.name = tmpstr;
	templ.extra = d;
	templ.interrupt_assert = aviion_lan0_irq_assert;
	templ.interrupt_deassert = aviion_lan0_irq_deassert;
	interrupt_handler_register(&templ);

	d->lan0 = dev_le_ilacc_init(machine, tmpstr, aviion_lan0_mem_access, d);
	if (dev_le_mac(d->lan0) != NULL)
		memcpy(d->mac, dev_le_mac(d->lan0), sizeof(d->mac));
	else
		net_generate_unique_mac(machine, d->mac);

	memory_device_register(mem, "aviion_ilacc0", 0xfffb0100ULL,
	    0x08ULL, dev_aviion_ilacc_access, d, DM_DEFAULT, NULL);

	/*  On-board Ethernet MAC PROM at 0xfffb0110..0xfffb0127:  */
	memory_device_register(mem, "aviion_macprom", 0xfffb0110ULL,
	    0x18ULL, dev_aviion_macprom_access, d, DM_DEFAULT, NULL);

	aviion_board_reset(d, true);
	machine_add_tickfunction(machine, dev_aviion_tick, d, 14);

	return d;
}
