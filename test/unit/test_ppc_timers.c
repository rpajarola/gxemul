/*
 *  Unit test of the time base and the decrementer of the PowerPC
 *  (src/cpus/cpu_ppc.c and src/cpus/cpu_ppc_instr.c). They count instructions,
 *  so the host's speed doesn't matter. (See also test_ppc_405.c.)
 */

#include "test_ppc_run.h"

/*  More than the instructions of a call of run_instr():  */
#define	SOME		0x10000


/*  TBL and TBU have 32 bits each, and TBL carries into TBU:  */
static void test_time_base(void)
{
	int i, single;

	for (i = 0; i < 2; i++)
		for (single = 0; single <= 1; single++) {
			put(CODE, B_SELF);
			put(0xd00, B_SELF);
			spr[SPR_TBU] = i ? 0xffffffff : 5;
			spr[SPR_TBL] = 0xffffffff;
			run(CODE, single ? PPC_MSR_SE | sf : sf);
			CHECK(spr[SPR_TBL] < SOME);
			CHECK_EQ(spr[SPR_TBL], 0x7fffffff - spr[SPR_DEC] - 1);
			CHECK_EQ(spr[SPR_TBU], i ? 0 : 6);
		}

	/*  Only then:  */
	spr[SPR_TBU] = 5;
	spr[SPR_TBL] = 0x7fffffff;
	run(CODE, sf);
	CHECK(spr[SPR_TBL] > 0x7fffffff && spr[SPR_TBL] < 0x80000000 + SOME);
	CHECK_EQ(spr[SPR_TBU], 5);

	/*  mftb r6; mftbu r7; b .  A 64-bit CPU reads both with mftb. The time
	    base also counts when it is read.  */
	for (i = 0; i < 2; i++) {
		put(CODE, MFTB(RT, 268));
		put(CODE + 4, MFTB(7, 269));
		put(CODE + 8, B_SELF);
		spr[SPR_TBU] = i ? 0xffffffff : 5;
		spr[SPR_TBL] = 0xffffffff;
		run(CODE, sf);
		CHECK_EQ(gpr[RT], i || sf == 0 ? 0 : 0x600000000ULL);
		CHECK_EQ(gpr[7], i ? 0 : 6);
	}

	/*  mtspr 285,r7; mtspr 284,r6; mftbu r8; mftb r9; b .  */
	put(CODE, MTSPR(SPR_TBU, 7));
	put(CODE + 4, MTSPR(SPR_TBL, RT));
	put(CODE + 8, MFTB(8, 269));
	put(CODE + 12, MFTB(9, 268));
	put(CODE + 16, B_SELF);
	gpr[RT] = 0x12345678;
	gpr[7] = 0x9abcdef0;
	if (sf != 0) {
		gpr[RT] |= 0x5500000000ULL;
		gpr[7] |= 0x6600000000ULL;
	}
	run(CODE, sf);
	CHECK_EQ(gpr[8], 0x9abcdef0);
	CHECK_EQ(gpr[9], sf == 0 ? 0x12345679 : 0x9abcdef012345679ULL);
}


/*  Runs mtspr DEC,r6; b .  with another value in DEC:  */
static void write_dec(uint32_t old, uint64_t value, uint64_t msr)
{
	put(CODE, MTSPR(SPR_DEC, RT));
	put(CODE + 4, B_SELF);
	put(0x900, B_SELF);
	run(CODE + 4, sf);		/*  (this changes DEC)  */
	cpu->cd.ppc.dec_intr_pending = 0;
	cpu->cd.ppc.msr = msr | sf;
	spr[SPR_DEC] = old;
	gpr[RT] = value;
	cpu->pc = CODE;
	cpu->run_instr(cpu);
}

/*  A decrementer interrupt is requested whenever the top bit of DEC changes from 0
    to 1, by counting or by writing to it:  */
static void test_decrementer(void)
{
	static const struct { uint32_t old, new; int pending; } tests[] = {
		{ 0x7fffff00, 0x80000000, 1 }, { 0x7fffff00, 0xffffff80, 1 },
		{ 0x100000, 0x7fffff80, 0 }, { 0x100000, 0x100080, 0 },
		{ 0xffffff80, 0xf0000000, 0 }, { 0x80100000, 0x7fffff80, 0 },
		{ 0x100000, 0, 1 },	/*  counts  */
	};
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		write_dec(tests[i].old, tests[i].new, 0);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.dec_intr_pending, tests[i].pending);
		CHECK(tests[i].new + 127 - (uint32_t) spr[SPR_DEC] < SOME);

		/*  It stays pending until it is enabled, and comes once:  */
		cpu->cd.ppc.msr |= PPC_MSR_EE;
		cpu->run_instr(cpu);
		CHECK_EQ(cpu->pc, tests[i].pending ? 0x900 : CODE + 4);
		CHECK_EQ(cpu->cd.ppc.dec_intr_pending, 0);

		/*  Enabled when DEC is written:  */
		write_dec(tests[i].old, tests[i].new, PPC_MSR_EE);
		cpu->run_instr(cpu);
		CHECK_EQ(cpu->pc, tests[i].pending ? 0x900 : CODE + 4);
	}

	/*  It comes soon after that, and not at the end of a long run:  */
	put(CODE + 8, 0x38e70001);	/*  addi r7,r7,1  */
	put(CODE + 12, 0x4bfffffc);	/*  b .-4  */
	put(CODE + 4, 0x48000004);	/*  b .+4  */
	put(CODE, MTSPR(SPR_DEC, RT));
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->cd.ppc.msr = PPC_MSR_EE | sf;
	spr[SPR_DEC] = 0x1000000;
	gpr[RT] = 0x80000000;
	gpr[7] = 0;
	cpu->pc = CODE;
	cpu->run_instr(cpu);
	cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, 0x900);
	CHECK(gpr[7] < 200);

	/*  DEC has 32 bits:  */
	write_dec(0xffffff80, ~(uint64_t) 0, 0);
	CHECK_EQ(spr[SPR_DEC] >> 32, 0);
}


/*  The 601's DEC doesn't have the low 7 bits:  */
static void test_dec_601(void)
{
	uint64_t n;

	/*  mtspr DEC,r6; mfspr r8,DEC; b .  */
	put(CODE, MTSPR(SPR_DEC, RT));
	put(CODE + 4, MFSPR(8, SPR_DEC));
	put(CODE + 8, B_SELF);
	gpr[RT] = 0x123456ff;
	run(CODE, 0);
	CHECK_EQ(gpr[8], 0x12345680);

	/*  In user mode too, with SPR 6:  */
	for (n = 0x1000; n < 0x1200; n += 0x3f) {
		put(CODE, MFSPR(8, 6));
		put(CODE + 4, B_SELF);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		cpu->cd.ppc.msr = PPC_MSR_PR;
		spr[SPR_DEC] = n;
		cpu->pc = CODE;
		cpu->run_instr(cpu);
		CHECK_EQ(gpr[8], n & ~0x7fULL);
	}

	/*  0 lasts for 128 ns, before the interrupt is requested:  */
	n = cpu->ninstrs;
	write_dec(0x1000, 0, 0);
	n = cpu->ninstrs - n;		/*  (of two runs)  */
	CHECK_EQ(127 - (uint32_t) spr[SPR_DEC], n / 2);
}


int main(void)
{
	const char *cpus[] = { "PPC601", "PPC603e", "PPC750",
		    "PPC970" };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		int failed = unit_n_failed;

		new_cpu(cpus[i]);
		if (!is_601)
			test_time_base();
		test_decrementer();
		if (is_601)
			test_dec_601();
		if (unit_n_failed != failed)
			printf("    ^ %s\n", cpus[i]);
	}

	return unit_result();
}
