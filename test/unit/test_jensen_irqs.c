/*
 *  Unit test of when the Jensen's EISA cards interrupt: the DE422 after INIT
 *  (src/devices/dev_de422.c), and the AHA-1742A after a command
 *  (src/devices/dev_aha1742.c).
 *
 *  Real cards need some time for that. The firmware's power-up tests don't
 *  survive an interrupt that comes in the first few instructions after they
 *  wrote to the card.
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
#include "net.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	CODE		0x20000
#define	PORTBASE	0x40000000
#define	MEMBASE		0x50000000
#define	SLOT		3

#define	NICSR		0x00
#define	RDP		0x04
#define	RAP		0x06

#define	AHA_BASE	0x60000000
#define	AHA_INTDEF	0x42
#define	AHA_ATTN	0x54
#define	AHA_G2CNTRL	0x55
#define	AHA_G2STAT	0x57
#define	CLEAR_EISA_INT	0x40
#define	INT_PEND	0x02

/*  CSR0 bits:  */
#define	INIT		0x0001
#define	STOP		0x0004
#define	INEA		0x0040
#define	INTR		0x0080
#define	IDON		0x0100

extern struct settings *global_settings;

static struct cpu *cpu;
static int irq;


static void irq_assert(struct interrupt *interrupt)
{
	irq = interrupt->line;
}

static void irq_deassert(struct interrupt *interrupt)
{
	if (irq == (int) interrupt->line)
		irq = 0;
}


/*  Like the Jensen's bridge, a byte at a time:  */
static uint8_t access_byte(int reg, uint8_t b, int writeflag)
{
	memory_device_dispatch(cpu, cpu->mem, PORTBASE + SLOT * 0x1000 +
	    0xc00 + reg, &b, 1, writeflag);
	return b;
}

static void write_reg(int reg, uint16_t v)
{
	access_byte(reg, v & 0xff, MEM_WRITE);
	access_byte(reg + 1, v >> 8, MEM_WRITE);
}

static uint16_t read_reg(int reg)
{
	uint16_t v = access_byte(reg, 0, MEM_READ);
	return v | (access_byte(reg + 1, 0, MEM_READ) << 8);
}


static uint8_t aha_access(int reg, uint8_t b, int writeflag)
{
	memory_device_dispatch(cpu, cpu->mem, AHA_BASE + reg, &b, 1, writeflag);
	return b;
}


/*  Runs until there is an interrupt, and returns after how many
    instructions it came:  */
static int64_t run_until_irq(void)
{
	int64_t start = cpu->ninstrs;
	int i;

	for (i = 0; i < 10 && irq == 0; i++)
		machine_run(cpu->machine);
	return cpu->ninstrs - start;
}


/*  The firmware needs about 40 instructions until it can take the interrupt,
    and a clock interrupt may come in between. It waits for 100 us, or 15000
    clock cycles.  */
static void check_delay(int64_t n)
{
	CHECK(n >= 200);
	CHECK(n <= 2000);
}


static void test_init(void)
{
	int64_t n;

	write_reg(RAP, 0);
	write_reg(RDP, STOP);
	write_reg(RDP, INEA);
	CHECK_EQ(irq, 0);

	write_reg(RDP, INEA | INIT);
	CHECK_EQ(irq, 0);
	n = run_until_irq();
	CHECK_EQ(irq, 5);
	check_delay(n);
	CHECK_EQ(read_reg(RDP) & (IDON | INTR), IDON | INTR);

	write_reg(RDP, IDON | INEA);
	CHECK_EQ(irq, 0);
}


/*  What stops the interrupt during INIT, and what doesn't:  */
static void test_during_init(void)
{
	/*  STOP:  */
	write_reg(RDP, STOP);
	write_reg(RDP, INEA | INIT);
	write_reg(RDP, STOP);
	run_until_irq();
	CHECK_EQ(irq, 0);

	/*  The card's own interrupt mask:  */
	write_reg(RDP, INEA | INIT);
	write_reg(NICSR, 0x0006);
	run_until_irq();
	CHECK_EQ(irq, 0);
	write_reg(NICSR, 0x0002);
	CHECK_EQ(irq, 5);

	/*  An interrupt that is there already stays:  */
	write_reg(RDP, INEA | INIT);
	CHECK_EQ(irq, 5);
	write_reg(RDP, STOP);
	CHECK_EQ(irq, 0);
}


static void test_aha1742(void)
{
	int64_t n;

	/*  An immediate command to target 7, on IRQ 12:  */
	aha_access(AHA_INTDEF, 0x13, MEM_WRITE);
	aha_access(AHA_ATTN, 0x17, MEM_WRITE);
	CHECK_EQ(irq, 0);
	n = run_until_irq();
	CHECK_EQ(irq, 12);
	check_delay(n);
	CHECK(aha_access(AHA_G2STAT, 0, MEM_READ) & INT_PEND);

	/*  The end of a second command waits until the first interrupt has
	    been cleared:  */
	aha_access(AHA_ATTN, 0x17, MEM_WRITE);
	aha_access(AHA_G2CNTRL, CLEAR_EISA_INT, MEM_WRITE);
	CHECK_EQ(irq, 12);
	aha_access(AHA_G2CNTRL, CLEAR_EISA_INT, MEM_WRITE);
	CHECK_EQ(irq, 0);

	/*  No interrupt if the host was faster:  */
	aha_access(AHA_ATTN, 0x17, MEM_WRITE);
	CHECK(aha_access(AHA_G2STAT, 0, MEM_READ) & INT_PEND);
	aha_access(AHA_G2CNTRL, CLEAR_EISA_INT, MEM_WRITE);
	run_until_irq();
	CHECK_EQ(irq, 0);
}


int main(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	unsigned char buf[4];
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
	emul->net = net_init(emul, NET_INIT_FLAG_GATEWAY, NULL,
	    NET_DEFAULT_IPV4_MASK, NET_DEFAULT_IPV4_LEN, NULL, NULL, 0, 0,
	    NULL);
	m = emul_add_machine(emul, NULL);

	/*  Any machine will do; the loaded program isn't used.  */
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

	for (i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "test.isa.%i", i);
		memset(&templ, 0, sizeof(templ));
		templ.line = i;
		templ.name = name;
		templ.interrupt_assert = irq_assert;
		templ.interrupt_deassert = irq_deassert;
		interrupt_handler_register(&templ);
	}
	dev_de422_init(m, m->memory, PORTBASE, MEMBASE, SLOT, "test");
	dev_aha1742_init(m, m->memory, AHA_BASE, "test");

	/*  An endless loop of or r0,r0,r0 and br:  */
	memory_writemax64(cpu, buf, 4, 0xf4005800);
	for (i = 0; i < 16; i++)
		cpu->memory_rw(cpu, cpu->mem, CODE + 4 * i, buf, 4, MEM_WRITE,
		    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	memory_writemax64(cpu, buf, 4, 0xc3fffff0);
	cpu->memory_rw(cpu, cpu->mem, CODE + 4 * i, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = CODE;
	cpu->running = true;

	write_reg(NICSR, 0x0002);	/*  IEN  */
	test_init();
	test_during_init();
	test_init();
	test_aha1742();

	return unit_result();
}
