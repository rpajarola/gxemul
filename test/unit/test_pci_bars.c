/*
 *  Unit test of the PCI base addresses of the devices in bus_pci.c: which there
 *  are, and their sizes; and of writes to their command and status registers.
 */

#include <stdio.h>
#include <string.h>

#include "bus_pci.h"
#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

/*  Where the bus' I/O and memory space are:  */
#define	IO_BASE		0x80000000ULL
#define	MEM_BASE	0xc0000000ULL

extern struct settings *global_settings;

static struct machine *machine;
static struct cpu *cpu;
static struct pci_data *pci;


static void ignore(struct interrupt *interrupt)
{
}


static uint32_t cfg_read(int device, int reg)
{
	uint64_t data = 0;

	bus_pci_setaddr(cpu, pci, 0, device, 0, reg);
	bus_pci_data_access(cpu, pci, &data, 4, MEM_READ);
	return data;
}

static void cfg_write_len(int device, int reg, uint32_t value, int len)
{
	uint64_t data = value;

	bus_pci_setaddr(cpu, pci, 0, device, 0, reg);
	bus_pci_data_access(cpu, pci, &data, len, MEM_WRITE);
}

static void cfg_write(int device, int reg, uint32_t value)
{
	cfg_write_len(device, reg, value, 4);
}


/*  What a base address reads as after all ones were written to it:  */
static uint32_t bar_size(int device, int bar)
{
	uint32_t old = cfg_read(device, PCI_MAPREG_START + 4 * bar), size;

	cfg_write(device, PCI_MAPREG_START + 4 * bar, 0xffffffff);
	size = cfg_read(device, PCI_MAPREG_START + 4 * bar);
	cfg_write(device, PCI_MAPREG_START + 4 * bar, old);
	return size;
}

static void check_sizes(int device, uint32_t s0, uint32_t s1, uint32_t s2,
	uint32_t s3, uint32_t s4, uint32_t s5)
{
	CHECK_EQ(bar_size(device, 0), s0);
	CHECK_EQ(bar_size(device, 1), s1);
	CHECK_EQ(bar_size(device, 2), s2);
	CHECK_EQ(bar_size(device, 3), s3);
	CHECK_EQ(bar_size(device, 4), s4);
	CHECK_EQ(bar_size(device, 5), s5);
}


/*  Adds a device, as on a machine of that type:  */
static void add(int machine_type, int device, const char *name)
{
	machine->machine_type = machine_type;
	bus_pci_add(machine, pci, machine->memory, 0, device, 0, name);
}


/*  Adds an interrupt line which does nothing.  */
static void add_irq(const char *path, int nr)
{
	char name[20];
	struct interrupt templ;

	snprintf(name, sizeof(name), "%s.%i", path, nr);
	memset(&templ, 0, sizeof(templ));
	templ.name = name;
	templ.interrupt_assert = ignore;
	templ.interrupt_deassert = ignore;
	interrupt_handler_register(&templ);
}


static bool new_machine(struct emul *emul)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	int i;

	/*  Any machine will do. The loaded program isn't used.  */
	machine = emul_add_machine(emul, NULL);
	if (!machine_name_to_type(type, NULL, &machine->machine_type,
	    &machine->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}
	machine->cpu_name = strdup("88100");
	if (!emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = machine->cpus[0];

	for (i = 0; i < 32; i++) {
		add_irq("pci", i);
		add_irq("pci.pirq", i);
	}

	pci = bus_pci_init(machine, "pci", IO_BASE, MEM_BASE, 0, 0, "pci",
	    IO_BASE, MEM_BASE, "pci");
	return true;
}


int main(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	if (!new_machine(emul_new(NULL)))
		return unit_result();

	/*  Those that don't exist are always 0. This one has none:  */
	add(MACHINE_CATS, 8, "s3_virge");
	check_sizes(8, 0, 0, 0, 0, 0, 0);

	/*  I/O and memory:  */
	add(MACHINE_CATS, 10, "dec21143");
	check_sizes(10, 0xffffff01, 0xffffff00, 0, 0, 0, 0);
	add(MACHINE_MACPPC, 15, "gc_obio");
	check_sizes(15, 0xffff0001, 0xffff0000, 0, 0, 0, 0);
	add(MACHINE_MACPPC, 16, "ati_radeon_9200_2");
	check_sizes(16, 0xfffff001, 0xffc00000, 0, 0, 0, 0);

	/*  The bus master registers, whose upper half is hardwired to 0:  */
	add(MACHINE_EVBMIPS, 17, "piix4_ide");
	check_sizes(17, 0, 0, 0, 0, 0xfff1, 0);

	/*  NetBSD sets these, although the controller is in legacy mode:  */
	add(MACHINE_NETWINDER, 18, "symphony_82c105");
	check_sizes(18, 0xfffffff9, 0xfffffffd, 0xfffffff9, 0xfffffffd,
	    0xfffffff1, 0);
	add(MACHINE_NETWINDER, 19, "igsfb");
	check_sizes(19, 0xff000000, 0, 0, 0, 0, 0);

	/*  Base addresses that don't exist stay 0, and the others are aligned to
	    their size:  */
	cfg_write(18, PCI_MAPREG_START + 20, 0x12345678);
	CHECK_EQ(cfg_read(18, PCI_MAPREG_START + 20), 0);
	cfg_write(18, PCI_MAPREG_START + 16, 0xe80f);
	CHECK_EQ(cfg_read(18, PCI_MAPREG_START + 16), 0xe801);

	/*  Bits 23 (fast back-to-back) and 25 (medium DEVSEL timing) of the
	    status are read-only:  */
	add(MACHINE_AVANTI, 11, "dec21040");
	CHECK_EQ(cfg_read(11, PCI_COMMAND_STATUS_REG), 0x02800000);
	cfg_write(11, PCI_COMMAND_STATUS_REG, 0xffff0004);
	CHECK_EQ(cfg_read(11, PCI_COMMAND_STATUS_REG), 0x02800004);

	/*  A write of one byte leaves the others alone:  */
	cfg_write(11, PCI_BHLC_REG, 0x0000ff08);
	cfg_write_len(11, PCI_BHLC_REG + 1, 0x20, 1);
	CHECK_EQ(cfg_read(11, PCI_BHLC_REG), 0x00002008);

	/*  The IDE controllers' command registers:  */
	add(MACHINE_COBALT, 20, "vt82c586_ide");
	cfg_write(20, PCI_COMMAND_STATUS_REG, 5);
	CHECK_EQ(cfg_read(20, PCI_COMMAND_STATUS_REG), 5);
	cfg_write(18, PCI_COMMAND_STATUS_REG, 5);
	CHECK_EQ(cfg_read(18, PCI_COMMAND_STATUS_REG), 5);
	cfg_write(17, PCI_COMMAND_STATUS_REG, 5);
	CHECK_EQ(cfg_read(17, PCI_COMMAND_STATUS_REG), 5);

	return unit_result();
}
