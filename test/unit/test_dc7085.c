/*
 *  Unit test of the master clear of the DC7085 serial controller
 *  (src/devices/dev_dc7085.c): it turns the transmitters off, and empties the
 *  receive silo. With a line left enabled, Sprite got transmitter interrupts
 *  without end after a reboot.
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

#include "thirdparty/dc7085.h"

#include "unit.h"

#define	DC		0x20000000ULL

#define	DC_CSR		0x00
#define	DC_RBUF		0x08
#define	DC_TCR		0x10
#define	DC_TDR		0x18

#define	TCR_ENABLES	(TCR_EN0 | TCR_EN1 | TCR_EN2 | TCR_EN3)
#define	TCR_MODEM	(TCR_DTR2 | TCR_DTR3 | TCR_RTS2 | TCR_RTS3)

extern struct settings *global_settings;

static struct cpu *cpu;
static int irq;


static void irq_assert(struct interrupt *interrupt)
{
	irq = 1;
}

static void irq_deassert(struct interrupt *interrupt)
{
	irq = 0;
}


static void put(int reg, uint16_t value)
{
	unsigned char data[2];

	memory_writemax64(cpu, data, 2, value);
	memory_device_dispatch(cpu, cpu->mem, DC + reg, data, 2, MEM_WRITE);
}


static uint16_t get(int reg)
{
	unsigned char data[2] = { 0, 0 };

	memory_device_dispatch(cpu, cpu->mem, DC + reg, data, 2, MEM_READ);
	return memory_readmax64(cpu, data, 2);
}


/*  Writes which don't change anything, but let the device do its work:  */
static void ticks(void)
{
	int i;

	for (i = 0; i < 10; i++)
		put(DC_CSR, get(DC_CSR) & (CSR_TIE | CSR_RIE | CSR_MSE |
		    CSR_MAINT));
}


static void test_transmitters(int line)
{
	int failed = unit_n_failed;

	/*  An enabled line is ready to transmit:  */
	put(DC_CSR, CSR_CLR);
	put(DC_CSR, CSR_MSE | CSR_TIE);
	put(DC_TCR, TCR_MODEM | (1 << line));
	ticks();
	CHECK_EQ(irq, 1);
	CHECK_EQ(get(DC_CSR) & (CSR_TRDY | CSR_TX_LINE_NUM),
	    CSR_TRDY | (line << 8));

	/*  Not after a master clear, also if interrupts are enabled again. The
	    modem control bits stay.  */
	put(DC_CSR, CSR_CLR);
	CHECK_EQ(irq, 0);
	CHECK_EQ(get(DC_CSR), 0);
	CHECK_EQ(get(DC_TCR), TCR_MODEM);
	put(DC_CSR, CSR_MSE | CSR_TIE);
	ticks();
	CHECK_EQ(irq, 0);
	CHECK_EQ(get(DC_CSR), CSR_MSE | CSR_TIE);

	/*  The same if one write clears it and enables interrupts:  */
	put(DC_TCR, TCR_ENABLES);
	ticks();
	CHECK_EQ(irq, 1);
	put(DC_CSR, CSR_CLR | CSR_MSE | CSR_TIE);
	ticks();
	CHECK_EQ(irq, 0);
	CHECK_EQ(get(DC_TCR), 0);

	/*  The line works when it is enabled again:  */
	put(DC_TCR, 1 << line);
	ticks();
	CHECK_EQ(irq, 1);
	CHECK_EQ(get(DC_CSR) & (CSR_TRDY | CSR_TX_LINE_NUM),
	    CSR_TRDY | (line << 8));

	if (unit_n_failed != failed)
		printf("    ^ line %i\n", line);
}


/*  In maintenance mode, a transmitted character is received again.  */
static void test_receiver(void)
{
	int i;

	for (i = 0; i <= 1; i++) {
		put(DC_CSR, CSR_CLR);
		put(DC_CSR, CSR_MSE | CSR_MAINT | CSR_RIE);
		put(DC_TCR, TCR_EN1);
		ticks();
		put(DC_TDR, 0x42);
		put(DC_TCR, 0);
		ticks();
		CHECK_EQ(irq, 1);
		CHECK_EQ(get(DC_CSR) & CSR_RDONE, CSR_RDONE);

		if (i == 0) {
			CHECK_EQ(get(DC_RBUF), RBUF_DVAL |
			    (1 << RBUF_LINE_NUM_SHIFT) | 0x42);
			continue;
		}

		/*  A master clear loses it:  */
		put(DC_CSR, CSR_CLR);
		put(DC_CSR, CSR_MSE | CSR_MAINT | CSR_RIE);
		ticks();
		CHECK_EQ(irq, 0);
		CHECK_EQ(get(DC_CSR) & CSR_RDONE, 0);
		CHECK_EQ(get(DC_RBUF) & RBUF_DVAL, 0);
	}
}


int main(void)
{
	static char program[] = "0x80010000:0:0x80010000:test/FileLoader_NonsenseFile";
	static char type[] = "testmips";
	static char irq_name[] = "test.dc";
	char *files[1] = { program };
	struct interrupt templ;
	struct machine *m;
	struct emul *emul;
	int line;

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

	/*  Any machine will do. The loaded program isn't used.  */
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype) ||
	    !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	memset(&templ, 0, sizeof(templ));
	templ.name = irq_name;
	templ.interrupt_assert = irq_assert;
	templ.interrupt_deassert = irq_deassert;
	interrupt_handler_register(&templ);
	dev_dc7085_init(m, m->memory, DC, irq_name, 0);

	for (line = 0; line < 4; line++)
		test_transmitters(line);
	test_receiver();

	return unit_result();
}
