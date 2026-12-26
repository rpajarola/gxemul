/*
 *  Unit test of the results and flags of some PowerPC instructions
 *  (src/cpus/cpu_ppc_instr.c): fcmpu and fcmpo, and the word shifts.
 *
 *  Small programs are run on emulated 32-bit and 64-bit CPUs. Each program, and
 *  each exception vector, ends with a branch to itself.
 *
 *  The expected results are those of The Programming Environments Manual, both
 *  the 32-bit edition (MPCFPE32B/AD, 1/97) and the 64-bit one (IBM, version
 *  3.0, 2005), chapter 8.
 */

#include <stdio.h>
#include <string.h>

#include "test_ppc.h"

#define	XER_SO		0x80000000
#define	XER_CA		0x20000000

#define	RA		4
#define	RB		5
#define	RD		6

#define	OLD_RD		0x0123456789abcdefULL

#define	CR_LT		8
#define	CR_GT		4
#define	CR_EQ		2
#define	CR_SO		1
#define	CR_UN		1

/*  FPSCR bits:  */
#define	FX		0x80000000
#define	FEX		0x40000000
#define	VX		0x20000000
#define	OX		0x10000000
#define	VXSNAN		0x01000000
#define	VXVC		0x00080000
#define	VE		0x00000080

#define	ONE		0x3ff0000000000000ULL
#define	TWO		0x4000000000000000ULL
#define	MINUS_0		0x8000000000000000ULL
#define	MINUS_INF	0xfff0000000000000ULL
#define	INF		0x7ff0000000000000ULL
#define	QNAN		0x7ff8000000000000ULL
#define	QNAN2		0xffffffffffffffffULL
#define	SNAN		0x7ff0000000000001ULL
#define	SNAN2		0xfff7ffffffffffffULL


/*  xo is 0 for fcmpu, and 32 for fcmpo.  */
static uint32_t fcmp(int xo, int crf, int fra, int frb)
{
	return (63U << 26) | (crf << 23) | (fra << 16) | (frb << 11) | (xo << 1);
}


static void test_fcmp(uint64_t a, uint64_t b, uint32_t old_fpscr,
	uint32_t c, uint32_t unordered_bits, uint32_t ordered_bits)
{
	int crf, ordered, failed = unit_n_failed;

	for (ordered = 0; ordered <= 1; ordered++)
		for (crf = 0; crf < 8; crf++) {
			int shift = 28 - 4 * crf;
			uint32_t old_cr = crf & 1 ? 0xffffffff : 0;

			put(CODE, fcmp(ordered ? 32 : 0, crf, 1, 2));
			put(CODE + 4, B_SELF);
			cpu->cd.ppc.fpr[1] = a;
			cpu->cd.ppc.fpr[2] = b;
			cpu->cd.ppc.cr = old_cr;
			cpu->cd.ppc.fpscr = old_fpscr;
			run(CODE, PPC_MSR_FP);

			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(cpu->cd.ppc.cr, (old_cr & ~(0xfU << shift)) |
			    (c << shift));
			CHECK_EQ(cpu->cd.ppc.fpscr, (old_fpscr & ~0xf000U) |
			    (c << 12) |
			    (ordered ? ordered_bits : unordered_bits));

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s 0x%" PRIx64 ", 0x%" PRIx64
				    " (cr%i, old fpscr 0x%x)\n",
				    cpu->name, ordered ? "fcmpo" : "fcmpu",
				    a, b, crf, (int) old_fpscr);
				return;
			}
		}
}


static void test_all_fcmp(void)
{
	/*  Other bits, among them an old class descriptor, are kept:  */
	test_fcmp(ONE, TWO, 0, CR_LT, 0, 0);
	test_fcmp(TWO, ONE, 0xf000, CR_GT, 0, 0);
	test_fcmp(ONE, ONE, 0x1f003, CR_EQ, 0, 0);
	test_fcmp(0, MINUS_0, 0, CR_EQ, 0, 0);
	test_fcmp(MINUS_INF, ONE, 0, CR_LT, 0, 0);
	test_fcmp(INF, INF, 0, CR_EQ, 0, 0);

	/*  The exception bits are sticky:  */
	test_fcmp(ONE, TWO, FX | VX | VXSNAN | VXVC, CR_LT, 0, 0);

	test_fcmp(QNAN, ONE, 0, CR_UN, 0, FX | VX | VXVC);
	test_fcmp(ONE, QNAN2, 0, CR_UN, 0, FX | VX | VXVC);
	test_fcmp(QNAN, QNAN, 0, CR_UN, 0, FX | VX | VXVC);
	test_fcmp(QNAN, ONE, VE, CR_UN, 0, FX | FEX | VX | VXVC);

	test_fcmp(SNAN, ONE, 0, CR_UN, FX | VX | VXSNAN,
	    FX | VX | VXSNAN | VXVC);
	test_fcmp(QNAN, SNAN2, 0, CR_UN, FX | VX | VXSNAN,
	    FX | VX | VXSNAN | VXVC);
	test_fcmp(SNAN, ONE, VE, CR_UN, FX | FEX | VX | VXSNAN,
	    FX | FEX | VX | VXSNAN);

	/*  FX is only set by a bit which wasn't set before:  */
	test_fcmp(SNAN, ONE, VX | VXSNAN | VXVC, CR_UN, 0, 0);
	test_fcmp(SNAN, ONE, VX | VXSNAN, CR_UN, 0, FX | VXVC);
	test_fcmp(QNAN, ONE, FX | OX, CR_UN, 0, VX | VXVC);
}


int main(void)
{
	static const char *cpus[] = { "PPC601", "PPC750", "PPC970" };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		if (!ppc_new_cpu(cpus[i]))
			break;

		test_all_fcmp();
	}

	return unit_result();
}
