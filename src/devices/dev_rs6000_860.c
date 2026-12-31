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
 *  COMMENT: IBM RS/6000 Model 860 / 850 (ThinkPad Power Series, PReP) board
 *
 *  Ported to C11 from the BSD-3-Clause MPC105/PReP board devices in
 *  prozacchiwawa/gxemul-rs6000-860 (dev_eagle.cc, dev_ibm_isa.cc,
 *  dev_i82378zb.cc, dev_pccmos.cc, dev_prep.cc).
 *
 *  Memory map (MPC105 Address Map A / PReP):
 *    0x00000000 .. RAM_SIZE    Physical RAM
 *    0x80000000 .. 0x807fffff  8 MB ISA I/O window (contiguous & discontiguous)
 *    0x80800800 .. 0x80ffffff  Direct PReP PCI Type 0 configuration space
 *    0xbffffff0 .. 0xbfffffff  PCI / 8259 Interrupt Acknowledge
 *    0xc0000000 .. 0xffefffff  PCI Memory space (S3 Aurora VGA / BAR0, SCSI)
 *    0xfff00000 .. 0xffffffff  1 MB Firmware ROM window (512 KB mirrored x2)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus_isa.h"
#include "bus_pci.h"
#include "cpu.h"
#include "dev_rs6000_860.h"
#include "device.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


struct rs6000_860_data {
	struct machine	*machine;
	struct interrupt irq;
	struct pci_data	*pci_data;

	/*  1 MB ROM window (512 KB P91G1671.IMG mirrored twice):  */
	unsigned char	*rom;

	/*  8 KB battery-backed PReP NVRAM (ports 0x74..0x76) + upper 0x78..0x7f:  */
	unsigned char	nvram[RS6000_860_NVRAM_SIZE];
	uint16_t	nvram_addr;
	unsigned char	cmos_upper[8];
	char		*nvram_file;

	/*  Discontiguous PReP ISA I/O mode (port 0x850 bit 0 == 0):  */
	int		discontiguous;

	/*  PReP system / motherboard registers:  */
	uint8_t		l2_cache;
	uint16_t	password_protect_1;
	uint16_t	password_protect_2;
	int		carerra_state;
	int		game_timer;

	/*  CS4231 audio codec register bank (ports 0x830..0x83f):  */
	uint8_t		cs4231_index;
	uint8_t		cs4231_status;
	uint8_t		cs4231_regs[0x20];

	/*  ISA DMA controller (Intel 82357 / 82378ZB):  */
	struct isadma_data *dma;

	/*  Dual Intel 82365SL PCMCIA controller + IBM Ethernet II card:  */
	struct rs6000_pcic_data *pcic;
	struct dp8390_data *eth;

	/*  Port 0x92 endian / system control latch:  */
	uint8_t		port_92;
};


static void rs6000_nvram_load(struct rs6000_860_data *d)
{
	FILE *f;
	size_t n;

	if (d->nvram_file == NULL)
		return;

	f = fopen(d->nvram_file, "rb");
	if (f == NULL)
		return;

	n = fread(d->nvram, 1, sizeof(d->nvram), f);
	fclose(f);

	debugmsg(SUBSYS_DEVICE, "rs6000_860", VERBOSITY_DEBUG,
	    "loaded %zu bytes of NVRAM from %s", n, d->nvram_file);
}


static void rs6000_nvram_save(struct rs6000_860_data *d)
{
	FILE *f;

	if (d->nvram_file == NULL)
		return;

	f = fopen(d->nvram_file, "wb");
	if (f == NULL)
		return;

	(void) fwrite(d->nvram, 1, sizeof(d->nvram), f);
	fclose(f);
}


/*
 *  MPC105 Address Map A bus master DMA translation:
 *  PCI addresses >= 0x80000000 map to system RAM at (busaddr & 0x7fffffff).
 */
static int rs6000_dma_translate(struct cpu *cpu, void *extra, uint32_t busaddr,
	uint64_t *paddrp)
{
	(void) cpu;
	(void) extra;

	if (!(busaddr & 0x80000000U))
		return 0;

	*paddrp = busaddr & 0x7fffffffU;
	return 1;
}


/*
 *  8 MB ISA I/O window at 0x80000000..0x807fffff.
 *
 *  Translates both contiguous (0x80000000 + port) and discontiguous PReP I/O
 *  (page = (addr >> 12) & 0x1fff, port = (page << 5) | (addr & 0x1f)) into
 *  RS6000_860_ISA_PORTBASE + port via memory_device_dispatch().
 */
DEVICE_ACCESS(rs6000_isa_window)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t port;

	if (!d->discontiguous && relative_addr >= 0x10000) {
		debugmsg(SUBSYS_DEVICE, "rs6000_860", VERBOSITY_DEBUG,
		    "auto-enabling discontiguous ISA I/O at 0x%" PRIx64,
		    relative_addr);
		d->discontiguous = 1;
	}

	if (d->discontiguous) {
		uint64_t page = (relative_addr >> 12) & 0x1fff;
		uint64_t subaddr = relative_addr & 0x1f;
		port = (page << 5) | subaddr;
	} else {
		port = relative_addr;
	}

	if (d->pcic != NULL && dev_rs6000_pcic_io_access(d->pcic, cpu,
	    port, data, len, writeflag))
		return 1;

	return memory_device_dispatch(cpu, mem,
	    RS6000_860_ISA_PORTBASE + port, data, len, writeflag);
}


/*
 *  Direct PReP PCI Type 0 configuration space at 0x80800800..0x80ffffff.
 */
DEVICE_ACCESS(rs6000_pci_direct_cfg)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0, odata = 0;
	int bus, dev, func, reg;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN);

	/*
	 *  Direct PReP Type 0 PCI config addresses have a single IDSEL bit set
	 *  in bits 11..21: 0x80800800 = dev 11, 0x80801000 = dev 12 (53c810),
	 *  0x80802000 = dev 13 (82378ZB), 0x80804000 = dev 14 (S3 Aurora64V+).
	 */
	{
		uint64_t abs_off = relative_addr + 0x800;
		uint32_t devbits = (uint32_t) (abs_off >> 11);
		if (devbits != 0 && (devbits & (devbits - 1)) == 0) {
			int bit = 0;
			while ((devbits >> bit) != 1)
				bit++;
			bus = 0;
			dev = 11 + bit;
			func = (int) ((abs_off >> 8) & 7);
			reg = (int) (abs_off & 0xfc);
		} else {
			bus_pci_decompose_1((uint32_t) (relative_addr & ~3ULL),
			    &bus, &dev, &func, &reg);
		}
	}

	/*  Handle sub-word reads/writes on 32-bit PCI config registers:  */
	{
		int sub = (int) (relative_addr & 3);
		bus_pci_setaddr(cpu, d->pci_data, bus, dev, func, reg);
		if (writeflag == MEM_WRITE) {
			if (len < 4) {
				uint64_t prev = 0;
				uint32_t mask = (1U << (len * 8)) - 1U;
				bus_pci_data_access(cpu, d->pci_data, &prev, 4,
				    MEM_READ);
				idata = (prev & ~((uint64_t) mask << (sub * 8))) |
				    ((idata & mask) << (sub * 8));
			}
			bus_pci_data_access(cpu, d->pci_data, &idata,
			    len > 4 ? len : 4, MEM_WRITE);
		} else {
			bus_pci_data_access(cpu, d->pci_data, &odata,
			    len > 4 ? len : 4, MEM_READ);
			odata >>= sub * 8;
			memory_writemax64(cpu, data,
			    len | MEM_PCI_LITTLE_ENDIAN, odata);
		}
	}

	return 1;
}


/*
 *  PCI Type 1 configuration ports at ISA 0xcf8..0xcff (with sub-word support).
 */
DEVICE_ACCESS(rs6000_pci_cf8)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0, odata = 0;
	int bus, dev, func, reg;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN);

	switch (relative_addr & ~3ULL) {
	case 0:
		if (writeflag == MEM_WRITE) {
			bus_pci_decompose_1((uint32_t) idata,
			    &bus, &dev, &func, &reg);
			bus_pci_setaddr(cpu, d->pci_data, bus, dev, func, reg);
		}
		break;

	case 4: {
		int sub = (int) (relative_addr & 3);
		if (writeflag == MEM_WRITE) {
			if (len < 4) {
				uint64_t prev = 0;
				uint32_t mask = (1U << (len * 8)) - 1U;
				bus_pci_data_access(cpu, d->pci_data, &prev, 4,
				    MEM_READ);
				idata = (prev & ~((uint64_t) mask << (sub * 8))) |
				    ((idata & mask) << (sub * 8));
			}
			bus_pci_data_access(cpu, d->pci_data, &idata,
			    len > 4 ? len : 4, MEM_WRITE);
		} else {
			bus_pci_data_access(cpu, d->pci_data, &odata,
			    len > 4 ? len : 4, MEM_READ);
			odata >>= sub * 8;
		}
		break;
	}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);

	return 1;
}


/*
 *  PCI Interrupt Acknowledge at 0xbffffff0..0xbfffffff.
 */
DEVICE_ACCESS(rs6000_intack)
{
	uint64_t odata = 0xff;

	(void) extra;

	if (writeflag == MEM_READ) {
		odata = (uint64_t) pic8259_acknowledge(
		    cpu->machine->isa_pic_data.pic1,
		    cpu->machine->isa_pic_data.pic2);
		memory_writemax64(cpu, data, len, odata);
	}

	return 1;
}


/*
 *  IBM PReP 8 KB NVRAM (ports 0x74..0x77) + upper CMOS/watchdog (0x78..0x7f).
 *  Registered at RS6000_860_ISA_PORTBASE + 0x74 (len 12).
 */
DEVICE_ACCESS(rs6000_nvram)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	switch (relative_addr) {
	case 0:	/*  0x74: NVRAM address low (or 16-bit LE)  */
		if (writeflag == MEM_WRITE) {
			if (len == 2)
				d->nvram_addr = (uint16_t)
				    (((idata >> 8) & 0xff) |
				    ((idata & 0xff) << 8));
			else
				d->nvram_addr = (uint16_t)
				    ((d->nvram_addr & 0xff00U) |
				    (idata & 0xffU));
		} else {
			odata = d->nvram_addr & 0xffU;
		}
		break;

	case 1:	/*  0x75: NVRAM address high  */
		if (writeflag == MEM_WRITE)
			d->nvram_addr = (uint16_t)
			    ((d->nvram_addr & 0x00ffU) |
			    ((idata & 0xffU) << 8));
		else
			odata = (d->nvram_addr >> 8) & 0xffU;
		break;

	case 2:	/*  0x76 / 0x77: NVRAM data  */
	case 3:
		if (writeflag == MEM_WRITE) {
			uint16_t idx = (uint16_t) (d->nvram_addr %
			    RS6000_860_NVRAM_SIZE);
			if (d->nvram[idx] != (uint8_t) idata) {
				d->nvram[idx] = (uint8_t) idata;
				rs6000_nvram_save(d);
			}
		} else {
			odata = d->nvram[d->nvram_addr % RS6000_860_NVRAM_SIZE];
		}
		break;

	default: {	/*  0x78..0x7f: upper CMOS / watchdog  */
		uint64_t idx = (relative_addr - 4) & 7;
		if (writeflag == MEM_WRITE) {
			d->cmos_upper[idx] = (uint8_t) idata;
		} else {
			odata = d->cmos_upper[idx];
			if (idx == 4)
				d->cmos_upper[idx] = (uint8_t)
				    (d->cmos_upper[idx] + 0x35);
		}
		break;
	}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


/*
 *  Port 0x92: PReP System Control Port A (bit 1 = LE endian latch).
 */
DEVICE_ACCESS(rs6000_port92)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0;

	if (writeflag == MEM_WRITE) {
		idata = memory_readmax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN);
		d->port_92 = (uint8_t) idata;
		cpu->cd.ppc.bytelane_swap_latch = (d->port_92 >> 1) & 1;
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		debugmsg(SUBSYS_DEVICE, "rs6000_860", VERBOSITY_DEBUG,
		    "port 0x92 write 0x%02x (latch=%d) @ pc=0x%08" PRIx64,
		    d->port_92, cpu->cd.ppc.bytelane_swap_latch, cpu->pc);
	} else {
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN,
		    d->port_92);
	}

	return 1;
}


/*
 *  Ports 0x800..0x81f: PReP System / Equipment Presence / L2 cache registers.
 */
DEVICE_ACCESS(rs6000_sys800)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN);

	switch (relative_addr) {
	case 0x00:
		if (writeflag == MEM_READ)
			odata = 6;
		break;
	case 0x08:	/*  HD activity LED  */
		return 1;
	case 0x0c:	/*  Equipment Presence Register (PReP 9.10.2)  */
		if (writeflag == MEM_READ)
			odata = 0x7f;
		break;
	case 0x10:
		if (writeflag == MEM_READ)
			odata = d->password_protect_1;
		else
			d->password_protect_1 |= (uint16_t) idata;
		break;
	case 0x12:
		if (writeflag == MEM_READ)
			odata = d->password_protect_2;
		else
			d->password_protect_2 |= (uint16_t) idata;
		break;
	case 0x1c:
		if (writeflag == MEM_READ)
			odata = d->l2_cache;
		else
			d->l2_cache = (uint8_t) (idata & 0xe1U);
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);

	return 1;
}


/*
 *  Ports 0x830..0x83f: Crystal CS4231 audio codec register stub.
 */
DEVICE_ACCESS(rs6000_cs4231)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN);

	switch (relative_addr) {
	case 0:
		if (writeflag == MEM_WRITE)
			d->cs4231_index = (uint8_t) (idata & 0x1fU);
		else
			odata = d->cs4231_index;
		break;
	case 1:
		if (writeflag == MEM_WRITE)
			d->cs4231_regs[d->cs4231_index] = (uint8_t) idata;
		else
			odata = d->cs4231_regs[d->cs4231_index];
		break;
	case 2:
	case 14:
		odata = d->cs4231_status;
		break;
	default:
		odata = 0;
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);

	return 1;
}


/*
 *  Ports 0x850..0x853: PReP Discontiguous I/O mode (0x850) & System ID (0x852).
 */
DEVICE_ACCESS(rs6000_sys850)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t idata = 0, odata = 0;

	if (writeflag == MEM_WRITE) {
		idata = memory_readmax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN);
		if (relative_addr == 0) {
			d->discontiguous = !(idata & 1);
			debugmsg(SUBSYS_DEVICE, "rs6000_860", VERBOSITY_DEBUG,
			    "discontiguous I/O = %d", d->discontiguous);
		}
	} else {
		if (relative_addr == 0)
			odata = d->discontiguous ? 0 : 1;
		else if (relative_addr == 2)
			odata = 0xda;
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);
	}

	return 1;
}


/*
 *  Ports 0x880..0x88f: SIMM memory bank presence registers.
 *
 *  0xc2 = 16 MB SIMM, 0xff = empty slot.
 *  Default 32 MB: banks 0 & 1 = 0xc2, banks 2 & 3 = 0xff.
 */
DEVICE_ACCESS(rs6000_simm880)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t odata = 0;

	(void) d;

	if (writeflag == MEM_READ) {
		switch (relative_addr) {
		case 0:
		case 4:
			odata = 0xc2;
			break;
		case 8:
		case 0xc:
			odata = 0xff;
			break;
		default:
			odata = 0;
			break;
		}
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);
	}

	return 1;
}


/*
 *  Ports 0x8a0..0x8bf, 0xd00..0xd01, 0x200..0x20f, 0x398..0x39f, 0x680..0x68f.
 */
DEVICE_ACCESS(rs6000_sys8a0)
{
	uint64_t odata = 0;

	(void) extra;

	if (writeflag == MEM_READ) {
		if (relative_addr == 0)
			odata = 0xff;
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);
	}

	return 1;
}


DEVICE_ACCESS(rs6000_sysd00)
{
	uint64_t odata = 0;

	(void) extra;

	if (writeflag == MEM_READ) {
		if (relative_addr == 1)
			odata = (cpu->machine->machine_subtype ==
			    MACHINE_PREP_IBM860) ? 1 : 0;
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);
	}

	return 1;
}


DEVICE_ACCESS(rs6000_game200)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t odata = 0;

	if (writeflag == MEM_WRITE) {
		d->game_timer = 1;
	} else {
		if (relative_addr == 0 && d->game_timer) {
			d->game_timer = 0;
			odata = 15;
		}
		memory_writemax64(cpu, data, len | MEM_PCI_LITTLE_ENDIAN, odata);
	}

	return 1;
}


DEVICE_ACCESS(rs6000_stub_io)
{
	(void) extra;

	if (writeflag == MEM_READ)
		memset(data, 0, len);

	return 1;
}


/*
 *  Ports 0x4100..0x4101: IBM Carrera (PCI 0x0f / 1014:001C on RS/6000 860).
 */
DEVICE_ACCESS(rs6000_carerra)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;
	uint64_t odata = 0;

	if (writeflag == MEM_WRITE) {
		if (relative_addr == 0)
			d->carerra_state++;
	} else {
		if (relative_addr == 1)
			odata = (d->carerra_state > 20) ? 0 : 2;
		memory_writemax64(cpu, data, len, odata);
	}

	return 1;
}


/*
 *  Firmware ROM window at 0xfff00000..0xffffffff (1 MB, read-only).
 */
DEVICE_ACCESS(rs6000_rom)
{
	struct rs6000_860_data *d = (struct rs6000_860_data *) extra;

	if (writeflag == MEM_READ) {
		if (relative_addr + len <= RS6000_860_ROM_SIZE)
			memcpy(data, d->rom + relative_addr, len);
		else
			memset(data, 0xff, len);
	}

	return 1;
}


void dev_rs6000_860_set_rom(struct rs6000_860_data *d,
	const unsigned char *buf, size_t len)
{
	size_t off = 0;

	if (d == NULL || buf == NULL || len == 0)
		return;

	while (off < RS6000_860_ROM_SIZE) {
		size_t chunk = RS6000_860_ROM_SIZE - off;
		if (chunk > len)
			chunk = len;
		memcpy(d->rom + off, buf, chunk);
		off += chunk;
	}
}


struct pci_data *dev_rs6000_860_pci_data(struct rs6000_860_data *d)
{
	return d != NULL ? d->pci_data : NULL;
}


struct rs6000_860_data *dev_rs6000_860_init(struct machine *machine,
	const char *irq_path)
{
	struct rs6000_860_data *d;
	struct memory *mem = machine->memory;
	uint64_t isa = RS6000_860_ISA_PORTBASE;
	char irq_buf[300], fdc_irq_path[320], isa_irq_path[320], eth_irq_path[340];

	CHECK_ALLOCATION(d = (struct rs6000_860_data *) malloc(sizeof(*d)));
	memset(d, 0, sizeof(*d));

	d->machine = machine;
	CHECK_ALLOCATION(d->rom = (unsigned char *) malloc(RS6000_860_ROM_SIZE));
	memset(d->rom, 0xff, RS6000_860_ROM_SIZE);

	d->cs4231_regs[2] = 0x88;
	d->cs4231_regs[3] = 0x88;
	d->cs4231_regs[4] = 0x88;
	d->cs4231_regs[5] = 0x88;
	d->cs4231_regs[6] = 0x80;
	d->cs4231_regs[7] = 0x80;
	d->cs4231_regs[9] = 0x08;
	d->cs4231_regs[12] = 0x8a;
	d->cs4231_regs[18] = 0x88;
	d->cs4231_regs[19] = 0x88;
	d->cs4231_regs[25] = 0xa2;
	d->cs4231_regs[26] = 0xa0;

	if (machine->nvram_filename != NULL && machine->nvram_filename[0]) {
		CHECK_ALLOCATION(d->nvram_file = strdup(machine->nvram_filename));
		rs6000_nvram_load(d);
	}

	snprintf(irq_buf, sizeof(irq_buf), "%s", irq_path);
	INTERRUPT_CONNECT(irq_buf, d->irq);

	/*  1 MB Firmware ROM window at 0xfff00000..0xffffffff:  */
	memory_device_register(mem, "rs6000_rom",
	    RS6000_860_ROM_BASE, RS6000_860_ROM_SIZE,
	    dev_rs6000_rom_access, d,
	    DM_DYNTRANS_OK | DM_READS_HAVE_NO_SIDE_EFFECTS, d->rom);

	/*  PCI Interrupt Acknowledge at 0xbffffff0..0xbfffffff:  */
	memory_device_register(mem, "rs6000_intack",
	    0xbffffff0ULL, 0x10, dev_rs6000_intack_access, d,
	    DM_DEFAULT, NULL);

	/*  8 MB ISA I/O window at 0x80000000..0x807fffff:  */
	memory_device_register(mem, "rs6000_isa_window",
	    0x80000000ULL, 0x00800000ULL, dev_rs6000_isa_window_access, d,
	    DM_DEFAULT, NULL);

	/*  Direct PReP PCI Type 0 configuration space:  */
	memory_device_register(mem, "rs6000_pci_direct_cfg",
	    0x80800800ULL, 0x01000000ULL - 0x00800800ULL,
	    dev_rs6000_pci_direct_cfg_access, d, DM_DEFAULT, NULL);

	/*  Standard ISA bus devices in private virtual ISA port space:  */
	bus_isa_init(machine, irq_buf,
	    BUS_ISA_LPTBASE_3BC | BUS_ISA_IDE0 | BUS_ISA_IDE1 |
	    BUS_ISA_PCKBC_FORCE_USE | BUS_ISA_NO_ELCR,
	    isa, 0xc0000000ULL);

	/*  ISA DMA (82378ZB) and Intel 82077AA floppy controller (IRQ 6, ch 2):  */
	d->dma = dev_isadma_init(machine, mem, isa);
	snprintf(fdc_irq_path, sizeof(fdc_irq_path), "%s.isa.6", irq_buf);
	dev_fdc_init(machine, mem, isa + 0x3f0ULL, fdc_irq_path, d->dma, 2);

	/*  Dual Intel 82365SL PCMCIA controller (0x3e0..0x3e7) + IBM Ethernet II:  */
	snprintf(isa_irq_path, sizeof(isa_irq_path), "%s.isa", irq_buf);
	d->pcic = dev_rs6000_pcic_init(machine, mem, isa, 0xc0000000ULL,
	    isa_irq_path);
	snprintf(eth_irq_path, sizeof(eth_irq_path), "%s.pcic[0].0",
	    isa_irq_path);
	d->eth = dev_dp8390_init(machine, eth_irq_path);
	dev_rs6000_pcic_attach_card(d->pcic, 0, 0, d->eth);

	/*  IBM PReP 8 KB NVRAM (0x74..0x77) + upper CMOS/watchdog (0x78..0x7f):  */
	memory_device_register(mem, "rs6000_nvram",
	    isa + 0x74, 12, dev_rs6000_nvram_access, d, DM_DEFAULT, NULL);

	/*  PCI Type 1 config ports (0xcf8..0xcff):  */
	memory_device_register(mem, "rs6000_pci_cf8",
	    isa + BUS_PCI_ADDR, 8, dev_rs6000_pci_cf8_access, d,
	    DM_DEFAULT, NULL);

	/*  PReP System Control Port A (0x92):  */
	memory_device_register(mem, "rs6000_port92",
	    isa + 0x92, 4, dev_rs6000_port92_access, d, DM_DEFAULT, NULL);

	/*  PReP motherboard / system I/O ports:  */
	memory_device_register(mem, "rs6000_game200",
	    isa + 0x200, 16, dev_rs6000_game200_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_sio398",
	    isa + 0x398, 8, dev_rs6000_stub_io_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_sys680",
	    isa + 0x680, 0x10, dev_rs6000_stub_io_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_sys800",
	    isa + 0x800, 0x20, dev_rs6000_sys800_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_cs4231",
	    isa + 0x830, 16, dev_rs6000_cs4231_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_sys850",
	    isa + 0x850, 4, dev_rs6000_sys850_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_simm880",
	    isa + 0x880, 16, dev_rs6000_simm880_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_sys8a0",
	    isa + 0x8a0, 0x20, dev_rs6000_sys8a0_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_sysd00",
	    isa + 0xd00, 2, dev_rs6000_sysd00_access, d, DM_DEFAULT, NULL);
	memory_device_register(mem, "rs6000_carerra",
	    isa + 0x4100, 2, dev_rs6000_carerra_access, d, DM_DEFAULT, NULL);

	/*  PCI bus (MPC105 Eagle):  */
	d->pci_data = bus_pci_init(machine, irq_buf,
	    0x80000000ULL, 0xc0000000ULL,
	    0x81000000ULL, 0x00000000ULL, irq_buf,
	    isa, 0xc0000000ULL, irq_buf);
	bus_pci_set_dma_translate(d->pci_data, rs6000_dma_translate, d);

	/*  PCI devices on RS/6000 Model 860 / 850:  */
	bus_pci_add(machine, d->pci_data, mem, 0, 0, 0, "eagle_860");
	bus_pci_add(machine, d->pci_data, mem, 0, 11, 0, "ibm_isa");
	bus_pci_add(machine, d->pci_data, mem, 0, 12, 0, "sym53c810");
	bus_pci_add(machine, d->pci_data, mem, 0, 13, 0, "i82378zb_860");
	bus_pci_add(machine, d->pci_data, mem, 0, 14, 0,
	    machine->machine_subtype == MACHINE_PREP_IBM860 ?
	    "s3_aurora" : "wd90c00");

	return d;
}
