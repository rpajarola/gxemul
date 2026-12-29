/*
 *  Copyright (C) 2026  Rico Pajarola.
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
 *  COMMENT: Motorola MVME376 VMEbus Ethernet Controller (Am7990 LANCE)
 *
 *  Emulates the Motorola MVME376 board:
 *    - VME A16 registers at 0xffff1200 (CSR, VEC, LANCE RDP/RAP, X2444 EAR)
 *    - 256 KB dual-ported SRAM at 0xfd6c0000 (LANCE 24-bit addr & 0x3ffff)
 *    - X2444 serial NOVRAM holding the 6-byte Ethernet station address
 *    - VMEbus interrupt request (active-low IPL and INTR_EN, auto-disabled
 *      on VME IACK cycle per MVME376 hardware and OpenBSD if_le.c)
 *
 *  References: OpenBSD sys/arch/mvme88k/dev/{if_le.c,if_lereg.h} (BSD-3)
 *  and Motorola 188Bug 5.2 firmware (_v376ed*).
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_mvme376.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


#define	MVME376_NOVRAM_WORDS	16

struct mvme376_data {
	struct machine			*machine;
	int				subsys;
	struct mvme376_callbacks	cb;

	struct le_data			*le;
	uint8_t				*sram;

	/*  Board control/interrupt state:  */
	uint16_t			csr;
	uint16_t			vec;
	bool				lance_irq;
	int				vme_irq_level;	/*  0 = none, 1..7  */

	/*  X2444 serial NOVRAM state (16 x 16-bit words):  */
	uint16_t			novram[MVME376_NOVRAM_WORDS];
	uint8_t				nv_cmd;
	int				nv_cmd_bits;
	bool				nv_reading;
	uint16_t			nv_word;
	int				nv_read_idx;
};


/*****************************************************************************
 *  VMEbus IRQ routing
 */

static void mvme376_update_vme_irq(struct mvme376_data *d)
{
	int want_level = 0;

	if (d->lance_irq &&
	    (d->csr & MVME376_CSR_HW_RS) != 0 &&
	    (d->csr & MVME376_CSR_INTR_EN) == 0) {
		/*  IPL bits (2:0) in MVME376 CSR are active-low:  */
		want_level = (~d->csr) & MVME376_CSR_IPL_MASK;
	}

	if (want_level == d->vme_irq_level)
		return;

	if (d->vme_irq_level != 0 && d->cb.vme_irq_cb != NULL)
		d->cb.vme_irq_cb(d->cb.extra, d->vme_irq_level, 0);

	d->vme_irq_level = want_level;

	if (d->vme_irq_level != 0 && d->cb.vme_irq_cb != NULL)
		d->cb.vme_irq_cb(d->cb.extra, d->vme_irq_level, 1);
}

void dev_mvme376_set_lance_irq(struct mvme376_data *d, int asserted)
{
	if (d == NULL)
		return;
	d->lance_irq = asserted != 0;
	mvme376_update_vme_irq(d);
}

static void mvme376_le_irq_assert(struct interrupt *interrupt)
{
	dev_mvme376_set_lance_irq((struct mvme376_data *) interrupt->extra, 1);
}

static void mvme376_le_irq_deassert(struct interrupt *interrupt)
{
	dev_mvme376_set_lance_irq((struct mvme376_data *) interrupt->extra, 0);
}

int dev_mvme376_vme_iack(struct mvme376_data *d, int level)
{
	int vec;

	if (d == NULL || level < 1 || level > 7)
		return -1;
	if (d->vme_irq_level != level)
		return -1;

	vec = d->vec & 0xff;
	/*  MVME376 disables VME IRQ (sets active-low INTR_EN = 1) on IACK;
	    the ISR re-enables it via ENABLE_INTR after servicing LANCE:  */
	d->csr |= MVME376_CSR_INTR_EN;
	mvme376_update_vme_irq(d);
	return vec;
}


/*****************************************************************************
 *  Am7990 LANCE dual-ported SRAM callback
 */

static void mvme376_le_mem(void *extra, uint32_t addr,
	unsigned char *buf, size_t len, int writeflag)
{
	struct mvme376_data *d = (struct mvme376_data *) extra;
	uint32_t mask = (uint32_t) (MVME376_SRAM_SIZE - 1);
	size_t i;

	if (writeflag == MEM_READ) {
		for (i = 0; i < len; i++)
			buf[i] = d->sram[(addr + i) & mask];
	} else {
		for (i = 0; i < len; i++)
			d->sram[(addr + i) & mask] = buf[i];
	}
}


/*****************************************************************************
 *  X2444 serial NOVRAM (MAC address storage)
 */

static void mvme376_nvram_cs_reset(struct mvme376_data *d)
{
	d->nv_cmd = 0;
	d->nv_cmd_bits = 0;
	d->nv_reading = false;
	d->nv_word = 0;
	d->nv_read_idx = 0;
}

static void mvme376_nvram_write_bit(struct mvme376_data *d, uint16_t val)
{
	if ((d->csr & MVME376_CSR_NVRAM_EN) != 0)
		return;

	if (d->nv_cmd_bits < 8) {
		if (val & 1U)
			d->nv_cmd |= (uint8_t) (1U << d->nv_cmd_bits);
		d->nv_cmd_bits++;
		if (d->nv_cmd_bits == 8) {
			/*  X2444 command byte (LSB-first):
			    0x00 | (addr << 1) = READ word at addr (0..15)
			    0x40               = RCL (recall EEPROM -> RAM)  */
			if ((d->nv_cmd & 0xe0) == 0x00) {
				unsigned int addr = (d->nv_cmd >> 1) & 0x0f;
				d->nv_word = d->novram[addr];
				d->nv_reading = true;
				d->nv_read_idx = 0;
			} else {
				d->nv_reading = false;
			}
		}
	}
}

static uint16_t mvme376_nvram_read_bit(struct mvme376_data *d)
{
	uint16_t bit;

	if ((d->csr & MVME376_CSR_NVRAM_EN) != 0 || !d->nv_reading)
		return 0;

	/*  Both OpenBSD nvram_read() and 188Bug _v376edgea() clock out
	    bits 14..0 on reads 0..14 and bit 15 on read 15:  */
	if (d->nv_read_idx < 15)
		bit = (d->nv_word >> (14 - d->nv_read_idx)) & 1U;
	else if (d->nv_read_idx == 15)
		bit = (d->nv_word >> 15) & 1U;
	else
		bit = 0;

	if (d->nv_read_idx < 16)
		d->nv_read_idx++;
	return bit;
}


/*****************************************************************************
 *  CSR and SRAM register access
 */

static uint16_t mvme376_lance_access(struct mvme376_data *d, struct cpu *cpu,
	int rap, int writeflag, uint16_t val)
{
	if (d->cb.lance_reg_cb != NULL)
		return d->cb.lance_reg_cb(d->cb.extra, rap, writeflag, val);
	if (d->le != NULL)
		return dev_le_reg_access(cpu, d->le, rap, writeflag, val);
	return 0;
}

static void mvme376_lance_reset(struct mvme376_data *d)
{
	if (d->cb.lance_reset_cb != NULL)
		d->cb.lance_reset_cb(d->cb.extra);
	else if (d->le != NULL)
		dev_le_reset(d->le);
	d->lance_irq = false;
	mvme376_update_vme_irq(d);
}

static uint16_t mvme376_read_reg16(struct mvme376_data *d, struct cpu *cpu,
	uint32_t reg_off)
{
	switch (reg_off) {
	case MVME376_REG_CSR:
		return d->csr;
	case MVME376_REG_VEC:
		return d->vec;
	case MVME376_REG_RDP:
		return mvme376_lance_access(d, cpu, 0, MEM_READ, 0);
	case MVME376_REG_RAP:
		return mvme376_lance_access(d, cpu, 1, MEM_READ, 0);
	case MVME376_REG_EAR:
		return mvme376_nvram_read_bit(d);
	default:
		return 0;
	}
}

static void mvme376_write_reg16(struct mvme376_data *d, struct cpu *cpu,
	uint32_t reg_off, uint16_t val)
{
	switch (reg_off) {
	case MVME376_REG_CSR: {
		uint16_t old_csr = d->csr;
		d->csr = val & 0x00ff;
		/*  NVRAM chip-select edge resets serial shift state:  */
		if (((old_csr ^ d->csr) & MVME376_CSR_NVRAM_EN) != 0)
			mvme376_nvram_cs_reset(d);
		/*  Active-low hardware reset resets the LANCE chip:  */
		if ((d->csr & MVME376_CSR_HW_RS) == 0)
			mvme376_lance_reset(d);
		else
			mvme376_update_vme_irq(d);
		break;
	}
	case MVME376_REG_VEC:
		d->vec = val & 0x00ff;
		break;
	case MVME376_REG_RDP:
		mvme376_lance_access(d, cpu, 0, MEM_WRITE, val);
		break;
	case MVME376_REG_RAP:
		mvme376_lance_access(d, cpu, 1, MEM_WRITE, val);
		break;
	case MVME376_REG_EAR:
		mvme376_nvram_write_bit(d, val);
		break;
	default:
		break;
	}
}

int dev_mvme376_csr_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct mvme376_data *d = (struct mvme376_data *) extra;
	uint32_t off = (uint32_t) relative_addr;

	(void) mem;

	if (d == NULL || off + len > MVME376_CSR_SIZE)
		return 0;

	if (len == 2 && (off & 1) == 0) {
		if (writeflag == MEM_READ) {
			uint16_t v = mvme376_read_reg16(d, cpu, off);
			data[0] = (uint8_t) (v >> 8);
			data[1] = (uint8_t) v;
		} else {
			uint16_t v = (uint16_t) (((uint16_t) data[0] << 8) |
			    data[1]);
			mvme376_write_reg16(d, cpu, off, v);
		}
		return 1;
	}

	if (len == 1) {
		uint32_t reg_off = off & ~1U;
		uint16_t v = mvme376_read_reg16(d, cpu, reg_off);
		if (writeflag == MEM_READ) {
			data[0] = (off & 1) ? (uint8_t) v : (uint8_t) (v >> 8);
		} else {
			if (off & 1)
				v = (v & 0xff00U) | data[0];
			else
				v = (v & 0x00ffU) | ((uint16_t) data[0] << 8);
			mvme376_write_reg16(d, cpu, reg_off, v);
		}
		return 1;
	}

	if (len == 4 && (off & 1) == 0) {
		if (writeflag == MEM_READ) {
			uint16_t hi = mvme376_read_reg16(d, cpu, off);
			uint16_t lo = mvme376_read_reg16(d, cpu, off + 2);
			data[0] = (uint8_t) (hi >> 8);
			data[1] = (uint8_t) hi;
			data[2] = (uint8_t) (lo >> 8);
			data[3] = (uint8_t) lo;
		} else {
			uint16_t hi = (uint16_t) (((uint16_t) data[0] << 8) |
			    data[1]);
			uint16_t lo = (uint16_t) (((uint16_t) data[2] << 8) |
			    data[3]);
			mvme376_write_reg16(d, cpu, off, hi);
			mvme376_write_reg16(d, cpu, off + 2, lo);
		}
		return 1;
	}

	return 0;
}

int dev_mvme376_sram_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct mvme376_data *d = (struct mvme376_data *) extra;

	(void) cpu;
	(void) mem;

	if (d == NULL || relative_addr + len > MVME376_SRAM_SIZE)
		return 0;

	if (writeflag == MEM_READ)
		memcpy(data, d->sram + relative_addr, len);
	else
		memcpy(d->sram + relative_addr, data, len);
	return 1;
}


/*****************************************************************************
 *  Lifecycle
 */

uint8_t *dev_mvme376_sram(struct mvme376_data *d)
{
	return d != NULL ? d->sram : NULL;
}

void dev_mvme376_reset(struct mvme376_data *d)
{
	if (d == NULL)
		return;
	d->csr = MVME376_CSR_HW_RS | MVME376_CSR_INTR_EN |
	    MVME376_CSR_NVRAM_EN | MVME376_CSR_IPL_MASK;
	d->vec = 0;
	mvme376_nvram_cs_reset(d);
	mvme376_lance_reset(d);
}

struct mvme376_data *dev_mvme376_create(struct machine *machine,
	const struct mvme376_callbacks *cb)
{
	struct mvme376_data *d;
	const uint8_t *mac = NULL;
	static const uint8_t default_mac[6] = {
		0x08, 0x00, 0x3e, 0x03, 0x76, 0x00
	};

	CHECK_ALLOCATION(d = (struct mvme376_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->subsys = debugmsg_register_subsystem("mvme376");
	if (cb != NULL)
		d->cb = *cb;

	CHECK_ALLOCATION(d->sram = (uint8_t *) calloc(1, MVME376_SRAM_SIZE));

	if (machine != NULL) {
		struct interrupt irq_templ;
		char irq_path[300];

		snprintf(irq_path, sizeof(irq_path), "%s.mvme376_le",
		    machine->path);
		memset(&irq_templ, 0, sizeof(irq_templ));
		irq_templ.name = irq_path;
		irq_templ.extra = d;
		irq_templ.interrupt_assert = mvme376_le_irq_assert;
		irq_templ.interrupt_deassert = mvme376_le_irq_deassert;
		interrupt_handler_register(&irq_templ);

		d->le = dev_le_mem_init(machine, irq_path, mvme376_le_mem, d);
		mac = dev_le_mac(d->le);
	} else if (d->cb.mac != NULL) {
		mac = d->cb.mac;
	}

	if (mac == NULL)
		mac = default_mac;

	d->novram[0] = (uint16_t) (((uint16_t) mac[0] << 8) | mac[1]);
	d->novram[1] = (uint16_t) (((uint16_t) mac[2] << 8) | mac[3]);
	d->novram[2] = (uint16_t) (((uint16_t) mac[4] << 8) | mac[5]);

	dev_mvme376_reset(d);
	return d;
}

void dev_mvme376_destroy(struct mvme376_data *d)
{
	if (d == NULL)
		return;
	if (d->vme_irq_level != 0 && d->cb.vme_irq_cb != NULL)
		d->cb.vme_irq_cb(d->cb.extra, d->vme_irq_level, 0);
	free(d->sram);
	free(d);
}
