/*
 *  Unit test of the 8259 interrupt controllers (src/devices/dev_8259.c), as
 *  they are connected by src/devices/bus_isa.c. The page numbers are those of
 *  the Intel 8259A datasheet, 231468-003.
 *
 *  See also test_apecs_iack.c, test_jensen_inta.c and test_isa_iack.c.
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

#include "unit.h"

#define	PORTBASE	0x10000000000ULL
#define	MEMBASE		0x20000000000ULL

#define	PIC1		0x20
#define	PIC2		0xa0

#define	BASE1		0x08
#define	BASE2		0x10

/*  Commands:  */
#define	EOI		0x20
#define	SPECIFIC_EOI	0x60
#define	READ_IRR	0x0a
#define	READ_ISR	0x0b
#define	POLL		0x0c

extern struct settings *global_settings;

static struct emul *emul;
static struct cpu *cpu;
static struct machine *machine;
static struct pic8259_data *pic1, *pic2;
static int cpu_irq;		/*  the PICs' interrupt line to the CPU  */
static struct interrupt isa_irq[16];


static void cpu_irq_assert(struct interrupt *interrupt)
{
	cpu_irq = 1;
}

static void cpu_irq_deassert(struct interrupt *interrupt)
{
	cpu_irq = 0;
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


static uint8_t read_irr(int pic)
{
	outb(pic, READ_IRR);
	return inb(pic);
}

static uint8_t read_isr(int pic)
{
	outb(pic, READ_ISR);
	return inb(pic);
}

static uint8_t poll(int pic)
{
	outb(pic, POLL);
	return inb(pic);
}

static int ack(void)
{
	return pic8259_acknowledge(pic1, pic2);
}


/*  Initializes a PIC, with the given bits in ICW4:  */
static void pic_init(int pic, int icw4)
{
	outb(pic, 0x11);
	outb(pic + 1, pic == PIC1? BASE1 : BASE2);
	outb(pic + 1, pic == PIC1? 0x04 : 0x02);
	outb(pic + 1, 0x01 | icw4);
	outb(pic + 1, 0x00);
}

/*  All inputs low, and both PICs in their normal mode:  */
static void reset(void)
{
	int i;

	for (i = 0; i < 16; i++)
		if (i != 2)
			INTERRUPT_DEASSERT(isa_irq[i]);
	pic_init(PIC1, 0);
	pic_init(PIC2, 0);
	CHECK_EQ(cpu_irq, 0);
}


/*  The initialization sequence (pages 9 and 10):  */
static void test_init(void)
{
	/*  ICW1 clears the mask, and selects the IRR for reading:  */
	reset();
	outb(PIC1 + 1, 0xff);
	outb(PIC1, READ_ISR);
	outb(PIC1, 0x11);
	CHECK_EQ(inb(PIC1 + 1), 0x00);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(inb(PIC1), 0x20);

	/*  There are no interrupts until the last ICW:  */
	CHECK_EQ(cpu_irq, 0);
	outb(PIC1 + 1, BASE1);
	CHECK_EQ(cpu_irq, 0);
	outb(PIC1 + 1, 0x04);
	CHECK_EQ(cpu_irq, 0);
	outb(PIC1 + 1, 0x01);
	CHECK_EQ(cpu_irq, 1);
	INTERRUPT_DEASSERT(isa_irq[5]);

	reset();
	outb(PIC1 + 1, 0xff);
	outb(PIC1, 0x11);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0x04);
	outb(PIC1 + 1, 0x01);
	CHECK_EQ(inb(PIC1 + 1), 0x00);

	/*  Reading port 1 isn't an ICW:  */
	reset();
	outb(PIC1, 0x11);
	inb(PIC1 + 1);
	outb(PIC1 + 1, 0x40);
	inb(PIC1 + 1);
	outb(PIC1 + 1, 0x04);
	inb(PIC1 + 1);
	outb(PIC1 + 1, 0x01);
	outb(PIC1 + 1, 0xa5);
	CHECK_EQ(inb(PIC1 + 1), 0xa5);
	outb(PIC1 + 1, 0x00);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(ack(), 0x45);

	/*  IC4 = 0: no ICW4  */
	reset();
	outb(PIC1, 0x10);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0x04);
	outb(PIC1 + 1, 0xa5);
	CHECK_EQ(inb(PIC1 + 1), 0xa5);

	/*  SNGL = 1: no ICW3  */
	reset();
	outb(PIC1, 0x13);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0x01);
	outb(PIC1 + 1, 0xa5);
	CHECK_EQ(inb(PIC1 + 1), 0xa5);

	/*  Only ICW1 and ICW2:  */
	reset();
	outb(PIC1, 0x12);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0xa5);
	CHECK_EQ(inb(PIC1 + 1), 0xa5);
}


/*  Bits 2..0 of a non-specific EOI aren't used (page 14):  */
static void test_nonspecific_eoi(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		reset();
		INTERRUPT_ASSERT(isa_irq[5]);
		CHECK_EQ(ack(), BASE1 + 5);
		INTERRUPT_ASSERT(isa_irq[3]);
		CHECK_EQ(ack(), BASE1 + 3);
		outb(PIC1, EOI + i);
		CHECK_EQ(read_isr(PIC1), 0x20);
	}

	/*  This is "no operation":  */
	outb(PIC1, 0x45);
	CHECK_EQ(read_isr(PIC1), 0x20);
}


/*  A poll command makes the next read an acknowledge (page 16):  */
static void test_poll(void)
{
	/*  Nothing there, or only something that is masked:  */
	reset();
	CHECK_EQ(poll(PIC1) & 0x80, 0);
	outb(PIC1 + 1, 0x20);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(poll(PIC1) & 0x80, 0);
	CHECK_EQ(read_isr(PIC1), 0);

	/*  The request is in service after the poll:  */
	outb(PIC1 + 1, 0x00);
	INTERRUPT_ASSERT(isa_irq[6]);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(poll(PIC1), 0x85);
	CHECK_EQ(cpu_irq, 0);
	CHECK_EQ(read_isr(PIC1), 0x20);
	CHECK_EQ(poll(PIC1) & 0x80, 0);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(poll(PIC1), 0x86);
	INTERRUPT_DEASSERT(isa_irq[6]);
	outb(PIC1, EOI);

	/*  Only the next read is a poll. It has precedence over reading a
	    register (page 17), and may be a read of the other port.  */
	reset();
	outb(PIC1, READ_ISR);
	INTERRUPT_ASSERT(isa_irq[4]);
	CHECK_EQ(poll(PIC1), 0x84);
	CHECK_EQ(inb(PIC1), 0x10);
	outb(PIC1, EOI);
	INTERRUPT_DEASSERT(isa_irq[4]);
	INTERRUPT_ASSERT(isa_irq[3]);
	outb(PIC1, POLL | READ_IRR);
	CHECK_EQ(inb(PIC1 + 1), 0x83);
	CHECK_EQ(inb(PIC1 + 1), 0x00);

	/*  Both PICs, one after the other:  */
	reset();
	INTERRUPT_ASSERT(isa_irq[14]);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(poll(PIC1), 0x82);
	CHECK_EQ(cpu_irq, 0);
	CHECK_EQ(poll(PIC2), 0x86);
	CHECK_EQ(read_isr(PIC1), 0x04);
	CHECK_EQ(read_isr(PIC2), 0x40);
	INTERRUPT_DEASSERT(isa_irq[14]);
	outb(PIC2, SPECIFIC_EOI + 6);
	outb(PIC1, SPECIFIC_EOI + 2);
	CHECK_EQ(cpu_irq, 0);
	CHECK_EQ(poll(PIC1) & 0x80, 0);
}


/*  The acknowledge ends an edge triggered request, and the EOI doesn't touch
    requests (pages 7 and 17):  */
static void test_requests(void)
{
	int irq, pic, bit;

	for (irq = 0; irq < 16; irq++) {
		if (irq == 2)
			continue;
		pic = irq < 8? PIC1 : PIC2;
		bit = 1 << (irq & 7);

		reset();
		INTERRUPT_ASSERT(isa_irq[irq]);
		CHECK_EQ(read_irr(pic), bit);
		CHECK_EQ(ack(), irq < 8? BASE1 + irq : BASE2 + irq - 8);
		CHECK_EQ(read_irr(PIC1), 0);
		CHECK_EQ(read_irr(PIC2), 0);
		CHECK_EQ(read_isr(PIC1), irq < 8? bit : 0x04);
		CHECK_EQ(read_isr(PIC2), irq < 8? 0 : bit);

		/*  The input is still high, but that is no new request:  */
		if (irq >= 8)
			outb(PIC2, SPECIFIC_EOI + (irq & 7));
		outb(PIC1, SPECIFIC_EOI + (irq < 8? irq : 2));
		CHECK_EQ(cpu_irq, 0);
		CHECK_EQ(read_isr(PIC1), 0);
		CHECK_EQ(read_isr(PIC2), 0);

		/*  A new one that comes while the last one is in service has to
		    wait for the EOI, unless its input goes low:  */
		INTERRUPT_DEASSERT(isa_irq[irq]);
		INTERRUPT_ASSERT(isa_irq[irq]);
		ack();
		INTERRUPT_DEASSERT(isa_irq[irq]);
		INTERRUPT_ASSERT(isa_irq[irq]);
		CHECK_EQ(read_irr(pic), bit);
		CHECK_EQ(cpu_irq, 0);
		if (irq >= 8)
			outb(PIC2, EOI);
		outb(PIC1, EOI);
		CHECK_EQ(cpu_irq, 1);
		INTERRUPT_DEASSERT(isa_irq[irq]);
		CHECK_EQ(read_irr(pic), 0);
		CHECK_EQ(cpu_irq, 0);
	}

	/*  A specific EOI of something that isn't in service does nothing:  */
	reset();
	INTERRUPT_ASSERT(isa_irq[5]);
	outb(PIC1, SPECIFIC_EOI + 5);
	CHECK_EQ(read_irr(PIC1), 0x20);
	CHECK_EQ(cpu_irq, 1);

	/*  ICW1 resets the edge sense circuit, so the input has to go low and
	    high again (page 9):  */
	pic_init(PIC1, 0);
	CHECK_EQ(read_irr(PIC1), 0);
	CHECK_EQ(cpu_irq, 0);
	INTERRUPT_DEASSERT(isa_irq[5]);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(cpu_irq, 1);
}


/*  A level triggered input requests interrupts as long as it is high. (An
    8259A has one bit for all inputs, but EISA and later ISA bridges have the
    ELCR registers.)  */
static void test_level(void)
{
	reset();
	pic1->elcr = 0x20;
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(ack(), BASE1 + 5);
	CHECK_EQ(read_irr(PIC1), 0x20);
	CHECK_EQ(cpu_irq, 0);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(ack(), BASE1 + 5);
	INTERRUPT_DEASSERT(isa_irq[5]);
	CHECK_EQ(read_irr(PIC1), 0);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 0);

	/*  ICW1 has no effect on it:  */
	INTERRUPT_ASSERT(isa_irq[5]);
	pic_init(PIC1, 0);
	CHECK_EQ(cpu_irq, 1);
	INTERRUPT_DEASSERT(isa_irq[5]);
	CHECK_EQ(cpu_irq, 0);
	pic1->elcr = 0;
}


/*  Adds a machine with an ISA bus. Returns false on failure.  */
static bool new_machine(const char *path, uint32_t bus_isa_flags)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	char irq_path[100], name[200];
	struct interrupt templ;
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

	snprintf(irq_path, sizeof(irq_path), "%s", path);
	memset(&templ, 0, sizeof(templ));
	templ.name = irq_path;
	templ.interrupt_assert = cpu_irq_assert;
	templ.interrupt_deassert = cpu_irq_deassert;
	interrupt_handler_register(&templ);

	machine->machine_type = MACHINE_EVBMIPS;	/*  for the clock chip  */
	bus_isa_init(machine, irq_path, bus_isa_flags, PORTBASE, MEMBASE);

	for (i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "%s.isa.%i", path, i);
		INTERRUPT_CONNECT(name, isa_irq[i]);
	}
	pic1 = machine->isa_pic_data.pic1;
	pic2 = machine->isa_pic_data.pic2;

	return true;
}


/*  A bus with only one PIC:  */
static void test_single(void)
{
	outb(PIC1, 0x13);
	outb(PIC1 + 1, BASE1);
	outb(PIC1 + 1, 0x01);

	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(cpu_irq, 1);
	CHECK_EQ(ack(), BASE1 + 5);
	CHECK_EQ(cpu_irq, 0);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1, EOI);

	/*  IRQ 2 is an input like the others:  */
	INTERRUPT_ASSERT(isa_irq[2]);
	CHECK_EQ(cpu_irq, 1);
	INTERRUPT_ASSERT(isa_irq[3]);
	CHECK_EQ(ack(), BASE1 + 2);
	INTERRUPT_DEASSERT(isa_irq[2]);
	outb(PIC1, EOI);
	CHECK_EQ(ack(), BASE1 + 3);
	INTERRUPT_DEASSERT(isa_irq[3]);
	outb(PIC1, EOI);
	CHECK_EQ(cpu_irq, 0);

	/*  There is no IRQ 8 to 15:  */
	INTERRUPT_ASSERT(isa_irq[12]);
	CHECK_EQ(cpu_irq, 0);
	INTERRUPT_DEASSERT(isa_irq[12]);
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
	emul = emul_new(NULL);

	if (new_machine("two", 0)) {
		test_init();
		test_nonspecific_eoi();
		test_poll();
		test_requests();
		test_level();
	}

	if (new_machine("single", BUS_ISA_NO_SECOND_PIC))
		test_single();

	return unit_result();
}
