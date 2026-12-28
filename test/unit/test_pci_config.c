/*
 *  Unit test of PCI configuration writes, as NetBSD's pci_configure_bus() does
 *  them: devices are switched off with the command register, their base
 *  addresses are sized and set, and then they are switched on again. On PReP,
 *  the Ethernet card moves to the new addresses.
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

#define	IO_BASE		0x80000000ULL
#define	MEM_BASE	0xc0000000ULL

#define	BRIDGE		11
#define	ETHERNET	13
#define	VGA		14

/*  The Ethernet card's bus mode register, and its value after a reset:  */
#define	CSR0		0
#define	CSR0_RESET	0xfe000000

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

static void cfg_write(int device, int reg, uint32_t value, int len)
{
	uint64_t data = value;

	bus_pci_setaddr(cpu, pci, 0, device, 0, reg);
	bus_pci_data_access(cpu, pci, &data, len, MEM_WRITE);
}


/*  Is there a device at this address?  */
static bool mapped(uint64_t addr)
{
	int i;

	for (i = 0; i < cpu->mem->n_mmapped_devices; i++)
		if (addr >= cpu->mem->devices[i].baseaddr &&
		    addr < cpu->mem->devices[i].endaddr)
			return true;
	return false;
}


/*  A little-endian register, as a big-endian CPU sees it:  */
static uint32_t read_le32(uint64_t addr)
{
	unsigned char b[4] = { 0, 0, 0, 0 };

	memory_device_dispatch(cpu, cpu->mem, addr, b, 4, MEM_READ);
	return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t) b[3] << 24);
}


static bool new_machine(struct emul *emul)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	char name[20];
	struct interrupt templ;
	int i;

	/*  Any big-endian machine will do. The loaded program isn't used.  */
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
	machine->machine_type = MACHINE_PREP;

	/*  The CPU's interrupt, and the ISA ones:  */
	for (i = -1; i < 16; i++) {
		snprintf(name, sizeof(name), i < 0? "prep" : "prep.isa.%i", i);
		memset(&templ, 0, sizeof(templ));
		templ.name = name;
		templ.interrupt_assert = ignore;
		templ.interrupt_deassert = ignore;
		interrupt_handler_register(&templ);
	}

	return true;
}


int main(void)
{
	char eagle[] = "eagle irq=prep";
	uint32_t old_io;
	uint64_t paddr = 0;
	int reg;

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

	/*  The PCI host bridge adds the ISA bridge.  */
	pci = (struct pci_data *) device_add(machine, eagle);
	bus_pci_add(machine, pci, machine->memory, 0, ETHERNET, 0, "dec21143");
	bus_pci_add(machine, pci, machine->memory, 0, VGA, 0, "s3_virge");

	/*  A device without code for configuration writes: I/O and memory
	    space off, and on. The IDs are read-only, and so is the interrupt
	    pin.  */
	CHECK_EQ(cfg_read(VGA, PCI_COMMAND_STATUS_REG) & 3, 3);
	cfg_write(VGA, PCI_COMMAND_STATUS_REG, 0, 4);
	CHECK_EQ(cfg_read(VGA, PCI_COMMAND_STATUS_REG), 0);
	cfg_write(VGA, PCI_COMMAND_STATUS_REG, 0x0147, 4);
	CHECK_EQ(cfg_read(VGA, PCI_COMMAND_STATUS_REG), 0x0147);
	cfg_write(VGA, PCI_COMMAND_STATUS_REG, 0x03, 1);
	CHECK_EQ(cfg_read(VGA, PCI_COMMAND_STATUS_REG), 0x0103);
	cfg_write(VGA, PCI_ID_REG, 0, 4);
	CHECK_EQ(cfg_read(VGA, PCI_ID_REG), 0x8a015333);
	cfg_write(VGA, PCI_INTERRUPT_REG, 0xffffff05, 4);
	CHECK_EQ(cfg_read(VGA, PCI_INTERRUPT_REG), 0x05);

	/*  The Ethernet card is at the addresses that it says:  */
	old_io = cfg_read(ETHERNET, PCI_MAPREG_START);
	CHECK_EQ(old_io & 3, 1);
	old_io &= ~3;
	CHECK(mapped(IO_BASE + old_io));
	CHECK_EQ(read_le32(IO_BASE + old_io + CSR0), CSR0_RESET);

	/*  Switched off:  */
	cfg_write(ETHERNET, PCI_COMMAND_STATUS_REG, 0, 4);
	CHECK(!mapped(IO_BASE + old_io));

	/*  128 bytes of I/O, 128 bytes of memory, and nothing else:  */
	for (reg = PCI_MAPREG_START; reg < PCI_MAPREG_END; reg += 4) {
		cfg_write(ETHERNET, reg, 0xffffffff, 4);
		CHECK_EQ(cfg_read(ETHERNET, reg), reg == PCI_MAPREG_START?
		    0xffffff81 : reg == PCI_MAPREG_START + 4? 0xffffff80 : 0);
		cfg_write(ETHERNET, reg, 0, 4);
	}

	/*  New addresses. NetBSD uses 0 for the memory.  */
	cfg_write(ETHERNET, PCI_MAPREG_START, 0x8001, 4);
	cfg_write(ETHERNET, PCI_MAPREG_START + 4, 0, 4);
	CHECK(!mapped(IO_BASE + 0x8000));
	CHECK(!mapped(MEM_BASE));
	cfg_write(ETHERNET, PCI_COMMAND_STATUS_REG, 7, 4);
	CHECK(mapped(IO_BASE + 0x8000));
	CHECK(mapped(MEM_BASE));
	CHECK(!mapped(IO_BASE + old_io));
	CHECK_EQ(read_le32(IO_BASE + 0x8000 + CSR0), CSR0_RESET);
	CHECK_EQ(read_le32(MEM_BASE + CSR0), CSR0_RESET);

	/*  The memory is at 2 GB for bus masters:  */
	CHECK(bus_pci_dma_translate(cpu, pci, 0x80123456, &paddr));
	CHECK_EQ(paddr, 0x123456);
	CHECK(!bus_pci_dma_translate(cpu, pci, 0x00123456, &paddr));

	return unit_result();
}
