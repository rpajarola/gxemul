/*
 *  Copyright (C) 2005-2021  Anders Gavare.  All rights reserved.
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
 *  COMMENT: Machines conforming to the PowerPC Reference Platform specs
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
#include "diskimage.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"



/*
 *  Residual data: what the firmware tells the operating system about the
 *  machine. (IBM Power Personal Systems Architecture: Residual Data, document
 *  number PPS-AR-FW0001; the layout is as in NetBSD's prep/include/residual.h,
 *  pnp.h, and pcipnp.h, which are based on it.) There is room for 256 devices,
 *  followed by a heap of Plug and Play packets which describe them.
 */
#define	RESIDUAL_REVISION		0x0005
#define	RESIDUAL_MODEL			0x0008
#define	RESIDUAL_TOTAL_MEMORY		0x01f8
#define	RESIDUAL_ACTUAL_NUM_DEVICES	0x0608
#define	RESIDUAL_DEVICES		0x060c
#define	RESIDUAL_HEAP			0x2a0c
#define	RESIDUAL_SIZE			0x6a0c

/*  In a device:  */
#define	DEVICE_BUSID			0x00
#define	DEVICE_DEVID			0x04
#define	DEVICE_BASETYPE			0x10	/*  type, subtype, interface  */
#define	DEVICE_BUSNR			0x14	/*  PCI: bus, device/function  */
#define	DEVICE_ALLOCATED_OFFSET		0x18
#define	DEVICE_POSSIBLE_OFFSET		0x1c
#define	DEVICE_COMPATIBLE_OFFSET	0x20
#define	DEVICE_SIZE			0x24

#define	BUSID_ISA			0x01
#define	BUSID_PROCESSOR			0x80
#define	DEVID_PNP0A03			0x41d00a03	/*  "PNP0A03", PCI bus  */
#define	DEVID_PNP0600			0x41d00600	/*  "PNP0600", IDE  */
#define	DEVID_PNP0B00			0x41d00b00	/*  "PNP0B00", clock  */
#define	BRIDGE_PCI_INDIRECT		0x06040100
#define	MASS_STORAGE_IDE		0x01010000
#define	SYSTEM_RTC_ISA			0x08030100

#define	PNP_IRQ				0x22	/*  followed by 2 bytes  */
#define	PNP_IO_PORTS			0x47	/*  ... 7 bytes  */
#define	PNP_CHIP_ID			0x75	/*  ... 5 bytes  */
#define	PNP_IO_16BIT			1
#define	CHIP_DALLAS_RTC			0x8f00	/*  "IBM8F00", DS1385  */
#define	PNP_LARGE_VENDOR		0x84
#define	PNP_VENDOR_PCI_BRIDGE		3
#define	PNP_END				0x78
#define	PCI_BRIDGE_SIZE			21	/*  without interrupt map  */
#define	PCI_BRIDGE_MAP_SIZE		12
#define	INTR_8259			1


static uint64_t store_pnp_irq(struct cpu *cpu, uint64_t p, int irq)
{
	store_byte(cpu, p++, PNP_IRQ);
	store_byte(cpu, p++, (1 << irq) & 255);
	store_byte(cpu, p++, (1 << irq) >> 8);
	return p;
}

static uint64_t store_pnp_ports(struct cpu *cpu, uint64_t p, int port, int n)
{
	int i;

	store_byte(cpu, p++, PNP_IO_PORTS);
	store_byte(cpu, p++, PNP_IO_16BIT);
	for (i = 0; i < 2; i++) {	/*  lowest and highest base address  */
		store_byte(cpu, p++, port & 255);
		store_byte(cpu, p++, port >> 8);
	}
	store_byte(cpu, p++, 1);	/*  alignment  */
	store_byte(cpu, p++, n);
	return p;
}

static uint64_t store_pnp_end(struct cpu *cpu, uint64_t p)
{
	store_byte(cpu, p++, PNP_END);
	store_byte(cpu, p++, 0);
	return p;
}


/*
 *  store_residual_isa_device():
 *
 *  Stores ISA device number nr, whose packets start at p. The caller then stores
 *  these. The packets of possible resources, and of compatible devices, are
 *  empty.
 */
static uint64_t store_residual_isa_device(struct cpu *cpu, uint64_t addr,
	int nr, uint32_t devid, uint32_t basetype, uint64_t p)
{
	uint64_t dev = addr + RESIDUAL_DEVICES + nr * DEVICE_SIZE;
	uint32_t empty = p - (addr + RESIDUAL_HEAP);

	store_32bit_word(cpu, dev + DEVICE_BUSID, BUSID_ISA);
	store_32bit_word(cpu, dev + DEVICE_DEVID, devid);
	store_32bit_word(cpu, dev + DEVICE_BASETYPE, basetype);
	store_32bit_word(cpu, dev + DEVICE_BUSNR, 0);
	p = store_pnp_end(cpu, p);
	store_32bit_word(cpu, dev + DEVICE_ALLOCATED_OFFSET, empty + 2);
	store_32bit_word(cpu, dev + DEVICE_POSSIBLE_OFFSET, empty);
	store_32bit_word(cpu, dev + DEVICE_COMPATIBLE_OFFSET, empty);
	return p;
}


/*
 *  store_residual_ibm6050_isa():
 *
 *  Stores the ISA devices which NetBSD 5 and later find only in the residual
 *  data: the real-time clock, and the IDE controllers which are there (see
 *  bus_isa_init()). Returns the number of devices, including those before nr.
 *
 *  TODO: The serial ports, the keyboard controller, etc.
 */
static int store_residual_ibm6050_isa(struct cpu *cpu, uint64_t addr, int nr,
	uint64_t p)
{
	static const int ide_ports[2] = { 0x1f0, 0x170 };
	struct machine *machine = cpu->machine;
	int i;

	/*  XXX guess: that the clock is a Dallas DS1385. NetBSD's driver wants
	    that chip ID, or the DS1585's.  */
	p = store_residual_isa_device(cpu, addr, nr++, DEVID_PNP0B00,
	    SYSTEM_RTC_ISA, p);
	store_byte(cpu, p++, PNP_CHIP_ID);
	store_byte(cpu, p++, 1);
	store_byte(cpu, p++, 0x24);	/*  "IBM"  */
	store_byte(cpu, p++, 0x4d);
	store_byte(cpu, p++, CHIP_DALLAS_RTC & 255);
	store_byte(cpu, p++, CHIP_DALLAS_RTC >> 8);
	p = store_pnp_ports(cpu, p, 0x70, 2);
	p = store_pnp_irq(cpu, p, 8);
	p = store_pnp_end(cpu, p);

	for (i = 0; i < 2; i++) {
		if (!diskimage_exist(machine, i * 2, DISKIMAGE_IDE) &&
		    !diskimage_exist(machine, i * 2 + 1, DISKIMAGE_IDE))
			continue;

		/*  Both use interrupt 13, as in bus_isa_init():  */
		p = store_residual_isa_device(cpu, addr, nr++, DEVID_PNP0600,
		    MASS_STORAGE_IDE, p);
		p = store_pnp_ports(cpu, p, ide_ports[i], 8);
		p = store_pnp_ports(cpu, p, ide_ports[i] + 0x206, 2);
		p = store_pnp_irq(cpu, p, 13);
		p = store_pnp_end(cpu, p);
	}

	return nr;
}


/*
 *  store_residual():
 *
 *  Stores the residual data at addr: the model name, the amount of memory, and
 *  the PCI host bridge with its interrupt routing, i.e. the ISA interrupts that
 *  the devices' pins are connected to; and ISA devices, on the IBM 6050.
 */
static void store_residual(struct cpu *cpu, uint64_t addr,
	const char *model_name)
{
	/*  The devices with an interrupt on the IBM 6050, and it is always 15;
	    from NetBSD 2.1's pci_intr_fixup_ibm_6050().  */
	static const int pci_devs[] = { 12, 13, 16, 18, 22 };
	int n_devs = cpu->machine->machine_subtype == MACHINE_PREP_IBM6050?
	    sizeof(pci_devs) / sizeof(pci_devs[0]) : 0;
	int i, pin, size = PCI_BRIDGE_SIZE + n_devs * PCI_BRIDGE_MAP_SIZE;
	uint64_t dev = addr + RESIDUAL_DEVICES, p = addr + RESIDUAL_HEAP;

	store_32bit_word(cpu, addr, RESIDUAL_SIZE);

	/*  Revision 0 has no information about PCI bridges:  */
	store_byte(cpu, addr + RESIDUAL_REVISION, 1);

	store_string(cpu, addr + RESIDUAL_MODEL, model_name);
	store_32bit_word(cpu, addr + RESIDUAL_TOTAL_MEMORY,
	    cpu->machine->physical_ram_in_mb * 1048576);

	store_32bit_word(cpu, addr + RESIDUAL_ACTUAL_NUM_DEVICES, 1);
	store_32bit_word(cpu, dev + DEVICE_BUSID, BUSID_PROCESSOR);
	store_32bit_word(cpu, dev + DEVICE_DEVID, DEVID_PNP0A03);
	store_32bit_word(cpu, dev + DEVICE_BASETYPE, BRIDGE_PCI_INDIRECT);
	store_32bit_word(cpu, dev + DEVICE_BUSNR, 0);
	store_32bit_word(cpu, dev + DEVICE_ALLOCATED_OFFSET, 0);

	/*  The packet. Its numbers are little-endian. The addresses are those
	    of the configuration address and data registers.  */
	store_byte(cpu, p++, PNP_LARGE_VENDOR);
	store_byte(cpu, p++, size & 255);
	store_byte(cpu, p++, size >> 8);
	store_byte(cpu, p++, PNP_VENDOR_PCI_BRIDGE);
	for (i = 0; i < 8; i++)
		store_byte(cpu, p++, 0x80000cf8ULL >> (8 * i));
	for (i = 0; i < 8; i++)
		store_byte(cpu, p++, 0x80000cfcULL >> (8 * i));
	for (i = 0; i < 4; i++)
		store_byte(cpu, p++, 0);	/*  bus 0, and 3 reserved  */

	for (i = 0; i < n_devs; i++) {
		/*  XXX guess: slot number 0 (integrated) for all of them  */
		store_byte(cpu, p++, 0);
		store_byte(cpu, p++, pci_devs[i] << 3);
		store_byte(cpu, p++, INTR_8259);
		store_byte(cpu, p++, 0);
		for (pin = 0; pin < 4; pin++) {
			store_byte(cpu, p++, 15);
			store_byte(cpu, p++, 0);
		}
	}

	p = store_pnp_end(cpu, p);

	if (cpu->machine->machine_subtype == MACHINE_PREP_IBM6050)
		store_32bit_word(cpu, addr + RESIDUAL_ACTUAL_NUM_DEVICES,
		    store_residual_ibm6050_isa(cpu, addr, 1, p));
}


MACHINE_SETUP(prep)
{
	char tmpstr[300];

	struct pci_data *pci_data;
	const char *model_name = "";

	switch (machine->machine_subtype) {

	case MACHINE_PREP_IBM850:
	case MACHINE_PREP_IBM860:
		machine->machine_name = strdup(
		    machine->machine_subtype == MACHINE_PREP_IBM860 ?
		    "IBM RS/6000 Model 860" : "IBM RS/6000 Model 850");
		model_name = "IBM PPS Model 7249 (E)";

		if (machine->emulated_hz == 0)
			machine->emulated_hz = 20000000;

		machine->prom_emulation = false;

		snprintf(tmpstr, sizeof(tmpstr), "%s.cpu[%i]",
		    machine->path, machine->bootstrap_cpu);
		machine->md.rs6000_860 = dev_rs6000_860_init(machine, tmpstr);
		break;

	case MACHINE_PREP_IBM6050:
		machine->machine_name =
		    strdup("PowerPC Reference Platform, IBM 6050/6070");
		model_name = "IBM PPS Model 6050/6070 (E)";

		if (machine->emulated_hz == 0)
			machine->emulated_hz = 20000000;

		snprintf(tmpstr, sizeof(tmpstr), "prep irq=%s.cpu[%i]",
		    machine->path, machine->bootstrap_cpu);
		device_add(machine, tmpstr);

		snprintf(tmpstr, sizeof(tmpstr), "eagle irq=%s.cpu[%i]",
		    machine->path, machine->bootstrap_cpu);
		pci_data = (struct pci_data *) device_add(machine, tmpstr);

		bus_pci_add(machine, pci_data, machine->memory,
		    0, 13, 0, "dec21143");

		if (machine->display_md.in_use) {
			bus_pci_add(machine, pci_data, machine->memory,
			    0, 14, 0, "s3_virge");
		}
		break;

	case MACHINE_PREP_MVME2400:
		machine->machine_name = strdup("PowerPC Reference Platform, MVME2400");

		/*  TODO: _EXACT_ model name for mvme2400?  */
		model_name = "MOT MVME2400";

		snprintf(tmpstr, sizeof(tmpstr), "prep irq=%s.cpu[%i]",
		    machine->path, machine->bootstrap_cpu);
		device_add(machine, tmpstr);

		snprintf(tmpstr, sizeof(tmpstr), "eagle irq=%s.cpu[%i]",
		    machine->path, machine->bootstrap_cpu);
		pci_data = (struct pci_data *) device_add(machine, tmpstr);

		break;

	default:fatal_error(SUBSYS_MACHINE, "machine", "Unimplemented PReP machine subtype %i",
		    machine->machine_subtype);
	}

	if (!machine->prom_emulation)
		return;


	/*  Linux on PReP has 0xdeadc0de at address 0? (See
	    http://joshua.raleigh.nc.us/docs/linux-2.4.10_html/
	    113568.html)  */
	store_32bit_word(cpu, 0, 0xdeadc0de);

	/*
	 *  r4 should point to first free byte after the loaded kernel.
	 *  r6 should point to bootinfo.
	 *
	 *  TODO: The real end of the kernel isn't known here. NetBSD 9.3's
	 *  GENERIC ends at 6.1 MB, and uses r4 as the start of free memory.
	 */
	cpu->cd.ppc.gpr[4] = (machine->physical_ram_in_mb > 8? 8 : 6) * 1048576;
	cpu->cd.ppc.gpr[6] = machine->physical_ram_in_mb*1048576-0x8000;

	/*
	 *  (See NetBSD's prep/include/bootinfo.h for details.)
	 *
	 *  32-bit "next" offset;
	 *  32-bit "type";
	 *  type-specific data...
	 */

	/*  type: clock  */
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+ 0, 12);
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+ 4, 2);
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+ 8, machine->emulated_hz);

	/*  type: console  */
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+12, 20);
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+16, 1);
	store_buf(cpu, cpu->cd.ppc.gpr[6]+20,
	    machine->display_md.in_use? "vga":"com", 4);
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+24, 0x3f8);/*  addr  */
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+28, 9600);/*  speed  */

	/*  type: residual  */
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+32, 0);
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+36, 0);
	store_32bit_word(cpu, cpu->cd.ppc.gpr[6]+40,/*  addr of data  */
	    cpu->cd.ppc.gpr[6] + 0x100);

	store_residual(cpu, cpu->cd.ppc.gpr[6] + 0x100, model_name);
}


MACHINE_DEFAULT_CPU(prep)
{
	switch (machine->machine_subtype) {

	case MACHINE_PREP_IBM850:
	case MACHINE_PREP_IBM860:
		machine->cpu_name = strdup("PPC604");
		break;

	case MACHINE_PREP_IBM6050:
		machine->cpu_name = strdup("PPC604");
		break;

	case MACHINE_PREP_MVME2400:
		machine->cpu_name = strdup("PPC750");
		break;

	default:fatal_error(SUBSYS_MACHINE, "machine", "Unimplemented PReP machine subtype %i",
		    machine->machine_subtype);
	}
}


MACHINE_DEFAULT_RAM(prep)
{
	if (machine->machine_subtype == MACHINE_PREP_IBM860 ||
	    machine->machine_subtype == MACHINE_PREP_IBM850)
		machine->physical_ram_in_mb = 32;
	else
		machine->physical_ram_in_mb = 64;
}


/*
 *  prep_load_rom():
 *
 *  Loads a 512 KB (up to 1 MB) RS/6000 Model 860/850 firmware ROM image
 *  (e.g. P91G1671.IMG) into 0xfff00000..0xffffffff and sets the reset
 *  entrypoint to 0xfff00100.
 */
int prep_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	if (machine->machine_type != MACHINE_PREP ||
	    (machine->machine_subtype != MACHINE_PREP_IBM860 &&
	    machine->machine_subtype != MACHINE_PREP_IBM850))
		return 0;

	if (machine->md.rs6000_860 == NULL)
		return 0;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000 ||
	    size > (long) RS6000_860_ROM_SIZE) {
		fclose(f);
		return 0;
	}

	CHECK_ALLOCATION(buf = (unsigned char *) malloc((size_t) size));
	if (fread(buf, 1, (size_t) size, f) != (size_t) size) {
		fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);

	/*  Do not treat ELF executables as raw firmware ROM images.  */
	if (buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' && buf[3] == 'F') {
		free(buf);
		return 0;
	}

	dev_rs6000_860_set_rom(machine->md.rs6000_860, buf, (size_t) size);
	free(buf);

	*entrypointp = 0xfff00100ULL;
	return 1;
}


MACHINE_REGISTER(prep)
{
	MR_DEFAULT(prep, "PowerPC Reference Platform", MACHINE_PREP);

	machine_entry_add_alias(me, "prep");
	me->set_default_ram = machine_default_ram_prep;

	machine_entry_add_subtype(me, "IBM 850", MACHINE_PREP_IBM850,
	    "ibm850", NULL);

	machine_entry_add_subtype(me, "IBM 860", MACHINE_PREP_IBM860,
	    "ibm860", "rs6000-860", NULL);

	machine_entry_add_subtype(me, "IBM 6050/6070", MACHINE_PREP_IBM6050,
	    "ibm6050", "ibm6070", NULL);

	machine_entry_add_subtype(me, "MVME2400", MACHINE_PREP_MVME2400,
	    "mvme2400", NULL);
}

