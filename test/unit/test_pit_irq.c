/*
 *  Unit test of the interrupts of the 8253 timer (src/devices/dev_8253.c) on
 *  an ISA bus: they come at the programmed rate, however often the device's
 *  tick function runs. The time is the host's.
 */

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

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
#define	PIT_COUNTER0	0x40
#define	PIT_MODE	0x43

/*  Counter 0, 16 bits:  */
#define	RATE_GENERATOR	0x34
#define	ONE_SHOT	0x30	/*  mode 0  */
#define	SW_STROBE	0x38	/*  mode 4  */

#define	EOI		0x20
#define	BASE		0x20

#define	PIT_HZ		1193182

extern struct settings *global_settings;

static struct machine *machine;
static struct cpu *cpu;
static int cpu_irq;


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

static void set_timer(int mode, int count)
{
	outb(PIT_MODE, mode);
	outb(PIT_COUNTER0, count & 0xff);
	outb(PIT_COUNTER0, count >> 8);
}


static double now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec * 0.000001;
}


/*  Runs the devices' tick functions for some time, many times more often than
    the timer ends. Returns the number of interrupts that the CPU got.  */
static int run(double seconds)
{
	double end = now() + seconds;
	int i, n = 0;

	while (now() < end) {
		for (i = 0; i < machine->tick_functions.n_entries; i++)
			machine->tick_functions.f[i](cpu,
			    machine->tick_functions.extra[i]);

		if (cpu_irq) {
			CHECK_EQ(pic8259_acknowledge(
			    machine->isa_pic_data.pic1,
			    machine->isa_pic_data.pic2), BASE);
			outb(PIC1, EOI);
			n ++;
		}

		usleep(100);
	}

	return n;
}


static bool new_machine(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k", path[] = "test";
	char *files[1] = { program };
	struct interrupt templ;

	/*  Any machine will do. The loaded program isn't used.  */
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

	memset(&templ, 0, sizeof(templ));
	templ.name = path;
	templ.interrupt_assert = cpu_irq_assert;
	templ.interrupt_deassert = cpu_irq_deassert;
	interrupt_handler_register(&templ);
	machine->machine_type = MACHINE_EVBMIPS;
	bus_isa_init(machine, path, 0, PORTBASE, MEMBASE);

	return true;
}


int main(void)
{
	double start;
	int n;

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
	timer_start();

	/*  Only the timer's interrupt:  */
	outb(PIC1, 0x11);
	outb(PIC1 + 1, BASE);
	outb(PIC1 + 1, 0x04);
	outb(PIC1 + 1, 0x01);
	outb(PIC1 + 1, 0xfe);

	/*  Nothing before it is set:  */
	CHECK_EQ(run(0.1), 0);

	/*  100 Hz, with some room for the timers of a busy host:  */
	set_timer(RATE_GENERATOR, PIT_HZ / 100);
	start = now();
	n = run(1.5);
	CHECK(n >= 100 * (now() - start) * 0.6);
	CHECK(n <= 100 * (now() - start) * 1.4);

	/*  The ones that the CPU doesn't want are lost, except for one:  */
	outb(PIC1 + 1, 0xff);
	run(0.5);
	set_timer(RATE_GENERATOR, 0);	/*  18.2 Hz  */
	outb(PIC1 + 1, 0xfe);
	n = run(0.01);
	CHECK(n >= 1 && n <= 2);

	/*  The one-shot modes interrupt once, and not too early:  */
	run(0.1);
	set_timer(ONE_SHOT, 0);	/*  55 ms  */
	CHECK_EQ(run(0.005), 0);
	CHECK_EQ(run(0.3), 1);
	CHECK_EQ(run(0.1), 0);
	set_timer(SW_STROBE, PIT_HZ / 1000);
	CHECK_EQ(run(0.1), 1);

	timer_stop();

	return unit_result();
}
