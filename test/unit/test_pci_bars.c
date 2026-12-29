/*
 *  Unit test of the PCI base addresses of the devices in bus_pci.c: which there
 *  are, and their sizes; of writes to their command and status registers; and
 *  that the devices respond where these registers say, and only then.
 */

#include <stdio.h>
#include <string.h>

#include "bus_pci.h"
#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "diskimage.h"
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


/*  What responds at this address? NULL if there is nothing.  */
static const char *at(uint64_t addr)
{
	int i;

	for (i = 0; i < cpu->mem->n_mmapped_devices; i++)
		if (addr >= cpu->mem->devices[i].baseaddr &&
		    addr < cpu->mem->devices[i].endaddr)
			return cpu->mem->devices[i].name;
	return NULL;
}

/*  Is it the device with this name (or the start of it)?  */
static bool is_at(uint64_t addr, const char *name)
{
	return at(addr) != NULL && strncmp(at(addr), name, strlen(name)) == 0;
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
		add_irq("pci.isa", i);
		add_irq("pci.10.isa", i);
	}

	pci = bus_pci_init(machine, "pci", IO_BASE, MEM_BASE, 0, 0, "pci",
	    IO_BASE, MEM_BASE, "pci");
	return true;
}


/*  A device with an I/O and a memory base address:  */
static void test_ethernet(void)
{
	uint32_t io = cfg_read(10, PCI_MAPREG_START) & ~3;
	uint32_t mem = cfg_read(10, PCI_MAPREG_START + 4);

	CHECK(is_at(IO_BASE + io, "dec21143"));
	CHECK(is_at(MEM_BASE + mem, "dec21143"));

	/*  Finding the sizes doesn't move it:  */
	cfg_write(10, PCI_MAPREG_START, 0xffffffff);
	CHECK(is_at(IO_BASE + io, "dec21143"));
	cfg_write(10, PCI_MAPREG_START, io | 1);
	CHECK(is_at(IO_BASE + io, "dec21143"));

	/*  Only memory, only I/O, and nothing:  */
	cfg_write(10, PCI_COMMAND_STATUS_REG, 2);
	CHECK(at(IO_BASE + io) == NULL);
	CHECK(is_at(MEM_BASE + mem, "dec21143"));
	cfg_write(10, PCI_COMMAND_STATUS_REG, 1);
	CHECK(is_at(IO_BASE + io, "dec21143"));
	CHECK(at(MEM_BASE + mem) == NULL);
	cfg_write(10, PCI_COMMAND_STATUS_REG, 0);
	CHECK(at(IO_BASE + io) == NULL);

	/*  To other addresses; 0 is as good as any:  */
	cfg_write(10, PCI_MAPREG_START, 0x4001);
	cfg_write(10, PCI_MAPREG_START + 4, 0);
	CHECK(at(IO_BASE + 0x4000) == NULL);
	cfg_write(10, PCI_COMMAND_STATUS_REG, 3);
	CHECK(is_at(IO_BASE + 0x4000, "dec21143"));
	CHECK(is_at(IO_BASE + 0x407f, "dec21143"));
	CHECK(at(IO_BASE + 0x4080) == NULL);
	CHECK(is_at(MEM_BASE, "dec21143"));
	CHECK(at(IO_BASE + io) == NULL);
	CHECK(at(MEM_BASE + mem) == NULL);

	/*  A second one, which takes the address of the first one, before that
	    moves away:  */
	add(MACHINE_CATS, 12, "dec21143");
	cfg_write(12, PCI_MAPREG_START, 0x4001);
	cfg_write(10, PCI_MAPREG_START, 0x5001);
	CHECK(is_at(IO_BASE + 0x4000, "dec21143"));
	CHECK(is_at(IO_BASE + 0x5000, "dec21143"));
	cfg_write(10, PCI_COMMAND_STATUS_REG, 0);
	CHECK(is_at(IO_BASE + 0x4000, "dec21143"));
	CHECK(at(IO_BASE + 0x5000) == NULL);

	/*  Not on top of the CPU's memory:  */
	pci = bus_pci_init(machine, "pci", 0, 0, 0x90000000, 0x98000000, "pci",
	    0x90000000, 0x98000000, "pci");
	add(MACHINE_PMPPC, 8, "dec21143");
	mem = cfg_read(8, PCI_MAPREG_START + 4);
	CHECK(is_at(mem, "dec21143"));
	cfg_write(8, PCI_MAPREG_START + 4, 0);
	CHECK(at(0) == NULL);
	CHECK(at(mem) == NULL);
	cfg_write(8, PCI_MAPREG_START + 4, mem + 0x1000);
	CHECK(is_at(mem + 0x1000, "dec21143"));
}


/*  Graphics cards: VGA is at fixed addresses, the other one moves.  */
static void test_graphics(void)
{
	CHECK(is_at(IO_BASE + 0x3c0, "vga_ctrl"));
	CHECK(is_at(MEM_BASE + 0xa0000, "vga_gfx"));
	CHECK(is_at(MEM_BASE + 0xb8000, "vga_charcells"));
	cfg_write(8, PCI_COMMAND_STATUS_REG, 1);
	CHECK(is_at(IO_BASE + 0x3c0, "vga_ctrl"));
	CHECK(at(MEM_BASE + 0xa0000) == NULL);
	CHECK(at(MEM_BASE + 0xb8000) == NULL);
	cfg_write(8, PCI_COMMAND_STATUS_REG, 2);
	CHECK(at(IO_BASE + 0x3c0) == NULL);
	CHECK(is_at(MEM_BASE + 0xa0000, "vga_gfx"));
	CHECK(is_at(MEM_BASE + 0xb8000, "vga_charcells"));

	CHECK(is_at(MEM_BASE + 0x08800000, "igsfb"));
	cfg_write(19, PCI_MAPREG_START, 0x0a000000);
	CHECK(is_at(MEM_BASE + 0x0a800000, "igsfb"));
	CHECK(at(MEM_BASE + 0x0a400000) != NULL);
	CHECK(at(MEM_BASE + 0x08800000) == NULL);
	CHECK(at(MEM_BASE + 0x08400000) == NULL);
}


/*  IDE controllers with a disk, in legacy mode at fixed ports, and in native
    mode:  */
static void test_ide(void)
{
	static char disk[] = "ir0:test/FileLoader_A.OUT_M88K";
	static const struct {
		int machine_type;
		const char *name;
	} legacy[] = {
		{ MACHINE_CATS, "ali_m5229" },
		{ MACHINE_EVBMIPS, "piix3_ide" },
		{ MACHINE_EVBMIPS, "piix4_ide" },
		{ MACHINE_COBALT, "vt82c586_ide" },
		{ MACHINE_NETWINDER, "symphony_82c105" }
	};
	int i, dev;

	diskimage_add(machine, disk);
	for (i = 0; i < 5; i++) {
		dev = 20 + i;
		pci = bus_pci_init(machine, "pci", IO_BASE, MEM_BASE, 0, 0,
		    "pci", IO_BASE, MEM_BASE, "pci");
		add(legacy[i].machine_type, dev, legacy[i].name);
		CHECK(is_at(IO_BASE + 0x1f0, "wdc"));
		CHECK(is_at(IO_BASE + 0x3f6, "wdc_altstatus"));
		cfg_write(dev, PCI_COMMAND_STATUS_REG, 0);
		CHECK(at(IO_BASE + 0x1f0) == NULL);
		CHECK(at(IO_BASE + 0x3f6) == NULL);
		cfg_write(dev, PCI_COMMAND_STATUS_REG, 1);
		CHECK(is_at(IO_BASE + 0x1f0, "wdc"));
		CHECK(is_at(IO_BASE + 0x3f6, "wdc_altstatus"));
		cfg_write(dev, PCI_COMMAND_STATUS_REG, 0);
		if (is_at(IO_BASE + 0x1f0, "wdc"))
			return;
	}

	add(MACHINE_IQ80321, 6, "i31244");
	check_sizes(6, 0xfffffff9, 0xfffffffd, 0, 0, 0, 0);
	cfg_write(6, PCI_MAPREG_START, 0x6001);
	cfg_write(6, PCI_MAPREG_START + 4, 0x7001);
	CHECK(is_at(IO_BASE + 0x6000, "wdc"));
	CHECK(is_at(IO_BASE + 0x7002, "wdc_altstatus"));
}


/*  A SCSI controller whose I/O space is off until the guest has set it up:  */
static void test_scsi(void)
{
	add(MACHINE_SGI, 9, "ahc");
	check_sizes(9, 0xffffff01, 0xfffff000, 0, 0, 0, 0);
	CHECK(at(IO_BASE) == NULL);
	cfg_write(9, PCI_MAPREG_START, 0x3001);
	CHECK(at(IO_BASE + 0x3000) == NULL);
	cfg_write(9, PCI_COMMAND_STATUS_REG, 1);
	CHECK(is_at(IO_BASE + 0x3000, "ahc"));
	CHECK(is_at(IO_BASE + 0x30ff, "ahc"));
	CHECK(at(IO_BASE + 0x3100) == NULL);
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
	check_sizes(10, 0xffffff81, 0xffffff80, 0, 0, 0, 0);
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

	test_graphics();
	test_scsi();
	test_ethernet();
	test_ide();

	return unit_result();
}
