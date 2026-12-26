/*
 *  Unit test of the results and flags of some PowerPC instructions
 *  (src/cpus/cpu_ppc_instr.c): fcmpu and fcmpo, and shifts.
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


/*  Shift instructions:  */
#define	SLW		24
#define	SRW		536
#define	SRAW		792
#define	SRAWI		824
#define	SLD		27

static const struct shift_test {
	const char	*name;
	int		xo;
	uint32_t	rs;
	int		count;
	uint32_t	result;		/*  low 32 bits  */
	int		negative;	/*  sign bits in the high 32 bits  */
	int		ca;		/*  for sraw and srawi  */
} shift_tests[] = {
	{ "slw",   SLW,   0x81234567,  0, 0x81234567, 0, 0 },
	{ "slw",   SLW,   0x81234567,  1, 0x02468ace, 0, 0 },
	{ "slw",   SLW,   0x41234567,  1, 0x82468ace, 0, 0 },
	{ "slw",   SLW,   0x81234567, 31, 0x80000000, 0, 0 },
	{ "slw",   SLW,   0x81234567, 32, 0, 0, 0 },
	{ "slw",   SLW,   0x71234567, 33, 0, 0, 0 },
	{ "slw",   SLW,   0xffffffff, 63, 0, 0, 0 },

	{ "srw",   SRW,   0x81234567,  0, 0x81234567, 0, 0 },
	{ "srw",   SRW,   0x81234567,  1, 0x4091a2b3, 0, 0 },
	{ "srw",   SRW,   0x81234567, 31, 1, 0, 0 },
	{ "srw",   SRW,   0x81234567, 32, 0, 0, 0 },
	{ "srw",   SRW,   0x71234567, 33, 0, 0, 0 },
	{ "srw",   SRW,   0xffffffff, 63, 0, 0, 0 },

	{ "sraw",  SRAW,  0x81234567,  0, 0x81234567, 1, 0 },
	{ "sraw",  SRAW,  0x81234567,  1, 0xc091a2b3, 1, 1 },
	{ "sraw",  SRAW,  0x81234566,  1, 0xc091a2b3, 1, 0 },
	{ "sraw",  SRAW,  0x81234567, 31, 0xffffffff, 1, 1 },
	{ "sraw",  SRAW,  0x80000000, 31, 0xffffffff, 1, 0 },
	{ "sraw",  SRAW,  0x81234567, 32, 0xffffffff, 1, 1 },
	{ "sraw",  SRAW,  0x80000000, 32, 0xffffffff, 1, 1 },
	{ "sraw",  SRAW,  0x81234567, 33, 0xffffffff, 1, 1 },
	{ "sraw",  SRAW,  0x80000000, 63, 0xffffffff, 1, 1 },
	{ "sraw",  SRAW,  0x71234567,  0, 0x71234567, 0, 0 },
	{ "sraw",  SRAW,  0x71234567,  1, 0x3891a2b3, 0, 0 },
	{ "sraw",  SRAW,  0x71234567, 31, 0, 0, 0 },
	{ "sraw",  SRAW,  0x71234567, 32, 0, 0, 0 },
	{ "sraw",  SRAW,  0x71234567, 33, 0, 0, 0 },
	{ "sraw",  SRAW,  0x7fffffff, 63, 0, 0, 0 },

	{ "srawi", SRAWI, 0x81234567,  0, 0x81234567, 1, 0 },
	{ "srawi", SRAWI, 0x81234567,  1, 0xc091a2b3, 1, 1 },
	{ "srawi", SRAWI, 0x81234566,  1, 0xc091a2b3, 1, 0 },
	{ "srawi", SRAWI, 0x81234567, 31, 0xffffffff, 1, 1 },
	{ "srawi", SRAWI, 0x80000000, 31, 0xffffffff, 1, 0 },
	{ "srawi", SRAWI, 0x71234567, 31, 0, 0, 0 },
};


/*  Runs "op rD, rA, rB", which for shifts is "op rA, rS, rB".  */
static void run_integer(uint32_t iword, uint64_t a, uint64_t b, uint32_t xer,
	uint64_t msr)
{
	put(CODE, iword);
	put(CODE + 4, B_SELF);
	cpu->cd.ppc.gpr[RA] = a;
	cpu->cd.ppc.gpr[RB] = b;
	cpu->cd.ppc.gpr[RD] = OLD_RD;
	cpu->cd.ppc.cr = 0x05555555;
	cpu->cd.ppc.spr[SPR_XER] = xer;
	run(CODE, msr);
}


/*  Checks the state afterwards. For a 32-bit CPU, only the low half of result
    is valid. If rc is set, CR0 is compared with the result.  */
static void check_integer(uint64_t result, uint32_t xer, int rc)
{
	int64_t r = cpu->is_32bit ? (int32_t) result : (int64_t) result;
	uint32_t cr0 = 0;

	if (rc)
		cr0 = (r < 0 ? CR_LT : r > 0 ? CR_GT : CR_EQ) |
		    (xer & XER_SO ? CR_SO : 0);

	CHECK_EQ(cpu->pc, CODE + 4);
	if (cpu->is_32bit)
		CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD], (uint32_t) result);
	else
		CHECK_EQ(cpu->cd.ppc.gpr[RD], result);
	CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], xer);
	CHECK_EQ(cpu->cd.ppc.cr, 0x05555555 | (cr0 << 28));
}


static void test_shift(const struct shift_test *t)
{
	/*  Only the low six bits of rB are the count, and the high half of the
	    source is ignored by a 64-bit CPU:  */
	static const uint64_t high[] = { 0, 0xffffffff00000000ULL,
	    0x5a5a5a5a00000000ULL };
	int i, rc, xer, n = cpu->is_32bit ? 1 : 3, failed = unit_n_failed;
	int alg = t->xo == SRAW || t->xo == SRAWI;

	for (i = 0; i < n; i++)
	    for (rc = 0; rc <= 1; rc++)
		for (xer = 0; xer < 4; xer++) {
			uint32_t old_xer = (xer & 1 ? XER_SO : 0) |
			    (xer & 2 ? XER_CA : 0);
			uint32_t new_xer = old_xer;
			uint64_t result = t->result;

			if (alg)
				new_xer = (old_xer & XER_SO) |
				    (t->ca ? XER_CA : 0);
			if (t->negative)
				result |= 0xffffffff00000000ULL;

			run_integer((31U << 26) | (RA << 21) | (RD << 16) |
			    ((t->xo == SRAWI ? t->count : RB) << 11) |
			    (t->xo << 1) | rc, high[i] | t->rs,
			    high[i] | (xer & 1 ? 0xffffffc0 : 0) | t->count,
			    old_xer, PPC_MSR_SF);
			check_integer(result, new_xer, rc);

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s%s 0x%" PRIx64 ", %i "
				    "(xer 0x%x)\n", cpu->name, t->name,
				    rc ? "." : "", high[i] | t->rs, t->count,
				    (int) old_xer);
				return;
			}
		}
}


static void test_all_shifts(void)
{
	size_t i;

	for (i = 0; i < sizeof(shift_tests) / sizeof(shift_tests[0]); i++)
		test_shift(&shift_tests[i]);

	/*  sld has a seven bit count:  */
	if (!cpu->is_32bit)
		for (i = 0; i < 256; i++) {
			uint64_t s = 0x8123456789abcdefULL;

			run_integer((31U << 26) | (RA << 21) | (RD << 16) |
			    (RB << 11) | (SLD << 1) | 1, s, i, 0, PPC_MSR_SF);
			check_integer((i & 127) >= 64 ? 0 : s << (i & 127),
			    0, 1);
		}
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
		test_all_shifts();
	}

	return unit_result();
}
