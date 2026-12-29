/*
 *  Unit test of the time base of the PowerPC (src/cpus/cpu_ppc.c and
 *  src/cpus/cpu_ppc_instr.c). It counts instructions, so the host's speed
 *  doesn't matter. (See also test_ppc_405.c.)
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


int main(void)
{
	const char *cpus[] = { "PPC603e", "PPC750", "PPC970" };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		int failed = unit_n_failed;

		new_cpu(cpus[i]);
		test_time_base();
		if (unit_n_failed != failed)
			printf("    ^ %s\n", cpus[i]);
	}

	return unit_result();
}
