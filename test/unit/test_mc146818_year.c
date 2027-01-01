/*
 *  Unit test of the year in the MC146818 (src/devices/dev_mc146818.c) of the
 *  Malta and Algor boards, a Jazz machine, and a DECstation:
 *
 *  Linux on Malta stores the last two digits, and NetBSD counts from 1920, and
 *  doesn't accept anything else. NetBSD sets SQWE and binary mode first, Linux
 *  2.6 binary mode, and Linux 3.16 BCD. The clock is this test's own.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/mc146818reg.h"

#include "unit.h"

#define	MALTA_RTC	0x18000070ULL
#define	ALGOR_RTC	0x1d000070ULL
#define	JAZZ_RTC	0x80004000ULL
#define	DEC_RTC		0x1fe80000ULL
#define	NETBSD		(MC_REGB_SQWE | MC_REGB_BINARY | MC_REGB_24HR)

extern struct settings *global_settings;

static struct emul *emul;
static struct cpu *cpu;

/*  The host's clock, used instead of the C library's:  */
static time_t clock_s;

int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	tv->tv_sec = clock_s;
	tv->tv_usec = 0;
	return 0;
}

time_t time(time_t *t)
{
	if (t != NULL)
		*t = clock_s;
	return clock_s;
}


static int rtc(uint64_t addr, int reg, int value, int writeflag)
{
	unsigned char r = reg, b = value;

	cpu->memory_rw(cpu, cpu->mem, addr, &r, 1, MEM_WRITE, PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, addr + 1, &b, 1, writeflag, PHYSICAL);
	return b;
}

static int dec_rtc(int reg)
{
	unsigned char b;

	cpu->memory_rw(cpu, cpu->mem, DEC_RTC + reg * 4, &b, 1, MEM_READ,
	    PHYSICAL);
	return b;
}


static bool setup(const char *machine_type, const char *machine_subtype)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	char type[20], subtype[20], *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);

	strlcpy(type, machine_type, sizeof(type));
	strlcpy(subtype, machine_subtype, sizeof(subtype));

	/*  The loaded program isn't used, but there must be one.  */
	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype) || !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	return true;
}


int main(void)
{
	static const struct { time_t t; int year; } dates[] = {
		{ 915148800, 1999 }, { 946684800, 2000 }, { 1798761600, 2027 } };
	size_t i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();
	emul = emul_new(NULL);

	for (i = 0; i < sizeof(dates) / sizeof(dates[0]); i++) {
		if (!setup("evbmips", "malta"))
			return unit_result();
		int y = dates[i].year, yy = y % 100;
		clock_s = dates[i].t;

		/*  Linux 2.6, and 3.16:  */
		rtc(MALTA_RTC, MC_REGB, MC_REGB_24HR | MC_REGB_BINARY,
		    MEM_WRITE);
		CHECK_EQ(rtc(MALTA_RTC, MC_YEAR, 0, MEM_READ), yy);
		rtc(MALTA_RTC, MC_REGB, MC_REGB_24HR, MEM_WRITE);
		CHECK_EQ(rtc(MALTA_RTC, MC_YEAR, 0, MEM_READ),
		    yy / 10 * 16 + yy % 10);

		/*  NetBSD:  */
		rtc(MALTA_RTC, MC_REGB, NETBSD, MEM_WRITE);
		CHECK_EQ(rtc(MALTA_RTC, MC_YEAR, 0, MEM_READ) + 1920, y);

		/*  It is what the guest writes:  */
		rtc(MALTA_RTC, MC_REGB, NETBSD | MC_REGB_SET, MEM_WRITE);
		rtc(MALTA_RTC, MC_YEAR, y + 1 - 1920, MEM_WRITE);
		CHECK_EQ(rtc(MALTA_RTC, MC_YEAR, 0, MEM_READ), y + 1 - 1920);
		rtc(MALTA_RTC, MC_REGB, NETBSD, MEM_WRITE);
		CHECK_EQ(rtc(MALTA_RTC, MC_YEAR, 0, MEM_READ) + 1920, y + 1);
	}

	if (!setup("algor", "p5064"))
		return unit_result();
	for (i = 0; i < sizeof(dates) / sizeof(dates[0]); i++) {
		clock_s = dates[i].t;
		rtc(ALGOR_RTC, MC_REGB, NETBSD, MEM_WRITE);
		CHECK_EQ(rtc(ALGOR_RTC, MC_YEAR, 0, MEM_READ) + 1920,
		    dates[i].year);
	}

	/*  Jazz counts from 1980. The register number is at 0x90000070, where
	    this CPU has its PROM in the unmapped address space:  */
	if (!setup("arc", "pica"))
		return unit_result();
	for (i = 0; i < sizeof(dates) / sizeof(dates[0]); i++) {
		unsigned char b = MC_YEAR;
		clock_s = dates[i].t;
		cpu->memory_rw(cpu, cpu->mem, 0x90000070ULL, &b, 1, MEM_WRITE,
		    PHYSICAL);
		cpu->memory_rw(cpu, cpu->mem, JAZZ_RTC, &b, 1, MEM_READ,
		    PHYSICAL);
		CHECK_EQ(b + 1980, dates[i].year);
	}

	/*  DECstations always have 72, and Linux has the year in 63:  */
	if (!setup("decstation", "5000/200"))
		return unit_result();
	CHECK_EQ(dec_rtc(MC_YEAR), 72);
	CHECK_EQ(dec_rtc(63), 27);

	return unit_result();
}
