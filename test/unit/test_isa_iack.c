/*
 *  Unit test of the interrupt acknowledge registers of the GT-64xxx (Malta,
 *  Cobalt), the Footbridge (CATS, NetWinder), and PReP. They all end in
 *  pic8259_acknowledge(), which test_8259.c tests; the ones of the Jensen and
 *  the AlphaStation are in test_jensen_inta.c and test_apecs_iack.c. Also of
 *  the registers for level triggered inputs (ELCR).
 */

#include <stdio.h>
#include <string.h>

#include "bus_isa.h"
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

#include "thirdparty/dc21285reg.h"

#include "unit.h"

#define	PORTBASE	0x10000000000ULL
#define	MEMBASE		0x20000000000ULL

#define	GT_BASE		0x1be00000ULL
#define	GT_IACK		(GT_BASE + 0xc34)	/*  GT_PCI0_INTR_ACK  */
#define	FOOTBRIDGE_BASE	0x42000000ULL
#define	FOOTBRIDGE_PORTBASE 0x7c000000ULL
#define	FOOTBRIDGE_IACK	0x79000000ULL
#define	PREP_PORTBASE	0x80000000ULL
#define	PREP_IACK	0xbffffff0ULL

#define	PIC1		0x20
#define	PIC2		0xa0
#define	ELCR1		0x4d0
#define	ELCR2		0x4d1

#define	BASE1		0x20
#define	BASE2		0x28

#define	EOI		0x20
#define	READ_ISR	0x0b

extern struct settings *global_settings;

static struct emul *emul;
static struct machine *machine;
static struct cpu *cpu;
static uint64_t portbase;
static int cpu_irq;		/*  the PICs' interrupt line to the CPU  */
static struct interrupt isa_irq[16];


static void cpu_irq_assert(struct interrupt *interrupt)
{
	if (interrupt->line == 0)
		cpu_irq = 1;
}

static void cpu_irq_deassert(struct interrupt *interrupt)
{
	if (interrupt->line == 0)
		cpu_irq = 0;
}


static void outb(int port, uint8_t b)
{
	memory_device_dispatch(cpu, cpu->mem, portbase + port, &b, 1,
	    MEM_WRITE);
}

static uint8_t read_isr(int pic)
{
	uint8_t b = READ_ISR;

	outb(pic, b);
	memory_device_dispatch(cpu, cpu->mem, portbase + pic, &b, 1, MEM_READ);
	return b;
}

static uint8_t inb(int port)
{
	uint8_t b = 0;

	memory_device_dispatch(cpu, cpu->mem, portbase + port, &b, 1, MEM_READ);
	return b;
}

static uint32_t iack(uint64_t addr, int len)
{
	unsigned char data[4] = { 0, 0, 0, 0 };

	memory_device_dispatch(cpu, cpu->mem, addr, data, len, MEM_READ);
	return memory_readmax64(cpu, data, len);
}


static void register_irq(const char *format, const char *arg, int line)
{
	char name[200];
	struct interrupt templ;

	snprintf(name, sizeof(name), format, arg);
	memset(&templ, 0, sizeof(templ));
	templ.line = line;
	templ.name = name;
	templ.interrupt_assert = cpu_irq_assert;
	templ.interrupt_deassert = cpu_irq_deassert;
	interrupt_handler_register(&templ);
}


/*  Adds a machine with an interrupt controller called path (line 0). Returns
    false on failure.  */
static bool new_machine(const char *path)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };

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
	register_irq("%s", path, 0);

	return true;
}


static void pic_init(int pic, int base, int icw3)
{
	outb(pic, 0x11);
	outb(pic + 1, base);
	outb(pic + 1, icw3);
	outb(pic + 1, 0x01);
	outb(pic + 1, 0x00);
}


static void test(const char *path, uint64_t base, uint64_t addr, int len)
{
	char name[200];
	unsigned char data[4] = { 0, 0, 0, 0 };
	int i;

	portbase = base;
	for (i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "%s.isa.%i", path, i);
		INTERRUPT_CONNECT(name, isa_irq[i]);
	}
	pic_init(PIC1, BASE1, 0x04);
	pic_init(PIC2, BASE2, 0x02);

	/*  No request:  */
	CHECK_EQ(cpu_irq, 0);
	CHECK_EQ(iack(addr, len), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0);

	/*  Of two, the one with the higher priority, and then the other one,
	    but only after the EOI. A write isn't an acknowledge.  */
	INTERRUPT_ASSERT(isa_irq[5]);
	INTERRUPT_ASSERT(isa_irq[12]);
	CHECK_EQ(cpu_irq, 1);
	memory_device_dispatch(cpu, cpu->mem, addr, data, len, MEM_WRITE);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(iack(addr, len), BASE2 + 4);
	CHECK_EQ(cpu_irq, 0);
	CHECK_EQ(read_isr(PIC1), 0x04);
	CHECK_EQ(read_isr(PIC2), 0x10);
	CHECK_EQ(iack(addr, len), BASE1 + 7);
	INTERRUPT_DEASSERT(isa_irq[12]);
	outb(PIC2, EOI);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(iack(addr, len), BASE1 + 5);
	CHECK_EQ(read_isr(PIC1), 0x20);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1, EOI);

	/*  One that is gone again, not the last one:  */
	INTERRUPT_ASSERT(isa_irq[14]);
	INTERRUPT_DEASSERT(isa_irq[14]);
	CHECK_EQ(cpu_irq, 0);
	CHECK_EQ(iack(addr, len), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);

	/*  An edge triggered request ends at the acknowledge, a level
	    triggered one when the device ends it. The ELCRs choose, and not
	    ICW1; some inputs are always edge triggered.  */
	CHECK_EQ(inb(ELCR1), 0);
	CHECK_EQ(inb(ELCR2), 0);
	outb(ELCR1, 0xff);
	outb(ELCR2, 0xff);
	CHECK_EQ(inb(ELCR1), 0xf8);
	CHECK_EQ(inb(ELCR2), 0xde);
	outb(ELCR1, 0x20);
	outb(ELCR2, 0x04);
	for (i = 5; i <= 10; i++) {
		int slave = i >= 8, level = i == 5 || i == 10;
		int vector = slave? BASE2 + i - 8 : BASE1 + i;

		INTERRUPT_ASSERT(isa_irq[i]);
		CHECK_EQ(cpu_irq, 1);
		CHECK_EQ(iack(addr, len), vector);
		CHECK_EQ(cpu_irq, 0);
		if (slave)
			outb(PIC2, EOI);
		outb(PIC1, EOI);
		CHECK_EQ(cpu_irq, level);
		if (level) {
			CHECK_EQ(iack(addr, len), vector);
			INTERRUPT_DEASSERT(isa_irq[i]);
			if (slave)
				outb(PIC2, EOI);
			outb(PIC1, EOI);
			CHECK_EQ(cpu_irq, 0);
		} else
			INTERRUPT_DEASSERT(isa_irq[i]);
	}

	/*  A change is seen at once:  */
	outb(ELCR1, 0x00);
	outb(ELCR2, 0x00);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(iack(addr, len), BASE1 + 5);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 0);
	outb(ELCR1, 0x20);
	CHECK_EQ(cpu_irq, 1);
	INTERRUPT_DEASSERT(isa_irq[5]);
	CHECK_EQ(cpu_irq, 0);
	outb(ELCR1, 0x00);

	/*  Level triggering in ICW1 is ignored:  */
	outb(PIC1, 0x19);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0x04);
	outb(PIC1 + 1, 0x01);
	outb(PIC1 + 1, 0x00);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(iack(addr, len), BASE1 + 5);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 0);
	INTERRUPT_DEASSERT(isa_irq[5]);
}


int main(void)
{
	static char gt_timer[] = "gt.timer", gt_isa[] = "gt";
	char tmpstr[200];
	int i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);

	/*  The Malta's GT-64120:  */
	if (new_machine("gt")) {
		register_irq("%s", gt_timer, 1);
		machine->machine_type = MACHINE_EVBMIPS;
		bus_isa_init(machine, gt_isa, 0, PORTBASE, MEMBASE);
		dev_gt_init(machine, machine->memory, GT_BASE, gt_timer,
		    gt_isa, 120);
		test("gt", PORTBASE, GT_IACK, 4);
	}

	/*  This has its own ISA bus, at its interrupt 10 on the CATS:  */
	if (new_machine("fb")) {
		uint8_t enable[4] = { 0, 1 << (10 - 8), 0, 0 };

		machine->machine_type = MACHINE_CATS;
		snprintf(tmpstr, sizeof(tmpstr), "footbridge irq=fb addr=0x%x",
		    (int)FOOTBRIDGE_BASE);
		device_add(machine, tmpstr);
		cpu->byte_order = EMUL_LITTLE_ENDIAN;
		memory_device_dispatch(cpu, cpu->mem, FOOTBRIDGE_BASE +
		    IRQ_ENABLE_SET, enable, 4, MEM_WRITE);
		test("fb.footbridge.10", FOOTBRIDGE_PORTBASE, FOOTBRIDGE_IACK,
		    4);
	}

	/*  This has its own ISA bus too. Only its last 16 bytes are the
	    acknowledge register.  */
	if (new_machine("prep")) {
		machine->machine_type = MACHINE_PREP;
		snprintf(tmpstr, sizeof(tmpstr), "prep irq=prep");
		device_add(machine, tmpstr);
		test("prep", PREP_PORTBASE, PREP_IACK, 1);
		INTERRUPT_ASSERT(isa_irq[5]);
		for (i = 0; i < 0xff0; i += 0x10)
			iack(PREP_IACK - 0xff0 + i, 1);
		CHECK_EQ(cpu_irq, 1);
	}

	return unit_result();
}
