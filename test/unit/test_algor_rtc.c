/*
 *  Unit test of the RTC's interrupt in the Algor P5064's LOCINT register
 *  (src/devices/dev_algor.c):
 *
 *  NetBSD/algor measures how fast the count register runs by polling LOCINT
 *  until the RTC's periodic interrupt comes, at 16 Hz. So it must come then,
 *  and not after some number of reads. The clock is this test's own.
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
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/algor_p5064reg.h"
#include "thirdparty/mc146818reg.h"

#include "unit.h"

#define	RTC		0x1d000070ULL
#define	REGB		(MC_REGB_SQWE | MC_REGB_BINARY | MC_REGB_24HR)

/*  In us:  */
#define	PERIOD		62500
#define	STEP		100

extern struct settings *global_settings;

static struct machine *m;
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


static uint8_t rtc_access(int reg, uint8_t value, int writeflag)
{
	uint8_t r = reg;

	cpu->memory_rw(cpu, cpu->mem, RTC, &r, 1, MEM_WRITE, PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, RTC + 1, &value, 1, writeflag, PHYSICAL);
	return value;
}

static void locint_write(uint32_t value)
{
	uint8_t b[4];

	memory_writemax64(cpu, b, 4, value);
	cpu->memory_rw(cpu, cpu->mem, P5064_LOCINT, b, 4, MEM_WRITE, PHYSICAL);
}

static bool rtc_pending(void)
{
	uint8_t b[4];

	cpu->memory_rw(cpu, cpu->mem, P5064_LOCINT, b, 4, MEM_READ, PHYSICAL);
	return memory_readmax64(cpu, b, 4) & LOCINT_RTC;
}

static uint32_t read_count(void)
{
	uint64_t c;

	coproc_register_read(cpu, cpu->cd.mips.coproc[0], COP0_COUNT, &c, 0);
	return c;
}

/*  Let time pass, and the devices see it:  */
static void step(void)
{
	clock_us += STEP;
	for (int i = 0; i < m->tick_functions.n_entries; i++)
		m->tick_functions.f[i](cpu, m->tick_functions.extra[i]);
}


int main(void)
{
	static char program[] = "test/FileLoader_ELF_MIPS", type[] = "algor";
	static char subtype[] = "p5064";
	char *files[1] = { program };
	int64_t t;
	uint32_t c, expected;
	int early = 0;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();

	m = emul_add_machine(emul_new(NULL), NULL);
	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	/*  As NetBSD's algor_p5064_cal_timer():  */
	rtc_access(MC_REGB, REGB, MEM_WRITE);
	rtc_access(MC_REGA, MC_BASE_32_KHz | MC_RATE_16_Hz, MEM_WRITE);
	locint_write(LOCINT_RTC);

	for (int i = 0; i < 4; i++) {
		rtc_access(MC_REGB, REGB | MC_REGB_PIE, MEM_WRITE);
		t = clock_us;
		c = read_count();
		while (!rtc_pending() && clock_us < t + 10 * PERIOD)
			step();
		c = read_count() - c;
		CHECK_EQ(clock_us - t, PERIOD);
		expected = (int64_t) m->emulated_hz * PERIOD / 1000000;
		CHECK(c >= expected - 1000 && c <= expected + 1000);

		/*  Reading LOCINT doesn't end the request, but C does:  */
		CHECK(rtc_pending());
		rtc_access(MC_REGC, 0, MEM_READ);
		CHECK(!rtc_pending());
		rtc_access(MC_REGB, REGB, MEM_WRITE);
	}

	/*  The number of reads doesn't matter:  */
	rtc_access(MC_REGB, REGB | MC_REGB_PIE, MEM_WRITE);
	for (int i = 0; i < 70000; i++)
		early += rtc_pending();
	CHECK_EQ(early, 0);

	/*  Masked, the request isn't seen, but it isn't lost:  */
	locint_write(0);
	t = clock_us;
	while (clock_us < t + PERIOD)
		step();
	CHECK(!rtc_pending());
	locint_write(LOCINT_COM1);
	CHECK(!rtc_pending());
	locint_write(LOCINT_RTC);
	CHECK(rtc_pending());

	/*  Disabling the interrupt in the RTC ends the request, too:  */
	rtc_access(MC_REGB, REGB, MEM_WRITE);
	CHECK(!rtc_pending());

	return unit_result();
}
