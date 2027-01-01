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
 *  COMMENT: Tadpole Technology TP881V board logic
 *
 *  Memory map (from TPROM-88K V5.04 EPROM and MAME BSD-3 tp881v.cpp):
 *    0x00000000 - 0x0003ffff  256 KB EPROM
 *    0x40000000 - 0x7fffffff  DRAM (default 32 MB at 0x40000000)
 *    0xfff00000 - 0xfff1ffff  MC88200 CMMU control space (code=0x00..0x03, data=0x08..0x0b)
 *    0xfff30000 - 0xfff3003f  NCR 53C90A SCSI 0 (stride 4)
 *    0xfff30080 - 0xfff300ff  SCSI 0 DMAC
 *    0xfff38000 - 0xfff3803f  NCR 53C90A SCSI 1 (stride 4)
 *    0xfff38080 - 0xfff380ff  SCSI 1 DMAC
 *    0xfff52000 - 0xfff5207f  Z8030 SCC 1 (ports 2 & 3, stride 4)
 *    0xfff54000 - 0xfff5407f  Z8030 SCC 0 (port A = console, port B = ser1)
 *    0xfff56000 - 0xfff560bf  Z8036 GCS 0 (LEDs, SCSI DMA dir, VME IRQ level)
 *    0xfff58000 - 0xfff580bf  Z8036 GCS 1 (Port C = 93C06 serial EEPROM)
 *    0xfff5a000 - 0xfff5a0bf  Z8036 VCS (VME control & status)
 *    0xfff5e000 - 0xfff5ffff  MK48T02 Timekeeper RTC/NVRAM (2 KB, stride 4)
 *    0xfff70000 - 0xfff700ff  MC68440 SCC DMAC
 *    0xfff78000 - 0xfff7ffff  Intel 82596CA/DX Ethernet (PORT / CA)
 *    0xfff80000 - 0xfff800bf  Z8036 CIO 0 (CPU 0 IRQ controller, IPI & timers)
 *    0xfff80400 - 0xfff80cbf  Z8036 CIO 1..3 (CPUs 1..3 IRQ controllers & IPIs)
 *    0xfff90000 - 0xfff90cbf  Z8036 CIO 4..7 (expansion CPU1 board)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "dev_tp881v.h"
#include "dev_z8030.h"
#include "dev_z8036.h"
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
#include "thirdparty/mk48txxreg.h"


#define	TP881V_MAX_CPUS		4
#define	TP881V_CPU_HZ		20000000U	/*  40 MHz XTAL / 2  */
#define	TP881V_CIO_PCLK_HZ	4000000U	/*  4 MHz CIO PCLK  */

#define	TP881V_ROM_BASE		0x00000000ULL
#define	TP881V_ROM_SIZE		0x00040000ULL	/*  256 KB  */
#define	TP881V_RAM_BASE		0x40000000ULL
#define	TP881V_RAM_LIMIT	0x80000000ULL

#define	TP881V_CMMU_BASE	0xfff00000ULL
#define	TP881V_CMMU_SIZE	0x00020000ULL

#define	TP881V_M48T02_SIZE	2048
#define	TP881V_M48T02_CLK	(TP881V_M48T02_SIZE - 8)

#define	BCD(x)			((((x) / 10) << 4) + ((x) % 10))
#define	FROM_BCD(x)		((((x) >> 4) & 0xf) * 10 + ((x) & 0xf))

/*
 *  93C06 16x16-bit Microwire Serial EEPROM (connected to GCS1 Port C):
 *    PC0 (in):  DO
 *    PC1 (out): DI
 *    PC2 (out): CS
 *    PC3 (out): CLK
 */
struct eeprom93c06 {
	uint16_t	data[16];
	int		cs;
	int		clk;
	int		di;
	int		do_bit;
	int		ewen;

	int		state;		/*  0=idle, 1=cmd, 2=read, 3=write  */
	uint32_t	shift;
	int		bits;
	int		addr;
};

struct tp881v_scsi_dmac {
	struct tp881v_data	*tp;
	int			chan;
	uint32_t		addr;
	uint32_t		latch;
	int			latch_bytes;
};

struct tp881v_cio_ctx {
	struct tp881v_data	*tp;
	int			idx;
};

struct tp881v_data {
	struct machine		*machine;
	struct cpu		*cpu;
	int			ncpus;
	struct interrupt	cpu_irq[TP881V_MAX_CPUS];

	uint8_t			*rom;
	uint64_t		ram_size;

	struct m8820x_data	*cmmu_dev[TP881V_MAX_CPUS * 2];
	struct z8036_data	*cio[8];
	struct tp881v_cio_ctx	cio_ctx[TP881V_MAX_CPUS];
	struct z8036_data	*gcs[2];
	struct z8036_data	*vcs;
	struct z8030_data	*scc[2];
	void			*asc[2];
	struct tp881v_scsi_dmac	scsi_dmac[2];

	uint8_t			cio_pa;		/*  active-low shared IRQ lines  */
	int			scc_irq[2];
	uint8_t			gcs0_pb;

	struct eeprom93c06	eeprom;

	/*  MK48T02 RTC & NVRAM (2 KB, stride 4 at 0xfff5e000):  */
	uint8_t			nvram[TP881V_M48T02_SIZE];
	int64_t			rtc_offset;
	int64_t			rtc_file_offset;
	char			*nvram_file;
};

static struct tp881v_data *tp881v_nvram_dev;


/*----------------------------------------------------------------------
 *  93C06 Microwire Serial EEPROM
 *----------------------------------------------------------------------*/

static void eeprom93c06_init(struct eeprom93c06 *e)
{
	int i;

	memset(e, 0, sizeof(*e));
	for (i = 0; i < 16; i++)
		e->data[i] = 0xffff;
	e->do_bit = 1;
}

static void eeprom93c06_write_pins(struct eeprom93c06 *e, uint8_t pc)
{
	int cs  = (pc >> 2) & 1;
	int di  = (pc >> 1) & 1;
	int clk = (pc >> 3) & 1;
	int rising = (clk && !e->clk);

	e->di = di;
	e->clk = clk;

	if (!cs) {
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
		e->do_bit = 1;
	}

	if (!rising)
		return;

	switch (e->state) {
	case 0:
		/*  Original NMC9306 latches CS on the first SK rising edge
		    before accepting the start bit (both TPROM and TP-IX
		    issue one sync clock right after raising CS).  */
		e->state = 1;
		break;

	case 1:
		/*  Wait for start bit (DI = 1):  */
		if (di) {
			e->state = 2;
			e->shift = 0;
			e->bits = 0;
		}
		break;

	case 2:
		/*  Shift 8-bit opcode + 6-bit address (2 + 6 = 8 bits):  */
		e->shift = (e->shift << 1) | (uint32_t) di;
		e->bits++;
		if (e->bits == 8) {
			int op = (int) ((e->shift >> 6) & 3);
			int addr = (int) (e->shift & 0x3f);
			e->addr = addr & 0x0f;
			switch (op) {
			case 2:	/*  READ:  */
				e->state = 3;
				e->shift = e->data[e->addr];
				e->bits = 16;
				e->do_bit = 0;	/*  dummy 0 bit  */
				break;
			case 1:	/*  WRITE:  */
				e->state = 4;
				e->shift = 0;
				e->bits = 0;
				break;
			case 3:	/*  ERASE:  */
				if (e->ewen)
					e->data[e->addr] = 0xffff;
				e->state = 1;
				e->do_bit = 1;
				break;
			case 0:	/*  EWDS / WRAL / ERAL / EWEN:  */
				switch ((addr >> 4) & 3) {
				case 0: e->ewen = 0; break;
				case 3: e->ewen = 1; break;
				case 2:
					if (e->ewen) {
						int i;
						for (i = 0; i < 16; i++)
							e->data[i] = 0xffff;
					}
					break;
				}
				e->state = 1;
				e->do_bit = 1;
				break;
			}
		}
		break;

	case 3:
		/*  Shift out 16 data bits MSB first:  */
		if (e->bits > 0) {
			e->bits--;
			e->do_bit = (int) ((e->shift >> e->bits) & 1);
		} else {
			e->do_bit = 1;
			e->state = 1;
		}
		break;

	case 4:
		/*  Shift in 16 data bits MSB first:  */
		e->shift = (e->shift << 1) | (uint32_t) di;
		e->bits++;
		if (e->bits == 16) {
			if (e->ewen)
				e->data[e->addr] = (uint16_t) (e->shift & 0xffff);
			e->state = 1;
			e->do_bit = 1;
		}
		break;
	}
}


/*----------------------------------------------------------------------
 *  MK48T02 Timekeeper RTC & NVRAM (2 KB, stride 4 at 0xfff5e000)
 *----------------------------------------------------------------------*/

static void tp881v_nvram_save(struct tp881v_data *d)
{
	FILE *f;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "wb");
	if (f == NULL)
		return;
	fwrite(d->nvram, 1, TP881V_M48T02_SIZE, f);
	if (!guest_time_is_set())
		d->rtc_file_offset = d->rtc_offset;
	fprintf(f, "%lld\n", (long long) d->rtc_file_offset);
	fclose(f);
}

static void tp881v_nvram_save_atexit(void)
{
	if (tp881v_nvram_dev != NULL)
		tp881v_nvram_save(tp881v_nvram_dev);
}

static void tp881v_nvram_load(struct tp881v_data *d)
{
	FILE *f;
	long long off;

	if (d->nvram_file == NULL)
		return;
	f = fopen(d->nvram_file, "rb");
	if (f == NULL)
		return;
	if (fread(d->nvram, 1, TP881V_M48T02_SIZE, f) == TP881V_M48T02_SIZE &&
	    fscanf(f, "%lld", &off) == 1) {
		d->rtc_file_offset = off;
		if (!guest_time_is_set())
			d->rtc_offset = off;
	}
	fclose(f);
}

static void tp881v_rtc_update_regs(struct tp881v_data *d)
{
	time_t t = guest_time() + d->rtc_offset;
	struct tm *tm = gmtime(&t);

	d->nvram[TP881V_M48T02_CLK + 1] =
	    (uint8_t) ((d->nvram[TP881V_M48T02_CLK + 1] & MK48TXX_SEC_STOP) |
	    BCD(tm->tm_sec));
	d->nvram[TP881V_M48T02_CLK + 2] = (uint8_t) BCD(tm->tm_min);
	d->nvram[TP881V_M48T02_CLK + 3] = (uint8_t) BCD(tm->tm_hour);
	d->nvram[TP881V_M48T02_CLK + 4] =
	    (uint8_t) ((d->nvram[TP881V_M48T02_CLK + 4] & 0xf8) |
	    (tm->tm_wday + 1));
	d->nvram[TP881V_M48T02_CLK + 5] = (uint8_t) BCD(tm->tm_mday);
	d->nvram[TP881V_M48T02_CLK + 6] = (uint8_t) BCD(tm->tm_mon + 1);
	d->nvram[TP881V_M48T02_CLK + 7] = (uint8_t) BCD(tm->tm_year % 100);
}

static void tp881v_rtc_set_time(struct tp881v_data *d)
{
	struct tm tm;
	int year = FROM_BCD(d->nvram[TP881V_M48T02_CLK + 7]);

	memset(&tm, 0, sizeof(tm));
	tm.tm_sec = FROM_BCD(d->nvram[TP881V_M48T02_CLK + 1] & 0x7f);
	tm.tm_min = FROM_BCD(d->nvram[TP881V_M48T02_CLK + 2] & 0x7f);
	tm.tm_hour = FROM_BCD(d->nvram[TP881V_M48T02_CLK + 3] & 0x3f);
	tm.tm_mday = FROM_BCD(d->nvram[TP881V_M48T02_CLK + 5] & 0x3f);
	tm.tm_mon = FROM_BCD(d->nvram[TP881V_M48T02_CLK + 6] & 0x1f) - 1;
	tm.tm_year = year < 70 ? year + 100 : year;

	d->rtc_offset = (int64_t) timegm(&tm) - (int64_t) guest_time();
	tp881v_nvram_save(d);
}

static int dev_tp881v_m48t02_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;
	uint32_t a = (uint32_t) ((relative_addr >> 2) & (TP881V_M48T02_SIZE - 1));

	(void) mem;

	if (writeflag == MEM_READ) {
		if (a > TP881V_M48T02_CLK &&
		    !(d->nvram[TP881V_M48T02_CLK] &
		    (MK48TXX_CSR_READ | MK48TXX_CSR_WRITE)))
			tp881v_rtc_update_regs(d);
		memory_writemax64(cpu, data, len, d->nvram[a]);
		return 1;
	}

	uint8_t v = (uint8_t) (memory_readmax64(cpu, data, len) & 0xff);
	if (a == TP881V_M48T02_CLK) {
		uint8_t old = d->nvram[a];
		if (((v & MK48TXX_CSR_READ) && !(old & MK48TXX_CSR_READ)) ||
		    ((v & MK48TXX_CSR_WRITE) && !(old & MK48TXX_CSR_WRITE)))
			tp881v_rtc_update_regs(d);
		d->nvram[a] = v;
		if (!(v & MK48TXX_CSR_WRITE) && (old & MK48TXX_CSR_WRITE))
			tp881v_rtc_set_time(d);
	} else if (a > TP881V_M48T02_CLK) {
		if (d->nvram[TP881V_M48T02_CLK] & MK48TXX_CSR_WRITE)
			d->nvram[a] = v;
		else if (a == TP881V_M48T02_CLK + 1)
			d->nvram[a] = (uint8_t) ((d->nvram[a] & 0x7f) |
			    (v & MK48TXX_SEC_STOP));
	} else {
		if (d->nvram[a] != v) {
			d->nvram[a] = v;
			tp881v_nvram_save(d);
		}
	}

	return 1;
}


/*----------------------------------------------------------------------
 *  CIO & SCC Interrupt Wiring
 *----------------------------------------------------------------------*/

static void tp881v_cio_irq(void *extra, int asserted)
{
	struct tp881v_cio_ctx *ctx = (struct tp881v_cio_ctx *) extra;
	struct tp881v_data *d = ctx->tp;

	if (asserted)
		INTERRUPT_ASSERT(d->cpu_irq[ctx->idx]);
	else
		INTERRUPT_DEASSERT(d->cpu_irq[ctx->idx]);
}

static void tp881v_cio_set_irq_line(struct tp881v_data *d, int bit, int active)
{
	int i;

	/*  CIO Port A shared peripheral IRQ inputs are active-low and bused
	    to all active CPU CIOs (each CPU masks them via its own PA_PM):  */
	if (active)
		d->cio_pa &= (uint8_t) ~(1U << bit);
	else
		d->cio_pa |= (uint8_t) (1U << bit);

	for (i = 0; i < d->ncpus; i++) {
		if (d->cio[i] != NULL)
			dev_z8036_set_port_bit(d->cio[i], Z8036_PORT_A, bit,
			    !active);
	}
}

static uint8_t tp881v_cio_port_read(void *extra, int port)
{
	struct tp881v_cio_ctx *ctx = (struct tp881v_cio_ctx *) extra;
	struct tp881v_data *d = ctx->tp;

	switch (port) {
	case Z8036_PORT_A: return d->cio_pa;
	case Z8036_PORT_B: return 0xff;
	case Z8036_PORT_C: return 0x0f;
	}
	return 0xff;
}

static uint8_t tp881v_absent_cio_port_read(void *extra, int port)
{
	(void) extra;
	return (port == Z8036_PORT_C) ? 0x0f : 0xff;
}

static void tp881v_gcs0_port_write(void *extra, int port, uint8_t val)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;

	if (port == Z8036_PORT_B)
		d->gcs0_pb = val;
}

static uint8_t tp881v_gcs1_port_read(void *extra, int port)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;

	if (port == Z8036_PORT_C)
		return (uint8_t) (d->eeprom.do_bit & 1);
	return 0xff;
}

static void tp881v_gcs1_port_write(void *extra, int port, uint8_t val)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;

	if (port == Z8036_PORT_C)
		eeprom93c06_write_pins(&d->eeprom, val);
}

static void tp881v_scc0_irq(void *extra, int asserted)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;

	d->scc_irq[0] = asserted ? 1 : 0;
	tp881v_cio_set_irq_line(d, 5, d->scc_irq[0] || d->scc_irq[1]);
}

static void tp881v_scc1_irq(void *extra, int asserted)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;

	d->scc_irq[1] = asserted ? 1 : 0;
	tp881v_cio_set_irq_line(d, 5, d->scc_irq[0] || d->scc_irq[1]);
}


/*----------------------------------------------------------------------
 *  NCR 53C90A SCSI IRQ & 32-bit Packing SCSI DMAC
 *
 *  DMAC register map (SCSI 0 at 0xfff30080, SCSI 1 at 0xfff38080):
 *    +0x00 (read)  : read 32-bit big-endian residual byte latch & reset latch
 *    +0x40 (write) : set 32-bit physical DMA address & reset latch
 *  DMA direction is controlled by GCS0 Port B:
 *    bit 7 = SCSI 0, bit 6 = SCSI 1 (1 = mem->dev WRITE, 0 = dev->mem READ)
 *----------------------------------------------------------------------*/

static void tp881v_scsi_irq_assert(struct interrupt *interrupt)
{
	struct tp881v_data *d = (struct tp881v_data *) interrupt->extra;

	tp881v_cio_set_irq_line(d, 3 + (int) interrupt->line, 1);
}

static void tp881v_scsi_irq_deassert(struct interrupt *interrupt)
{
	struct tp881v_data *d = (struct tp881v_data *) interrupt->extra;

	tp881v_cio_set_irq_line(d, 3 + (int) interrupt->line, 0);
}

static void tp881v_net_irq_assert(struct interrupt *interrupt)
{
	struct tp881v_data *d = (struct tp881v_data *) interrupt->extra;

	tp881v_cio_set_irq_line(d, 1, 1);
}

static void tp881v_net_irq_deassert(struct interrupt *interrupt)
{
	struct tp881v_data *d = (struct tp881v_data *) interrupt->extra;

	tp881v_cio_set_irq_line(d, 1, 0);
}

static int dev_tp881v_scsi_dmac_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct tp881v_scsi_dmac *dmac = (struct tp881v_scsi_dmac *) extra;
	uint32_t reg = (uint32_t) (relative_addr & 0x7c);

	(void) mem;

	if (writeflag == MEM_WRITE) {
		uint32_t v = (uint32_t) memory_readmax64(cpu, data, len);
		if (reg == 0x40) {
			dmac->addr = v;
			dmac->latch = 0;
			dmac->latch_bytes = 0;
		} else if (reg == 0x00) {
			dmac->latch = 0;
			dmac->latch_bytes = 0;
		}
		return 1;
	}

	if (reg == 0x00) {
		uint32_t v = dmac->latch;
		dmac->latch = 0;
		dmac->latch_bytes = 0;
		memory_writemax64(cpu, data, len, v);
		return 1;
	}

	memory_writemax64(cpu, data, len, 0);
	return 1;
}

static size_t tp881v_scsi_dma(void *extra, unsigned char *data, size_t len,
	int writeflag)
{
	struct tp881v_scsi_dmac *dmac = (struct tp881v_scsi_dmac *) extra;
	struct tp881v_data *d = dmac->tp;
	struct cpu *cpu = d->cpu;
	struct memory *mem = d->machine->memory;
	int dir_mem_to_dev = (d->gcs0_pb >> (7 - dmac->chan)) & 1;

	if ((writeflag != 0) == (dir_mem_to_dev != 0)) {
		debugmsg(SUBSYS_DEVICE, "tp881v", VERBOSITY_DEBUG,
		    "SCSI%i DMA direction mismatch (writeflag=%i, gcs0_pb=0x%02x)\n",
		    dmac->chan, writeflag, d->gcs0_pb);
	}

	if (writeflag) {
		/*  Device -> Memory (32-bit big-endian packing latch):  */
		size_t i = 0;

		/*  Flush any previously latched partial word first:  */
		while (i < len && dmac->latch_bytes != 0) {
			dmac->latch |= ((uint32_t) data[i++]) <<
			    (24 - 8 * dmac->latch_bytes);
			dmac->latch_bytes++;
			if (dmac->latch_bytes == 4) {
				unsigned char w[4];
				w[0] = (unsigned char) (dmac->latch >> 24);
				w[1] = (unsigned char) (dmac->latch >> 16);
				w[2] = (unsigned char) (dmac->latch >> 8);
				w[3] = (unsigned char) (dmac->latch);
				cpu->memory_rw(cpu, mem, dmac->addr, w, 4,
				    MEM_WRITE, PHYSICAL | NO_EXCEPTIONS);
				dmac->addr += 4;
				dmac->latch = 0;
				dmac->latch_bytes = 0;
			}
		}

		/*  Write full 32-bit words directly in page-sized chunks:  */
		if (len - i >= 4) {
			size_t aligned = (len - i) & ~(size_t) 3;
			size_t done = 0;
			while (done < aligned) {
				size_t chunk = 0x1000 - (dmac->addr & 0xfff);
				chunk &= ~(size_t) 3;
				if (chunk == 0)
					chunk = 4;
				if (chunk > aligned - done)
					chunk = aligned - done;
				cpu->memory_rw(cpu, mem, dmac->addr,
				    data + i + done, chunk,
				    MEM_WRITE, PHYSICAL | NO_EXCEPTIONS);
				dmac->addr += (uint32_t) chunk;
				done += chunk;
			}
			i += aligned;
		}

		/*  Keep trailing 1..3 bytes in the big-endian residual latch:  */
		while (i < len) {
			dmac->latch |= ((uint32_t) data[i++]) <<
			    (24 - 8 * dmac->latch_bytes);
			dmac->latch_bytes++;
		}
	} else {
		/*  Memory -> Device:  */
		size_t done = 0;
		while (done < len) {
			size_t chunk = 0x1000 - (dmac->addr & 0xfff);
			if (chunk > len - done)
				chunk = len - done;
			cpu->memory_rw(cpu, mem, dmac->addr, data + done, chunk,
			    MEM_READ, PHYSICAL | NO_EXCEPTIONS);
			dmac->addr += (uint32_t) chunk;
			done += chunk;
		}
	}

	return len;
}


/*----------------------------------------------------------------------
 *  Memory & Stub Device Handlers
 *----------------------------------------------------------------------*/

static int dev_tp881v_rom_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;

	(void) cpu;
	(void) mem;

	if (writeflag == MEM_READ) {
		if (relative_addr + len <= TP881V_ROM_SIZE)
			memcpy(data, d->rom + relative_addr, len);
		else
			memset(data, 0xff, len);
	}
	return 1;
}

static int dev_tp881v_nodev_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	(void) cpu;
	(void) mem;
	(void) relative_addr;
	(void) data;
	(void) len;
	(void) writeflag;
	(void) extra;
	return 0;	/*  bus error (TEA)  */
}

static int dev_tp881v_cmmus_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct tp881v_data *d = (struct tp881v_data *) extra;
	int slot = (int) (relative_addr >> 12);
	uint64_t off = relative_addr & 0xfffULL;

	if (slot < d->ncpus) {
		return dev_m8820x_access_reg(cpu, mem, off, data, len,
		    writeflag, d->cmmu_dev[slot * 2 + 0]);
	}
	if (slot >= 8 && slot < 8 + d->ncpus) {
		return dev_m8820x_access_reg(cpu, mem, off, data, len,
		    writeflag, d->cmmu_dev[(slot - 8) * 2 + 1]);
	}

	/*  Absent CMMU slots read as 0 and ignore writes:  */
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}

static int dev_tp881v_nop_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	(void) cpu;
	(void) mem;
	(void) relative_addr;
	(void) extra;
	if (writeflag == MEM_READ)
		memset(data, 0, len);
	return 1;
}


/*----------------------------------------------------------------------
 *  Initialization & ROM loading
 *----------------------------------------------------------------------*/

void dev_tp881v_set_rom(struct tp881v_data *d, const unsigned char *image,
	size_t len)
{
	size_t copy_len;

	if (d == NULL || image == NULL || len == 0)
		return;
	copy_len = len < TP881V_ROM_SIZE ? len : TP881V_ROM_SIZE;
	memset(d->rom, 0xff, TP881V_ROM_SIZE);
	memcpy(d->rom, image, copy_len);
}

struct tp881v_data *dev_tp881v_init(struct machine *machine)
{
	struct tp881v_data *d;
	struct memory *mem = machine->memory;
	struct m8820x_cmmu *cmmu;
	struct z8036_callbacks cb;
	char tmpstr[200];
	uint64_t ram_mb;
	int i, j, console_handle = -1;
	static const uint64_t cio_addrs[8] = {
		0xfff80000ULL, 0xfff80400ULL, 0xfff80800ULL, 0xfff80c00ULL,
		0xfff90000ULL, 0xfff90400ULL, 0xfff90800ULL, 0xfff90c00ULL
	};

	if (machine->ncpus != 1 && machine->ncpus != 2 && machine->ncpus != 4)
		fatal_error(SUBSYS_MACHINE, "tp881v",
		    "TP881V supports 1, 2, or 4 CPUs (got %i)",
		    machine->ncpus);

	CHECK_ALLOCATION(d = (struct tp881v_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->cpu = machine->cpus[machine->bootstrap_cpu];
	d->ncpus = machine->ncpus;
	d->cio_pa = 0xfe;	/*  bit 0 = 0, active-low IRQ lines high  */

	/*  Connect each CPU's INT pin and enable synchronous M-bus IRQ
	    delivery (needed for TPROM's 16-iteration CIO WHOAMI probe):  */
	for (i = 0; i < d->ncpus; i++) {
		snprintf(tmpstr, sizeof(tmpstr), "%s.cpu[%i]",
		    machine->path, i);
		INTERRUPT_CONNECT(tmpstr, d->cpu_irq[i]);
		machine->cpus[i]->cd.m88k.immediate_irq = true;
	}

	/*  256 KB EPROM at 0x00000000:  */
	CHECK_ALLOCATION(d->rom = (uint8_t *) malloc(TP881V_ROM_SIZE));
	memset(d->rom, 0xff, TP881V_ROM_SIZE);
	memory_device_register(mem, "tp881v_rom", TP881V_ROM_BASE,
	    TP881V_ROM_SIZE, dev_tp881v_rom_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);

	/*  Block GXemul's default backing RAM below 0x40000000 so unmapped
	    reads above EPROM raise a bus error:  */
	memory_device_register(mem, "tp881v_low_unmapped",
	    TP881V_ROM_SIZE, TP881V_RAM_BASE - TP881V_ROM_SIZE,
	    dev_tp881v_nodev_access, d, DM_DEFAULT, NULL);

	/*  DRAM at 0x40000000:  */
	ram_mb = (uint64_t) machine->physical_ram_in_mb;
	if (ram_mb == 0)
		ram_mb = 32;
	if (ram_mb > 1024)
		ram_mb = 1024;
	d->ram_size = ram_mb << 20;
	dev_ram_init(machine, TP881V_RAM_BASE, d->ram_size, DEV_RAM_RAM,
	    0, "tp881v_ram");
	if (TP881V_RAM_BASE + d->ram_size < TP881V_RAM_LIMIT) {
		memory_device_register(mem, "tp881v_ram_unmapped",
		    TP881V_RAM_BASE + d->ram_size,
		    TP881V_RAM_LIMIT - (TP881V_RAM_BASE + d->ram_size),
		    dev_tp881v_nop_access, d, DM_DEFAULT, NULL);
	}

	/*  HYPERmodule MC88200 CMMU control space (0xfff00000..0xfff1ffff):
	    CPU i has Code CMMU at slot i (0xfff00000 + i*0x1000, ID i) and
	    Data CMMU at slot 8+i (0xfff08000 + i*0x1000, ID 8+i). Absent
	    slots read as 0.  */
	for (i = 0; i < d->ncpus; i++) {
		for (j = 0; j < 2; j++) {
			uint32_t id = (uint32_t) (j == 0 ? i : (8 + i));

			CHECK_ALLOCATION(cmmu = (struct m8820x_cmmu *)
			    calloc(1, sizeof(*cmmu)));
			machine->cpus[i]->cd.m88k.cmmu[j] = cmmu;
			cmmu->reg[CMMU_IDR] = (id << 24) |
			    (M88200_ID << 21) | (9 << 16);
			cmmu->batc[8] = BATC8;
			cmmu->batc[9] = BATC9;
			d->cmmu_dev[i * 2 + j] = dev_m8820x_create(i, j);
		}
	}
	memory_device_register(mem, "tp881v_cmmus", TP881V_CMMU_BASE,
	    TP881V_CMMU_SIZE, dev_tp881v_cmmus_access, d, DM_DEFAULT, NULL);

	/*  93C06 serial EEPROM & MK48T02 RTC/NVRAM:  */
	eeprom93c06_init(&d->eeprom);
	{
		unsigned char mac[6];
		net_generate_unique_mac(machine, mac);
		d->eeprom.data[0] = (uint16_t) (((uint16_t) mac[0] << 8) | mac[1]);
		d->eeprom.data[1] = (uint16_t) (((uint16_t) mac[2] << 8) | mac[3]);
		d->eeprom.data[2] = (uint16_t) (((uint16_t) mac[4] << 8) | mac[5]);
	}

	if (machine->nvram_filename != NULL && machine->nvram_filename[0] &&
	    tp881v_nvram_dev == NULL) {
		d->nvram_file = machine->nvram_filename;
		tp881v_nvram_load(d);
		tp881v_nvram_dev = d;
		atexit(tp881v_nvram_save_atexit);
	}
	d->nvram[TP881V_M48T02_CLK] = 0;
	tp881v_rtc_update_regs(d);
	memory_device_register(mem, "tp881v_m48t02", 0xfff5e000ULL, 0x2000ULL,
	    dev_tp881v_m48t02_access, d, DM_DEFAULT, NULL);

	/*  Per-CPU Z8036 CIOs (CIO 0..7):  */
	for (i = 0; i < 8; i++) {
		memset(&cb, 0, sizeof(cb));
		if (i < d->ncpus) {
			d->cio_ctx[i].tp = d;
			d->cio_ctx[i].idx = i;
			cb.extra = &d->cio_ctx[i];
			cb.irq_cb = tp881v_cio_irq;
			cb.port_read = tp881v_cio_port_read;
		} else {
			cb.extra = d;
			cb.port_read = tp881v_absent_cio_port_read;
		}
		snprintf(tmpstr, sizeof(tmpstr), "tp881v_cio%i", i);
		d->cio[i] = dev_z8036_init(machine, tmpstr, cio_addrs[i], 4,
		    TP881V_CIO_PCLK_HZ, TP881V_CPU_HZ, &cb);
	}

	/*  GCS 0, GCS 1 (with 93C06 EEPROM), VCS:  */
	memset(&cb, 0, sizeof(cb));
	cb.extra = d;
	cb.port_read = tp881v_absent_cio_port_read;
	cb.port_write = tp881v_gcs0_port_write;
	d->gcs[0] = dev_z8036_init(machine, "tp881v_gcs0", 0xfff56000ULL, 4,
	    TP881V_CIO_PCLK_HZ, TP881V_CPU_HZ, &cb);

	memset(&cb, 0, sizeof(cb));
	cb.extra = d;
	cb.port_read = tp881v_gcs1_port_read;
	cb.port_write = tp881v_gcs1_port_write;
	d->gcs[1] = dev_z8036_init(machine, "tp881v_gcs1", 0xfff58000ULL, 4,
	    TP881V_CIO_PCLK_HZ, TP881V_CPU_HZ, &cb);

	memset(&cb, 0, sizeof(cb));
	cb.extra = d;
	cb.port_read = tp881v_absent_cio_port_read;
	d->vcs = dev_z8036_init(machine, "tp881v_vcs", 0xfff5a000ULL, 4,
	    TP881V_CIO_PCLK_HZ, TP881V_CPU_HZ, &cb);

	/*  Dual Z8030 Z-SCCs (SCC 0 ch A = main console, SCC 1 = serial 2/3):  */
	d->scc[0] = dev_z8030_init(machine, "tp881v_scc0", 0xfff54000ULL, 4, 1,
	    tp881v_scc0_irq, d, &console_handle);
	d->scc[1] = dev_z8030_init(machine, "tp881v_scc1", 0xfff52000ULL, 4, 0,
	    tp881v_scc1_irq, d, NULL);
	machine->main_console_handle = (size_t) console_handle;

	/*  Dual NCR 53C90A SCSI controllers & 32-bit packing SCSI DMACs:  */
	for (i = 0; i < 2; i++) {
		static const uint64_t scsi_addrs[2] = {
			0xfff30000ULL, 0xfff38000ULL
		};
		struct interrupt templ;
		char irq_name[200], dmac_name[64];

		d->scsi_dmac[i].tp = d;
		d->scsi_dmac[i].chan = i;

		snprintf(irq_name, sizeof(irq_name), "%s.tp881v.scsi%i",
		    machine->path, i);
		memset(&templ, 0, sizeof(templ));
		templ.line = (uint64_t) i;
		templ.name = irq_name;
		templ.extra = d;
		templ.interrupt_assert = tp881v_scsi_irq_assert;
		templ.interrupt_deassert = tp881v_scsi_irq_deassert;
		interrupt_handler_register(&templ);

		d->asc[i] = dev_asc_init(machine, mem, scsi_addrs[i], irq_name,
		    NULL, DEV_ASC_STRIDE4, tp881v_scsi_dma, &d->scsi_dmac[i]);
		dev_asc_set_target_offset(d->asc[i], 8 * i);
		dev_asc_set_live_phase(d->asc[i]);

		snprintf(dmac_name, sizeof(dmac_name), "tp881v_scsi%i_dmac", i);
		memory_device_register(mem, dmac_name, scsi_addrs[i] + 0x80ULL,
		    0x80ULL, dev_tp881v_scsi_dmac_access, &d->scsi_dmac[i],
		    DM_DEFAULT, NULL);
	}

	/*  Intel 82596DX/CA Ethernet at 0xfff78000 (PORT) / 0xfff7c000 (CA):  */
	{
		struct interrupt templ;
		char irq_name[128], devstr[256];

		snprintf(irq_name, sizeof(irq_name), "%s.tp881v.net",
		    machine->path);
		memset(&templ, 0, sizeof(templ));
		templ.line = 1;
		templ.name = irq_name;
		templ.extra = d;
		templ.interrupt_assert = tp881v_net_irq_assert;
		templ.interrupt_deassert = tp881v_net_irq_deassert;
		interrupt_handler_register(&templ);

		snprintf(devstr, sizeof(devstr),
		    "i82596 addr=0xfff78000 addr2=1 irq=%s", irq_name);
		device_add(machine, devstr);
	}

	/*  Stubs for unmapped high M-bus, board/VSB control, VME A16/IACK, SCC DMAC:  */
	memory_device_register(mem, "tp881v_high_unmapped", 0xff000000ULL,
	    0x00f00000ULL, dev_tp881v_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "tp881v_board_ctl_stub", 0xfff20000ULL,
	    0x10000ULL, dev_tp881v_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "tp881v_vme_a16_stub", 0xfff40000ULL,
	    0x10000ULL, dev_tp881v_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "tp881v_vme_iack_stub", 0xfff60000ULL,
	    0x10000ULL, dev_tp881v_nop_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "tp881v_scc_dmac_stub", 0xfff70000ULL,
	    0x100ULL, dev_tp881v_nop_access, d, DM_DEFAULT, NULL);

	return d;
}
