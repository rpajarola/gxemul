/*
 *  Unit test of the UIP bit of the MC146818 (src/devices/dev_mc146818.c):
 *
 *  Linux measures how fast the MIPS count register runs from one UIP bit to
 *  the next, and expects that this is a second. So where count follows the
 *  host's clock, it must be. The clock is this test's own.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "console.h"
#include "cop0.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "mips_cpu_types.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/mc146818reg.h"

#include "unit.h"

#define	RTC		0x18000070ULL
#define	HZ		33000000

extern struct settings *global_settings;

static struct cpu *cpu;

/*  The host's clock, in us, used instead of the C library's:  */
static int64_t clock_us = 1000000000000000LL;

int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	tv->tv_sec = clock_us / 1000000;
	tv->tv_usec = clock_us % 1000000;
	return 0;
}

time_t time(time_t *t)
{
	if (t != NULL)
		*t = clock_us / 1000000;
	return clock_us / 1000000;
}


static uint32_t read_count(void)
{
	uint64_t c;

	coproc_register_read(cpu, cpu->cd.mips.coproc[0], COP0_COUNT, &c, 0);
	return c;
}


/*  Poll UIP every 100 us, as Linux does, but only until it has been set:  */
static void wait_for_uip(void)
{
	unsigned char b;

	for (int i = 0; i < 200000; i++) {
		b = MC_REGA;
		cpu->memory_rw(cpu, cpu->mem, RTC, &b, 1, MEM_WRITE, PHYSICAL);
		cpu->memory_rw(cpu, cpu->mem, RTC + 1, &b, 1, MEM_READ,
		    PHYSICAL);
		if (b & MC_REGA_UIP)
			return;
		clock_us += 100;
		read_count();
	}
	CHECK(!"UIP is set at least every 20 s");
}


int main(void)
{
	static char program[] = "test/FileLoader_ELF_MIPS", type[] = "baremips";
	char *files[1] = { program }, irq[] = "machine[0].cpu[0].2";
	struct machine *m;
	int64_t t;
	uint32_t c;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();

	m = emul_add_machine(emul_new(NULL), NULL);
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}
	m->cpu_name = strdup("5Kc");
	m->emulated_hz = HZ;

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];
	dev_mc146818_init(m, m->memory, RTC, irq, MC146818_PC_CMOS, 1);

	/*  Count follows the clock, so Linux finds the right speed:  */
	wait_for_uip();
	for (int i = 0; i < 5; i++) {
		t = clock_us;
		c = read_count();
		clock_us += 100;
		wait_for_uip();
		c = read_count() - c;
		CHECK_EQ(clock_us - t, 1000000);
		CHECK(c >= HZ - 100 && c <= HZ + 100);
	}

	/*  Otherwise, it finds a faster CPU, and its polling takes less of the
	    CPU's time:  */
	m->emulated_hz = 0;
	wait_for_uip();
	t = clock_us;
	clock_us += 100;
	wait_for_uip();
	CHECK_EQ(clock_us - t, 9000000);

	m->emulated_hz = HZ;
	cpu->cd.mips.cpu_type.exc_model = EXC3K;
	wait_for_uip();
	t = clock_us;
	clock_us += 100;
	wait_for_uip();
	CHECK_EQ(clock_us - t, 9000000);

	return unit_result();
}
