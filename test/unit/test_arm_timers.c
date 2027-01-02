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
 *  Unit test of the timers of the 21285 "footbridge" (CATS, NetWinder) and of
 *  the i80321 (IQ80321): the counters run down with time, at the right speed,
 *  and their interrupts come when they reach zero. NetBSD takes the time from
 *  one timer and its clock interrupts from another.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/dc21285reg.h"
#include "thirdparty/i80321reg.h"

#include "unit.h"

#define	FOOTBRIDGE	0x42000000
#define	FCLK		50000000
#define	BUS_CLOCK	200000000

extern struct settings *global_settings;

static struct emul *emul;
static struct cpu *cpu;


/*  The host's clock, in us, used instead of the C library's:  */
static int64_t clock_us = 1000000000000000LL;

int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	tv->tv_sec = clock_us / 1000000;
	tv->tv_usec = clock_us % 1000000;
	return 0;
}


static bool setup(const char *name)
{
	static char program[] = "0:0:0xc000:test/FileLoader_NonsenseFile";
	char *files[1] = { program }, type[20], subtype[] = "";
	struct machine *m = emul_add_machine(emul, NULL);

	snprintf(type, sizeof(type), "%s", name);
	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	return true;
}


/*  All tick functions, as if the CPU had run for a while:  */
static void tick(void)
{
	struct tick_functions *t = &cpu->machine->tick_functions;

	for (int i = 0; i < t->n_entries; i++)
		t->f[i](cpu, t->extra[i]);
}


/*
 *  The footbridge:
 */

static uint32_t fb_read(int reg)
{
	unsigned char b[4];

	cpu->memory_rw(cpu, cpu->mem, FOOTBRIDGE + reg, b, 4, MEM_READ,
	    PHYSICAL);
	return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t) b[3] << 24;
}


static void fb_write(int reg, uint32_t x)
{
	unsigned char b[4] = { x, x >> 8, x >> 16, x >> 24 };

	cpu->memory_rw(cpu, cpu->mem, FOOTBRIDGE + reg, b, 4, MEM_WRITE,
	    PHYSICAL);
}


#define	FB_IRQ(nr)	(fb_read(IRQ_RAW_STATUS) >> (IRQ_TIMER_1 + (nr)-1) & 1)


static void test_footbridge(void)
{
	uint32_t last, x, sum = 0;
	int n = 0;

	if (!setup("cats"))
		return;
	CHECK_EQ(cpu->machine->emulated_hz, FCLK);

	/*  Timer 3 runs freely, without ever being cleared, as NetBSD uses it
	    for the time. Timer 1 is periodic, at 100 Hz.  */
	fb_write(TIMER_3_LOAD, TIMER_MAX_VAL);
	fb_write(TIMER_3_CONTROL, TIMER_ENABLE);
	fb_write(TIMER_1_LOAD, FCLK / 100);
	fb_write(TIMER_1_CONTROL, TIMER_ENABLE | TIMER_MODE_PERIODIC);
	fb_write(TIMER_1_CLEAR, 0);
	CHECK_EQ(fb_read(TIMER_3_VALUE), TIMER_MAX_VAL);

	last = TIMER_MAX_VAL;
	for (int i = 0; i < 1000; i++) {
		clock_us += 1000;
		tick();
		if (FB_IRQ(1)) {
			n ++;
			CHECK_EQ(fb_read(TIMER_1_VALUE), FCLK / 100);
			fb_write(TIMER_1_CLEAR, 0);
			CHECK(!FB_IRQ(1));
		}
		x = fb_read(TIMER_3_VALUE);
		CHECK(((last - x) & TIMER_MAX_VAL) <= 2 * FCLK / 1000);
		sum += (last - x) & TIMER_MAX_VAL;
		last = x;
	}
	CHECK_EQ(n, 100);
	CHECK_EQ(sum, FCLK);
	CHECK(FB_IRQ(3));

	/*  A late interrupt: the counter waits for it, and then catches up. The
	    interrupts after that one come at the right time again.  */
	clock_us += 14000;
	tick();
	CHECK(FB_IRQ(1));
	CHECK_EQ(fb_read(TIMER_1_VALUE), FCLK / 100);
	fb_write(TIMER_1_CLEAR, 0);
	clock_us += 2000;
	tick();
	CHECK_EQ(fb_read(TIMER_1_VALUE), FCLK / 100 * 6 / 10);
	clock_us += 3000;
	tick();
	CHECK_EQ(fb_read(TIMER_1_VALUE), FCLK / 100 * 1 / 10);
	CHECK(!FB_IRQ(1));
	clock_us += 1000;
	tick();
	CHECK(FB_IRQ(1));

	/*  Loading restarts the counter, but doesn't clear the interrupt, and
	    the value can't be written.  */
	fb_write(TIMER_1_LOAD, 5000);
	CHECK(FB_IRQ(1));
	fb_write(TIMER_1_VALUE, 77);
	CHECK_EQ(fb_read(TIMER_1_VALUE), 5000);

	/*  Stopped, a timer keeps its value, and goes on from there:  */
	clock_us += 20;
	fb_write(TIMER_1_CONTROL, TIMER_MODE_PERIODIC);
	CHECK_EQ(fb_read(TIMER_1_VALUE), 4000);
	clock_us += 20;
	CHECK_EQ(fb_read(TIMER_1_VALUE), 4000);
	fb_write(TIMER_1_CONTROL, TIMER_ENABLE | TIMER_MODE_PERIODIC |
	    TIMER_FCLK_16);
	clock_us += 320;
	CHECK_EQ(fb_read(TIMER_1_VALUE), 3000);
	fb_write(TIMER_1_CONTROL, TIMER_ENABLE | TIMER_MODE_PERIODIC |
	    TIMER_FCLK_256);
	clock_us += 5120;
	CHECK_EQ(fb_read(TIMER_1_VALUE), 2000);

	/*  Nothing loaded (this was a division by zero):  */
	fb_write(TIMER_2_LOAD, 0);
	fb_write(TIMER_2_CONTROL, TIMER_ENABLE | TIMER_MODE_PERIODIC);
	clock_us += 20000;
	tick();
	tick();
	CHECK_EQ(fb_read(TIMER_2_VALUE), 0);
}


/*
 *  The i80321:
 */

static uint32_t cp6_read(int crn)
{
	cpu->cd.arm.r[3] = 0x12345678;
	cpu->cd.arm.coproc[6](cpu, 0, 0, 1, crn, 1, 3);
	return cpu->cd.arm.r[3];
}


static void cp6_write(int crn, uint32_t x)
{
	cpu->cd.arm.r[3] = x;
	cpu->cd.arm.coproc[6](cpu, 0, 0, 0, crn, 1, 3);
}


enum { TMR0, TMR1, TCR0, TCR1, TRR0, TRR1, TISR };

#define	RUN	(TMRx_ENABLE | TMRx_RELOAD | TMRx_CSEL_CORE)

static void test_i80321(void)
{
	uint32_t last, x, sum = 0;
	int n = 0;

	if (!setup("iq80321"))
		return;

	/*  As NetBSD does it: timer 0 at 100 Hz, timer 1 for the time.  */
	cp6_write(TMR0, 0);
	cp6_write(TISR, TISR_TMR0);
	cp6_write(TRR0, BUS_CLOCK / 100);
	cp6_write(TCR0, BUS_CLOCK / 100);
	cp6_write(TMR0, RUN);
	cp6_write(TRR1, 0xffffffff);
	cp6_write(TCR1, 0xffffffff);
	cp6_write(TMR1, RUN);

	last = cp6_read(TCR1);
	CHECK_EQ(last, 0xffffffff);
	for (int i = 0; i < 1000; i++) {
		clock_us += 1000;
		tick();
		if (cp6_read(TISR) & TISR_TMR0) {
			n ++;
			CHECK(cpu->cd.arm.i80321_isrc & (1 << 9));
			CHECK_EQ(cp6_read(TCR0), BUS_CLOCK / 100);
			cp6_write(TISR, TISR_TMR0);
			CHECK(!(cpu->cd.arm.i80321_isrc & (1 << 9)));
		}

		/*  Time never goes backwards, even between two reads:  */
		x = cp6_read(TCR1);
		CHECK_EQ(last - x, BUS_CLOCK / 1000);
		CHECK(x - cp6_read(TCR1) < 200);
		sum += last - x;
		last = x;
	}
	CHECK_EQ(n, 100);
	CHECK_EQ(sum, BUS_CLOCK);

	/*  Without reload, a timer stops at zero. Reading TMR clears TC.  */
	cp6_write(TMR0, 0);
	cp6_write(TCR0, 1000);
	cp6_write(TMR0, TMRx_ENABLE | TMRx_CSEL_CORE_div4);
	clock_us += 10;
	CHECK_EQ(cp6_read(TCR0), 500);
	CHECK_EQ(cp6_read(TISR) & TISR_TMR0, 0);
	clock_us += 20;
	tick();
	CHECK_EQ(cp6_read(TCR0), 0);
	CHECK_EQ(cp6_read(TISR) & TISR_TMR0, TISR_TMR0);
	CHECK_EQ(cp6_read(TMR0), TMRx_TC | TMRx_CSEL_CORE_div4);
	CHECK_EQ(cp6_read(TMR0), TMRx_CSEL_CORE_div4);

	/*  Timer 1 has an interrupt as well:  */
	cp6_write(TCR1, 200);
	clock_us += 1;
	tick();
	CHECK_EQ(cp6_read(TISR) & TISR_TMR1, TISR_TMR1);
	CHECK(cpu->cd.arm.i80321_isrc & (1 << 10));
	CHECK_EQ(cp6_read(TCR1), 0xffffffff);
}


int main(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();
	emul = emul_new(NULL);

	test_footbridge();
	test_i80321();

	return unit_result();
}
