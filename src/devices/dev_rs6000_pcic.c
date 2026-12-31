/*
 *  Copyright (C) 2005-2026  Anders Gavare, Art Yerkes, and contributors.
 *  All rights reserved.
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
 *  Dual Intel 82365SL PC Card Interface Controller (PCIC) for the IBM
 *  RS/6000 Model 860 / 850 (ThinkPad Power Series, PReP).
 *
 *  Ported to C11 from Anders Gavare and Art Yerkes' BSD-3-Clause PCIC
 *  implementation in prozacchiwawa/gxemul-rs6000-860, with dynamic PCI
 *  memory window registration and direct ISA I/O window dispatch.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_rs6000_860.h"
#include "device.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "thirdparty/i82365reg.h"

#define	RS6000_PCIC_NUM_CTRL		2
#define	RS6000_PCIC_SOCKETS_PER_CTRL	2
#define	RS6000_PCIC_MEM_WINS		5
#define	RS6000_PCIC_IO_WINS		2
#define	RS6000_PCIC_VALID_IRQ_MASK	0xdeb8U

struct rs6000_pcic_data;

struct rs6000_pcic_mem_win {
	struct rs6000_pcic_data	*pcic;
	int			ctrl;
	int			sock;
	int			win;
	uint32_t		sys_low;
	uint32_t		sys_high;
	uint32_t		card_add;
	int			regspace;
	int			readonly;
	int			mapped;
	uint64_t		mapped_addr;
	uint64_t		mapped_len;
};

struct rs6000_pcic_io_win {
	uint16_t		low;
	uint16_t		high;
};

struct rs6000_pcic_ctrl {
	struct interrupt		inbound_irq[RS6000_PCIC_SOCKETS_PER_CTRL];
	int				regnr;
	uint8_t				regs[RS6000_PCIC_SOCKETS_PER_CTRL][0x40];
	struct rs6000_pcic_mem_win	mem_win[RS6000_PCIC_SOCKETS_PER_CTRL][RS6000_PCIC_MEM_WINS];
	struct rs6000_pcic_io_win	io_win[RS6000_PCIC_SOCKETS_PER_CTRL][RS6000_PCIC_IO_WINS];
	struct dp8390_data		*card[RS6000_PCIC_SOCKETS_PER_CTRL];
	int				csc_asserted_irq;
};

struct rs6000_pcic_data {
	struct machine		*machine;
	struct memory		*mem;
	uint64_t		pci_mem_offset;
	struct interrupt	isa_irq[16];
	int			has_isa_irq;
	struct rs6000_pcic_ctrl	ctrl[RS6000_PCIC_NUM_CTRL];
};


static void pcic_update_csc_irq(struct rs6000_pcic_data *d,
	struct rs6000_pcic_ctrl *c, int sock)
{
	int irq = c->regs[sock][PCIC_CSC_INTR] >> PCIC_CSC_INTR_IRQ_SHIFT;
	int enabled = (c->regs[sock][PCIC_CSC_INTR] & PCIC_CSC_INTR_CD_ENABLE) != 0;

	if (!d->has_isa_irq)
		return;

	if (c->csc_asserted_irq >= 0) {
		INTERRUPT_DEASSERT(d->isa_irq[c->csc_asserted_irq]);
		c->csc_asserted_irq = -1;
	}

	if (!enabled || !(RS6000_PCIC_VALID_IRQ_MASK & (1U << irq)))
		return;

	if ((c->regs[sock][PCIC_CARD_DETECT] & PCIC_CARD_DETECT_SW_INTR) ||
	    c->regs[sock][PCIC_CSC] != 0) {
		c->regs[sock][PCIC_CARD_DETECT] &=
		    (uint8_t) ~PCIC_CARD_DETECT_SW_INTR;
		c->csc_asserted_irq = irq;
		INTERRUPT_ASSERT(d->isa_irq[irq]);
	}
}


DEVICE_ACCESS(rs6000_pcic_mem_win)
{
	struct rs6000_pcic_mem_win *w = (struct rs6000_pcic_mem_win *) extra;
	struct rs6000_pcic_data *d = w->pcic;
	struct dp8390_data *card = d->ctrl[w->ctrl].card[w->sock];
	uint32_t sys_addr = w->sys_low + (uint32_t) relative_addr;
	uint32_t card_addr = (sys_addr + w->card_add) & 0x03ffffffU;

	if (card == NULL) {
		if (writeflag == MEM_READ)
			memset(data, 0xff, len);
		return 1;
	}

	if (writeflag == MEM_WRITE && w->readonly)
		return 1;

	return dev_dp8390_mem_access(card, cpu, card_addr, data, len,
	    writeflag, w->regspace);
}


static int pcic_range_free(struct memory *mem, uint64_t addr, uint64_t len)
{
	int i;

	for (i = 0; i < mem->n_mmapped_devices; i++) {
		if (addr < mem->devices[i].endaddr &&
		    addr + len > mem->devices[i].baseaddr)
			return 0;
	}
	return 1;
}


static void pcic_unmap_mem_win(struct rs6000_pcic_data *d,
	struct rs6000_pcic_mem_win *w)
{
	int i;

	if (!w->mapped)
		return;

	for (i = 0; i < d->mem->n_mmapped_devices; i++) {
		if (d->mem->devices[i].baseaddr == w->mapped_addr &&
		    d->mem->devices[i].extra == w &&
		    d->mem->devices[i].f == dev_rs6000_pcic_mem_win_access) {
			memory_device_remove(d->mem, i);
			break;
		}
	}
	w->mapped = 0;
}


static void pcic_sync_mem_win(struct rs6000_pcic_data *d, int ci, int si,
	int wi)
{
	struct rs6000_pcic_ctrl *c = &d->ctrl[ci];
	struct rs6000_pcic_mem_win *w = &c->mem_win[si][wi];
	int enabled = (c->regs[si][PCIC_ADDRWIN_ENABLE] & (1U << wi)) != 0;
	uint32_t end = w->sys_high | 0x0fffU;
	uint64_t new_addr, new_len;

	if (!enabled || end < w->sys_low) {
		pcic_unmap_mem_win(d, w);
		return;
	}

	new_addr = d->pci_mem_offset + (uint64_t) w->sys_low;
	new_len = (uint64_t) (end - w->sys_low) + 1ULL;

	if (w->mapped && w->mapped_addr == new_addr &&
	    w->mapped_len == new_len)
		return;

	pcic_unmap_mem_win(d, w);

	if (!pcic_range_free(d->mem, new_addr, new_len)) {
		debugmsg(SUBSYS_DEVICE, "rs6000_pcic", VERBOSITY_WARNING,
		    "mem window %d.%d.%d [0x%" PRIx64 "..0x%" PRIx64 "] "
		    "overlaps existing mapping; skipped",
		    ci, si, wi, new_addr, new_addr + new_len - 1);
		return;
	}

	memory_device_register(d->mem, "rs6000_pcic_mem",
	    new_addr, new_len, dev_rs6000_pcic_mem_win_access, w,
	    DM_DEFAULT, NULL);
	w->mapped = 1;
	w->mapped_addr = new_addr;
	w->mapped_len = new_len;
}


static void pcic_card_irq_assert(struct interrupt *intr)
{
	struct rs6000_pcic_data *d = (struct rs6000_pcic_data *) intr->extra;
	int ci = intr->line >> 1;
	int si = intr->line & 1;
	uint8_t reg = d->ctrl[ci].regs[si][PCIC_INTR];

	if (!d->has_isa_irq)
		return;

	/*  On Intel 82365SL, bit 4 == 0 steers card IRQ to ISA IRQ[3:0]:  */
	if (!(reg & PCIC_INTR_ENABLE)) {
		int irq = reg & PCIC_INTR_IRQ_MASK;
		if (RS6000_PCIC_VALID_IRQ_MASK & (1U << irq))
			INTERRUPT_ASSERT(d->isa_irq[irq]);
	}
}


static void pcic_card_irq_deassert(struct interrupt *intr)
{
	struct rs6000_pcic_data *d = (struct rs6000_pcic_data *) intr->extra;
	int ci = intr->line >> 1;
	int si = intr->line & 1;
	uint8_t reg = d->ctrl[ci].regs[si][PCIC_INTR];

	if (!d->has_isa_irq)
		return;

	if (!(reg & PCIC_INTR_ENABLE)) {
		int irq = reg & PCIC_INTR_IRQ_MASK;
		if (RS6000_PCIC_VALID_IRQ_MASK & (1U << irq))
			INTERRUPT_DEASSERT(d->isa_irq[irq]);
	}
}


DEVICE_ACCESS(rs6000_pcic)
{
	struct rs6000_pcic_data *d = (struct rs6000_pcic_data *) extra;
	int ci = (relative_addr & PCIC_IOSIZE) ? 1 : 0;
	int port_off = (int) (relative_addr & (PCIC_IOSIZE - 1U));
	struct rs6000_pcic_ctrl *c = &d->ctrl[ci];
	int si = (c->regnr >= 0x40) ? 1 : 0;
	int regnr = c->regnr & 0x3f;
	uint64_t idata = 0, odata = 0;

	if (c->regnr >= 0x80 && port_off == 1 && writeflag == MEM_READ) {
		memory_writemax64(cpu, data, len, 0);
		return 1;
	}

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	if (port_off == 0) {
		if (writeflag == MEM_WRITE)
			c->regnr = (int) (idata & 0xffU);
		else
			odata = (uint64_t) c->regnr;
	} else {
		uint8_t v = (uint8_t) (idata & 0xffU);

		switch (regnr) {
		case PCIC_IDENT:
		case PCIC_IF_STATUS:
			odata = c->regs[si][regnr];
			break;

		case PCIC_CSC:
			odata = c->regs[si][regnr];
			c->regs[si][regnr] = 0;
			pcic_update_csc_irq(d, c, si);
			break;

		case PCIC_CARD_DETECT:
			if (writeflag == MEM_WRITE) {
				c->regs[si][regnr] = v;
				if (v & PCIC_CARD_DETECT_SW_INTR) {
					c->regs[si][PCIC_CSC] |= PCIC_CSC_CD;
					pcic_update_csc_irq(d, c, si);
				}
			} else {
				odata = c->regs[si][regnr];
				c->regs[si][regnr] = 0;
			}
			break;

		case PCIC_CSC_INTR:
			if (writeflag == MEM_WRITE) {
				c->regs[si][regnr] = v;
				pcic_update_csc_irq(d, c, si);
			} else {
				odata = c->regs[si][regnr];
			}
			break;

		case PCIC_ADDRWIN_ENABLE:
			if (writeflag == MEM_WRITE) {
				int wi;
				c->regs[si][regnr] = v;
				for (wi = 0; wi < RS6000_PCIC_MEM_WINS; wi++)
					pcic_sync_mem_win(d, ci, si, wi);
			} else {
				odata = c->regs[si][regnr];
			}
			break;

		case PCIC_IOADDR0_START_LSB:
		case PCIC_IOADDR0_STOP_LSB:
		case PCIC_IOADDR1_START_LSB:
		case PCIC_IOADDR1_STOP_LSB:
			if (writeflag == MEM_WRITE) {
				int wi = (regnr & 4) ? 1 : 0;
				uint16_t *p = (regnr & 2) ?
				    &c->io_win[si][wi].high :
				    &c->io_win[si][wi].low;
				c->regs[si][regnr] = v;
				*p = (uint16_t) ((*p & 0xff00U) | v);
			} else {
				odata = c->regs[si][regnr];
			}
			break;

		case PCIC_IOADDR0_START_MSB:
		case PCIC_IOADDR0_STOP_MSB:
		case PCIC_IOADDR1_START_MSB:
		case PCIC_IOADDR1_STOP_MSB:
			if (writeflag == MEM_WRITE) {
				int wi = (regnr & 4) ? 1 : 0;
				uint16_t *p = (regnr & 2) ?
				    &c->io_win[si][wi].high :
				    &c->io_win[si][wi].low;
				c->regs[si][regnr] = v;
				*p = (uint16_t) ((*p & 0x00ffU) |
				    ((uint16_t) v << 8));
			} else {
				odata = c->regs[si][regnr];
			}
			break;

		default:
			if (writeflag == MEM_WRITE) {
				c->regs[si][regnr] = v;
				if (regnr >= PCIC_SYSMEM_ADDR0_START_LSB &&
				    regnr <= PCIC_CARDMEM_ADDR4_MSB) {
					int wi = (regnr -
					    PCIC_SYSMEM_ADDR0_START_LSB) / 8;
					int sub = (regnr -
					    PCIC_SYSMEM_ADDR0_START_LSB) % 8;
					struct rs6000_pcic_mem_win *w =
					    &c->mem_win[si][wi];

					switch (sub) {
					case 0:
						w->sys_low =
						    (w->sys_low & ~0x000ff000U) |
						    ((uint32_t) v << 12);
						break;
					case 1:
						w->sys_low =
						    (w->sys_low & ~0x00f00000U) |
						    (((uint32_t) v & 0x0fU) << 20);
						break;
					case 2:
						w->sys_high =
						    (w->sys_high & ~0x000ff000U) |
						    ((uint32_t) v << 12);
						break;
					case 3:
						w->sys_high =
						    (w->sys_high & ~0x00f00000U) |
						    (((uint32_t) v & 0x0fU) << 20);
						break;
					case 4:
						w->card_add =
						    (w->card_add & ~0x000ff000U) |
						    ((uint32_t) v << 12);
						break;
					case 5:
						w->card_add =
						    (w->card_add & ~0x03f00000U) |
						    (((uint32_t) v & 0x3fU) << 20);
						w->regspace = (v & 0x40U) != 0;
						w->readonly = (v & 0x80U) != 0;
						break;
					}
					pcic_sync_mem_win(d, ci, si, wi);
				}
			} else {
				odata = c->regs[si][regnr];
			}
			break;
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


/*
 *  Claim an ISA I/O cycle if it falls within an enabled PCIC I/O window.
 *  Returns 1 if claimed and handled, 0 otherwise.
 */
int dev_rs6000_pcic_io_access(struct rs6000_pcic_data *d, struct cpu *cpu,
	uint64_t port, unsigned char *data, size_t len, int writeflag)
{
	int ci, si, wi;

	if (d == NULL || port > 0xffffULL)
		return 0;

	for (ci = 0; ci < RS6000_PCIC_NUM_CTRL; ci++) {
		struct rs6000_pcic_ctrl *c = &d->ctrl[ci];
		for (si = 0; si < RS6000_PCIC_SOCKETS_PER_CTRL; si++) {
			uint8_t en = c->regs[si][PCIC_ADDRWIN_ENABLE];
			for (wi = 0; wi < RS6000_PCIC_IO_WINS; wi++) {
				if (!(en & (1U << (6 + wi))))
					continue;
				if (port >= c->io_win[si][wi].low &&
				    port <= c->io_win[si][wi].high) {
					struct dp8390_data *card = c->card[si];
					if (card != NULL)
						return dev_dp8390_io_access(
						    card, cpu, (uint32_t) port,
						    data, len, writeflag);
					if (writeflag == MEM_READ)
						memset(data, 0xff, len);
					return 1;
				}
			}
		}
	}

	return 0;
}


void dev_rs6000_pcic_attach_card(struct rs6000_pcic_data *d, int ctrl,
	int sock, struct dp8390_data *card)
{
	struct rs6000_pcic_ctrl *c;

	if (d == NULL || ctrl < 0 || ctrl >= RS6000_PCIC_NUM_CTRL ||
	    sock < 0 || sock >= RS6000_PCIC_SOCKETS_PER_CTRL)
		return;

	c = &d->ctrl[ctrl];
	c->card[sock] = card;
	if (card != NULL) {
		c->regs[sock][PCIC_IF_STATUS] |=
		    PCIC_IF_STATUS_CARDDETECT_PRESENT;
		c->regs[sock][PCIC_CSC] |= PCIC_CSC_CD | PCIC_CSC_READY;
	} else {
		c->regs[sock][PCIC_IF_STATUS] &=
		    (uint8_t) ~PCIC_IF_STATUS_CARDDETECT_PRESENT;
	}
}


struct rs6000_pcic_data *dev_rs6000_pcic_init(struct machine *machine,
	struct memory *mem, uint64_t isa_portbase, uint64_t pci_mem_offset,
	const char *isa_irq_path)
{
	struct rs6000_pcic_data *d;
	int ci, si, wi, i;
	char tmpstr[300];

	CHECK_ALLOCATION(d = (struct rs6000_pcic_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->mem = mem;
	d->pci_mem_offset = pci_mem_offset;

	for (ci = 0; ci < RS6000_PCIC_NUM_CTRL; ci++) {
		struct rs6000_pcic_ctrl *c = &d->ctrl[ci];
		c->csc_asserted_irq = -1;

		for (si = 0; si < RS6000_PCIC_SOCKETS_PER_CTRL; si++) {
			c->regs[si][PCIC_IDENT] =
			    PCIC_IDENT_IFTYPE_MEM_AND_IO |
			    PCIC_IDENT_REV_I82365SLR1;
			c->regs[si][PCIC_IF_STATUS] =
			    PCIC_IF_STATUS_POWERACTIVE |
			    PCIC_IF_STATUS_READY |
			    PCIC_IF_STATUS_BATTERY_GOOD;

			for (wi = 0; wi < RS6000_PCIC_MEM_WINS; wi++) {
				c->mem_win[si][wi].pcic = d;
				c->mem_win[si][wi].ctrl = ci;
				c->mem_win[si][wi].sock = si;
				c->mem_win[si][wi].win = wi;
			}

			if (isa_irq_path != NULL && isa_irq_path[0] != '\0') {
				snprintf(tmpstr, sizeof(tmpstr),
				    "%s.pcic[%i].%i", isa_irq_path, ci, si);
				c->inbound_irq[si].name = strdup(tmpstr);
				c->inbound_irq[si].line = (ci << 1) | si;
				c->inbound_irq[si].extra = d;
				c->inbound_irq[si].interrupt_assert =
				    pcic_card_irq_assert;
				c->inbound_irq[si].interrupt_deassert =
				    pcic_card_irq_deassert;
				interrupt_handler_register(&c->inbound_irq[si]);
			}
		}
	}

	if (isa_irq_path != NULL && isa_irq_path[0] != '\0') {
		for (i = 0; i < 16; i++) {
			snprintf(tmpstr, sizeof(tmpstr), "%s.%i",
			    isa_irq_path, i);
			INTERRUPT_CONNECT(tmpstr, d->isa_irq[i]);
		}
		d->has_isa_irq = 1;
	}

	memory_device_register(mem, "rs6000_pcic",
	    isa_portbase + 0x3e0ULL, 8,
	    dev_rs6000_pcic_access, d, DM_DEFAULT, NULL);

	return d;
}
