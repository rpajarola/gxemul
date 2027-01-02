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
 */

/*
 *  Unit test of the speed of the PowerPC's time base, decrementer, and the 601's RTCU
 *  and RTCL (ppc_timers_update() in src/cpus/cpu_ppc.c):
 *
 *  Where it is known, they follow the host's clock, and agree with each other, also
 *  during a run of the CPU. If the emulator runs late for DEC's interrupt, they catch up
 *  afterwards. The clock is this test's own, so it doesn't matter how busy
 *  the host is. test_ppc_timers.c has the CPUs whose timers count instructions.
 */

#include <stdlib.h>
#include <sys/time.h>

#include "test_ppc_run.h"

#define	HZ		20		/*  ticks per us  */
#define	ADDI(rt, ra, n)	(14U << 26 | (rt) << 21 | (ra) << 16 | (n))

/*  The host's clock, in us, and how much time passes each time it is read:  */
static int64_t clock_us = 1000000000000000LL;
static int step;


/*  Used instead of the C library's:  */
int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	clock_us += step;
	tv->tv_sec = clock_us / 1000000;
	tv->tv_usec = clock_us % 1000000;
	return 0;
}


/*  Starts the program at CODE, with these values in the timers:  */
static void start(uint32_t tbl, uint32_t dec)
{
	step = 0;
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->cd.ppc.msr = sf;
	cpu->pc = CODE;
	cpu->running = 1;
	spr[SPR_DEC] = 0x7fffffff;
	clock_us += 500000;
	cpu->run_instr(cpu);		/*  (now it is up to date)  */
	cpu->cd.ppc.dec_intr_pending = 0;
	spr[SPR_TBU] = spr[SPR_RTCU_W] = 5;
	spr[SPR_TBL] = tbl;
	spr[SPR_RTCL_W] = 900000000;
	spr[SPR_DEC] = dec;
	cpu->pc = CODE;
}


/*  After us microseconds, all timers have the right value, with ticks per second. There
    may be one tick more, because of the time before that:  */
static void check_timers(uint64_t us, uint64_t ticks, uint32_t tbl, uint32_t dec)
{
	uint64_t n = (spr[SPR_TBU] << 32 | spr[SPR_TBL]) - 0x500000000ULL - tbl;

	CHECK(n - us * ticks / 1000000 <= 1);
	CHECK_EQ(spr[SPR_DEC], (uint32_t) (dec - n));
	if (is_601) {
		us += 900000;
		CHECK_EQ(spr[SPR_RTCU_W], 5 + us / 1000000);
		CHECK_EQ(spr[SPR_RTCL_W], us % 1000000 * 1000);
	}
}

static void test_rate(uint64_t ticks)
{
	int64_t t0;
	int i;

	put(CODE, B_SELF);
	start(0xfffff000, 0x12345678);
	t0 = clock_us;
	for (i = 0; i < 300; i++) {
		clock_us += i * 37 % 1000;
		cpu->run_instr(cpu);
		check_timers(clock_us - t0, ticks, 0xfffff000, 0x12345678);
	}

	/*  A long time is a pause of the emulator, and the host's clock may be
	    set back:  */
	start(0, 0x7fffffff);
	clock_us += 1000001;
	cpu->run_instr(cpu);
	check_timers(0, ticks, 0, 0x7fffffff);
	clock_us -= 3000000;
	cpu->run_instr(cpu);
	check_timers(0, ticks, 0, 0x7fffffff);
	clock_us += 1000;
	cpu->run_instr(cpu);
	check_timers(1000, ticks, 0, 0x7fffffff);
}


/*  Time passes while a program runs. Each read of a timer takes 10 us:  */
static void test_reads(void)
{
	const uint32_t ticks = 10 * (is_601 ? 1000 : HZ);

	if (is_601) {
		put(CODE, MFSPR(7, SPR_RTCL_R));
		put(CODE + 4, MFSPR(8, 6));
		put(CODE + 8, MFSPR(9, SPR_RTCL_R));
		put(CODE + 12, MFSPR(10, 6));
		put(CODE + 16, MFSPR(11, SPR_RTCU_R));
	} else {
		put(CODE, MFTB(7, 268));
		put(CODE + 4, MFSPR(8, SPR_DEC));
		put(CODE + 8, MFTB(9, 268));
		put(CODE + 12, MFSPR(10, SPR_DEC));
		put(CODE + 16, MFTB(11, 269));
	}
	put(CODE + 20, B_SELF);
	start(0, 0x7fffffff);
	spr[SPR_RTCU_W] = 4;
	spr[SPR_TBU] = 4;
	spr[SPR_TBL] = -3 * ticks;
	spr[SPR_RTCL_W] = 1000000000 - 3 * ticks;
	step = 10;
	cpu->run_instr(cpu);
	if (is_601) {
		CHECK_EQ(gpr[7], (1000000000 - 2 * ticks) & ~127);
		CHECK_EQ(gpr[9], 0);
	} else {
		CHECK_EQ((uint32_t) gpr[7], -2 * ticks);
		CHECK_EQ((uint32_t) gpr[9], 0);
		if (sf != 0)
			CHECK_EQ(gpr[7] >> 32, 4);
	}
	CHECK_EQ(gpr[11], 5);
	CHECK_EQ(gpr[8], (0x7fffffff - 2 * ticks) & ~(is_601 ? 127 : 0));
	CHECK_EQ(gpr[10], (0x7fffffff - 4 * ticks) & ~(is_601 ? 127 : 0));

	/*  The time before a write isn't added to the new value:  */
	gpr[RT] = 1000000;
	put(CODE, MTSPR(SPR_DEC, RT));
	put(CODE + 4, MFSPR(7, SPR_DEC));
	put(CODE + 8, MTSPR(is_601 ? SPR_RTCL_W : SPR_TBL, RT));
	put(CODE + 12, is_601 ? MFSPR(8, SPR_RTCL_R) : MFTB(8, 268));
	put(CODE + 16, MTSPR(is_601 ? SPR_RTCU_W : SPR_TBU, RT));
	put(CODE + 20, is_601 ? MFSPR(9, SPR_RTCU_R) : MFTB(9, 269));
	put(CODE + 24, B_SELF);
	start(0, 0x7fffffff);
	clock_us += 900000;
	step = 10;
	cpu->run_instr(cpu);
	CHECK_EQ(gpr[7], is_601 ? ((1000000 | 127) - ticks) & ~127 :
	    1000000 - ticks);
	CHECK_EQ((uint32_t) gpr[8], (1000000 + ticks) & ~(is_601 ? 127 : 0));
	CHECK_EQ(gpr[9], 1000000);
}


/*  A delay in the guest takes as long on the host, and the decrementer interrupt comes
    soon after DEC has reached it, when the guest reads a timer:  */
static void test_delay(void)
{
	int64_t t0;
	int i;

	/*  1: addi r7,r7,1; mftb r6 (601: mfspr r6,RTCL); cmplw r6,r4; blt 1b; b .  */
	put(CODE, ADDI(7, 7, 1));
	put(CODE + 4, is_601 ? MFSPR(RT, SPR_RTCL_R) : MFTB(RT, 268));
	put(CODE + 8, 0x7c062040);
	put(CODE + 12, 0x4180fff4);
	put(CODE + 16, B_SELF);
	gpr[RA] = 200000 * (is_601 ? 1000 : HZ);
	start(0, 0x7fffffff);
	t0 = clock_us;
	spr[SPR_RTCL_W] = 0;
	step = 1;
	for (i = 0; i < 1000000 && cpu->pc != CODE + 16; i++)
		cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, CODE + 16);
	CHECK(clock_us - t0 >= 200000 && clock_us - t0 < 201000);

	start(0, 100 * (is_601 ? 1000 : HZ));
	spr[SPR_RTCL_W] = 0;
	cpu->cd.ppc.msr |= PPC_MSR_EE;
	gpr[7] = 0;
	step = 1;
	cpu->run_instr(cpu);
	cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, 0x900);
	CHECK(gpr[7] >= 100 && gpr[7] < 200);
}


/*  The CPU is run too late for the decrementer interrupt. The timers stop there, and
    catch up at twice their speed, so no time is lost:  */
static void test_late(void)
{
	const int hz = is_601 ? 1000 : HZ;
	uint32_t tbl;
	int64_t t0;
	int i, n = 0;

	put(CODE, B_SELF);
	start(0, 10000 * hz);
	clock_us += 35000;
	cpu->run_instr(cpu);
	CHECK(cpu->cd.ppc.dec_intr_pending);
	CHECK_EQ(spr[SPR_DEC], 0xffffffff);
	CHECK(spr[SPR_TBL] - 10000 * hz <= 2);

	/*  The handler adds its period:  */
	cpu->cd.ppc.dec_intr_pending = 0;
	spr[SPR_DEC] = 10000 * hz - 1;
	clock_us += 4999;
	cpu->run_instr(cpu);
	CHECK(!cpu->cd.ppc.dec_intr_pending);
	clock_us += 2;
	cpu->run_instr(cpu);
	CHECK(cpu->cd.ppc.dec_intr_pending);
	CHECK(spr[SPR_TBL] - 20000 * hz <= 2);
	cpu->cd.ppc.dec_intr_pending = 0;
	spr[SPR_DEC] = 0x7fffffff;
	tbl = spr[SPR_TBL];
	clock_us += 29999;	/*  at 70 ms now  */
	cpu->run_instr(cpu);
	CHECK(spr[SPR_TBL] - 70000 * hz <= 2);
	CHECK_EQ(spr[SPR_DEC], 0x7fffffff - (spr[SPR_TBL] - tbl));

	/*  A guest with 250 interrupts per second, which is sometimes not run for
	    30 ms, gets all of them:  */
	start(0, 4000 * hz);
	t0 = clock_us;
	for (i = 0; clock_us - t0 < 10000000; i++) {
		clock_us += i % 100 == 99 ? 30000 : 700;
		cpu->run_instr(cpu);
		if (cpu->cd.ppc.dec_intr_pending) {
			cpu->cd.ppc.dec_intr_pending = 0;
			spr[SPR_DEC] = (uint32_t) (spr[SPR_DEC] + 4000 * hz);
			CHECK_EQ(spr[SPR_DEC] >> 31, 0);
			n ++;
		}
	}
	CHECK(n >= 2490 && n <= 2510);

	/*  If it is far behind, then it can't get all, but the time is right:  */
	start(0, 1000 * hz);
	t0 = clock_us;
	for (i = 0; i < 1000; i++) {
		clock_us += 1700;
		cpu->run_instr(cpu);
		CHECK(cpu->cd.ppc.dec_intr_pending);
		cpu->cd.ppc.dec_intr_pending = 0;
		spr[SPR_DEC] = 1000 * hz;
	}
	spr[SPR_DEC] = 0x7fffffff;
	clock_us += 200000;
	cpu->run_instr(cpu);
	CHECK(spr[SPR_TBL] - (clock_us - t0) * hz <= 2);
}


/*  The speed which each machine has:  */
static void test_machines(void)
{
	static const struct { int type, subtype; uint32_t hz, ticks; } tests[] = {
		{ MACHINE_BAREPPC, 0, 33333333, 33333333 },
		{ MACHINE_MACPPC, MACHINE_MACPPC_G4, 40000000, 10000000 },
		{ MACHINE_MVMEPPC, MACHINE_MVMEPPC_1600, 0, 8250000 },
		{ MACHINE_PMPPC, 0, 33000000, 16666666 },
		{ MACHINE_PREP, MACHINE_PREP_IBM6050, 20000000, 20000000 },
		{ MACHINE_PREP, MACHINE_PREP_IBM860, 20000000, 16666666 },
	};
	struct machine *m = cpu->machine, old = *m;
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		m->machine_type = tests[i].type;
		m->machine_subtype = tests[i].subtype;
		m->emulated_hz = tests[i].hz;
		test_rate(is_601 ? 1000000000 : tests[i].ticks);
	}

	/*  These count instructions:  */
	for (i = 0; i < 3; i++) {
		m->machine_type = i == 2 ? MACHINE_PREP : old.machine_type;
		m->machine_subtype = i == 2 ? MACHINE_PREP_IBM850 :
		    old.machine_subtype;
		m->emulated_hz = i == 0 ? 0 : 20000000;
		m->realtime_hz = i == 1 ? 20000000 : 0;
		put(CODE, B_SELF);
		start(0, 0x7fffffff);
		clock_us += 900000;
		cpu->run_instr(cpu);
		CHECK(spr[SPR_TBL] > 0 && spr[SPR_TBL] < 0x10000);
		CHECK_EQ(spr[SPR_DEC], 0x7fffffff - spr[SPR_TBL]);
	}
	m->machine_type = old.machine_type;
	m->machine_subtype = old.machine_subtype;
	m->emulated_hz = old.emulated_hz;
	m->realtime_hz = old.realtime_hz;
}


int main(void)
{
	const char *cpus[] = { "PPC601", "PPC603e", "PPC604", "PPC750",
		    "PPC970" };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		int failed = unit_n_failed;

		new_cpu(cpus[i]);
		cpu->machine->emulated_hz = HZ * 1000000;
		test_rate(is_601 ? 1000000000 : HZ * 1000000);
		test_reads();
		test_delay();
		test_late();
		test_machines();
		if (unit_n_failed != failed)
			printf("    ^ %s\n", cpus[i]);
	}

	return unit_result();
}
