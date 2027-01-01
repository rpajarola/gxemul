/*
 *  Copyright (C) 2004-2021  Anders Gavare.  All rights reserved.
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
 *  COMMENT: Generic PCI bus framework
 *
 *  This is not a normal "device", but is used by individual PCI controllers
 *  and devices.
 *
 *  See NetBSD's pcidevs.h for more PCI vendor and device identifiers.
 *
 *  TODO:
 *
 *	x) Generalize the PCI and legacy ISA interrupt routing stuff.
 *
 *	x) Make sure that pci_little_endian is used correctly everywhere.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BUS_PCI_C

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

#include "thirdparty/cpc700reg.h"
#include "thirdparty/igsfbreg.h"

extern int verbose;

static int pci_subsys = -1;


/*
 *  bus_pci_decompose_1():
 *
 *  Helper function for decomposing Mechanism 1 tags.
 */
void bus_pci_decompose_1(uint32_t t, int *bus, int *dev, int *func, int *reg)
{
	*bus  = (t >> 16) & 0xff;
	*dev  = (t >> 11) & 0x1f;
	*func = (t >>  8) &  0x7;
	*reg  =  t        & 0xff;

	/*  Warn about unaligned register access:  */
	if (t & 3)
		debugmsg(SUBSYS_DEVICE, "bus_pci", VERBOSITY_WARNING, "[ bus_pci_decompose_1: WARNING: reg = 0x%02x ]",
		    t & 0xff);
}


static uint32_t pci_cfg32(struct pci_device *pd, int reg)
{
	return pd->cfg_mem[reg] | (pd->cfg_mem[reg + 1] << 8) |
	    (pd->cfg_mem[reg + 2] << 16) | ((uint32_t) pd->cfg_mem[reg + 3] << 24);
}

static uint32_t pci_cfg_size32(struct pci_device *pd, int reg)
{
	return pd->cfg_mem_size[reg] | (pd->cfg_mem_size[reg + 1] << 8) |
	    (pd->cfg_mem_size[reg + 2] << 16) |
	    ((uint32_t) pd->cfg_mem_size[reg + 3] << 24);
}


/*  Is this register written by pci_common_cfg_reg_write()?  */
static int pci_common_reg(int reg)
{
	return reg == PCI_ID_REG || reg == PCI_COMMAND_STATUS_REG ||
	    reg == PCI_CLASS_REG || reg == PCI_INTERRUPT_REG ||
	    (reg >= PCI_MAPREG_START && reg < PCI_MAPREG_END);
}


/*
 *  pci_common_cfg_reg_write():
 *
 *  Writes a whole register of the predefined header, if it is one that works in
 *  the same way in all devices (PCI Local Bus Specification, revision 2.2,
 *  pages 191 to 204):
 *
 *	The IDs and the class code are read-only.
 *	The command register is writable, except for its reserved bits.
 *	In the status register, writing a one clears the bits which report
 *	errors, and the others are read-only.
 *	A base address has as many writable bits as its size allows; those
 *	that don't exist are always 0.
 *	The interrupt line is writable, but not the interrupt pin.
 *
 *  Returns 1 if the register was handled, 0 otherwise.
 */
#define	PCI_COMMAND_BITS	0x03ff
#define	PCI_STATUS_ERROR_BITS	0xf900

static int pci_common_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	uint32_t old = pci_cfg32(pd, reg), size, type;

	if (!pci_common_reg(reg))
		return 0;

	switch (reg) {
	case PCI_ID_REG:
	case PCI_CLASS_REG:
		return 1;
	case PCI_COMMAND_STATUS_REG:
		value = (value & PCI_COMMAND_BITS) | (old & 0xffff0000 &
		    ~(value & ((uint32_t) PCI_STATUS_ERROR_BITS << 16)));
		break;
	case PCI_INTERRUPT_REG:
		value = (old & ~0xff) | (value & 0xff);
		break;
	default:
		size = pci_cfg_size32(pd, reg);
		type = size & (size & PCI_MAPREG_TYPE_IO? 0x3 : 0xf);
		value = (value & size) | type;
	}

	PCI_SET_DATA(reg, value);
	return 1;
}


/*
 *  A part of a device (something registered with memory_device_register()) which
 *  responds only while the command register allows it, and which moves with a
 *  base address, unless that is a fixed one (e.g. the legacy addresses of VGA
 *  and IDE).
 */
#define	BAR_FIXED	-1

struct pci_window {
	struct pci_window	*next;
	int			bar;	/*  0..5, or BAR_FIXED  */
	uint32_t		space;	/*  PCI_COMMAND_IO_ENABLE or
					    PCI_COMMAND_MEM_ENABLE  */
	uint64_t		offset;	/*  from the base address, or the
					    fixed address  */
	int			mapped;
	struct memory_device	dev;	/*  as it is or was registered  */
};


/*
 *  pci_add_window():
 *
 *  Makes what is registered at address addr now a window of the device pd.
 */
static void pci_add_window(struct pci_device *pd, int bar, uint32_t space,
	uint64_t offset, uint64_t addr)
{
	struct memory *mem = pd->pcibus->machine->memory;
	struct pci_window *w;
	int i;

	for (i = 0; i < mem->n_mmapped_devices; i++)
		if (mem->devices[i].baseaddr == addr)
			break;
	if (i == mem->n_mmapped_devices) {
		fatal_error(SUBSYS_DEVICE, "bus_pci", "%s: nothing at 0x%llx",
		    pd->name, (long long) addr);
		return;
	}

	CHECK_ALLOCATION(w = (struct pci_window *) malloc(sizeof(struct pci_window)));
	memset(w, 0, sizeof(struct pci_window));
	w->bar = bar;
	w->space = space;
	w->offset = offset;
	w->mapped = 1;
	w->dev = mem->devices[i];
	CHECK_ALLOCATION(w->dev.name = strdup(w->dev.name));

	w->next = pd->windows;
	pd->windows = w;
}

static void pci_add_fixed_window(struct pci_device *pd, uint32_t space,
	uint64_t addr)
{
	pci_add_window(pd, BAR_FIXED, space, addr, addr);
}


/*
 *  pci_window_wanted():
 *
 *  Does the device respond at this window, and where?
 */
static int pci_window_wanted(struct pci_device *pd, struct pci_window *w,
	uint64_t *addrp)
{
	struct pci_data *d = pd->pcibus;
	uint32_t base;

	*addrp = w->offset;
	if (!(pci_cfg32(pd, PCI_COMMAND_STATUS_REG) & w->space))
		return 0;
	if (w->bar == BAR_FIXED)
		return 1;

	base = pci_cfg32(pd, PCI_MAPREG_START + 4 * w->bar);
	if (w->space == PCI_COMMAND_IO_ENABLE)
		*addrp += PCI_MAPREG_IO_ADDR(base) + d->pci_actual_io_offset;
	else
		*addrp += PCI_MAPREG_MEM_ADDR(base) + d->pci_actual_mem_offset;

	/*  The CPU has its own memory there, not the PCI bus. (Some host
	    bridges have no offset, so a base address of 0 ends up here.)  */
	return *addrp >= d->machine->memory->physical_max;
}


static int pci_space_is_free(struct memory *mem, uint64_t addr, uint64_t len)
{
	int i;

	for (i = 0; i < mem->n_mmapped_devices; i++)
		if (addr < mem->devices[i].endaddr &&
		    addr + len > mem->devices[i].baseaddr)
			return 0;
	return 1;
}


/*
 *  pci_update_windows():
 *
 *  Moves the windows of the devices on a bus to where their base addresses say,
 *  and hides those which are switched off. (PCI Local Bus Specification,
 *  revision 2.2, page 194.) First, all windows are removed which must be, so
 *  that others can take their place.
 */
static void pci_update_windows(struct pci_data *d)
{
	struct memory *mem = d->machine->memory;
	struct pci_device *pd;
	struct pci_window *w;
	uint64_t addr;
	int i, wanted, changed = 0;

	for (pd = d->first_device; pd != NULL; pd = pd->next)
		for (w = pd->windows; w != NULL; w = w->next) {
			wanted = pci_window_wanted(pd, w, &addr);
			if (!w->mapped ||
			    (wanted && addr == w->dev.baseaddr))
				continue;
			for (i = 0; i < mem->n_mmapped_devices; i++)
				if (mem->devices[i].baseaddr ==
				    w->dev.baseaddr)
					break;
			w->mapped = 0;
			if (i == mem->n_mmapped_devices)
				continue;
			/*  (Removing the device frees its name.)  */
			free((char *) w->dev.name);
			w->dev = mem->devices[i];
			CHECK_ALLOCATION(w->dev.name = strdup(w->dev.name));
			memory_device_remove(mem, i);
			changed |= w->dev.flags;
		}

	for (pd = d->first_device; pd != NULL; pd = pd->next)
		for (w = pd->windows; w != NULL; w = w->next) {
			wanted = pci_window_wanted(pd, w, &addr);
			if (!wanted || w->mapped)
				continue;
			if (!pci_space_is_free(mem, addr, w->dev.length)) {
				debugmsg(pci_subsys, "pci", VERBOSITY_WARNING,
				    "%s: 0x%llx is taken; not mapped\n",
				    pd->name, (long long) addr);
				continue;
			}
			memory_device_register(mem, w->dev.name, addr,
			    w->dev.length, w->dev.f, w->dev.extra,
			    w->dev.flags, w->dev.dyntrans_data);
			w->dev.baseaddr = addr;
			w->mapped = 1;
			changed |= w->dev.flags;
		}

	/*  The CPUs may know addresses of pages in such a device:  */
	if (changed & (DM_DYNTRANS_OK | DM_DYNTRANS_WRITE_OK))
		for (i = 0; i < d->machine->ncpus; i++)
			d->machine->cpus[i]->invalidate_translation_caches(
			    d->machine->cpus[i], 0, INVALIDATE_ALL);
}


/*
 *  bus_pci_data_access():
 *
 *  Reads from or writes to the PCI configuration registers of a device.
 */
void bus_pci_data_access(struct cpu *cpu, struct pci_data *pci_data,
	uint64_t *data, int len, int writeflag)
{
	struct pci_device *dev;
	unsigned char *cfg_base;
	uint64_t x, idata = *data;
	uint32_t value;
	int i, reg, handled;

	/*  Scan through the list of pci_device entries.  */
	dev = pci_data->first_device;
	while (dev != NULL) {
		if (dev->bus      == pci_data->cur_bus &&
		    dev->function == pci_data->cur_func &&
		    dev->device   == pci_data->cur_device)
			break;
		dev = dev->next;
	}

	/*  No device? Then return emptiness.  */
	if (dev == NULL) {
		if (writeflag == MEM_READ) {
			if (pci_data->cur_reg == 0)
				*data = (uint64_t) -1;
			else
				*data = 0;
		} else {
			debugmsg(SUBSYS_DEVICE, "bus_pci", VERBOSITY_DEBUG, "[ bus_pci_data_access(): write to non-existant"
			    " device, bus %i func %i device %i ]",
			    pci_data->cur_bus, pci_data->cur_func,
			    pci_data->cur_device);
		}
		return;
	}

	/*
	 *  Return normal config data, or length data? A BAR that was written
	 *  with all ones reads as its size until it is written again (ARC
	 *  sizes all of a device's BARs first, and then reads them back).
	 */
	if (pci_data->cur_reg >= PCI_MAPREG_START &&
	    pci_data->cur_reg <= PCI_MAPREG_END - 4 &&
	    dev->bars_sizing & (1 << ((pci_data->cur_reg -
	    PCI_MAPREG_START) / 4)))
		cfg_base = dev->cfg_mem_size;
	else
		cfg_base = dev->cfg_mem;

	/*  Read data as little-endian:  */
	x = 0;
	for (i=len-1; i>=0; i--) {
		int ofs = pci_data->cur_reg + i;
		x <<= 8;
		x |= cfg_base[ofs & (PCI_CFG_MEM_SIZE - 1)];
	}

	if (pci_subsys < 0)
		pci_subsys = debugmsg_register_subsystem("pci");

	/*  Register write:  */
	if (writeflag == MEM_WRITE) {
		debugmsg(pci_subsys, "pci", VERBOSITY_DEBUG,
		    "write to PCI DATA: data = 0x%08llx\n",
		    (long long)idata);

		/*  A write of less than a register leaves the rest of it as it
		    is. (Zeroes don't change the status register.)  */
		reg = pci_data->cur_reg & (PCI_CFG_MEM_SIZE - 4);
		value = idata;
		if (len < 4) {
			int shift = 8 * (pci_data->cur_reg & 3);
			uint32_t mask = ((1U << (8 * len)) - 1) << shift;
			value = pci_cfg32(dev, reg);
			if (reg == PCI_COMMAND_STATUS_REG)
				value &= 0xffff;
			value = (value & ~mask) | ((idata << shift) & mask);
		}

		if (reg >= PCI_MAPREG_START && reg < PCI_MAPREG_END) {
			int bar = 1 << ((reg - PCI_MAPREG_START) / 4);
			if (value == 0xffffffff) {
				dev->bars_sizing |= bar;
				return;
			}
			dev->bars_sizing &= ~bar;
		}

		handled = pci_common_cfg_reg_write(dev, reg, value);
		if (dev->cfg_reg_write != NULL &&
		    dev->cfg_reg_write(dev, reg, value))
			handled = 1;

		if (reg == PCI_COMMAND_STATUS_REG ||
		    (reg >= PCI_MAPREG_START && reg < PCI_MAPREG_END))
			pci_update_windows(pci_data);

		if (!handled) {
			/*  Print a warning for unhandled writes:  */
			debugmsg(pci_subsys, "pci", VERBOSITY_WARNING,
			    "write to PCI DATA: data = 0x%08llx"
			    " (current value = 0x%08llx); NOT YET"
			    " SUPPORTED. bus %i, device %i, function %i (%s)"
			    " register 0x%02x\n", (long long)idata,
			    (long long)x, pci_data->cur_bus,
			    pci_data->cur_device, pci_data->cur_func,
			    dev->name, pci_data->cur_reg);
		}
		return;
	}

	/*  Register read:  */
	*data = x;

	debugmsg(pci_subsys, "pci", VERBOSITY_DEBUG,
	    "read from PCI DATA, bus %i, device %i, function %i (%s) register 0x%02x: (len=%i) 0x%08lx\n",
	    pci_data->cur_bus, pci_data->cur_device, pci_data->cur_func,
	    dev->name, pci_data->cur_reg, len, (long)*data);
}


/*
 *  bus_pci_cfg_read32():
 *
 *  A configuration register of another device, as the hardware sees it
 *  (e.g. a bridge's interrupt routing registers); 0xffffffff if there is
 *  no such device.
 */
uint32_t bus_pci_cfg_read32(struct pci_data *pci_data, int bus, int device,
	int function, int reg)
{
	struct pci_device *dev;

	for (dev = pci_data->first_device; dev != NULL; dev = dev->next)
		if (dev->bus == bus && dev->device == device &&
		    dev->function == function)
			break;

	if (dev == NULL)
		return 0xffffffff;

	return pci_cfg32(dev, reg & (PCI_CFG_MEM_SIZE - 4));
}


/*
 *  bus_pci_dma_translate(), bus_pci_set_dma_translate():
 *
 *  Bus master cycles: the host bridge maps PCI memory addresses to physical
 *  memory. Without a translation function, they are the same.
 */
int bus_pci_dma_translate(struct cpu *cpu, struct pci_data *pci_data,
	uint32_t busaddr, uint64_t *paddrp)
{
	if (pci_data->dma_translate == NULL) {
		*paddrp = busaddr;
		return 1;
	}

	return pci_data->dma_translate(cpu, pci_data->dma_translate_extra,
	    busaddr, paddrp);
}

void bus_pci_set_dma_translate(struct pci_data *pci_data,
	bus_pci_dma_translate_fn f, void *extra)
{
	pci_data->dma_translate = f;
	pci_data->dma_translate_extra = extra;
}


/*
 *  bus_pci_setaddr():
 *
 *  Sets the address in preparation for a PCI register transfer.
 */
void bus_pci_setaddr(struct cpu *cpu, struct pci_data *pci_data,
	int bus, int device, int function, int reg)
{
	if (cpu == NULL || pci_data == NULL) {
		fatal_error_cpu(cpu, SUBSYS_DEVICE, "bus_pci", "bus_pci_setaddr(): NULL ptr\n");
	}

	pci_data->cur_bus = bus;
	pci_data->cur_device = device;
	pci_data->cur_func = function;
	pci_data->cur_reg = reg;
}


/*
 *  bus_pci_add():
 *
 *  Add a PCI device to a bus_pci device.
 */
void bus_pci_add(struct machine *machine, struct pci_data *pci_data,
	struct memory *mem, int bus, int device, int function,
	const char *name)
{
	struct pci_device *pd;
	void (*init)(struct machine *, struct memory *, struct pci_device *);

	if (pci_data == NULL) {
		fatal_error(SUBSYS_DEVICE, "bus_pci", "bus_pci_add(): pci_data == NULL!\n");
	}

	/*  Find the PCI device:  */
	init = pci_lookup_initf(name);

	/*  Make sure this bus/device/function number isn't already in use:  */
	pd = pci_data->first_device;
	while (pd != NULL) {
		if (pd->bus == bus && pd->device == device &&
		    pd->function == function) {
			fatal_error(SUBSYS_DEVICE, "bus_pci", "bus_pci_add(): (bus %i, device %i, function"
			    " %i) already in use", bus, device, function);
		}
		pd = pd->next;
	}

	CHECK_ALLOCATION(pd = (struct pci_device *) malloc(sizeof(struct pci_device)));
	memset(pd, 0, sizeof(struct pci_device));

	/*  Add the new device first in the PCI bus' chain:  */
	pd->next = pci_data->first_device;
	pci_data->first_device = pd;

	CHECK_ALLOCATION(pd->name = strdup(name));
	pd->pcibus   = pci_data;
	pd->bus      = bus;
	pd->device   = device;
	pd->function = function;

	/*
	 *  Initialize with some default values:
	 *
	 *  TODO:  The command status register is best to set up per device.
	 *
	 *  The base addresses that a device doesn't declare with
	 *  PCI_SET_DATA_SIZE() are not there, and read as 0, also when they are
	 *  sized (PCI Local Bus Specification, revision 2.2, page 203). The
	 *  AlphaStation 200's ARC sizes all six, and gives up on a device with
	 *  some that it can't place.
	 */
	PCI_SET_DATA(PCI_COMMAND_STATUS_REG,
	    PCI_COMMAND_IO_ENABLE | PCI_COMMAND_MEM_ENABLE);

	if (init == NULL) {
		fatal_error(SUBSYS_DEVICE, "bus_pci", "No init function for PCI device \"%s\"?", name);
	}

	/*  Call the PCI device' init function:  */
	init(machine, mem, pd);
	pci_update_windows(pci_data);
}


/*
 *  allocate_device_space():
 *
 *  Used by glue code (see below) to allocate space for a PCI device.
 *
 *  The returned values in portp and memp are the actual (emulated) addresses
 *  that the device should use. (Normally only one of these is actually used.)
 *
 *  TODO: PCI irqs?
 */
static void allocate_device_space(struct pci_device *pd,
	uint64_t portsize, uint64_t memsize,
	uint64_t *portp, uint64_t *memp)
{
	uint64_t port, mem;

	/*  Calculate an aligned starting port:  */
	port = pd->pcibus->cur_pci_portbase;
	if (portsize != 0) {
		port = ((port - 1) | (portsize - 1)) + 1;
		pd->pcibus->cur_pci_portbase = port;
		PCI_SET_DATA(PCI_MAPREG_START + pd->cur_mapreg_offset,
		    port | PCI_MAPREG_TYPE_IO);
		PCI_SET_DATA_SIZE(PCI_MAPREG_START + pd->cur_mapreg_offset,
		    ~(portsize - 1) | PCI_MAPREG_TYPE_IO);
		pd->cur_mapreg_offset += sizeof(uint32_t);
	}

	/*  Calculate an aligned starting memory location:  */
	mem = pd->pcibus->cur_pci_membase;
	if (memsize != 0) {
		mem = ((mem - 1) | (memsize - 1)) + 1;
		pd->pcibus->cur_pci_membase = mem;
		PCI_SET_DATA(PCI_MAPREG_START + pd->cur_mapreg_offset, mem);
		PCI_SET_DATA_SIZE(PCI_MAPREG_START + pd->cur_mapreg_offset,
		    ~(memsize - 1));
		pd->cur_mapreg_offset += sizeof(uint32_t);
	}

	*portp = port + pd->pcibus->pci_actual_io_offset;
	*memp  = mem  + pd->pcibus->pci_actual_mem_offset;

	if (pci_subsys < 0)
		pci_subsys = debugmsg_register_subsystem("pci");

	if (portsize != 0 && memsize != 0) {
		debugmsg(pci_subsys, "pci", VERBOSITY_INFO,
		    "device '%s' at port 0x%llx-0x%llx mem 0x%llx-0x%llx\n",
		    pd->name,
		    (long long)pd->pcibus->cur_pci_portbase,
		    (long long)(pd->pcibus->cur_pci_portbase + portsize - 1),
		    (long long)pd->pcibus->cur_pci_membase,
		    (long long)(pd->pcibus->cur_pci_membase + memsize - 1));
	} else if (portsize != 0) {
		debugmsg(pci_subsys, "pci", VERBOSITY_INFO,
		    "device '%s' at port 0x%llx-0x%llx\n",
		    pd->name,
		    (long long)pd->pcibus->cur_pci_portbase,
		    (long long)(pd->pcibus->cur_pci_portbase + portsize - 1));
	} else if (memsize != 0) {
		debugmsg(pci_subsys, "pci", VERBOSITY_INFO,
		    "device '%s' at mem 0x%llx-0x%llx\n",
		    pd->name,
		    (long long)pd->pcibus->cur_pci_membase,
		    (long long)(pd->pcibus->cur_pci_membase + memsize - 1));
	}

	pd->pcibus->cur_pci_portbase += portsize;
	pd->pcibus->cur_pci_membase += memsize;
}


/*
 *  bus_pci_init():
 *
 *  This doesn't register a device, but instead returns a pointer to a struct
 *  which should be passed to other bus_pci functions when accessing the bus.
 *
 *  irq_path is the interrupt path to the PCI controller.
 *
 *  pci_portbase, pci_membase, and pci_irqbase are the port, memory, and
 *  interrupt bases for PCI devices (as found in the configuration registers).
 *
 *  pci_actual_io_offset and pci_actual_mem_offset are the offset from
 *  the values in the configuration registers to the actual (emulated) device.
 *
 *  isa_portbase, isa_membase, and isa_irqbase are the port, memory, and
 *  interrupt bases for legacy ISA devices.
 */
struct pci_data *bus_pci_init(struct machine *machine, const char *irq_path,
	uint64_t pci_actual_io_offset, uint64_t pci_actual_mem_offset,
	uint64_t pci_portbase, uint64_t pci_membase, const char *pci_irqbase,
	uint64_t isa_portbase, uint64_t isa_membase, const char *isa_irqbase)
{
	struct pci_data *d;

	CHECK_ALLOCATION(d = (struct pci_data *) malloc(sizeof(struct pci_data)));
	memset(d, 0, sizeof(struct pci_data));

	if (pci_subsys < 0)
		pci_subsys = debugmsg_register_subsystem("pci");

	d->machine = machine;

	CHECK_ALLOCATION(d->irq_path     = strdup(irq_path));
	CHECK_ALLOCATION(d->irq_path_isa = strdup(isa_irqbase));
	CHECK_ALLOCATION(d->irq_path_pci = strdup(pci_irqbase));

	d->pci_actual_io_offset  = pci_actual_io_offset;
	d->pci_actual_mem_offset = pci_actual_mem_offset;
	d->pci_portbase          = pci_portbase;
	d->pci_membase           = pci_membase;
	d->isa_portbase          = isa_portbase;
	d->isa_membase           = isa_membase;

	d->cur_pci_portbase = d->pci_portbase;
	d->cur_pci_membase  = d->pci_membase;

	/*  Assume that the first 64KB could be used by legacy ISA devices:  */
	if (d->isa_portbase != 0 || d->isa_membase != 0) {
		d->cur_pci_portbase += 0x10000;
		d->cur_pci_membase  += 0x10000;
	}

	return d;
}



/******************************************************************************
 *                                                                            *
 *  The following is glue code for PCI controllers and devices. The glue      *
 *  code does the minimal stuff necessary to get an emulated OS to detect     *
 *  the device (i.e. set up PCI configuration registers), and then if         *
 *  necessary adds a "normal" device.                                         *
 *                                                                            *
 ******************************************************************************/



/*
 *  Integraphics Systems "igsfb" Framebuffer (graphics) card, used in at
 *  least the NetWinder.
 */

#define	PCI_VENDOR_INTEGRAPHICS		0x10ea

PCIINIT(igsfb)
{
	char tmpstr[2000];

	PCI_SET_DATA(PCI_ID_REG,
	    PCI_ID_CODE(PCI_VENDOR_INTEGRAPHICS, 0x2010));

	PCI_SET_DATA(PCI_CLASS_REG,
	    PCI_CLASS_CODE(PCI_CLASS_DISPLAY,
	    PCI_SUBCLASS_DISPLAY_VGA, 0) + 0x01);

	/*  TODO  */
	PCI_SET_DATA(PCI_MAPREG_START, 0x08000000);
	/*  XXX guess: 16 MB, the smallest size with the registers, which are at
	    8 MB (IGS_MEM_MMIO_SELECT).  */
	PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xff000000);

	snprintf(tmpstr, sizeof(tmpstr), "igsfb addr=0x%llx",
	    (long long)(pd->pcibus->isa_membase + 0x08000000));
	device_add(machine, tmpstr);
	pci_add_window(pd, 0, PCI_COMMAND_MEM_ENABLE, 0x400000,
	    pd->pcibus->isa_membase + 0x08400000);
	pci_add_window(pd, 0, PCI_COMMAND_MEM_ENABLE, IGS_MEM_MMIO_SELECT,
	    pd->pcibus->isa_membase + 0x08000000 + IGS_MEM_MMIO_SELECT);
}



/*
 *  S3 ViRGE graphics.
 *
 *  TODO: Only emulates a standard VGA card, so far.
 */

#define PCI_VENDOR_S3			0x5333
#define PCI_PRODUCT_S3_VIRGE		0x5631
#define	PCI_PRODUCT_S3_VIRGE_DX		0x8a01

PCIINIT(s3_virge)
{
	PCI_SET_DATA(PCI_ID_REG,
	    PCI_ID_CODE(PCI_VENDOR_S3, PCI_PRODUCT_S3_VIRGE_DX));

	PCI_SET_DATA(PCI_CLASS_REG,
	    PCI_CLASS_CODE(PCI_CLASS_DISPLAY,
	    PCI_SUBCLASS_DISPLAY_VGA, 0) + 0x01);

	dev_vga_init(machine, mem, pd->pcibus->isa_membase + 0xa0000,
	    pd->pcibus->isa_portbase + 0x3c0, machine->machine_name);

	/*  The registers, graphics memory, and text memory:  */
	pci_add_fixed_window(pd, PCI_COMMAND_IO_ENABLE,
	    pd->pcibus->isa_portbase + 0x3c0);
	pci_add_fixed_window(pd, PCI_COMMAND_MEM_ENABLE,
	    pd->pcibus->isa_membase + 0xa0000);
	pci_add_fixed_window(pd, PCI_COMMAND_MEM_ENABLE,
	    pd->pcibus->isa_membase + 0xb8000);
}



/*
 *  add_legacy_ide():
 *
 *  Adds the primary (0) or secondary (1) channel of an IDE controller in legacy
 *  mode, if there is a disk on it: 8 ports at 0x1f0 or 0x170, and the alternate
 *  status register at 0x3f6 or 0x376.
 */
static void add_legacy_ide(struct machine *machine, struct pci_device *pd,
	int channel, const char *irq_path)
{
	char tmpstr[2000];
	uint64_t addr = pd->pcibus->isa_portbase + (channel? 0x170 : 0x1f0);

	if (!diskimage_exist(machine, 2 * channel, DISKIMAGE_IDE) &&
	    !diskimage_exist(machine, 2 * channel + 1, DISKIMAGE_IDE))
		return;

	snprintf(tmpstr, sizeof(tmpstr), "wdc addr=0x%llx irq=%s.%i",
	    (long long) addr, irq_path, 14 + channel);
	device_add(machine, tmpstr);
	pci_add_fixed_window(pd, PCI_COMMAND_IO_ENABLE, addr);
	pci_add_fixed_window(pd, PCI_COMMAND_IO_ENABLE, addr + 0x206);
}

static void add_legacy_isa_ide(struct machine *machine, struct pci_device *pd)
{
	char irqstr[1000];

	snprintf(irqstr, sizeof(irqstr), "%s.isa", pd->pcibus->irq_path_isa);
	add_legacy_ide(machine, pd, 0, irqstr);
	add_legacy_ide(machine, pd, 1, irqstr);
}



/*
 *  Acer Labs M5229 PCI-IDE (UDMA) controller.
 *  Acer Labs M1543 PCI->ISA bridge.
 */

#define PCI_VENDOR_ALI			0x10b9
#define PCI_PRODUCT_ALI_M1543		0x1533	/*  NOTE: not 1543  */
#define	PCI_PRODUCT_ALI_M5229		0x5229

PCIINIT(ali_m1543)
{
	PCI_SET_DATA(PCI_ID_REG,
	    PCI_ID_CODE(PCI_VENDOR_ALI, PCI_PRODUCT_ALI_M1543));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0xc3);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	/*  Linux uses these to detect which IRQ the IDE controller uses:  */
	PCI_SET_DATA(0x44, 0x0000000e);
	PCI_SET_DATA(0x58, 0x00000003);

	switch (machine->machine_type) {
	case MACHINE_CATS:
		bus_isa_init(machine, pd->pcibus->irq_path_isa,
		    BUS_ISA_PCKBC_FORCE_USE | BUS_ISA_PCKBC_NONPCSTYLE,
		    0x7c000000, 0x80000000);
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "ali_m1543 init: unimplemented machine type\n");
	}
}

PCIINIT(ali_m5229)
{
	char irqstr[1000];

	PCI_SET_DATA(PCI_ID_REG,
	    PCI_ID_CODE(PCI_VENDOR_ALI, PCI_PRODUCT_ALI_M5229));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_IDE, 0x60) + 0xc1);

	switch (machine->machine_type) {
	case MACHINE_CATS:
		/*  CATS ISA interrupts are at footbridge irq 10:  */
		snprintf(irqstr, sizeof(irqstr), "%s.10.isa",
		    pd->pcibus->irq_path);
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "ali_m5229 init: unimplemented machine type\n");
	}

	add_legacy_ide(machine, pd, 0, irqstr);

	/*  The secondary channel is disabled. TODO: fix this.  */
}



/*
 *  Adaptec AHC SCSI controller, with values as they are in my SGI O2.
 */

#define PCI_VENDOR_ADP			0x9004          /* Adaptec */
#define PCI_PRODUCT_ADP_AIC7880		0x8078          /* AIC7880 */

PCIINIT(ahc)
{
	char tmpstr[200];

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_ADP,
	    PCI_PRODUCT_ADP_AIC7880));

	PCI_SET_DATA(PCI_COMMAND_STATUS_REG, 0x02800046);

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_SCSI, 0) + 0x01);

	PCI_SET_DATA(PCI_BHLC_REG, 0x00001020);

	PCI_SET_DATA(PCI_MAPREG_START + 0x00, 0xffffff01);
	PCI_SET_DATA(PCI_MAPREG_START + 0x04, 0x80001000);
	PCI_SET_DATA(PCI_MAPREG_START + 0x08, 0x00000000);
	PCI_SET_DATA(PCI_MAPREG_START + 0x0c, 0x00000000);
	PCI_SET_DATA(PCI_MAPREG_START + 0x10, 0x00000000);
	PCI_SET_DATA(PCI_MAPREG_START + 0x14, 0x00000000);
	PCI_SET_DATA(PCI_MAPREG_START + 0x18, 0x00000000);

	PCI_SET_DATA(PCI_MAPREG_START + 0x1c, 0x00000000);

	/*  256 bytes of I/O and 4 KB of memory:  */
	PCI_SET_DATA_SIZE(PCI_MAPREG_START + 0x00, 0xffffff01);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START + 0x04, 0xfffff000);

	PCI_SET_DATA(0x30, 0x80010000);
	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x08080100);	/*  interrupt pin  */

	PCI_SET_DATA(0x40, 0x00000180);
	PCI_SET_DATA(0x40, 0x00000180);


	/*
	 *  The registers are at the I/O base address, once that is set. (The
	 *  first address here is temporary.)
	 *
	 *  TODO: They are also at the memory base address.
	 */
	snprintf(tmpstr, sizeof(tmpstr), "ahc addr=0x%llx",
	    (long long)pd->pcibus->pci_actual_io_offset);
	device_add(machine, tmpstr);
	pci_add_window(pd, 0, PCI_COMMAND_IO_ENABLE, 0,
	    pd->pcibus->pci_actual_io_offset);
}



/*
 *  Galileo Technology GT-64xxx PCI controller.
 *
 *	GT-64011	Used in Cobalt machines.
 *	GT-64120	Used in evbmips machines (Malta).
 *
 *  NOTE: This works in the opposite way compared to other devices; the PCI
 *  device is added from the normal device instead of the other way around.
 */

#define PCI_VENDOR_GALILEO           0x11ab    /* Galileo Technology */
#define PCI_PRODUCT_GALILEO_GT64011  0x4146    /* GT-64011 System Controller */
#define	PCI_PRODUCT_GALILEO_GT64120  0x4620    /* GT-64120 */
#define	PCI_PRODUCT_GALILEO_GT64260  0x6430    /* GT-64260 */

PCIINIT(gt64011)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_GALILEO,
	    PCI_PRODUCT_GALILEO_GT64011));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0x01);	/*  Revision 1  */
}

PCIINIT(gt64120)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_GALILEO,
	    PCI_PRODUCT_GALILEO_GT64120));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0x02);	/*  Revision 2?  */

	switch (machine->machine_type) {
	case MACHINE_EVBMIPS:
		PCI_SET_DATA(PCI_MAPREG_START + 0x10, 0x1be00000);
		/*  XXX guess: 4 KB, the size of the internal registers.  */
		PCI_SET_DATA_SIZE(PCI_MAPREG_START + 0x10, 0xfffff000);
		break;
	}
}

PCIINIT(gt64260)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_GALILEO,
	    PCI_PRODUCT_GALILEO_GT64260));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0x01);	/*  Revision 1?  */
}



/*
 *  AMD PCnet Ethernet card.
 *
 *  "Am79c970A PCnet-PCI II rev 0" or similar.
 */

#define	PCI_VENDOR_AMD			0x1022	/* Advanced Micro Devices */
#define	PCI_PRODUCT_AMD_PCNET_PCI	0x2000	/* PCnet-PCI Ethernet */

PCIINIT(pcn)
{
	int irq;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_AMD,
	    PCI_PRODUCT_AMD_PCNET_PCI));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_NETWORK,
	    PCI_SUBCLASS_NETWORK_ETHERNET, 0) + 0x00);	/*  Revision 0  */

	switch (machine->machine_type) {

	case MACHINE_EVBMIPS:
		irq = (1 << 8) + 10;	/*  TODO  */
		break;

	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "pcn in non-implemented machine type %i",
		    machine->machine_type);
		return;
	}

	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x01100000 | irq);

	/*
	 *  TODO: Add the pcn device here. The pcn device will need to work as
	 *  a wrapper for dev_le + all the DMA magic and whatever is required.
	 *  It's too much to implement right now.
	 */
}



/*
 *  Intel 31244   Serial ATA Controller
 *  Intel 82371SB PIIX3 PCI-ISA bridge
 *  Intel 82371AB PIIX4 PCI-ISA bridge
 *  Intel 82371SB IDE controller
 *  Intel 82371AB IDE controller
 *  Intel 82378ZB System I/O controller.
 */

#define	PCI_VENDOR_INTEL		0x8086
#define	PCI_PRODUCT_INTEL_31244		0x3200
#define	PCI_PRODUCT_INTEL_82371SB_ISA	0x7000
#define	PCI_PRODUCT_INTEL_82371SB_IDE	0x7010
#define	PCI_PRODUCT_INTEL_82371AB_ISA	0x7110
#define	PCI_PRODUCT_INTEL_82371AB_IDE	0x7111
#define	PCI_PRODUCT_INTEL_SIO		0x0484

PCIINIT(i31244)
{
	uint64_t port, memaddr;
	int irq = 0;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_31244));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_IDE, 0x33) + 0x00);

	switch (machine->machine_type) {
	case MACHINE_IQ80321:
		/*  S-PCI-X slot uses PCI IRQ A, int 29  */
		irq = (1 << 8) + 29;
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "i31244 in non-implemented machine type %i",
		    machine->machine_type);
	}

	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x01100000 | irq);

	/*  The primary channel's command and control blocks, as in all IDE
	    controllers in native mode:  */
	allocate_device_space(pd, 8, 0, &port, &memaddr);
	allocate_device_space(pd, 4, 0, &port, &memaddr);

	/*  PCI IDE using dev_wdc:  */
	if (diskimage_exist(machine, 0, DISKIMAGE_IDE) ||
	    diskimage_exist(machine, 1, DISKIMAGE_IDE)) {
		char tmpstr[2000];
		snprintf(tmpstr, sizeof(tmpstr), "wdc addr=0x%llx irq=%s.%i",
		    (long long)(pd->pcibus->pci_actual_io_offset + 0),
		    pd->pcibus->irq_path_pci, irq & 255);
		device_add(machine, tmpstr);

		/*  The alternate status register (at 0x402 for this machine
		    in dev_wdc.c) is in byte 2 of the control block:  */
		pci_add_window(pd, 0, PCI_COMMAND_IO_ENABLE, 0,
		    pd->pcibus->pci_actual_io_offset + 0);
		pci_add_window(pd, 1, PCI_COMMAND_IO_ENABLE, 2,
		    pd->pcibus->pci_actual_io_offset + 0x402);
	}
}

PCIINIT(piix3_isa)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_82371SB_ISA));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x01);	/*  Rev 1  */

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));
}

PCIINIT(piix4_isa)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_82371AB_ISA));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x01);	/*  Rev 1  */

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));
}

/*
 *  Symbios (NCR) 53C810 PCI SCSI I/O processor, as on the AlphaStation 200
 *  system board (src/devices/dev_sym53c810.c). The operating registers are
 *  mirrored at 80h..FFh in configuration space (as on the real chip); here
 *  they are kept as written, which is enough for the Avanti DROM's scratch
 *  register test (SCRATCHB, DCh).
 */
#define	PCI_VENDOR_SYMBIOS		0x1000
#define	PCI_PRODUCT_SYMBIOS_810		0x0001

static int sym53c810_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	uint32_t cmd, io, mem;
	uint64_t io_base;

	if (!pci_common_reg(reg))
		PCI_SET_DATA(reg, value);

	cmd = pci_cfg32(pd, PCI_COMMAND_STATUS_REG);
	io = pci_cfg32(pd, PCI_MAPREG_START) & ~0xffU;
	mem = pci_cfg32(pd, PCI_MAPREG_START + 4) & ~0xffU;
	io_base = pd->pcibus->pci_actual_io_offset + io;
	if (pd->pcibus->isa_portbase == RS6000_860_ISA_PORTBASE &&
	    io < 0x10000U)
		io_base = RS6000_860_ISA_PORTBASE + io;
	if (pd->extra != NULL)
		dev_sym53c810_set_bars((struct sym53c810_data *) pd->extra,
		    io_base,
		    (cmd & PCI_COMMAND_IO_ENABLE) && io != 0, io,
		    pd->pcibus->pci_actual_mem_offset + mem,
		    (cmd & PCI_COMMAND_MEM_ENABLE) && mem != 0, mem);

	return 1;
}

PCIINIT(sym53c810)
{
	char irqstr[300];

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_SYMBIOS,
	    PCI_PRODUCT_SYMBIOS_810));

	/*  SCSI storage controller, revision 2:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_SCSI, 0) + 0x02);

	PCI_SET_DATA(PCI_MAPREG_START, PCI_MAPREG_TYPE_IO);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xffffff01);
	PCI_SET_DATA(PCI_MAPREG_START + 4, 0);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START + 4, 0xffffff00);

	/*  Interrupt pin A:  */
	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x00000100);

	switch (machine->machine_type) {
	case MACHINE_AVANTI:
		/*  Through the SIO's PIRQ3 (see dev_avanti.c).  */
		snprintf(irqstr, sizeof(irqstr), "%s.pirq.3",
		    pd->pcibus->irq_path_pci);
		break;
	case MACHINE_PREP:
		snprintf(irqstr, sizeof(irqstr), "%s.isa.13",
		    pd->pcibus->irq_path_isa);
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "sym53c810 for this machine has not been "
		    "implemented yet\n");
	}

	pd->extra = dev_sym53c810_init(machine, mem, pd->pcibus, irqstr);
	pd->cfg_reg_write = sym53c810_cfg_reg_write;
}

/*  The SIO's configuration registers are kept as written (the PIRQ route
    control registers, ISA clock divisor, utility bus chip selects, ...).  */
static int i82378zb_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	if (!pci_common_reg(reg))
		PCI_SET_DATA(reg, value);
	return 1;
}

PCIINIT(i82378zb)
{
	pd->cfg_reg_write = i82378zb_cfg_reg_write;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_SIO));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x43);

	/*
	 *  The real 82378ZB predates PCI class codes: its class code reads
	 *  as 000000h. The AlphaStation 200's console reads the revision ID
	 *  with a byte read (which returns the whole longword) and compares
	 *  it with 88h; with a class code there, it leaves its direct mapped
	 *  DMA window at PCI address 0 instead of 1 GB, and Tru64 panics.
	 */
	if (machine->machine_type == MACHINE_AVANTI)
		PCI_SET_DATA(PCI_CLASS_REG, 0x43);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	PCI_SET_DATA(0x40, 0x20);

	/*  PIRQ[0]=10 PIRQ[1]=11 PIRQ[2]=14 PIRQ[3]=15  */
	PCI_SET_DATA(0x60, 0x0f0e0b0a);
}

/*  The other registers (e.g. IDETIM) are kept as written.  */
static int piix_ide_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	if (!pci_common_reg(reg))
		PCI_SET_DATA(reg, value);

	return 0;
}

PCIINIT(piix3_ide)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_82371SB_IDE));

	/*  Possibly not correct:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_IDE, 0x00) + 0x00);

	/*  PIIX_IDETIM (see NetBSD's pciide_piix_reg.h)  */
	/*  channel 0 and 1 enabled as IDE  */
	PCI_SET_DATA(0x40, 0x80008000);

	add_legacy_isa_ide(machine, pd);

	pd->cfg_reg_write = piix_ide_cfg_reg_write;
}

PCIINIT(piix4_ide)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_82371AB_IDE));

	/*  Possibly not correct:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_IDE, 0x80) + 0x01);

	/*  PIIX_BMIBA (see NetBSD's pciide_piix_reg.h)  */
	/*  2009-05-18: Needs to have the lowest bit set, or Linux/Malta
	    crashes. 16 bytes of I/O; bits 31..16 are always 0 (Intel
	    82371AB datasheet, 290562-001, page 92).  */
	PCI_SET_DATA(0x20, 1);
	PCI_SET_DATA_SIZE(0x20, 0x0000fff1);

	/*  PIIX_IDETIM (see NetBSD's pciide_piix_reg.h)  */
	/*  channel 0 and 1 enabled as IDE  */
	PCI_SET_DATA(0x40, 0x80008000);

	add_legacy_isa_ide(machine, pd);

	pd->cfg_reg_write = piix_ide_cfg_reg_write;
}



/*
 *  IBM ISA bridge (used by at least one PReP machine).
 */

#define	PCI_VENDOR_IBM			0x1014
#define	PCI_PRODUCT_IBM_ISABRIDGE	0x000a

static int ibm_isa_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	if (!pci_common_reg(reg))
		PCI_SET_DATA(reg, value);
	return 1;
}

PCIINIT(ibm_isa)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_IBM,
	    PCI_PRODUCT_IBM_ISABRIDGE));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x02);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	if (machine->machine_subtype == MACHINE_PREP_IBM860 ||
	    machine->machine_subtype == MACHINE_PREP_IBM850)
		pd->cfg_reg_write = ibm_isa_cfg_reg_write;
}



/*
 *  Heuricon PCI host bridge for PM/PPC.
 */

#define	PCI_VENDOR_HEURICON		0x1223
#define	PCI_PRODUCT_HEURICON_PMPPC	0x000e

PCIINIT(heuricon_pmppc)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_HEURICON,
	    PCI_PRODUCT_HEURICON_PMPPC));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0x00);   /*  Revision?  */

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));
}



/*
 *  VIATECH VT82C586 devices:
 *
 *	vt82c586_isa	PCI->ISA bridge
 *	vt82c586_ide	IDE controller
 *
 *  TODO:  This more or less just a dummy device, so far.
 */

#define PCI_VENDOR_VIATECH                0x1106  /* VIA Technologies */
#define PCI_PRODUCT_VIATECH_VT82C586_IDE  0x1571  /* VT82C586 (Apollo VP)
					             IDE Controller */
#define PCI_PRODUCT_VIATECH_VT82C586_ISA  0x0586  /* VT82C586 (Apollo VP)
						     PCI-ISA Bridge */

PCIINIT(vt82c586_isa)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_VIATECH,
	    PCI_PRODUCT_VIATECH_VT82C586_ISA));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x39);   /*  Revision 37 or 39  */

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	/*
	 *  NetBSD/cobalt specific: bits 7..4 are the "model id". See
	 *  netbsd/usr/src/sys/arch/cobalt/cobalt/machdep.c read_board_id()
	 *  for details.
	 */
	if (machine->machine_type == MACHINE_COBALT) {
#define	COBALT_PCIB_BOARD_ID_REG	0x94
#define	COBALT_QUBE2_ID			5
		PCI_SET_DATA(COBALT_PCIB_BOARD_ID_REG, COBALT_QUBE2_ID << 4);
	}
}

PCIINIT(vt82c586_ide)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_VIATECH,
	    PCI_PRODUCT_VIATECH_VT82C586_IDE));

	/*  Possibly not correct:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_IDE, 0x00) + 0x01);

	/*  APO_IDECONF  */
	/*  channel 0 and 1 enabled  */
	PCI_SET_DATA(0x40, 0x00000003);

	add_legacy_isa_ide(machine, pd);
}



/*
 *  Symphony Labs 83C553 PCI->ISA bridge.
 *  Symphony Labs 82C105 PCIIDE controller.
 */

#define PCI_VENDOR_SYMPHONY		0x10ad
#define PCI_PRODUCT_SYMPHONY_83C553	0x0565
#define	PCI_PRODUCT_SYMPHONY_82C105	0x0105

PCIINIT(symphony_83c553)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_SYMPHONY,
	    PCI_PRODUCT_SYMPHONY_83C553));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x10);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	switch (machine->machine_type) {
	case MACHINE_NETWINDER:
		bus_isa_init(machine, pd->pcibus->irq_path_isa,
		    0, 0x7c000000, 0x80000000);
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "symphony_83c553 init: unimplemented machine type\n");
	}
}

PCIINIT(symphony_82c105)
{
	int i;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_SYMPHONY,
	    PCI_PRODUCT_SYMPHONY_82C105));

	/*  Possibly not correct:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_MASS_STORAGE,
	    PCI_SUBCLASS_MASS_STORAGE_IDE, 0x00) + 0x05);

	/*  TODO: Interrupt line:  */
	/*  PCI_SET_DATA(PCI_INTERRUPT_REG, 0x28140000);  */

	/*  APO_IDECONF  */
	/*  channel 0 and 1 enabled  */
	PCI_SET_DATA(0x40, 0x00000003);

	/*  The base addresses, which aren't used in legacy mode: two channels
	    with 8 bytes and 4 bytes, and the bus master registers (NetBSD's
	    sys/arch/netwinder/pci/pci_machdep.c sets them).  */
	for (i = 0; i < 5; i++) {
		PCI_SET_DATA(PCI_MAPREG_START + 4 * i, PCI_MAPREG_TYPE_IO);
		PCI_SET_DATA_SIZE(PCI_MAPREG_START + 4 * i,
		    i == 4? 0xfffffff1 : i & 1? 0xfffffffd : 0xfffffff9);
	}

	add_legacy_isa_ide(machine, pd);
}



/*
 *  Realtek 8139C+ PCI ethernet.
 */

#define PCI_VENDOR_REALTEK		0x10ec
#define	PCI_PRODUCT_REALTEK_RT8139	0x8139

PCIINIT(rtl8139c)
{
	uint64_t port, memaddr;
	int pci_int_line = 0x101, irq = 0;
	char irqstr[1000];
	char tmpstr[2000];

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_REALTEK,
	    PCI_PRODUCT_REALTEK_RT8139));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_NETWORK,
	    PCI_SUBCLASS_NETWORK_ETHERNET, 0x00) + 0x20);

	switch (machine->machine_type) {
	case MACHINE_LANDISK:
		irq = 5;
		pci_int_line = 0x105;
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "rtl8139c for this machine has not been "
		    "implemented yet\n");
	}

	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x28140000 | pci_int_line);

	allocate_device_space(pd, 0x100, 0, &port, &memaddr);

	snprintf(irqstr, sizeof(irqstr), "%s.%i",
	    pd->pcibus->irq_path_pci, irq);

	snprintf(tmpstr, sizeof(tmpstr), "rtl8139c addr=0x%llx "
	    "irq=%s pci_little_endian=1", (long long)port, irqstr);

	device_add(machine, tmpstr);
	pci_add_window(pd, 0, PCI_COMMAND_IO_ENABLE, 0, port);
}



/*
 *  DEC 21143 ("Tulip") PCI ethernet.
 */

#define PCI_VENDOR_DEC          0x1011 /* Digital Equipment */
#define PCI_PRODUCT_DEC_21142   0x0019 /* DECchip 21142/21143 10/100 Ethernet */

/*
 *  The AlphaStation 200's PIRQ for pin A of a device: the 21040 (device
 *  11) has PIRQ0, slot 1 (device 12) PIRQ1, and slot 2 (device 13) PIRQ2
 *  (EK-PCDSA-TI, table 6-3).
 */
static int avanti_pirq_pin_a(struct pci_device *pd)
{
	return pd->device == 12? 1 : pd->device == 13? 2 : 0;
}

/*  Maps the CSRs where the BARs and the command register say:  */
static void dec21143_update_bars(struct pci_device *pd)
{
	uint32_t cmd, io, mem;
	int zero_valid = pd->bar_zero_valid;

	cmd = pci_cfg32(pd, PCI_COMMAND_STATUS_REG);
	io = pci_cfg32(pd, PCI_MAPREG_START) & ~0x7f;
	mem = pci_cfg32(pd, PCI_MAPREG_START + 4) & ~0x7f;
	if (pd->extra != NULL)
		dev_dec21143_set_bars((struct dec21143_data *) pd->extra,
		    pd->pcibus->pci_actual_io_offset + io,
		    (cmd & PCI_COMMAND_IO_ENABLE) && (io != 0 || zero_valid),
		    pd->pcibus->pci_actual_mem_offset + mem,
		    (cmd & PCI_COMMAND_MEM_ENABLE) && (mem != 0 || zero_valid));
}

/*  With BARs as the firmware or the OS sets them (the AlphaStation 200's
    DE500-BA, and PReP):  */
static int dec21143_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	if (!pci_common_reg(reg) && reg != PCI_SUBSYS_ID_REG)
		PCI_SET_DATA(reg, value);

	dec21143_update_bars(pd);

	return 1;
}

/*
 *  DEC 21040 ("Tulip") PCI Ethernet, as on the AlphaStation 200's riser
 *  card (device 11, PIRQ0, as in its technical information, EK-PCDSA-TI),
 *  in dev_dec21143.c.
 */
#define	PCI_PRODUCT_DEC_21040	0x0002

PCIINIT(dec21040)
{
	char irqstr[300];

	if (machine->machine_type != MACHINE_AVANTI) {
		fatal_error(SUBSYS_DEVICE, "bus_pci", "dec21040 for this machine has not been implemented\n");
	}

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_DEC,
	    PCI_PRODUCT_DEC_21040));
	PCI_SET_DATA(PCI_COMMAND_STATUS_REG, 0x02800000);
	/*  Ethernet, pass 2.4:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_NETWORK,
	    PCI_SUBCLASS_NETWORK_ETHERNET, 0) | 0x24);
	PCI_SET_DATA(PCI_BHLC_REG, 0);
	PCI_SET_DATA(PCI_MAPREG_START, PCI_MAPREG_TYPE_IO);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xffffff81);
	PCI_SET_DATA(PCI_MAPREG_START + 4, 0);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START + 4, 0xffffff80);
	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x28140100);
	snprintf(irqstr, sizeof(irqstr), "%s.pirq.0", pd->pcibus->irq_path_pci);
	pd->extra = dev_dec21143_pci_init(machine, mem, pd->pcibus, irqstr,
	    DEC21143_CHIP_21040);
	pd->cfg_reg_write = dec21143_cfg_reg_write;
}

PCIINIT(dec21143)
{
	uint64_t port, memaddr;
	int pci_int_line = 0x101, irq = 0;
	char irqstr[1000];
	char tmpstr[2000];

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_DEC,
	    PCI_PRODUCT_DEC_21142));

	PCI_SET_DATA(PCI_COMMAND_STATUS_REG, 0x02000017);

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_NETWORK,
	    PCI_SUBCLASS_NETWORK_ETHERNET, 0x00) + 0x41);

	PCI_SET_DATA(PCI_BHLC_REG, PCI_BHLC_CODE(0,0,0, 0x40,0));

	if (machine->machine_type == MACHINE_AVANTI) {
		/*  A DE500-BA in a slot (not there by default):  */
		PCI_SET_DATA(PCI_COMMAND_STATUS_REG, 0x02800000);
		PCI_SET_DATA(PCI_BHLC_REG, 0);
		PCI_SET_DATA(PCI_MAPREG_START, PCI_MAPREG_TYPE_IO);
		PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xffffff81);
		PCI_SET_DATA(PCI_MAPREG_START + 4, 0);
		PCI_SET_DATA_SIZE(PCI_MAPREG_START + 4, 0xffffff80);
		PCI_SET_DATA(PCI_SUBSYS_ID_REG,
		    (DEC21143_DE500_SUBSYS_ID << 16) | PCI_VENDOR_DEC);
		PCI_SET_DATA(PCI_INTERRUPT_REG, 0x28140100);
		snprintf(irqstr, sizeof(irqstr), "%s.pirq.%i",
		    pd->pcibus->irq_path_pci, avanti_pirq_pin_a(pd));
		pd->extra = dev_dec21143_pci_init(machine, mem, pd->pcibus,
		    irqstr, DEC21143_CHIP_DE500);
		pd->cfg_reg_write = dec21143_cfg_reg_write;
		return;
	}

	if (machine->machine_type == MACHINE_PREP) {
		/*  NetBSD/prep sets the base addresses itself, the memory one
		    to 0:  */
		pd->bar_zero_valid = 1;
		allocate_device_space(pd, 0x80, 0x80, &port, &memaddr);
		/*  IRQ 15 for PCI device 13, as in NetBSD 2.1's
		    pci_intr_fixup_ibm_6050():  */
		PCI_SET_DATA(PCI_INTERRUPT_REG, 0x2814020f);
		snprintf(irqstr, sizeof(irqstr), "%s.isa.15",
		    pd->pcibus->irq_path_isa);
		pd->extra = dev_dec21143_pci_init(machine, mem, pd->pcibus,
		    irqstr, 0);
		pd->cfg_reg_write = dec21143_cfg_reg_write;
		dec21143_update_bars(pd);
		return;
	}

	switch (machine->machine_type) {
	case MACHINE_CATS:
		/*  CATS int 18 = PCI.  */
		irq = 18;
		pci_int_line = 0x101;
		break;
	case MACHINE_COBALT:
		/*  On Cobalt, IRQ 7 = PCI.  */
		irq = 8 + 7;
		pci_int_line = 0x407;
		break;
	case MACHINE_MVMEPPC:
		/*  TODO  */
		irq = 10;
		pci_int_line = 0x40a;
		break;
	case MACHINE_PMPPC:
		/*  TODO, not working yet  */
		irq = 31 - CPC_IB_EXT1;
		pci_int_line = 0x101;
		break;
	case MACHINE_MACPPC:
		/*  TODO, not working yet  */
		irq = 25;
		pci_int_line = 0x101;
		break;
	}

	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x28140000 | pci_int_line);

	allocate_device_space(pd, 0x80, 0x80, &port, &memaddr);

	snprintf(irqstr, sizeof(irqstr), "%s.%i", pd->pcibus->irq_path_pci, irq);
	if (machine->machine_type == MACHINE_MVMEPPC)
		snprintf(irqstr, sizeof(irqstr), "%s.isa.%i",
		    pd->pcibus->irq_path_isa, irq);

	snprintf(tmpstr, sizeof(tmpstr), "dec21143 addr=0x%llx addr2=0x%llx "
	    "irq=%s pci_little_endian=1", (long long)port,
	    (long long)memaddr, irqstr);

	device_add(machine, tmpstr);
	pci_add_window(pd, 0, PCI_COMMAND_IO_ENABLE, 0, port);
	pci_add_window(pd, 1, PCI_COMMAND_MEM_ENABLE, 0, memaddr);
}



/*
 *  DEC 21030 "tga" graphics.
 */

#define PCI_PRODUCT_DEC_21030  0x0004          /*  DECchip 21030 ("TGA")  */

/*  The AlphaStation 200's TGA (dev_tga.c): its 128 MB BAR as the firmware
    sets it; there is no option ROM.  */
static int tga_cfg_reg_write(struct pci_device *pd, int reg, uint32_t value)
{
	uint32_t cmd, bar;

	if (!pci_common_reg(reg) && reg != PCI_MAPREG_ROM)
		PCI_SET_DATA(reg, value);

	cmd = pci_cfg32(pd, PCI_COMMAND_STATUS_REG);
	bar = pci_cfg32(pd, PCI_MAPREG_START) & 0xf8000000;
	if (pd->extra != NULL)
		dev_tga_set_bar((struct tga_data *) pd->extra,
		    pd->pcibus->pci_actual_mem_offset + bar,
		    (cmd & PCI_COMMAND_MEM_ENABLE) && bar != 0);

	return 1;
}

PCIINIT(dec21030)
{
	uint64_t base = 0;
	char tmpstr[2000];

	if (machine->machine_type == MACHINE_AVANTI) {
		/*  A ZLXp-E1 in a slot (dev_avanti.c puts it in slot 1):  */
		PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_DEC,
		    PCI_PRODUCT_DEC_21030));
		PCI_SET_DATA(PCI_COMMAND_STATUS_REG, 0x028000a0);
		PCI_SET_DATA(PCI_CLASS_REG, 0x03800002);	/*  step B  */
		PCI_SET_DATA(PCI_BHLC_REG, 0);
		PCI_SET_DATA(PCI_MAPREG_START, 8);
		PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xf8000008);
		PCI_SET_DATA(PCI_INTERRUPT_REG, 0x00000100);
		snprintf(tmpstr, sizeof(tmpstr), "%s.pirq.%i",
		    pd->pcibus->irq_path_pci, avanti_pirq_pin_a(pd));
		pd->extra = dev_tga_init(machine, mem, tmpstr);
		pd->cfg_reg_write = tga_cfg_reg_write;
		return;
	}

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_DEC,
	    PCI_PRODUCT_DEC_21030));

	PCI_SET_DATA(PCI_COMMAND_STATUS_REG, 0x02800087);  /*  TODO  */

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_DISPLAY,
	    PCI_SUBCLASS_DISPLAY_VGA, 0x00) + 0x03);

	/*
	 *  See http://mail-index.netbsd.org/port-arc/2001/08/13/0000.html
	 *  for more info.
	 */

	PCI_SET_DATA(PCI_BHLC_REG, 0x0000ff00);

	/*  8 = prefetchable; 128 MB  */
	PCI_SET_DATA(0x10, 0x00000008);
	PCI_SET_DATA_SIZE(0x10, 0xf8000008);
	PCI_SET_DATA(0x30, 0x08000001);
	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x00000100);	/*  interrupt pin A?  */

	/*
	 *  Experimental:
	 *
	 *  TODO: Base address, pci_little_endian, ...
	 */

	switch (machine->machine_type) {
	case MACHINE_ARC:
		base = 0x100000000ULL;
		break;
	default:fatal_error(SUBSYS_DEVICE, "bus_pci", "dec21030 in non-implemented machine type %i",
		    machine->machine_type);
	}

	snprintf(tmpstr, sizeof(tmpstr), "dec21030 addr=0x%llx",
	    (long long)(base));
	device_add(machine, tmpstr);
}



/*
 *  Motorola MPC105 "Eagle" Host Bridge
 *
 *  Used in at least PReP and BeBox.
 */

#define	PCI_VENDOR_MOT			0x1057
#define	PCI_PRODUCT_MOT_MPC105		0x0001

PCIINIT(eagle)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_MOT,
	    PCI_PRODUCT_MOT_MPC105));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0x24);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));
}



/*
 *  Apple (MacPPC) stuff:
 *
 *  Grand Central (I/O controller)
 *  Uni-North (PCI controller)
 */

#define	PCI_VENDOR_APPLE		0x106b
#define	PCI_PRODUCT_APPLE_GC		0x0002
#define	PCI_PRODUCT_APPLE_UNINORTH1	0x001e

PCIINIT(gc_obio)
{
	uint64_t port, memaddr;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_APPLE,
	    PCI_PRODUCT_APPLE_GC));

	/*  TODO:  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_SYSTEM,
	    PCI_SUBCLASS_SYSTEM_PIC, 0) + 0x00);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	/*  TODO  */
	allocate_device_space(pd, 0x10000, 0x10000, &port, &memaddr);
}

PCIINIT(uninorth)
{
	uint64_t port, memaddr;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_APPLE,
	    PCI_PRODUCT_APPLE_UNINORTH1));

	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0xff);

	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0,0, 1 /* multi-function */, 0x40,0));

	/*  TODO  */
	allocate_device_space(pd, 0x10000, 0x10000, &port, &memaddr);
}



/*
 *  ATI graphics cards
 */

#define	PCI_VENDOR_ATI			0x1002
#define	PCI_PRODUCT_ATI_RADEON_9200_2	0x5962

PCIINIT(ati_radeon_9200_2)
{
	uint64_t port, memaddr;

	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_ATI,
	    PCI_PRODUCT_ATI_RADEON_9200_2));

	/*  TODO: other subclass?  */
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_DISPLAY,
	    PCI_SUBCLASS_DISPLAY_VGA, 0) + 0x03);

	/*  TODO  */
	allocate_device_space(pd, 0x1000, 0x400000, &port, &memaddr);
}


/*
 *  RS/6000 Model 860 PCI devices:
 *    - eagle_860:    MPC105 Eagle host bridge with memory bank registers
 *    - i82378zb_860: Intel 82378ZB SIO with PReP BARs & PIRQ routing
 *    - s3_aurora:    S3 Aurora64V+ (86CM65) VGA / 2D accelerator
 */

static int eagle_860_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	switch (reg) {
	case 0x04: {
		uint32_t cur = pci_cfg32(pd, 0x04);
		uint16_t status = (uint16_t) ((cur >> 16) & ~(value >> 16));
		uint16_t cmd = (uint16_t) (value & 0xffffU);
		PCI_SET_DATA(0x04, ((uint32_t) status << 16) | cmd);
		return 1;
	}
	case 0xc0: {
		uint32_t cur = pci_cfg32(pd, 0xc0);
		uint8_t err_en = (uint8_t) (value & 0xffU);
		uint8_t err_det = (uint8_t) (((cur >> 8) & 0xffU) &
		    ~((value >> 8) & 0xffU));
		uint8_t bus_st = (uint8_t) ((value >> 24) & 0xffU);
		PCI_SET_DATA(0xc0, ((uint32_t) bus_st << 24) |
		    ((uint32_t) err_det << 8) | err_en);
		return 1;
	}
	default:
		if (!pci_common_reg(reg))
			PCI_SET_DATA(reg, value);
		return 1;
	}
}

PCIINIT(eagle_860)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_MOT,
	    PCI_PRODUCT_MOT_MPC105));
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_HOST, 0) + 0x24);
	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0, 0, 1 /* multi-function */, 0x40, 0));

	PCI_SET_DATA(0x0c, 8);		/*  Cache line size  */
	PCI_SET_DATA(0x80, 0x2000);	/*  Memory starting address 1  */
	PCI_SET_DATA(0x84, 0);		/*  Memory starting address 2  */
	PCI_SET_DATA(0x90, 0x4000);	/*  Memory ending address 1  */
	PCI_SET_DATA(0x94, 0);		/*  Memory ending address 2  */
	PCI_SET_DATA(0xa0, 3);		/*  Memory bank enable  */
	PCI_SET_DATA(0xc0, 1);		/*  Error reporting / enabling  */

	pd->cfg_reg_write = eagle_860_cfg_reg_write;
}

static int i82378zb_860_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	switch (reg) {
	case 0x04: {
		uint32_t cur = pci_cfg32(pd, 0x04);
		uint16_t status = (uint16_t) ((cur >> 16) & ~(value >> 16));
		uint16_t cmd = (uint16_t) (value & 0xffffU);
		PCI_SET_DATA(0x04, ((uint32_t) status << 16) | cmd);
		return 1;
	}
	case 0x10:
		PCI_SET_DATA(0x10, value & ~0xffffU);
		return 1;
	case 0x14:
		PCI_SET_DATA(0x14, value & ~0xffffffU);
		return 1;
	case 0xc0: {
		uint32_t cur = pci_cfg32(pd, 0xc0);
		uint8_t err_en = (uint8_t) (value & 0xffU);
		uint8_t err_det = (uint8_t) (((cur >> 8) & 0xffU) &
		    ~((value >> 8) & 0xffU));
		uint8_t bus_st = (uint8_t) ((value >> 24) & 0xffU);
		PCI_SET_DATA(0xc0, ((uint32_t) bus_st << 24) |
		    ((uint32_t) err_det << 8) | err_en);
		return 1;
	}
	default:
		if (!pci_common_reg(reg))
			PCI_SET_DATA(reg, value);
		return 1;
	}
}

PCIINIT(i82378zb_860)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_INTEL,
	    PCI_PRODUCT_INTEL_SIO));
	PCI_SET_DATA(PCI_CLASS_REG, PCI_CLASS_CODE(PCI_CLASS_BRIDGE,
	    PCI_SUBCLASS_BRIDGE_ISA, 0) + 0x43);
	PCI_SET_DATA(PCI_BHLC_REG,
	    PCI_BHLC_CODE(0, 0, 1 /* multi-function */, 0x40, 0));

	PCI_SET_DATA(0x10, 0x80000000);
	PCI_SET_DATA(0x14, 0xc0000000);
	PCI_SET_DATA(0x40, 0x20);
	PCI_SET_DATA(0x60, 0x0f0e0b0a);	/*  PIRQ[0..3] = 10, 11, 14, 15  */

	pd->cfg_reg_write = i82378zb_860_cfg_reg_write;
}

#define	PCI_PRODUCT_S3_AURORA		0x8812

static int s3_aurora_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	switch (reg) {
	case 0x04:
		PCI_SET_DATA(reg, value);
		return 1;
	case 0x10:
		PCI_SET_DATA(reg, value & 0xfc000000U);
		if (pd->extra != NULL)
			dev_s3_aurora_set_bar0(
			    (struct s3_aurora_data *) pd->extra, value);
		return 1;
	case 0x30:
		PCI_SET_DATA(reg, 0);
		return 1;
	case 0x3c:
		PCI_SET_DATA(reg, 0x100U | (value & 0xffU));
		return 1;
	default:
		return 0;
	}
}

PCIINIT(s3_aurora)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_S3,
	    PCI_PRODUCT_S3_AURORA));
	PCI_SET_DATA(PCI_CLASS_REG,
	    PCI_CLASS_CODE(PCI_CLASS_DISPLAY, PCI_SUBCLASS_DISPLAY_VGA, 0) +
	    0x01);
	PCI_SET_DATA(PCI_MAPREG_START, 0x04000000);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xfc000000);
	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x00000100);

	pd->extra = dev_s3_aurora_init(machine, mem,
	    pd->pcibus->isa_portbase, pd->pcibus->pci_actual_mem_offset,
	    0x04000000U, pd->cfg_mem, machine->machine_name);
	pd->cfg_reg_write = s3_aurora_cfg_reg_write;
}

#define	PCI_VENDOR_WD_850		0x101c
#define	PCI_PRODUCT_WD90C24A		0xc24a

static int wd90c00_cfg_reg_write(struct pci_device *pd, int reg,
	uint32_t value)
{
	switch (reg) {
	case 0x04:
		PCI_SET_DATA(reg, value);
		return 1;
	case 0x10:
		PCI_SET_DATA(reg, value & 0xff000000U);
		if (pd->extra != NULL)
			dev_wd90c00_set_bar0(
			    (struct wd90c00_data *) pd->extra, value);
		return 1;
	case 0x30:
		PCI_SET_DATA(reg, 0);
		return 1;
	case 0x3c:
		PCI_SET_DATA(reg, 0x100U | (value & 0xffU));
		return 1;
	default:
		return 0;
	}
}

PCIINIT(wd90c00)
{
	PCI_SET_DATA(PCI_ID_REG, PCI_ID_CODE(PCI_VENDOR_WD_850,
	    PCI_PRODUCT_WD90C24A));
	PCI_SET_DATA(PCI_CLASS_REG,
	    PCI_CLASS_CODE(PCI_CLASS_DISPLAY, PCI_SUBCLASS_DISPLAY_VGA, 0) +
	    0x01);
	PCI_SET_DATA(PCI_MAPREG_START, 0x00f00000);
	PCI_SET_DATA_SIZE(PCI_MAPREG_START, 0xff000000);
	PCI_SET_DATA(PCI_INTERRUPT_REG, 0x00000100);

	pd->extra = dev_wd90c00_init(machine, mem,
	    pd->pcibus->isa_portbase, pd->pcibus->pci_actual_mem_offset,
	    0x00f00000U, pd->cfg_mem, machine->machine_name);
	pd->cfg_reg_write = wd90c00_cfg_reg_write;
}

