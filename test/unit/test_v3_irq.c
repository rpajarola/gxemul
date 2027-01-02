/*
 *  Unit test of the ISA interrupts of the V3 PCI controller (dev_v3.c), as on
 *  the Algor P5064: ISA interrupts 1, 3, 4, 6, 7, 8, and 12 go to the CPU's
 *  interrupt 4, and the others to its interrupt 2. The P5064's own interrupt registers
 *  (dev_algor.c) mask them, too.
 */

#include <stdio.h>
#include <string.h>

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

#include "thirdparty/algor_p5064reg.h"

#include "unit.h"

#define	PORTBASE	0x1d000000ULL
#define	PIC1		0x20
#define	PIC2		0xa0

#define	BASE1		0x20
#define	BASE2		0x28

#define	EOI		0x20
#define	POLL		0x0c

#define	ISA		(1 << 2)
#define	LOCAL		(1 << 4)

extern struct settings *global_settings;

static struct cpu *cpu;
static int cpu_irqs;


static void cpu_irq_assert(struct interrupt *interrupt)
{
	cpu_irqs |= 1 << interrupt->line;
}

static void cpu_irq_deassert(struct interrupt *interrupt)
{
	cpu_irqs &= ~(1 << interrupt->line);
}


static void outb(int port, uint8_t b)
{
	memory_device_dispatch(cpu, cpu->mem, PORTBASE + port, &b, 1,
	    MEM_WRITE);
}

static uint8_t inb(int port)
{
	uint8_t b = 0;

	memory_device_dispatch(cpu, cpu->mem, PORTBASE + port, &b, 1,
	    MEM_READ);
	return b;
}


/*  The P5064's interrupt registers (the CPU here is big-endian):  */
static void algor_write(uint64_t addr, uint8_t value)
{
	uint8_t b[4] = { 0, 0, 0, value };

	memory_device_dispatch(cpu, cpu->mem, addr, b, 4, MEM_WRITE);
}

static uint8_t algor_read(uint64_t addr)
{
	uint8_t b[4] = { 0, 0, 0, 0 };

	memory_device_dispatch(cpu, cpu->mem, addr, b, 4, MEM_READ);
	return b[3];
}


static bool new_machine(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k", v3[] = "v3 irq=test addr=0";
	static char algor[] = "algor irq=test addr=0x1ff00000";
	char *files[1] = { program };
	char name[20];
	struct interrupt templ;
	struct machine *machine;
	int i;

	/*  Any CPU will do. The loaded program isn't used.  */
	machine = emul_add_machine(emul_new(NULL), NULL);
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

	for (i = 2; i <= 4; i++) {
		snprintf(name, sizeof(name), "test.%i", i);
		memset(&templ, 0, sizeof(templ));
		templ.line = i;
		templ.name = name;
		templ.interrupt_assert = cpu_irq_assert;
		templ.interrupt_deassert = cpu_irq_deassert;
		interrupt_handler_register(&templ);
	}

	machine->machine_type = MACHINE_ALGOR;
	device_add(machine, v3);
	device_add(machine, algor);

	return true;
}


int main(void)
{
	static const struct { int irq, locint, kbdint; } sources[] = {
		{ 1, LOCINT_MKBD, KBDINT_KBD }, { 6, LOCINT_FLP, 0 },
		{ 7, LOCINT_CENT, 0 }, { 12, LOCINT_MKBD, KBDINT_MOUSE } };
	struct interrupt irq[16];
	char name[30];
	int i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	if (!new_machine())
		return unit_result();

	for (i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "test.v3.isa.%i", i);
		INTERRUPT_CONNECT(name, irq[i]);
	}

	outb(PIC1, 0x11);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0x04);
	outb(PIC1 + 1, 0x01);
	outb(PIC2, 0x11);
	outb(PIC2 + 1, BASE2);
	outb(PIC2 + 1, 0x02);
	outb(PIC2 + 1, 0x01);
	outb(PIC1 + 1, 0xff);
	outb(PIC2 + 1, 0xff);

	/*  Masked, unmasked, and masked again:  */
	INTERRUPT_ASSERT(irq[5]);
	CHECK_EQ(cpu_irqs, 0);
	outb(PIC1 + 1, 0xdf);
	CHECK_EQ(cpu_irqs, ISA);
	outb(PIC1 + 1, 0xff);
	CHECK_EQ(cpu_irqs, 0);

	INTERRUPT_ASSERT(irq[4]);
	CHECK_EQ(cpu_irqs, 0);
	outb(PIC1 + 1, 0xcf);
	CHECK_EQ(cpu_irqs, ISA | LOCAL);
	outb(PIC1 + 1, 0xef);
	CHECK_EQ(cpu_irqs, LOCAL);
	INTERRUPT_DEASSERT(irq[4]);
	CHECK_EQ(cpu_irqs, 0);
	INTERRUPT_DEASSERT(irq[5]);

	/*  The second PIC:  */
	outb(PIC1 + 1, 0xfb);
	INTERRUPT_ASSERT(irq[14]);
	CHECK_EQ(cpu_irqs, 0);
	outb(PIC2 + 1, 0xbf);
	CHECK_EQ(cpu_irqs, ISA);
	outb(PIC2 + 1, 0xff);
	CHECK_EQ(cpu_irqs, 0);
	INTERRUPT_DEASSERT(irq[14]);

	/*  An interrupt in service holds back a lower one until its EOI:  */
	outb(PIC1 + 1, 0x00);
	INTERRUPT_ASSERT(irq[1]);
	outb(PIC1, POLL);
	CHECK_EQ(inb(PIC1), 0x81);
	INTERRUPT_DEASSERT(irq[1]);
	CHECK_EQ(cpu_irqs, 0);
	INTERRUPT_ASSERT(irq[6]);
	CHECK_EQ(cpu_irqs, 0);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irqs, LOCAL);
	INTERRUPT_DEASSERT(irq[6]);
	CHECK_EQ(cpu_irqs, 0);

	/*  A serial port, masked in the P5064's register. It stays pending when
	    that is read, and interrupts once it is unmasked.  */
	algor_write(P5064_LOCINT, 0);
	INTERRUPT_ASSERT(irq[4]);
	CHECK_EQ(cpu_irqs, 0);
	CHECK_EQ(algor_read(P5064_LOCINT), 0);
	algor_write(P5064_LOCINT, LOCINT_COM1);
	CHECK_EQ(cpu_irqs, LOCAL);
	CHECK_EQ(algor_read(P5064_LOCINT), LOCINT_COM1);
	CHECK_EQ(cpu_irqs, LOCAL);
	algor_write(P5064_LOCINT, LOCINT_COM2);
	CHECK_EQ(cpu_irqs, 0);
	INTERRUPT_ASSERT(irq[3]);
	CHECK_EQ(cpu_irqs, LOCAL);
	CHECK_EQ(algor_read(P5064_LOCINT), LOCINT_COM2);
	INTERRUPT_DEASSERT(irq[3]);
	INTERRUPT_DEASSERT(irq[4]);
	CHECK_EQ(cpu_irqs, 0);

	/*  The RTC, alone and together with an IDE channel, and it doesn't depend
	    on the first PIC:  */
	algor_write(P5064_ISAINT, 0);
	algor_write(P5064_LOCINT, 0);
	INTERRUPT_ASSERT(irq[8]);
	CHECK_EQ(cpu_irqs, 0);
	algor_write(P5064_LOCINT, LOCINT_RTC);
	CHECK_EQ(cpu_irqs, LOCAL);
	CHECK_EQ(algor_read(P5064_LOCINT), LOCINT_RTC);
	algor_write(P5064_ISAINT, ISAINT_IDE0);
	INTERRUPT_ASSERT(irq[14]);
	CHECK_EQ(cpu_irqs, ISA | LOCAL);
	INTERRUPT_DEASSERT(irq[8]);
	CHECK_EQ(cpu_irqs, ISA);
	INTERRUPT_DEASSERT(irq[14]);
	CHECK_EQ(cpu_irqs, 0);
	INTERRUPT_ASSERT(irq[8]);
	CHECK_EQ(cpu_irqs, LOCAL);
	outb(PIC1 + 1, 0xff);
	CHECK_EQ(cpu_irqs, LOCAL);
	INTERRUPT_DEASSERT(irq[8]);
	CHECK_EQ(cpu_irqs, 0);

	/*  The keyboard, the mouse, the floppy, and the parallel port:  */
	outb(PIC1 + 1, 0xfb);
	outb(PIC2 + 1, 0xff);
	for (i = 0; i < (int) (sizeof(sources) / sizeof(sources[0])); i++) {
		int bit = sources[i].locint;
		algor_write(P5064_LOCINT, 0xff & ~bit);
		INTERRUPT_ASSERT(irq[sources[i].irq]);
		CHECK_EQ(cpu_irqs, 0);
		CHECK_EQ(algor_read(P5064_LOCINT), 0);
		algor_write(P5064_LOCINT, bit);
		CHECK_EQ(cpu_irqs, LOCAL);
		CHECK_EQ(algor_read(P5064_LOCINT), bit);
		CHECK_EQ(algor_read(P5064_KBDINT), sources[i].kbdint);
		INTERRUPT_DEASSERT(irq[sources[i].irq]);
		CHECK_EQ(cpu_irqs, 0);
		CHECK_EQ(algor_read(P5064_LOCINT), 0);
		CHECK_EQ(algor_read(P5064_KBDINT), 0);
	}

	/*  An IDE channel:  */
	algor_write(P5064_ISAINT, 0);
	INTERRUPT_ASSERT(irq[15]);
	CHECK_EQ(cpu_irqs, 0);
	CHECK_EQ(algor_read(P5064_ISAINT), 0);
	algor_write(P5064_ISAINT, ISAINT_IDE1);
	CHECK_EQ(cpu_irqs, ISA);
	CHECK_EQ(algor_read(P5064_ISAINT), ISAINT_IDE1);
	algor_write(P5064_ISAINT, ISAINT_IDE0);
	CHECK_EQ(cpu_irqs, 0);
	INTERRUPT_DEASSERT(irq[15]);

	return unit_result();
}
