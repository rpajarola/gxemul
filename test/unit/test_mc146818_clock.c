/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  Unit test of the clock and the interrupt flags of the MC146818
 *  (src/devices/dev_mc146818.c):
 *
 *  Page numbers are those of the MC146818A datasheet. The clock is this test's
 *  own.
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
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/mc146818reg.h"

#include "unit.h"

#define	RTC		0x18000070ULL
#define	BCD24		MC_REGB_24HR
#define	BIN24		(MC_REGB_24HR | MC_REGB_BINARY)
#define	to_bcd(x)	((x) / 10 * 16 + (x) % 10)
#define	SECOND		1000000LL
#define	SGI_RTC		0x1f3a0000ULL
#define	SGI_CENTURY	72

extern struct settings *global_settings;

static struct cpu *cpu;
static struct machine *m;
static bool irq;

/*  The host's clock, in us, used instead of the C library's. It starts at
    2027-01-01 00:00:00.  */
static int64_t clock_us = 1798761600000000LL;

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


static void irq_assert(struct interrupt *interrupt)
{
	irq = true;
}

static void irq_deassert(struct interrupt *interrupt)
{
	irq = false;
}


static int rd(int reg)
{
	unsigned char b = reg;

	cpu->memory_rw(cpu, cpu->mem, RTC, &b, 1, MEM_WRITE, PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, RTC + 1, &b, 1, MEM_READ, PHYSICAL);
	return b;
}

static void wr(int reg, int value)
{
	unsigned char b = reg, v = value;

	cpu->memory_rw(cpu, cpu->mem, RTC, &b, 1, MEM_WRITE, PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, RTC + 1, &v, 1, MEM_WRITE, PHYSICAL);
}

/*  Let some time pass:  */
static void run(int64_t us)
{
	int n = m->tick_functions.n_entries - 1;

	clock_us += us;
	m->tick_functions.f[n](cpu, m->tick_functions.extra[n]);
}

static void check_time(int year, int month, int day, int h, int min, int s)
{
	CHECK_EQ(rd(MC_YEAR), year);
	CHECK_EQ(rd(MC_MONTH), month);
	CHECK_EQ(rd(MC_DOM), day);
	CHECK_EQ(rd(MC_HOUR), h);
	CHECK_EQ(rd(MC_MIN), min);
	CHECK_EQ(rd(MC_SEC), s);
}

static void set_time(int year, int month, int day, int h, int min, int s)
{
	wr(MC_YEAR, year);
	wr(MC_MONTH, month);
	wr(MC_DOM, day);
	wr(MC_HOUR, h);
	wr(MC_MIN, min);
	wr(MC_SEC, s);
}


/*
 *  PF and UF are set whether or not their interrupts are enabled, and IRQF only
 *  if they are (pp. 15 and 16). Nothing else sets them.
 */
static void test_flags(void)
{
	int i;

	/*  No periodic rate, so PF is never set:  */
	wr(MC_REGA, MC_BASE_32_KHz | MC_RATE_NONE);
	wr(MC_REGB, BCD24);
	run(SECOND);
	rd(MC_REGC);
	for (i = 0; i < 20; i++) {
		CHECK_EQ(rd(MC_REGC), 0);
		run(SECOND);
		rd(MC_REGA);
		CHECK(!irq);
		CHECK_EQ(rd(MC_REGC), MC_REGC_UF);
	}

	/*  UIE, also if UF is set already:  */
	run(SECOND);
	CHECK(!irq);
	wr(MC_REGB, BCD24 | MC_REGB_UIE);
	CHECK(irq);
	wr(MC_REGB, BCD24);
	CHECK(!irq);
	wr(MC_REGB, BCD24 | MC_REGB_UIE);
	CHECK(irq);
	CHECK_EQ(rd(MC_REGC), MC_REGC_UF | MC_REGC_IRQF);
	CHECK(!irq);
	CHECK_EQ(rd(MC_REGC), 0);

	/*  PIE:  */
	wr(MC_REGB, BCD24);
	wr(MC_REGA, MC_BASE_32_KHz | MC_RATE_16_Hz);
	run(SECOND / 16);
	CHECK(!irq);
	CHECK_EQ(rd(MC_REGC), MC_REGC_PF);
	wr(MC_REGB, BCD24 | MC_REGB_PIE);
	run(SECOND / 16);
	CHECK(irq);
	CHECK_EQ(rd(MC_REGC), MC_REGC_PF | MC_REGC_IRQF);
	CHECK(!irq);
	run(1000);
	CHECK_EQ(rd(MC_REGC), 0);

	/*  C and D are read-only:  */
	wr(MC_REGC, 0xff);
	CHECK_EQ(rd(MC_REGC), 0);
	wr(MC_REGD, 0x7f);
	CHECK_EQ(rd(MC_REGD), MC_REGD_VRT);

	/*  A reset of the divider stops the periods, too (p. 12):  */
	wr(MC_REGB, BCD24);
	wr(MC_REGA, MC_BASE_RESET | MC_RATE_16_Hz);
	run(SECOND * 2);
	CHECK_EQ(rd(MC_REGC), 0);
	wr(MC_REGA, MC_BASE_32_KHz | MC_RATE_16_Hz);
	run(1000);
	CHECK_EQ(rd(MC_REGC), 0);
	run(SECOND / 16);
	CHECK_EQ(rd(MC_REGC), MC_REGC_PF);
	wr(MC_REGA, MC_BASE_32_KHz | MC_RATE_NONE);
}


/*  Until the guest sets it, the clock has the host's time, unless it has been
    stopped:  */
static void test_stop(void)
{
	static const int reset[2] = { MC_BASE_NONE, MC_BASE_RESET };
	int i;

	run(250000);
	rd(MC_REGC);
	check_time(0x27, 1, 1, 0, 0, 0);

	wr(MC_REGB, BCD24 | MC_REGB_SET);
	run(SECOND * 10);
	CHECK(!(rd(MC_REGC) & MC_REGC_UF));
	check_time(0x27, 1, 1, 0, 0, 0);
	wr(MC_REGB, BCD24);
	check_time(0x27, 1, 1, 0, 0, 0);
	/*  SET doesn't change when the updates come:  */
	run(SECOND * 3 / 4 - 1);
	CHECK_EQ(rd(MC_SEC), 0);
	CHECK(rd(MC_REGA) & MC_REGA_UIP);
	run(1);
	CHECK_EQ(rd(MC_SEC), 1);
	CHECK(rd(MC_REGC) & MC_REGC_UF);

	/*  Both values hold the divider in reset (table 4). The first update
	    comes half a second after it (p. 13).  */
	for (i = 0; i < 2; i++) {
		rd(MC_REGC);
		wr(MC_REGA, reset[i]);
		run(SECOND - 1000);
		CHECK(!(rd(MC_REGA) & MC_REGA_UIP));
		run(SECOND * 9 + 124000);
		CHECK_EQ(rd(MC_REGC), 0);
		CHECK_EQ(rd(MC_SEC), 1 + i);
		wr(MC_REGA, MC_BASE_32_KHz);
		CHECK_EQ(rd(MC_SEC), 1 + i);
		run(499999);
		CHECK_EQ(rd(MC_SEC), 1 + i);
		CHECK_EQ(rd(MC_REGC), 0);
		CHECK(rd(MC_REGA) & MC_REGA_UIP);
		run(1);
		CHECK_EQ(rd(MC_SEC), 2 + i);
		CHECK_EQ(rd(MC_REGC), MC_REGC_UF);
	}
}


/*  A time set by the guest runs on from there:  */
static void test_set(void)
{
	/*  As Linux does it, with the divider held in reset:  */
	wr(MC_REGB, BCD24 | MC_REGB_SET);
	wr(MC_REGA, MC_BASE_RESET);
	set_time(0x99, 0x12, 0x31, 0x23, 0x59, 0x58);
	wr(MC_DOW, 7);
	wr(MC_REGB, BCD24);
	run(SECOND * 5);
	check_time(0x99, 0x12, 0x31, 0x23, 0x59, 0x58);
	wr(MC_REGA, MC_BASE_32_KHz);
	run(SECOND / 2);
	check_time(0x99, 0x12, 0x31, 0x23, 0x59, 0x59);
	CHECK_EQ(rd(MC_DOW), 7);
	run(SECOND);
	check_time(0, 1, 1, 0, 0, 0);
	CHECK_EQ(rd(MC_DOW), 1);

	/*  00 is a leap year for the chip:  */
	wr(MC_REGB, BIN24 | MC_REGB_SET);
	set_time(0, 2, 28, 23, 59, 59);
	wr(MC_REGB, BIN24);
	run(SECOND);
	check_time(0, 2, 29, 0, 0, 0);

	/*  A register written while the clock runs leaves the others as they
	    are now:  */
	run(SECOND * 61);
	wr(MC_HOUR, 12);
	check_time(0, 2, 29, 12, 1, 1);

	/*  Years above 99, in binary, as NetBSD on Malta has them:  */
	wr(MC_REGB, BIN24 | MC_REGB_SET);
	set_time(107, 12, 31, 23, 59, 59);
	wr(MC_REGB, BIN24);
	run(SECOND);
	check_time(108, 1, 1, 0, 0, 0);
	run(SECOND * 86400 * 59);
	check_time(108, 2, 29, 0, 0, 0);

	/*  The 12-hour form (table 3):  */
	wr(MC_REGB, MC_REGB_SET);
	set_time(0x27, 1, 1, 0x11, 0x59, 0x59);
	wr(MC_REGB, 0);
	check_time(0x27, 1, 1, 0x11, 0x59, 0x59);
	run(SECOND);
	check_time(0x27, 1, 1, 0x92, 0, 0);
	run(SECOND * 3600);
	check_time(0x27, 1, 1, 0x81, 0, 0);
	run(SECOND * 3600 * 11);
	check_time(0x27, 1, 2, 0x12, 0, 0);

	/*  The host's clock doesn't change:  */
	CHECK(time(NULL) > 1798761600);
}


/*  The alarm: three bytes which the time is compared with, in its format. Those
    from C0h to FFh match any time (pp. 11 and 14).  */
static void test_alarm(void)
{
	int i, n;

	wr(MC_REGB, BCD24 | MC_REGB_SET);
	set_time(0x27, 1, 1, 0x12, 0x34, 0x50);
	wr(MC_AHOUR, 0x12);
	wr(MC_AMIN, 0x34);
	wr(MC_ASEC, 0x56);
	wr(MC_REGB, BCD24);
	rd(MC_REGC);

	/*  AF is set whether or not AIE is, but doesn't interrupt without it:  */
	for (i = 0x51; i <= 0x59; i++) {
		run(SECOND);
		CHECK(!irq);
		CHECK_EQ(rd(MC_REGC), MC_REGC_UF |
		    (i == 0x56? MC_REGC_AF : 0));
	}

	/*  ... and once a day with it:  */
	wr(MC_REGB, BCD24 | MC_REGB_AIE);
	CHECK(!irq);
	for (i = n = 0; i < 86400; i += 60) {
		run(SECOND * 59);
		run(SECOND);
		n += irq;
		CHECK_EQ(irq, (rd(MC_REGC) & MC_REGC_AF) != 0);
		CHECK(!irq);
	}
	CHECK_EQ(n, 1);

	/*  Nothing is lost if the emulator misses some updates:  */
	run(SECOND * 86400);
	CHECK(irq);
	CHECK_EQ(rd(MC_REGC), MC_REGC_IRQF | MC_REGC_AF | MC_REGC_UF);

	/*  Every minute, and every second:  */
	wr(MC_AHOUR, 0xff);
	wr(MC_AMIN, 0xc0);
	for (i = n = 0; i < 180; i++) {
		run(SECOND);
		n += irq;
		if (irq)
			CHECK_EQ(rd(MC_SEC), 0x56);
		rd(MC_REGC);
	}
	CHECK_EQ(n, 3);
	wr(MC_ASEC, 0xff);
	for (i = n = 0; i < 10; i++) {
		run(SECOND);
		n += irq;
		rd(MC_REGC);
	}
	CHECK_EQ(n, 10);

	/*  None while the updates are stopped:  */
	wr(MC_REGB, BCD24 | MC_REGB_AIE | MC_REGB_SET);
	run(SECOND * 5);
	CHECK(!irq);

	/*  The 12-hour form, 3 PM:  */
	set_time(0x27, 1, 1, 0x82, 0x59, 0x59);
	wr(MC_AHOUR, 0x83);
	wr(MC_AMIN, 0);
	wr(MC_ASEC, 0);
	wr(MC_REGB, MC_REGB_AIE);
	CHECK(!irq);
	run(SECOND);
	CHECK(irq);
	check_time(0x27, 1, 1, 0x83, 0, 0);
	rd(MC_REGC);
	run(SECOND * 3600 * 12);
	CHECK(!irq);

	/*  Binary:  */
	wr(MC_REGB, BIN24 | MC_REGB_AIE | MC_REGB_SET);
	set_time(27, 1, 1, 15, 44, 59);
	wr(MC_AHOUR, 15);
	wr(MC_AMIN, 45);
	wr(MC_REGB, BIN24 | MC_REGB_AIE);
	rd(MC_REGC);
	run(SECOND);
	CHECK(irq);
	wr(MC_REGB, BCD24);
	CHECK(!irq);
	rd(MC_REGC);
}


/*  SET going high clears UIE (p. 15), but not the other enable bits:  */
static void test_set_clears_uie(void)
{
	wr(MC_REGB, BCD24 | MC_REGB_UIE | MC_REGB_PIE | MC_REGB_AIE);
	wr(MC_REGB, rd(MC_REGB) | MC_REGB_SET);
	CHECK_EQ(rd(MC_REGB), BCD24 | MC_REGB_SET | MC_REGB_PIE | MC_REGB_AIE);
	wr(MC_REGB, rd(MC_REGB) & ~MC_REGB_SET);
	CHECK_EQ(rd(MC_REGB), BCD24 | MC_REGB_PIE | MC_REGB_AIE);
	wr(MC_REGB, BCD24 | MC_REGB_UIE);
	CHECK_EQ(rd(MC_REGB), BCD24 | MC_REGB_UIE);
	wr(MC_REGB, BCD24);
	rd(MC_REGC);
}


/*  The day of the week stays from 1 to 7 if the host's clock is set back:  */
static void test_clock_set_back(void)
{
	int i;

	wr(MC_REGB, BCD24 | MC_REGB_SET);
	set_time(0x27, 1, 0x20, 0x12, 0, 0);
	wr(MC_DOW, 4);
	wr(MC_REGB, BCD24);
	for (i = 1; i <= 10; i++) {
		run(-SECOND * 86400);
		CHECK_EQ(rd(MC_DOM), to_bcd(20 - i));
		CHECK_EQ(rd(MC_DOW), (3 + 70 - i) % 7 + 1);
	}
	run(SECOND * 86400 * 10);
	CHECK_EQ(rd(MC_DOW), 4);
}


/*  The DS1687 of the SGI O2 counts the century, too. (Its registers are 256
    bytes apart.)  */
static int sgi_rd(int reg)
{
	unsigned char b;

	cpu->memory_rw(cpu, cpu->mem, SGI_RTC + reg * 256, &b, 1, MEM_READ,
	    PHYSICAL);
	return b;
}

static void sgi_wr(int reg, int value)
{
	unsigned char b = value;

	cpu->memory_rw(cpu, cpu->mem, SGI_RTC + reg * 256, &b, 1, MEM_WRITE,
	    PHYSICAL);
}

static void test_century(void)
{
	char irq_name[] = "test.rtc";

	dev_mc146818_init(m, m->memory, SGI_RTC, irq_name, MC146818_SGI, 0x40);
	CHECK_EQ(sgi_rd(SGI_CENTURY), 0x20);

	sgi_wr(MC_REGB, BCD24 | MC_REGB_SET);
	sgi_wr(MC_YEAR, 0x99);
	sgi_wr(MC_MONTH, 0x12);
	sgi_wr(MC_DOM, 0x31);
	sgi_wr(MC_HOUR, 0x23);
	sgi_wr(MC_MIN, 0x59);
	sgi_wr(MC_SEC, 0x59);
	sgi_wr(SGI_CENTURY, 0x19);
	sgi_wr(MC_REGB, BCD24);
	CHECK_EQ(sgi_rd(MC_YEAR), 0x99);
	CHECK_EQ(sgi_rd(SGI_CENTURY), 0x19);
	clock_us += SECOND;
	CHECK_EQ(sgi_rd(MC_YEAR), 0x00);
	CHECK_EQ(sgi_rd(SGI_CENTURY), 0x20);

	/*  It can also be set on its own:  */
	sgi_wr(SGI_CENTURY, 0x21);
	clock_us += SECOND;
	CHECK_EQ(sgi_rd(SGI_CENTURY), 0x21);
	CHECK_EQ(sgi_rd(MC_SEC), 1);
}


int main(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k", irq_name[] = "test.rtc";
	char *files[1] = { program };
	struct interrupt templ;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();

	/*  Any CPU will do. The loaded program isn't used.  */
	m = emul_add_machine(emul_new(NULL), NULL);
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype) || !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	memset(&templ, 0, sizeof(templ));
	templ.name = irq_name;
	templ.interrupt_assert = irq_assert;
	templ.interrupt_deassert = irq_deassert;
	interrupt_handler_register(&templ);
	dev_mc146818_init(m, m->memory, RTC, irq_name, MC146818_PC_CMOS, 1);

	test_stop();
	test_flags();
	test_set();
	test_alarm();
	test_set_clears_uie();
	test_clock_set_back();
	test_century();

	return unit_result();
}
