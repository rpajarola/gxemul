/*
 *  Unit test of the Jensen's interrupt acknowledge register (jensen_inta in
 *  src/devices/dev_jensen.c), mostly of spurious interrupts: ones whose
 *  request is gone when the CPU acknowledges it.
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

#include "unit.h"

#define	INTA		0x100000000ULL
#define	PORTBASE	0x10000000000ULL

#define	PIC1		0x20
#define	PIC2		0xa0

/*  The vectors, as the firmware sets them:  */
#define	BASE1		0x08
#define	BASE2		0x10

#define	EOI		0x20
#define	SPECIFIC_EOI	0x60
#define	READ_ISR	0x0b

extern struct settings *global_settings;

static struct cpu *cpu;
static struct pic8259_data *pic2;
static int irq_h1;		/*  the PICs' interrupt line to the CPU  */
static struct interrupt isa_irq[16];


static void cpu_irq_assert(struct interrupt *interrupt)
{
	if (interrupt->line == 1)
		irq_h1 = 1;
}

static void cpu_irq_deassert(struct interrupt *interrupt)
{
	if (interrupt->line == 1)
		irq_h1 = 0;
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

static uint8_t read_isr(int pic)
{
	outb(pic, READ_ISR);
	return inb(pic);
}


/*  Both INTA cycles. The first one has no data.  */
static uint8_t inta(void)
{
	uint8_t b = 0;

	memory_device_dispatch(cpu, cpu->mem, INTA, &b, 1, MEM_READ);
	CHECK_EQ(b, 0xff);
	memory_device_dispatch(cpu, cpu->mem, INTA, &b, 1, MEM_READ);
	return b;
}


static void pic_init(int pic, int base, int icw3)
{
	outb(pic, 0x11);
	outb(pic + 1, base);
	outb(pic + 1, icw3);
	outb(pic + 1, 0x01);
	outb(pic + 1, 0x00);
}


/*  Interrupts whose request is still there:  */
static void test_normal(void)
{
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 5);
	CHECK_EQ(read_isr(PIC1), 0x20);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1, EOI);
	CHECK_EQ(read_isr(PIC1), 0);

	/*  Real interrupts at the inputs that spurious ones use:  */
	INTERRUPT_ASSERT(isa_irq[7]);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0x80);
	INTERRUPT_DEASSERT(isa_irq[7]);
	outb(PIC1, EOI);

	INTERRUPT_ASSERT(isa_irq[15]);
	CHECK_EQ(inta(), BASE2 + 7);
	CHECK_EQ(read_isr(PIC1), 0x04);
	CHECK_EQ(read_isr(PIC2), 0x80);
	INTERRUPT_DEASSERT(isa_irq[15]);
	outb(PIC2, EOI);
	outb(PIC1, EOI);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);
	CHECK_EQ(irq_h1, 0);
}


/*  No request at all: IR7 of the first PIC, but not in service.  */
static void test_spurious_first(void)
{
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(irq_h1, 1);
	INTERRUPT_DEASSERT(isa_irq[5]);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);

	/*  The same with one of the second PIC's:  */
	INTERRUPT_ASSERT(isa_irq[12]);
	INTERRUPT_DEASSERT(isa_irq[12]);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);

	/*  A masked request doesn't count:  */
	outb(PIC1 + 1, 0x20);
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1 + 1, 0x00);
}


/*
 *  The request goes away after the first PIC has seen it, but before the
 *  second PIC is acknowledged: IR7 of the second PIC. That isn't in service,
 *  but the first PIC's IR2 is.
 */
static void test_spurious_second(void)
{
	/*  In the emulator, no time passes between the two PICs, so take the
	    request away behind the first one's back:  */
	INTERRUPT_ASSERT(isa_irq[12]);
	CHECK_EQ(irq_h1, 1);
	pic2->irr = 0;
	CHECK_EQ(inta(), BASE2 + 7);
	CHECK_EQ(read_isr(PIC1), 0x04);
	CHECK_EQ(read_isr(PIC2), 0);
	INTERRUPT_DEASSERT(isa_irq[12]);

	/*  So the handler sends an EOI only to the first PIC:  */
	outb(PIC1, EOI);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);
	CHECK_EQ(irq_h1, 0);
}


/*
 *  An 8259 doesn't keep a request whose input goes low before it is
 *  acknowledged. That includes the first PIC's IR2, from the second PIC.
 */
static void test_cascade_gone(void)
{
	/*  IRQ 11 waits while IRQ 10 is handled. The second PIC's EOI
	    requests an interrupt for it, but it is gone again before the
	    first PIC's EOI:  */
	INTERRUPT_ASSERT(isa_irq[10]);
	CHECK_EQ(inta(), BASE2 + 2);
	INTERRUPT_ASSERT(isa_irq[11]);
	outb(PIC2, EOI);
	INTERRUPT_DEASSERT(isa_irq[10]);
	INTERRUPT_DEASSERT(isa_irq[11]);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);

	/*  If it isn't gone, it does come after the first PIC's EOI:  */
	INTERRUPT_ASSERT(isa_irq[10]);
	CHECK_EQ(inta(), BASE2 + 2);
	INTERRUPT_ASSERT(isa_irq[11]);
	INTERRUPT_DEASSERT(isa_irq[10]);
	outb(PIC2, EOI);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE2 + 3);
	INTERRUPT_DEASSERT(isa_irq[11]);
	outb(PIC2, EOI);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);
}


/*  A non-specific EOI ends only the highest interrupt in service, which was
    acknowledged last.  */
static void test_eoi(void)
{
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(inta(), BASE1 + 5);
	INTERRUPT_ASSERT(isa_irq[3]);
	CHECK_EQ(inta(), BASE1 + 3);
	CHECK_EQ(read_isr(PIC1), 0x28);
	INTERRUPT_DEASSERT(isa_irq[3]);
	outb(PIC1, EOI);
	CHECK_EQ(read_isr(PIC1), 0x20);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1, EOI);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(irq_h1, 0);

	/*  With nothing in service, it does nothing. (Most machines never
	    have anything in service.)  */
	INTERRUPT_ASSERT(isa_irq[5]);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 5);
	INTERRUPT_DEASSERT(isa_irq[5]);

	/*  A specific EOI ends the one that it names:  */
	INTERRUPT_ASSERT(isa_irq[3]);
	CHECK_EQ(inta(), BASE1 + 3);
	INTERRUPT_DEASSERT(isa_irq[3]);
	outb(PIC1, SPECIFIC_EOI + 5);
	CHECK_EQ(read_isr(PIC1), 0x08);
	outb(PIC1, SPECIFIC_EOI + 3);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(irq_h1, 0);
}


/*  An interrupt in service holds back the ones of the same or a lower
    priority, until its EOI:  */
static void test_priority(void)
{
	/*  No second interrupt before the EOI, and the first one isn't
	    acknowledged again:  */
	INTERRUPT_ASSERT(isa_irq[5]);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 5);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0x20);

	/*  A lower one has to wait, also if the mask is written:  */
	INTERRUPT_ASSERT(isa_irq[6]);
	CHECK_EQ(irq_h1, 0);
	outb(PIC1 + 1, 0x40);
	outb(PIC1 + 1, 0x00);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(inta(), BASE1 + 7);
	CHECK_EQ(read_isr(PIC1), 0x20);

	/*  Not a higher one:  */
	INTERRUPT_ASSERT(isa_irq[3]);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 3);
	CHECK_EQ(read_isr(PIC1), 0x28);
	CHECK_EQ(irq_h1, 0);
	INTERRUPT_DEASSERT(isa_irq[3]);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
	INTERRUPT_DEASSERT(isa_irq[5]);
	outb(PIC1, EOI);

	/*  Now the lower one comes:  */
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 6);
	INTERRUPT_DEASSERT(isa_irq[6]);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(read_isr(PIC1), 0);
}


/*  The same with the second PIC, whose interrupts are the first one's IR2:  */
static void test_priority_second(void)
{
	INTERRUPT_ASSERT(isa_irq[12]);
	CHECK_EQ(inta(), BASE2 + 4);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(inta(), BASE1 + 7);

	/*  Even a higher one of the second PIC waits for the first PIC's EOI
	    (there is no special fully nested mode):  */
	INTERRUPT_ASSERT(isa_irq[14]);
	INTERRUPT_ASSERT(isa_irq[9]);
	CHECK_EQ(irq_h1, 0);

	/*  IRQ 3 is lower, IRQ 1 is higher than the first PIC's IR2:  */
	INTERRUPT_ASSERT(isa_irq[3]);
	CHECK_EQ(irq_h1, 0);
	INTERRUPT_ASSERT(isa_irq[1]);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 1);
	INTERRUPT_DEASSERT(isa_irq[1]);
	outb(PIC1, EOI);
	CHECK_EQ(read_isr(PIC1), 0x04);
	CHECK_EQ(irq_h1, 0);

	/*  After the first PIC's EOI, IRQ 9 interrupts IRQ 12:  */
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE2 + 1);
	CHECK_EQ(read_isr(PIC2), 0x12);
	INTERRUPT_DEASSERT(isa_irq[9]);
	outb(PIC2, EOI);
	CHECK_EQ(read_isr(PIC2), 0x10);
	outb(PIC1, EOI);

	/*  IRQ 14 still waits for IRQ 12, but IRQ 3 doesn't:  */
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE1 + 3);
	INTERRUPT_DEASSERT(isa_irq[3]);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
	INTERRUPT_DEASSERT(isa_irq[12]);
	outb(PIC2, EOI);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE2 + 6);
	INTERRUPT_DEASSERT(isa_irq[14]);
	outb(PIC2, EOI);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);
}


/*  All requests are there at the first acknowledge, which turns off the
    interrupt line to the CPU. Each one that has to wait gets its interrupt
    after the EOIs, in the order of the priorities.  */
static void test_all_waiting(int first_pic, int second_pic)
{
	static const int order[15] = { 0, 1, 8, 9, 10, 11, 12, 13, 14, 15,
	    3, 4, 5, 6, 7 };
	int i, irq;

	for (i = 0; i < 15; i++)
		INTERRUPT_ASSERT(isa_irq[order[i]]);

	for (i = 0; i < 15; i++) {
		irq = order[i];
		CHECK_EQ(irq_h1, 1);
		CHECK_EQ(inta(), irq < 8 ? BASE1 + irq : BASE2 + irq - 8);
		CHECK_EQ(irq_h1, 0);
		INTERRUPT_DEASSERT(isa_irq[irq]);
		CHECK_EQ(irq_h1, 0);
		if (irq < 8)
			outb(PIC1, EOI);
		else {
			outb(first_pic, EOI);
			outb(second_pic, EOI);
		}
	}

	CHECK_EQ(irq_h1, 0);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);
}


/*  An interrupt that the firmware left in service doesn't block the ones of
    an operating system that initializes the PICs again:  */
static void test_init(void)
{
	INTERRUPT_ASSERT(isa_irq[9]);
	CHECK_EQ(inta(), BASE2 + 1);
	INTERRUPT_ASSERT(isa_irq[1]);
	CHECK_EQ(inta(), BASE1 + 1);
	INTERRUPT_DEASSERT(isa_irq[9]);
	INTERRUPT_DEASSERT(isa_irq[1]);
	pic_init(PIC1, BASE1, 0x04);
	pic_init(PIC2, BASE2, 0x02);
	CHECK_EQ(read_isr(PIC1), 0);
	CHECK_EQ(read_isr(PIC2), 0);

	INTERRUPT_ASSERT(isa_irq[15]);
	CHECK_EQ(irq_h1, 1);
	CHECK_EQ(inta(), BASE2 + 7);
	INTERRUPT_DEASSERT(isa_irq[15]);
	outb(PIC2, EOI);
	outb(PIC1, EOI);
	CHECK_EQ(irq_h1, 0);
}


int main(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	static char cpu_irq[] = "test";
	char *files[1] = { program };
	char name[300];
	struct machine *m;
	struct emul *emul;
	struct interrupt templ;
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
	m = emul_add_machine(emul, NULL);

	/*  Any machine will do, and a real Jensen needs its firmware. The
	    loaded program isn't used.  */
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}
	m->cpu_name = strdup("88100");
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	for (i = 0; i < 6; i++) {
		snprintf(name, sizeof(name), "%s.%i", cpu_irq, i);
		memset(&templ, 0, sizeof(templ));
		templ.line = i;
		templ.name = name;
		templ.interrupt_assert = cpu_irq_assert;
		templ.interrupt_deassert = cpu_irq_deassert;
		interrupt_handler_register(&templ);
	}
	m->machine_type = MACHINE_JENSEN;	/*  for the clock chip  */
	dev_jensen_init(m, m->memory, 64 << 20, cpu_irq);
	pic2 = m->isa_pic_data.pic2;

	for (i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "%s.jensen.isa.%i", m->path, i);
		INTERRUPT_CONNECT(name, isa_irq[i]);
	}

	pic_init(PIC1, BASE1, 0x04);
	pic_init(PIC2, BASE2, 0x02);

	test_normal();
	test_spurious_first();
	test_spurious_second();
	test_cascade_gone();
	test_eoi();
	test_priority();
	test_priority_second();
	test_all_waiting(PIC2, PIC1);
	test_all_waiting(PIC1, PIC2);
	test_init();
	test_normal();

	return unit_result();
}
