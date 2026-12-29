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
 *  COMMENT: Motorola MVME374 VMEbus Ethernet IPC Controller
 *
 *  Emulates the Motorola MVME374 at the VMEbus IPC protocol level (no m68k
 *  CPU core):
 *    - 1 MB shared memory window at 0xff000000..0xff0fffff
 *    - Control/status byte at +0x00000 (write 0x08 resets board; read bit 0
 *      indicates board ready / self-test passed)
 *    - Local mailbox trigger at +0xfff80 arms the 188Bug command mailbox at
 *      +0x05000..+0x0500b (cmd 1 = get MAC, 2 = write LANCE RAP, 3 = write
 *      LANCE RDP, 4 = read LANCE RDP)
 *    - On-board AMD Am7990 LANCE (dev_le) accessing the 1 MB shared RAM at
 *      24-bit LANCE offset (addr & 0x000fffff), bridged to GXemul's NAT.
 *
 *  Reference: Motorola 188Bug 5.2 firmware (_v374ed*).
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_mvme374.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


struct mvme374_data {
	struct machine			*machine;
	int				subsys;
	struct mvme374_callbacks	cb;

	struct le_data			*le;
	uint8_t				*ram;
	uint8_t				mac[6];

	uint8_t				ctrl_status;
	bool				mbox_armed;
};


static inline uint16_t get_be16(const uint8_t *p)
{
	return (uint16_t) (((uint16_t) p[0] << 8) | p[1]);
}

static inline void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t) (v >> 8);
	p[1] = (uint8_t) v;
}


/*****************************************************************************
 *  Am7990 LANCE shared RAM & register helpers
 */

static void mvme374_le_mem(void *extra, uint32_t addr,
	unsigned char *buf, size_t len, int writeflag)
{
	struct mvme374_data *d = (struct mvme374_data *) extra;
	uint32_t mask = (uint32_t) (MVME374_RAM_SIZE - 1);
	size_t i;

	if (writeflag == MEM_READ) {
		for (i = 0; i < len; i++)
			buf[i] = d->ram[(addr + i) & mask];
	} else {
		for (i = 0; i < len; i++)
			d->ram[(addr + i) & mask] = buf[i];
	}
}

static uint16_t mvme374_lance_access(struct mvme374_data *d, struct cpu *cpu,
	int rap, int writeflag, uint16_t val)
{
	if (d->cb.lance_reg_cb != NULL)
		return d->cb.lance_reg_cb(d->cb.extra, rap, writeflag, val);
	if (d->le != NULL)
		return dev_le_reg_access(cpu, d->le, rap, writeflag, val);
	return 0;
}

static void mvme374_lance_reset(struct mvme374_data *d)
{
	if (d->cb.lance_reset_cb != NULL)
		d->cb.lance_reset_cb(d->cb.extra);
	else if (d->le != NULL)
		dev_le_reset(d->le);
}

static void mvme374_le_irq_nop(struct interrupt *interrupt)
{
	(void) interrupt;
}


/*****************************************************************************
 *  VMEbus shared-memory mailbox execution
 */

static void mvme374_exec_mbox(struct mvme374_data *d, struct cpu *cpu)
{
	uint16_t cmd = get_be16(d->ram + MVME374_OFF_MBOX_CMD);
	uint16_t cnt = get_be16(d->ram + MVME374_OFF_MBOX_COUNT);
	uint16_t arg = get_be16(d->ram + MVME374_OFF_MBOX_DATA);

	put_be16(d->ram + MVME374_OFF_MBOX_COUNT, (uint16_t) (cnt + 1));

	switch (cmd) {
	case MVME374_MBOX_GET_MAC:
		memcpy(d->ram + MVME374_OFF_MBOX_DATA, d->mac, sizeof(d->mac));
		break;
	case MVME374_MBOX_WRITE_RAP:
		mvme374_lance_access(d, cpu, 1, MEM_WRITE, arg);
		break;
	case MVME374_MBOX_WRITE_RDP:
		mvme374_lance_access(d, cpu, 0, MEM_WRITE, arg);
		break;
	case MVME374_MBOX_READ_RDP: {
		uint16_t val = mvme374_lance_access(d, cpu, 0, MEM_READ, 0);
		put_be16(d->ram + MVME374_OFF_MBOX_DATA, val);
		break;
	}
	default:
		debugmsg(d->subsys, "mbox", VERBOSITY_WARNING,
		    "unhandled MVME374 mailbox cmd=%u", cmd);
		break;
	}

	/*  Mark mailbox ready (non-zero):  */
	put_be16(d->ram + MVME374_OFF_MBOX_READY, 1);
}

int dev_mvme374_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct mvme374_data *d = (struct mvme374_data *) extra;
	uint32_t off = (uint32_t) relative_addr;

	(void) mem;

	if (d == NULL || relative_addr + len > MVME374_RAM_SIZE)
		return 0;

	if (writeflag == MEM_READ) {
		memcpy(data, d->ram + off, len);
		if (off == MVME374_OFF_CTRL_STATUS && len > 0)
			data[0] = d->ctrl_status;
		return 1;
	}

	memcpy(d->ram + off, data, len);

	/*  Byte +0x00000: board reset/control register  */
	if (off == MVME374_OFF_CTRL_STATUS && len > 0) {
		if ((data[0] & MVME374_CTRL_RESET) != 0) {
			d->mbox_armed = false;
			mvme374_lance_reset(d);
			d->ctrl_status = MVME374_STATUS_READY;
		}
	}

	/*  Byte +0xfff80: local mailbox interrupt arms the command loop  */
	if (off <= MVME374_OFF_LM_SIG && off + len > MVME374_OFF_LM_SIG) {
		d->mbox_armed = true;
		mvme374_lance_reset(d);
		put_be16(d->ram + MVME374_OFF_MBOX_READY, 1);
	}

	/*  Halfword +0x05000 written to 0 while armed: execute mailbox cmd  */
	if (d->mbox_armed &&
	    off <= MVME374_OFF_MBOX_READY + 1 &&
	    off + len > MVME374_OFF_MBOX_READY &&
	    get_be16(d->ram + MVME374_OFF_MBOX_READY) == 0) {
		mvme374_exec_mbox(d, cpu);
	}

	return 1;
}


/*****************************************************************************
 *  Lifecycle
 */

void dev_mvme374_reset(struct mvme374_data *d)
{
	if (d == NULL)
		return;
	d->ctrl_status = MVME374_STATUS_READY;
	d->mbox_armed = false;
	memset(d->ram, 0, MVME374_RAM_SIZE);
	mvme374_lance_reset(d);
}

struct mvme374_data *dev_mvme374_create(struct machine *machine,
	const struct mvme374_callbacks *cb)
{
	struct mvme374_data *d;
	const uint8_t *mac = NULL;
	static const uint8_t default_mac[6] = {
		0x08, 0x00, 0x3e, 0x03, 0x74, 0x00
	};

	CHECK_ALLOCATION(d = (struct mvme374_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->subsys = debugmsg_register_subsystem("mvme374");
	if (cb != NULL)
		d->cb = *cb;

	CHECK_ALLOCATION(d->ram = (uint8_t *) calloc(1, MVME374_RAM_SIZE));

	if (machine != NULL) {
		struct interrupt irq_templ;
		char irq_path[300];

		snprintf(irq_path, sizeof(irq_path), "%s.mvme374_le",
		    machine->path);
		memset(&irq_templ, 0, sizeof(irq_templ));
		irq_templ.name = irq_path;
		irq_templ.extra = d;
		irq_templ.interrupt_assert = mvme374_le_irq_nop;
		irq_templ.interrupt_deassert = mvme374_le_irq_nop;
		interrupt_handler_register(&irq_templ);

		d->le = dev_le_mem_init(machine, irq_path, mvme374_le_mem, d);
		mac = dev_le_mac(d->le);
	} else if (d->cb.mac != NULL) {
		mac = d->cb.mac;
	}

	if (mac == NULL)
		mac = default_mac;
	memcpy(d->mac, mac, sizeof(d->mac));

	dev_mvme374_reset(d);
	return d;
}

void dev_mvme374_destroy(struct mvme374_data *d)
{
	if (d == NULL)
		return;
	free(d->ram);
	free(d);
}
