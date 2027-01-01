/*
 *  Unit test of the UIP bit of the MC146818 (src/devices/dev_mc146818.c):
 *
 *  UIP is set 244 us before the update cycle, which takes 1984 us, once a
 *  second, and the registers have the new time when it is cleared (MC146818A
 *  datasheet, pp. 13 and 14). NetBSD/prep 2.1 doesn't find the chip if it is
 *  set at the first read, and waits for it for some 100 ms later.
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


static unsigned char rtc_read(int reg)
{
	unsigned char b = reg;

	cpu->memory_rw(cpu, cpu->mem, RTC, &b, 1, MEM_WRITE, PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, RTC + 1, &b, 1, MEM_READ, PHYSICAL);
	return b;
}

static void rtc_write(int reg, unsigned char value)
{
	unsigned char b = reg;

	cpu->memory_rw(cpu, cpu->mem, RTC, &b, 1, MEM_WRITE, PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, RTC + 1, &value, 1, MEM_WRITE, PHYSICAL);
}

static bool uip(void)
{
	return rtc_read(MC_REGA) & MC_REGA_UIP;
}


/*  Poll UIP every 4 us, as Linux does, until it changes to the value:  */
static void wait_for_uip(bool value)
{
	for (int i = 0; i < 5000000; i++) {
		if (uip() == value)
			return;
		clock_us += 4;
		if (cpu->cpu_family->arch == ARCH_MIPS)
			read_count();
	}
	CHECK(!"UIP is set at least every 20 s");
}


/*  The machine's RTC has the real UIP bit:  */
static void test_uip(void)
{
	int64_t t;
	int sec;

	/*  At the start of a second, and for most of it, it isn't set:  */
	CHECK(!uip());
	clock_us += 1000000 - 2232;
	CHECK(!uip());

	for (int i = 0; i < 3; i++) {
		sec = rtc_read(MC_SEC);
		wait_for_uip(true);
		CHECK_EQ(clock_us % 1000000, 1000000 - 2228);
		CHECK_EQ(rtc_read(MC_SEC), sec);
		t = clock_us;
		wait_for_uip(false);
		CHECK_EQ(clock_us - t, 2228);
		CHECK(rtc_read(MC_SEC) != sec);
	}

	/*  A guest that polls it sees it, even if the host was busy then. But
	    only once, and not if the guest did something else:  */
	clock_us += 950000;
	CHECK(!uip());
	clock_us += 60000;
	CHECK(uip());
	CHECK(!uip());
	clock_us += 1000000;
	CHECK(!uip());

	/*  SET stops the updates, and clears it:  */
	clock_us += 1000000 - 10000 - 1000;
	CHECK(uip());
	rtc_write(MC_REGB, MC_REGB_24HR | MC_REGB_SET);
	CHECK(!uip());
	rtc_write(MC_REGB, MC_REGB_24HR);
	CHECK(uip());
	clock_us += 1000;
	CHECK(!uip());
}


/*  A fast host: NetBSD/prep 2.1 reads it at most 1000000 times, and real reads
    take longer than a second in all. Returns whether that was enough.  */
static bool seen_in_a_million_polls(void)
{
	wait_for_uip(true);
	wait_for_uip(false);
	for (int i = 0; i < 1000000; i++)
		if (uip())
			return true;
	return false;
}


static bool setup(const char *machine_type, const char *filename)
{
	char type[20], irq[50];
	char *files[1] = { strdup(filename) };
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);

	strlcpy(type, machine_type, sizeof(type));
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}
	if (strcmp(type, "baremips") == 0) {
		m->cpu_name = strdup("5Kc");
		m->emulated_hz = HZ;
	}

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	snprintf(irq, sizeof(irq), "%s%s", cpu->path,
	    cpu->cpu_family->arch == ARCH_MIPS? ".2" : "");
	dev_mc146818_init(m, m->memory, RTC, irq, MC146818_PC_CMOS, 1);
	return true;
}


int main(void)
{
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

	/*  Other CPUs than MIPS have no count register:  */
	if (!setup("barem88k", "test/FileLoader_A.OUT_M88K"))
		return unit_result();
	test_uip();
	CHECK(seen_in_a_million_polls());

	if (!setup("baremips", "test/FileLoader_ELF_MIPS"))
		return unit_result();
	m = cpu->machine;
	test_uip();
	CHECK(!seen_in_a_million_polls());

	/*  Count follows the clock, so Linux finds the right speed:  */
	wait_for_uip(true);
	for (int i = 0; i < 5; i++) {
		t = clock_us;
		c = read_count();
		wait_for_uip(false);
		wait_for_uip(true);
		c = read_count() - c;
		CHECK_EQ(clock_us - t, 1000000);
		CHECK(c >= HZ - 100 && c <= HZ + 100);
	}

	/*  Otherwise, it finds a faster CPU, and its polling takes less of the
	    CPU's time:  */
	m->emulated_hz = 0;
	wait_for_uip(false);
	wait_for_uip(true);
	t = clock_us;
	wait_for_uip(false);
	wait_for_uip(true);
	CHECK_EQ(clock_us - t, 9000000);

	m->emulated_hz = HZ;
	cpu->cd.mips.cpu_type.exc_model = EXC3K;
	wait_for_uip(false);
	wait_for_uip(true);
	t = clock_us;
	wait_for_uip(false);
	wait_for_uip(true);
	CHECK_EQ(clock_us - t, 9000000);

	return unit_result();
}
