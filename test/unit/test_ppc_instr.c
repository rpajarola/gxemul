/*
 *  Unit test of the results and flags of some PowerPC instructions
 *  (src/cpus/cpu_ppc_instr.c), and of the processor version register.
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
#include <unistd.h>

#include "devices.h"

#include "test_ppc.h"

#define	XER_SO		0x80000000
#define	XER_OV		0x40000000
#define	XER_CA		0x20000000

#define	DATA		0x30000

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


static uint64_t get64(uint64_t addr)
{
	unsigned char buf[8];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 8, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 8);
}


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


/*
 *  mtfsf: each bit of the mask selects a field of four bits. FEX and VX are set
 *  from the other bits.
 */
static void test_mtfsf(uint32_t old_fpscr, uint64_t b, int fm,
	uint32_t new_fpscr)
{
	int failed = unit_n_failed;

	put(CODE, 0xfc00058e | (fm << 17) | (2 << 11));
	put(CODE + 4, B_SELF);
	cpu->cd.ppc.fpr[2] = b;
	cpu->cd.ppc.fpscr = old_fpscr;
	run(CODE, PPC_MSR_FP);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(cpu->cd.ppc.fpscr, new_fpscr);

	if (unit_n_failed != failed)
		printf("    ^ %s: mtfsf 0x%x, 0x%" PRIx64 " (old fpscr 0x%x)\n",
		    cpu->name, fm, b, (int) old_fpscr);
}


static void test_all_mtfsf(void)
{
	const uint64_t high = 0xfff8000000000000ULL;
	int i;

	/*  Each field, set and cleared (except for the exception bits):  */
	for (i = 3; i < 8; i++) {
		uint32_t field = 0xf0000000U >> (4 * i);

		/*  Without VXVC, VXSOFT, VXSQRT, and VXCVI:  */
		field &= ~0x80700U;
		test_mtfsf(0, high | 0xfff7f8ff, 0x80 >> i, field);
		test_mtfsf(0x7f8ff, high, 0x80 >> i, 0x7f8ff & ~field);
	}

	test_mtfsf(0, high | 0x3, 0xff, 0x3);
	test_mtfsf(0x3, high, 0xff, 0);
	test_mtfsf(0x3, high | 0xffffffff, 0, 0x3);

	/*  FX and OX are copied, but FEX and VX aren't:  */
	test_mtfsf(0, high | 0xf0000000, 0x80, FX | OX);
	test_mtfsf(0, high | FEX | VX | OX, 0x80, OX);
	test_mtfsf(FX | VX | VXSNAN, high, 0x80, VX | VXSNAN);

	/*  VX and FEX follow the bits which they are a summary of, whichever
	    field is written. FX doesn't.  */
	test_mtfsf(0, high | VXSNAN, 0x40, VX | VXSNAN);
	test_mtfsf(0, high | VXVC, 0x10, VX | VXVC);
	test_mtfsf(0, high | 0x100, 0x04, VX | 0x100);
	test_mtfsf(FX | VX | VXVC, high, 0x10, FX);
	test_mtfsf(FX | VX | VXVC, high | VE, 0x02, FX | FEX | VX | VXVC | VE);
	test_mtfsf(FX | FEX | VX | VXVC | VE, high, 0x02, FX | VX | VXVC);
	test_mtfsf(0, high | OX | 0x40, 0xff, FEX | OX | 0x40);
	test_mtfsf(0, high | 0x08000020, 0xff, FEX | 0x08000020);
	test_mtfsf(0, high | 0x04000010, 0xff, FEX | 0x04000010);
	test_mtfsf(0, high | 0x02000008, 0xff, FEX | 0x02000008);
	test_mtfsf(0, high | OX | 0xb8, 0xff, OX | 0xb8);
}


static void test_frsp(uint64_t b, uint32_t old_fpscr, uint64_t result,
	uint32_t new_fpscr)
{
	int failed = unit_n_failed;

	put(CODE, 0xfc000018 | (1 << 21) | (2 << 11));
	put(CODE + 4, B_SELF);
	cpu->cd.ppc.fpr[1] = OLD_RD;
	cpu->cd.ppc.fpr[2] = b;
	cpu->cd.ppc.fpscr = old_fpscr;
	run(CODE, PPC_MSR_FP);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(cpu->cd.ppc.fpr[1], result);
	CHECK_EQ(cpu->cd.ppc.fpscr, new_fpscr);

	if (unit_n_failed != failed)
		printf("    ^ %s: frsp 0x%" PRIx64 " (old fpscr 0x%x)\n",
		    cpu->name, b, (int) old_fpscr);
}


/*  The class bit of FPRF; the others are the same as in the CR.  */
#define	C		0x00010000

static void test_all_frsp(void)
{
	test_frsp(ONE, 0, ONE, CR_GT << 12);
	test_frsp(MINUS_0, 0, MINUS_0, C | (CR_EQ << 12));
	test_frsp(MINUS_INF, 0, MINUS_INF, (CR_LT | CR_UN) << 12);
	test_frsp(0x3ff0000010000001ULL, 0, 0x3ff0000020000000ULL,
	    0x82060000 | (CR_GT << 12));	/*  FX, XX, FR, FI  */

	/*  A NaN keeps its sign and the bits which fit:  */
	test_frsp(QNAN, 0, QNAN, C | (CR_UN << 12));
	test_frsp(QNAN2, CR_EQ << 12, 0xffffffffe0000000ULL,
	    C | (CR_UN << 12));
	test_frsp(QNAN, VE, QNAN, VE | C | (CR_UN << 12));
	test_frsp(SNAN, 0, QNAN, FX | VX | VXSNAN | C | (CR_UN << 12));
	test_frsp(SNAN2, 0, 0xffffffffe0000000ULL,
	    FX | VX | VXSNAN | C | (CR_UN << 12));

	/*  An enabled exception leaves the register and FPRF alone:  */
	test_frsp(SNAN, VE | (CR_EQ << 12), OLD_RD,
	    FX | FEX | VX | VXSNAN | VE | (CR_EQ << 12));

	/*  The exception bits are sticky:  */
	test_frsp(ONE, FX | VX | VXSNAN, ONE, FX | VX | VXSNAN | (CR_GT << 12));
	test_frsp(SNAN, VX | VXSNAN, QNAN, VX | VXSNAN | C | (CR_UN << 12));
}


/*
 *  Floating-point arithmetic: f4 = f1 op f2, f1 * f3, or f1 * f3 +- f2. The
 *  expected results were calculated with exact fractions, by a separate program
 *  which follows section 3.3 of the 64-bit edition. An operation which is
 *  suppressed leaves OLD_RD in f4.
 */
#define	FADD		0xfc81102a
#define	FSUB		0xfc811028
#define	FMUL		0xfc8100f2
#define	FDIV		0xfc811024
#define	FMADD		0xfc8110fa
#define	FMSUB		0xfc8110f8
#define	FADDS		0xec81102a
#define	FSUBS		0xec811028
#define	FMULS		0xec8100f2
#define	FDIVS		0xec811024
#define	FRSP		0xfc801018
#define	FCTIWZ		0xfc80101e
#define	FNMSUB		0xfc8110fc
#define	FNMADD		0xfc8110fe
#define	FMSUBS		0xec8110f8
#define	FMADDS		0xec8110fa
#define	FNMSUBS		0xec8110fc
#define	FNMADDS		0xec8110fe
#define	FCTIW		0xfc80101c

static const struct arith_test {
	uint32_t	iword;
	uint64_t	a, b, c;
	uint32_t	old_fpscr;
	uint64_t	result;
	uint32_t	fpscr;
} arith_tests[] = {
	{ FADD, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x0, 0x3ff0000000000000ULL, 0x82024000 },
	{ FSUB, 0xbff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x0, 0xbff0000000000000ULL, 0x82028000 },
	{ FDIV, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x0, 0x3fd5555555555555ULL, 0x82024000 },
	{ FDIVS, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x0, 0x3fd5555560000000ULL, 0x82064000 },
	{ FADDS, 0x3ff0000000000000ULL, 0x3e60000000000000ULL, 0x0,
	    0x0, 0x3ff0000000000000ULL, 0x82024000 },
	{ FMULS, 0x3ff19999a0000000ULL, 0x0, 0x3ff3333340000000ULL,
	    0x0, 0x3ff51eb860000000ULL, 0x82024000 },
	{ FMUL, 0x7fefffffffffffffULL, 0x0, 0xc000000000000000ULL,
	    0x0, 0xfff0000000000000ULL, 0x92029000 },
	{ FMULS, 0x47efffffe0000000ULL, 0x0, 0x4000000000000000ULL,
	    0x0, 0x7ff0000000000000ULL, 0x92025000 },
	{ FSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x0, 0x0, 0x2000 },
	{ FADD, 0x8000000000000000ULL, 0x0, 0x0,
	    0x0, 0x0, 0x2000 },
	{ FMUL, 0x10000000000000ULL, 0x0, 0x3fefffffffffffffULL,
	    0x0, 0x10000000000000ULL, 0x8a064000 },
	{ FDIV, 0x8000000000000001ULL, 0x4000000000000000ULL, 0x0,
	    0x0, 0x8000000000000000ULL, 0x8a032000 },
	{ FDIVS, 0x3810000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x0, 0x37f5555580000000ULL, 0x8a074000 },
	{ FMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x0, 0x3cc0000000000000ULL, 0x82024000 },
	{ FMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x0, 0x3cc0000000000000ULL, 0x82024000 },
	{ FRSP, 0x0, 0x3ff0000010000000ULL, 0x0,
	    0x0, 0x3ff0000000000000ULL, 0x82024000 },
	{ FADD, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x1, 0x3ff0000000000000ULL, 0x82024001 },
	{ FSUB, 0xbff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x1, 0xbff0000000000000ULL, 0x82028001 },
	{ FDIV, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x1, 0x3fd5555555555555ULL, 0x82024001 },
	{ FDIVS, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x1, 0x3fd5555540000000ULL, 0x82024001 },
	{ FADDS, 0x3ff0000000000000ULL, 0x3e60000000000000ULL, 0x0,
	    0x1, 0x3ff0000000000000ULL, 0x82024001 },
	{ FMULS, 0x3ff19999a0000000ULL, 0x0, 0x3ff3333340000000ULL,
	    0x1, 0x3ff51eb860000000ULL, 0x82024001 },
	{ FMUL, 0x7fefffffffffffffULL, 0x0, 0xc000000000000000ULL,
	    0x1, 0xffefffffffffffffULL, 0x92028001 },
	{ FMULS, 0x47efffffe0000000ULL, 0x0, 0x4000000000000000ULL,
	    0x1, 0x47efffffe0000000ULL, 0x92024001 },
	{ FSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x1, 0x0, 0x2001 },
	{ FADD, 0x8000000000000000ULL, 0x0, 0x0,
	    0x1, 0x0, 0x2001 },
	{ FMUL, 0x10000000000000ULL, 0x0, 0x3fefffffffffffffULL,
	    0x1, 0xfffffffffffffULL, 0x8a034001 },
	{ FDIV, 0x8000000000000001ULL, 0x4000000000000000ULL, 0x0,
	    0x1, 0x8000000000000000ULL, 0x8a032001 },
	{ FDIVS, 0x3810000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x1, 0x37f5555500000000ULL, 0x8a034001 },
	{ FMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x1, 0x3cc0000000000000ULL, 0x82024001 },
	{ FMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x1, 0x3cc0000000000000ULL, 0x82024001 },
	{ FRSP, 0x0, 0x3ff0000010000000ULL, 0x0,
	    0x1, 0x3ff0000000000000ULL, 0x82024001 },
	{ FADD, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x2, 0x3ff0000000000001ULL, 0x82064002 },
	{ FSUB, 0xbff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x2, 0xbff0000000000000ULL, 0x82028002 },
	{ FDIV, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x2, 0x3fd5555555555556ULL, 0x82064002 },
	{ FDIVS, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x2, 0x3fd5555560000000ULL, 0x82064002 },
	{ FADDS, 0x3ff0000000000000ULL, 0x3e60000000000000ULL, 0x0,
	    0x2, 0x3ff0000020000000ULL, 0x82064002 },
	{ FMULS, 0x3ff19999a0000000ULL, 0x0, 0x3ff3333340000000ULL,
	    0x2, 0x3ff51eb880000000ULL, 0x82064002 },
	{ FMUL, 0x7fefffffffffffffULL, 0x0, 0xc000000000000000ULL,
	    0x2, 0xffefffffffffffffULL, 0x92028002 },
	{ FMULS, 0x47efffffe0000000ULL, 0x0, 0x4000000000000000ULL,
	    0x2, 0x7ff0000000000000ULL, 0x92025002 },
	{ FSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x2, 0x0, 0x2002 },
	{ FADD, 0x8000000000000000ULL, 0x0, 0x0,
	    0x2, 0x0, 0x2002 },
	{ FMUL, 0x10000000000000ULL, 0x0, 0x3fefffffffffffffULL,
	    0x2, 0x10000000000000ULL, 0x8a064002 },
	{ FDIV, 0x8000000000000001ULL, 0x4000000000000000ULL, 0x0,
	    0x2, 0x8000000000000000ULL, 0x8a032002 },
	{ FDIVS, 0x3810000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x2, 0x37f5555580000000ULL, 0x8a074002 },
	{ FMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x2, 0x3cc0000000000001ULL, 0x82064002 },
	{ FMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x2, 0x3cc0000000000001ULL, 0x82064002 },
	{ FRSP, 0x0, 0x3ff0000010000000ULL, 0x0,
	    0x2, 0x3ff0000020000000ULL, 0x82064002 },
	{ FADD, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x3, 0x3ff0000000000000ULL, 0x82024003 },
	{ FSUB, 0xbff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x3, 0xbff0000000000001ULL, 0x82068003 },
	{ FDIV, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x3, 0x3fd5555555555555ULL, 0x82024003 },
	{ FDIVS, 0x3ff0000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x3, 0x3fd5555540000000ULL, 0x82024003 },
	{ FADDS, 0x3ff0000000000000ULL, 0x3e60000000000000ULL, 0x0,
	    0x3, 0x3ff0000000000000ULL, 0x82024003 },
	{ FMULS, 0x3ff19999a0000000ULL, 0x0, 0x3ff3333340000000ULL,
	    0x3, 0x3ff51eb860000000ULL, 0x82024003 },
	{ FMUL, 0x7fefffffffffffffULL, 0x0, 0xc000000000000000ULL,
	    0x3, 0xfff0000000000000ULL, 0x92029003 },
	{ FMULS, 0x47efffffe0000000ULL, 0x0, 0x4000000000000000ULL,
	    0x3, 0x47efffffe0000000ULL, 0x92024003 },
	{ FSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x3, 0x8000000000000000ULL, 0x12003 },
	{ FADD, 0x8000000000000000ULL, 0x0, 0x0,
	    0x3, 0x8000000000000000ULL, 0x12003 },
	{ FMUL, 0x10000000000000ULL, 0x0, 0x3fefffffffffffffULL,
	    0x3, 0xfffffffffffffULL, 0x8a034003 },
	{ FDIV, 0x8000000000000001ULL, 0x4000000000000000ULL, 0x0,
	    0x3, 0x8000000000000001ULL, 0x8a078003 },
	{ FDIVS, 0x3810000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x3, 0x37f5555500000000ULL, 0x8a034003 },
	{ FMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x3, 0x3cc0000000000000ULL, 0x82024003 },
	{ FMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x3, 0x3cc0000000000000ULL, 0x82024003 },
	{ FRSP, 0x0, 0x3ff0000010000000ULL, 0x0,
	    0x3, 0x3ff0000000000000ULL, 0x82024003 },
	{ FMADD, 0x3fb999999999999aULL, 0xbff0000000000000ULL, 0x4024000000000000ULL,
	    0x0, 0x3c90000000000000ULL, 0x4000 },
	{ FMSUB, 0x7fefffffffffffffULL, 0x7fefffffffffffffULL, 0x4000000000000000ULL,
	    0x0, 0x7fefffffffffffffULL, 0x4000 },
	{ FMADD, 0x10000000000000ULL, 0x1, 0x3ca0000000000000ULL,
	    0x0, 0x2, 0x8a074000 },
	{ FMSUB, 0x3ca0000000000000ULL, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL,
	    0x0, 0xbff0000000000000ULL, 0x82068000 },
	{ FADD, 0xfffffffffffffULL, 0x1, 0x0,
	    0x0, 0x10000000000000ULL, 0x4000 },
	{ FSUB, 0x10000000000000ULL, 0x1, 0x0,
	    0x0, 0xfffffffffffffULL, 0x14000 },
	{ FDIV, 0x10000000000000ULL, 0x4000000000000000ULL, 0x0,
	    0x0, 0x8000000000000ULL, 0x14000 },
	{ FSUB, 0x7ff0000000000000ULL, 0x7ff0000000000000ULL, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0811000 },
	{ FADD, 0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x0,
	    0x80, 0x123456789abcdefULL, 0xe0800080 },
	{ FADD, 0x7ff0000000000000ULL, 0x7ff0000000000000ULL, 0x0,
	    0x0, 0x7ff0000000000000ULL, 0x5000 },
	{ FDIV, 0x7ff0000000000000ULL, 0x7ff0000000000000ULL, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0411000 },
	{ FDIV, 0x0, 0x8000000000000000ULL, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0211000 },
	{ FDIV, 0x0, 0x0, 0x0,
	    0x5080, 0x123456789abcdefULL, 0xe0205080 },
	{ FMUL, 0x7ff0000000000000ULL, 0x0, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0111000 },
	{ FMADD, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0111000 },
	{ FMADD, 0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x4000000000000000ULL,
	    0x0, 0x7ff8000000000000ULL, 0xa0811000 },
	{ FDIV, 0x3ff0000000000000ULL, 0x8000000000000000ULL, 0x0,
	    0x0, 0xfff0000000000000ULL, 0x84009000 },
	{ FDIV, 0x3ff0000000000000ULL, 0x0, 0x0,
	    0x5010, 0x123456789abcdefULL, 0xc4005010 },
	{ FDIV, 0x3ff0000000000000ULL, 0xfff0000000000000ULL, 0x0,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FADD, 0x3ff0000000000000ULL, 0x7ff8000000000123ULL, 0x0,
	    0x60000, 0x7ff8000000000123ULL, 0x11000 },
	{ FADD, 0x7ff8000000000123ULL, 0x7ff0000000000001ULL, 0x0,
	    0x0, 0x7ff8000000000123ULL, 0xa1011000 },
	{ FSUB, 0x3ff0000000000000ULL, 0xfff8000000000123ULL, 0x0,
	    0x0, 0xfff8000000000123ULL, 0x11000 },
	{ FMSUB, 0x3ff0000000000000ULL, 0x7ff8000000000123ULL, 0x7ff0000000000001ULL,
	    0x0, 0x7ff8000000000123ULL, 0xa1011000 },
	{ FMUL, 0x3ff0000000000000ULL, 0x0, 0x7ff0000000000001ULL,
	    0x80, 0x123456789abcdefULL, 0xe1000080 },
	{ FMADD, 0x7ff0000000000000ULL, 0x7ff0000000000001ULL, 0x0,
	    0x0, 0x7ff8000000000001ULL, 0xa1111000 },
	{ FMUL, 0x7fefffffffffffffULL, 0x0, 0x7fefffffffffffffULL,
	    0x40, 0x5feffffffffffffeULL, 0xd2024040 },
	{ FMULS, 0x47efffffe0000000ULL, 0x0, 0x47efffffe0000000ULL,
	    0x40, 0x43efffffc0000000ULL, 0xd2024040 },
	{ FMUL, 0x10000000000000ULL, 0x0, 0x10000000000001ULL,
	    0x20, 0x2030000000000001ULL, 0xc8004020 },
	{ FMULS, 0x3810000000000000ULL, 0x0, 0x3810000000000000ULL,
	    0x20, 0x3c30000000000000ULL, 0xc8004020 },
	{ FDIV, 0x10000000000000ULL, 0x4000000000000000ULL, 0x0,
	    0x20, 0x6000000000000000ULL, 0xc8004020 },
	{ FMUL, 0x10000000000000ULL, 0x0, 0x1,
	    0x8, 0x0, 0xca022008 },
	{ FADD, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x8, 0x3ff0000000000000ULL, 0xc2024008 },
	{ FADD, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0xa3060000, 0x4000000000000000ULL, 0xa3004000 },
	{ FADD, 0x3ff0000000000000ULL, 0x3ca0000000000000ULL, 0x0,
	    0x2000000, 0x3ff0000000000000ULL, 0x2024000 },
	{ FRSP, 0x0, 0x36a0000000000000ULL, 0x0,
	    0x0, 0x36a0000000000000ULL, 0x14000 },
	{ FRSP, 0x0, 0x1b54000000000000ULL, 0x0,
	    0x0, 0x0, 0x8a022000 },
	{ FRSP, 0x0, 0x7fefffffffffffffULL, 0x0,
	    0x0, 0x7ff0000000000000ULL, 0x92025000 },
	{ FRSP, 0x0, 0x7fefffffffffffffULL, 0x0,
	    0x40, 0x73f0000000000000ULL, 0xd2064040 },
	{ FDIVS, 0x3810000000000000ULL, 0x4008000000000000ULL, 0x0,
	    0x20, 0x43f5555560000000ULL, 0xca064020 },
	{ FSUBS, 0x3810000000000000ULL, 0x36a0000000000000ULL, 0x0,
	    0x0, 0x380fffffc0000000ULL, 0x14000 },

	/*  FPRF, and the high half of the result, are undefined:  */
	{ FCTIWZ, 0, 0x4004000000000000ULL, 0, 0x4000, 2, 0x82024000 },
	{ FCTIWZ, 0, 0xc004000000000000ULL, 0, 0, 0xfffffffe, 0x82020000 },
	{ FCTIWZ, 0, 0xc010000000000000ULL, 0, 0x20000, 0xfffffffc, 0 },
	{ FCTIWZ, 0, 0x8000000000000000ULL, 0, 0, 0, 0 },
	{ FCTIWZ, 0, 0x3fefffffffffffffULL, 0, 2, 0, 0x82020002 },
	{ FCTIWZ, 0, 0x41dfffffffffffffULL, 0, 0, 0x7fffffff, 0x82020000 },
	{ FCTIWZ, 0, 0x41e0000000000000ULL, 0, 0, 0x7fffffff, 0xa0000100 },
	{ FCTIWZ, 0, 0xc1e00000001fffffULL, 0, 0, 0x80000000, 0x82020000 },
	{ FCTIWZ, 0, 0xc1e0000000200000ULL, 0, 0, 0x80000000, 0xa0000100 },
	{ FCTIWZ, 0, INF, 0, 0, 0x7fffffff, 0xa0000100 },
	{ FCTIWZ, 0, MINUS_INF, 0, 0, 0x80000000, 0xa0000100 },
	{ FCTIWZ, 0, QNAN, 0, 0, 0x80000000, 0xa0000100 },
	{ FCTIWZ, 0, SNAN, 0, 0, 0x80000000, 0xa1000100 },
	{ FCTIWZ, 0, QNAN, 0, VE, OLD_RD, 0xe0000180 },

	/*  The other multiply-add instructions, and fctiw. The expected values
	    were calculated with exact fractions, from the rules in the manual:
	    the result is rounded before it is negated, and a NaN isn't
	    negated.  */
	{ FNMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x0, 0xbcc0000000000000ULL, 0x82028000 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x0, 0xbcc0000000000000ULL, 0x82028000 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x4008000000000000ULL, 0x3ff0000000000001ULL,
	    0x0, 0x3ffffffffffffffeULL, 0x82064000 },
	{ FMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x0, 0x4010000020000000ULL, 0x82064000 },
	{ FMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x0, 0xbfffffffc0000000ULL, 0x82068000 },
	{ FNMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x0, 0xc010000020000000ULL, 0x82068000 },
	{ FNMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x0, 0x3fffffffc0000000ULL, 0x82064000 },
	{ FNMADD, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMADDS, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMADD, 0x7fefffffffffffffULL, 0x0, 0x4000000000000000ULL,
	    0x0, 0xfff0000000000000ULL, 0x92029000 },
	{ FMSUBS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x0, 0xfff0000000000000ULL, 0x92029000 },
	{ FNMADDS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x0, 0x7ff0000000000000ULL, 0x92025000 },
	{ FNMSUBS, 0x3810000000000000ULL, 0x36a0000000000000ULL, 0x3fe0000000000000ULL,
	    0x0, 0xb7ffffff80000000ULL, 0x18000 },
	{ FNMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x1, 0xbcc0000000000000ULL, 0x82028001 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x1, 0xbcc0000000000000ULL, 0x82028001 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x4008000000000000ULL, 0x3ff0000000000001ULL,
	    0x1, 0x3ffffffffffffffdULL, 0x82024001 },
	{ FMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x1, 0x4010000000000000ULL, 0x82024001 },
	{ FMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x1, 0xbfffffffa0000000ULL, 0x82028001 },
	{ FNMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x1, 0xc010000000000000ULL, 0x82028001 },
	{ FNMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x1, 0x3fffffffa0000000ULL, 0x82024001 },
	{ FNMADD, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x1, 0x8000000000000000ULL, 0x12001 },
	{ FNMSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x1, 0x8000000000000000ULL, 0x12001 },
	{ FNMADDS, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x1, 0x8000000000000000ULL, 0x12001 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x1, 0x8000000000000000ULL, 0x12001 },
	{ FNMADD, 0x7fefffffffffffffULL, 0x0, 0x4000000000000000ULL,
	    0x1, 0xffefffffffffffffULL, 0x92028001 },
	{ FMSUBS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x1, 0xc7efffffe0000000ULL, 0x92028001 },
	{ FNMADDS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x1, 0x47efffffe0000000ULL, 0x92024001 },
	{ FNMSUBS, 0x3810000000000000ULL, 0x36a0000000000000ULL, 0x3fe0000000000000ULL,
	    0x1, 0xb7ffffff80000000ULL, 0x18001 },
	{ FNMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x2, 0xbcc0000000000001ULL, 0x82068002 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x2, 0xbcc0000000000001ULL, 0x82068002 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x4008000000000000ULL, 0x3ff0000000000001ULL,
	    0x2, 0x3ffffffffffffffdULL, 0x82024002 },
	{ FMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x2, 0x4010000020000000ULL, 0x82064002 },
	{ FMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x2, 0xbfffffffa0000000ULL, 0x82028002 },
	{ FNMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x2, 0xc010000020000000ULL, 0x82068002 },
	{ FNMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x2, 0x3fffffffa0000000ULL, 0x82024002 },
	{ FNMADD, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x2, 0x8000000000000000ULL, 0x12002 },
	{ FNMSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x2, 0x8000000000000000ULL, 0x12002 },
	{ FNMADDS, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x2, 0x8000000000000000ULL, 0x12002 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x2, 0x8000000000000000ULL, 0x12002 },
	{ FNMADD, 0x7fefffffffffffffULL, 0x0, 0x4000000000000000ULL,
	    0x2, 0xfff0000000000000ULL, 0x92029002 },
	{ FMSUBS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x2, 0xc7efffffe0000000ULL, 0x92028002 },
	{ FNMADDS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x2, 0x47efffffe0000000ULL, 0x92024002 },
	{ FNMSUBS, 0x3810000000000000ULL, 0x36a0000000000000ULL, 0x3fe0000000000000ULL,
	    0x2, 0xb7ffffff80000000ULL, 0x18002 },
	{ FNMADD, 0x3ff0000000000001ULL, 0xbff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x3, 0xbcc0000000000000ULL, 0x82028003 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x3, 0xbcc0000000000000ULL, 0x82028003 },
	{ FNMSUB, 0x3ff0000000000001ULL, 0x4008000000000000ULL, 0x3ff0000000000001ULL,
	    0x3, 0x3ffffffffffffffeULL, 0x82064003 },
	{ FMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x3, 0x4010000000000000ULL, 0x82024003 },
	{ FMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x3, 0xbfffffffc0000000ULL, 0x82068003 },
	{ FNMADDS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x3, 0xc010000000000000ULL, 0x82028003 },
	{ FNMSUBS, 0x3ff0000020000000ULL, 0x4008000000000000ULL, 0x3ff0000020000000ULL,
	    0x3, 0x3fffffffc0000000ULL, 0x82064003 },
	{ FNMADD, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x3, 0x0, 0x2003 },
	{ FNMSUB, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x3, 0x0, 0x2003 },
	{ FNMADDS, 0x3ff0000000000000ULL, 0xbff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x3, 0x0, 0x2003 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x3, 0x0, 0x2003 },
	{ FNMADD, 0x7fefffffffffffffULL, 0x0, 0x4000000000000000ULL,
	    0x3, 0xffefffffffffffffULL, 0x92028003 },
	{ FMSUBS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x3, 0xfff0000000000000ULL, 0x92029003 },
	{ FNMADDS, 0x47efffffe0000000ULL, 0x0, 0xc000000000000000ULL,
	    0x3, 0x7ff0000000000000ULL, 0x92025003 },
	{ FNMSUBS, 0x3810000000000000ULL, 0x36a0000000000000ULL, 0x3fe0000000000000ULL,
	    0x3, 0xb7ffffff80000000ULL, 0x18003 },
	{ FMADDS, 0x3ff0010000000000ULL, 0x3af0000000000000ULL, 0x3ff0010000000000ULL,
	    0x0, 0x3ff0020020000000ULL, 0x82064000 },
	{ FMADDS, 0x3ff0010000000000ULL, 0x0, 0x3ff0010000000000ULL,
	    0x0, 0x3ff0020000000000ULL, 0x82024000 },
	{ FMSUBS, 0x3ff0010000000000ULL, 0x3af0000000000000ULL, 0x3ff0010000000000ULL,
	    0x0, 0x3ff0020000000000ULL, 0x82024000 },
	{ FMSUBS, 0x3ff0010000000000ULL, 0x0, 0x3ff0010000000000ULL,
	    0x0, 0x3ff0020000000000ULL, 0x82024000 },
	{ FNMADDS, 0x3ff0010000000000ULL, 0x3af0000000000000ULL, 0x3ff0010000000000ULL,
	    0x0, 0xbff0020020000000ULL, 0x82068000 },
	{ FNMADDS, 0x3ff0010000000000ULL, 0x0, 0x3ff0010000000000ULL,
	    0x0, 0xbff0020000000000ULL, 0x82028000 },
	{ FNMSUBS, 0x3ff0010000000000ULL, 0x3af0000000000000ULL, 0x3ff0010000000000ULL,
	    0x0, 0xbff0020000000000ULL, 0x82028000 },
	{ FNMSUBS, 0x3ff0010000000000ULL, 0x0, 0x3ff0010000000000ULL,
	    0x0, 0xbff0020000000000ULL, 0x82028000 },
	{ FNMADD, 0x7ff8000000000123ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x7ff8000000000123ULL, 0x11000 },
	{ FNMADD, 0x3ff0000000000000ULL, 0xfff8000000000123ULL, 0x7ff0000000000001ULL,
	    0x0, 0xfff8000000000123ULL, 0xa1011000 },
	{ FNMADD, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0xfff0000000000001ULL,
	    0x0, 0xfff8000000000001ULL, 0xa1011000 },
	{ FNMADD, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0111000 },
	{ FNMADD, 0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x7ff8000000000000ULL, 0xa0811000 },
	{ FNMADD, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0xfff0000000000000ULL, 0x9000 },
	{ FNMADD, 0x3ff0000000000000ULL, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0xfff0000000000000ULL, 0x9000 },
	{ FNMADD, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x5080, 0x123456789abcdefULL, 0xe0105080 },
	{ FNMADD, 0x7ff0000000000001ULL, 0x3ff0000000000000ULL, 0x0,
	    0x80, 0x123456789abcdefULL, 0xe1000080 },
	{ FNMADD, 0x0, 0x0, 0x3ff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMADD, 0x0, 0x0, 0xbff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMSUBS, 0x7ff8000000000123ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x7ff8000000000123ULL, 0x11000 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0xfff8000000000123ULL, 0x7ff0000000000001ULL,
	    0x0, 0xfff8000000000123ULL, 0xa1011000 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL, 0xfff0000000000001ULL,
	    0x0, 0xfff8000000000001ULL, 0xa1011000 },
	{ FNMSUBS, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x0, 0x7ff8000000000000ULL, 0xa0111000 },
	{ FNMSUBS, 0x7ff0000000000000ULL, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x7ff8000000000000ULL, 0xa0811000 },
	{ FNMSUBS, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0xfff0000000000000ULL, 0x9000 },
	{ FNMSUBS, 0x3ff0000000000000ULL, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x7ff0000000000000ULL, 0x5000 },
	{ FNMSUBS, 0x7ff0000000000000ULL, 0x3ff0000000000000ULL, 0x0,
	    0x5080, 0x123456789abcdefULL, 0xe0105080 },
	{ FNMSUBS, 0x7ff0000000000001ULL, 0x3ff0000000000000ULL, 0x0,
	    0x80, 0x123456789abcdefULL, 0xe1000080 },
	{ FNMSUBS, 0x0, 0x8000000000000000ULL, 0x3ff0000000000000ULL,
	    0x0, 0x8000000000000000ULL, 0x12000 },
	{ FNMSUBS, 0x0, 0x0, 0xbff0000000000000ULL,
	    0x0, 0x0, 0x2000 },
	{ FNMADD, 0x7fefffffffffffffULL, 0x0, 0x4000000000000000ULL,
	    0x40, 0x9fffffffffffffffULL, 0xd0008040 },
	{ FNMSUB, 0x10000000000000ULL, 0x0, 0x3fe0000000000000ULL,
	    0x20, 0xe000000000000000ULL, 0xc8008020 },
	{ FNMADDS, 0x47efffffe0000000ULL, 0x0, 0x4000000000000000ULL,
	    0x40, 0xbbffffffe0000000ULL, 0xd0008040 },
	{ FMADDS, 0x3810000000000000ULL, 0x0, 0x3fe0000000000000ULL,
	    0x20, 0x4400000000000000ULL, 0xc8004020 },
	{ FNMADD, 0x3ff0000000000001ULL, 0x3ff0000000000000ULL, 0x3ff0000000000001ULL,
	    0x8, 0xc000000000000001ULL, 0xc2028008 },
	{ FCTIW, 0x0, 0x4004000000000000ULL, 0x0,
	    0x0, 0x2, 0x82020000 },
	{ FCTIW, 0x0, 0xc004000000000000ULL, 0x0,
	    0x0, 0xfffffffe, 0x82020000 },
	{ FCTIW, 0x0, 0x3ff8000000000000ULL, 0x0,
	    0x0, 0x2, 0x82060000 },
	{ FCTIW, 0x0, 0x3fe0000000000000ULL, 0x0,
	    0x0, 0x0, 0x82020000 },
	{ FCTIW, 0x0, 0xbfe0000000000000ULL, 0x0,
	    0x0, 0x0, 0x82020000 },
	{ FCTIW, 0x0, 0x3fdf5c28f5c28f5cULL, 0x0,
	    0x0, 0x0, 0x82020000 },
	{ FCTIW, 0x0, 0x81a56e1fc2f8f359ULL, 0x0,
	    0x0, 0x0, 0x82020000 },
	{ FCTIW, 0x0, 0x41dfffffffe00000ULL, 0x0,
	    0x0, 0x7fffffff, 0xa0000100 },
	{ FCTIW, 0x0, 0x41dfffffffd00000ULL, 0x0,
	    0x0, 0x7fffffff, 0x82020000 },
	{ FCTIW, 0x0, 0xc1e0000000100000ULL, 0x0,
	    0x0, 0x80000000, 0x82020000 },
	{ FCTIW, 0x0, 0xc1e0000000180000ULL, 0x0,
	    0x0, 0x80000000, 0xa0000100 },
	{ FCTIW, 0x0, 0x4004000000000000ULL, 0x0,
	    0x1, 0x2, 0x82020001 },
	{ FCTIW, 0x0, 0xc004000000000000ULL, 0x0,
	    0x1, 0xfffffffe, 0x82020001 },
	{ FCTIW, 0x0, 0x3ff8000000000000ULL, 0x0,
	    0x1, 0x1, 0x82020001 },
	{ FCTIW, 0x0, 0x3fe0000000000000ULL, 0x0,
	    0x1, 0x0, 0x82020001 },
	{ FCTIW, 0x0, 0xbfe0000000000000ULL, 0x0,
	    0x1, 0x0, 0x82020001 },
	{ FCTIW, 0x0, 0x3fdf5c28f5c28f5cULL, 0x0,
	    0x1, 0x0, 0x82020001 },
	{ FCTIW, 0x0, 0x81a56e1fc2f8f359ULL, 0x0,
	    0x1, 0x0, 0x82020001 },
	{ FCTIW, 0x0, 0x41dfffffffe00000ULL, 0x0,
	    0x1, 0x7fffffff, 0x82020001 },
	{ FCTIW, 0x0, 0x41dfffffffd00000ULL, 0x0,
	    0x1, 0x7fffffff, 0x82020001 },
	{ FCTIW, 0x0, 0xc1e0000000100000ULL, 0x0,
	    0x1, 0x80000000, 0x82020001 },
	{ FCTIW, 0x0, 0xc1e0000000180000ULL, 0x0,
	    0x1, 0x80000000, 0x82020001 },
	{ FCTIW, 0x0, 0x4004000000000000ULL, 0x0,
	    0x2, 0x3, 0x82060002 },
	{ FCTIW, 0x0, 0xc004000000000000ULL, 0x0,
	    0x2, 0xfffffffe, 0x82020002 },
	{ FCTIW, 0x0, 0x3ff8000000000000ULL, 0x0,
	    0x2, 0x2, 0x82060002 },
	{ FCTIW, 0x0, 0x3fe0000000000000ULL, 0x0,
	    0x2, 0x1, 0x82060002 },
	{ FCTIW, 0x0, 0xbfe0000000000000ULL, 0x0,
	    0x2, 0x0, 0x82020002 },
	{ FCTIW, 0x0, 0x3fdf5c28f5c28f5cULL, 0x0,
	    0x2, 0x1, 0x82060002 },
	{ FCTIW, 0x0, 0x81a56e1fc2f8f359ULL, 0x0,
	    0x2, 0x0, 0x82020002 },
	{ FCTIW, 0x0, 0x41dfffffffe00000ULL, 0x0,
	    0x2, 0x7fffffff, 0xa0000102 },
	{ FCTIW, 0x0, 0x41dfffffffd00000ULL, 0x0,
	    0x2, 0x7fffffff, 0xa0000102 },
	{ FCTIW, 0x0, 0xc1e0000000100000ULL, 0x0,
	    0x2, 0x80000000, 0x82020002 },
	{ FCTIW, 0x0, 0xc1e0000000180000ULL, 0x0,
	    0x2, 0x80000000, 0x82020002 },
	{ FCTIW, 0x0, 0x4004000000000000ULL, 0x0,
	    0x3, 0x2, 0x82020003 },
	{ FCTIW, 0x0, 0xc004000000000000ULL, 0x0,
	    0x3, 0xfffffffd, 0x82060003 },
	{ FCTIW, 0x0, 0x3ff8000000000000ULL, 0x0,
	    0x3, 0x1, 0x82020003 },
	{ FCTIW, 0x0, 0x3fe0000000000000ULL, 0x0,
	    0x3, 0x0, 0x82020003 },
	{ FCTIW, 0x0, 0xbfe0000000000000ULL, 0x0,
	    0x3, 0xffffffff, 0x82060003 },
	{ FCTIW, 0x0, 0x3fdf5c28f5c28f5cULL, 0x0,
	    0x3, 0x0, 0x82020003 },
	{ FCTIW, 0x0, 0x81a56e1fc2f8f359ULL, 0x0,
	    0x3, 0xffffffff, 0x82060003 },
	{ FCTIW, 0x0, 0x41dfffffffe00000ULL, 0x0,
	    0x3, 0x7fffffff, 0x82020003 },
	{ FCTIW, 0x0, 0x41dfffffffd00000ULL, 0x0,
	    0x3, 0x7fffffff, 0x82020003 },
	{ FCTIW, 0x0, 0xc1e0000000100000ULL, 0x0,
	    0x3, 0x80000000, 0xa0000103 },
	{ FCTIW, 0x0, 0xc1e0000000180000ULL, 0x0,
	    0x3, 0x80000000, 0xa0000103 },
	{ FCTIW, 0x0, 0x0, 0x0,
	    0x24002, 0x0, 0x4002 },
	{ FCTIW, 0x0, 0xc01c000000000000ULL, 0x0,
	    0x24002, 0xfffffff9, 0x4002 },
	{ FCTIW, 0x0, 0x41dfffffffc00000ULL, 0x0,
	    0x24002, 0x7fffffff, 0x4002 },
	{ FCTIW, 0x0, 0xc1e0000000000000ULL, 0x0,
	    0x24002, 0x80000000, 0x4002 },
	{ FCTIW, 0x0, 0x41e0000000000000ULL, 0x0,
	    0x24002, 0x7fffffff, 0xa0004102 },
	{ FCTIW, 0x0, 0xc1e0000000200000ULL, 0x0,
	    0x24002, 0x80000000, 0xa0004102 },
	{ FCTIW, 0x0, 0x7e37e43c8800759cULL, 0x0,
	    0x24002, 0x7fffffff, 0xa0004102 },
	{ FCTIW, 0x0, 0x7ff0000000000000ULL, 0x0,
	    0x0, 0x7fffffff, 0xa0000100 },
	{ FCTIW, 0x0, 0xfff0000000000000ULL, 0x0,
	    0x0, 0x80000000, 0xa0000100 },
	{ FCTIW, 0x0, 0x7ff8000000000123ULL, 0x0,
	    0x0, 0x80000000, 0xa0000100 },
	{ FCTIW, 0x0, 0xfff0000000000001ULL, 0x0,
	    0x0, 0x80000000, 0xa1000100 },
	{ FCTIW, 0x0, 0x7ff8000000000123ULL, 0x0,
	    0x80, 0x123456789abcdefULL, 0xe0000180 },
	{ FCTIW, 0x0, 0x4004000000000000ULL, 0x0,
	    0x8, 0x2, 0xc2020008 },
};


/*  With Rc = 1, FPSCR[0-3] is copied to CR1 too. (2.1.3.2, table 2-2.)  */
#define	OLD_CR		0xa5a5a5a5U
static uint32_t cr1(uint32_t fpscr, int rc)
{
	return rc ? (OLD_CR & 0xf0ffffff) | (fpscr >> 28) << 24 : OLD_CR;
}


static void test_arithmetic(void)
{
	size_t i;

	for (i = 0; i < 2 * sizeof(arith_tests) / sizeof(arith_tests[0]); i++) {
		const struct arith_test *t = &arith_tests[i / 2];
		int rc = i & 1, failed = unit_n_failed;

		put(CODE, t->iword | rc);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.fpr[1] = t->a;
		cpu->cd.ppc.fpr[2] = t->b;
		cpu->cd.ppc.fpr[3] = t->c;
		cpu->cd.ppc.fpr[4] = OLD_RD;
		cpu->cd.ppc.fpscr = t->old_fpscr;
		cpu->cd.ppc.cr = OLD_CR;
		run(CODE, PPC_MSR_FP);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.fpr[4], t->result);
		CHECK_EQ(cpu->cd.ppc.fpscr, t->fpscr);
		CHECK_EQ(cpu->cd.ppc.cr, cr1(t->fpscr, rc));

		if (unit_n_failed != failed)
			printf("    ^ %s: 0x%08x, 0x%" PRIx64 ", 0x%" PRIx64
			    ", 0x%" PRIx64 " (old fpscr 0x%x)\n", cpu->name,
			    (int) t->iword | rc, t->a, t->b, t->c,
			    (int) t->old_fpscr);
	}
}


/*  fmr, fneg, fabs and fnabs only change the sign, even that of a NaN, and
    leave the FPSCR alone. mffs is similar.  */
static void test_fp_moves(void)
{
	static const uint64_t values[] = { ONE, MINUS_0, MINUS_INF, QNAN2, SNAN,
	    SNAN2 };
	static const uint32_t old_fpscr[] = { 0, 0x90064001, 0xe1000080 };
	static const struct {
		const char	*name;
		uint32_t	iword;
		uint64_t	clear;
		uint64_t	flip;
	} ops[] = {
		{ "fmr",   0xfc801090, 0, 0 },
		{ "fneg",  0xfc801050, 0, MINUS_0 },
		{ "fabs",  0xfc801210, MINUS_0, 0 },
		{ "fnabs", 0xfc801110, MINUS_0, MINUS_0 },
		{ "mffs",  0xfc80048e, 0, 0 },
	};
	size_t i, j, k;

	for (i = 0; i < 2 * sizeof(ops) / sizeof(ops[0]); i++)
	    for (j = 0; j < sizeof(values) / sizeof(values[0]); j++)
		for (k = 0; k < 3; k++) {
			int o = i / 2, rc = i & 1, failed = unit_n_failed;
			uint64_t result = (values[j] & ~ops[o].clear) ^
			    ops[o].flip;

			if (strcmp(ops[o].name, "mffs") == 0)
				result = old_fpscr[k];
			put(CODE, ops[o].iword | rc);
			put(CODE + 4, B_SELF);
			cpu->cd.ppc.fpr[2] = values[j];
			cpu->cd.ppc.fpr[4] = OLD_RD;
			cpu->cd.ppc.fpscr = old_fpscr[k];
			cpu->cd.ppc.cr = OLD_CR;
			run(CODE, PPC_MSR_FP);
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(cpu->cd.ppc.fpr[4], result);
			CHECK_EQ(cpu->cd.ppc.fpr[2], values[j]);
			CHECK_EQ(cpu->cd.ppc.fpscr, old_fpscr[k]);
			CHECK_EQ(cpu->cd.ppc.cr, cr1(old_fpscr[k], rc));

			if (unit_n_failed != failed)
				printf("    ^ %s: %s%s 0x%" PRIx64 "\n",
				    cpu->name, ops[o].name, rc ? "." : "",
				    values[j]);
		}
}


/*  fsel f4,f1,f3,f2: f3 if f1 >= 0, or else f2. It doesn't change the FPSCR.  */
static void test_fsel(void)
{
	static const struct {
		uint64_t	a;
		int		selects_c;
	} tests[] = {
		{ 0, 1 }, { MINUS_0, 1 }, { ONE, 1 }, { INF, 1 }, { 1, 1 },
		{ ONE | MINUS_0, 0 }, { MINUS_INF, 0 }, { MINUS_0 | 1, 0 },
		{ QNAN, 0 }, { QNAN2, 0 }, { SNAN, 0 }, { SNAN2, 0 },
	};
	size_t i;

	for (i = 0; i < 2 * sizeof(tests) / sizeof(tests[0]); i++) {
		int rc = i & 1, failed = unit_n_failed;

		put(CODE, 0xfc8110ee | rc);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.fpr[1] = tests[i / 2].a;
		cpu->cd.ppc.fpr[2] = SNAN;
		cpu->cd.ppc.fpr[3] = SNAN2;
		cpu->cd.ppc.fpr[4] = OLD_RD;
		cpu->cd.ppc.fpscr = 0x90064080;
		cpu->cd.ppc.cr = OLD_CR;
		run(CODE, PPC_MSR_FP);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.fpr[4], tests[i / 2].selects_c ? SNAN2 :
		    SNAN);
		CHECK_EQ(cpu->cd.ppc.fpscr, 0x90064080);
		CHECK_EQ(cpu->cd.ppc.cr, cr1(0x90064080, rc));

		if (unit_n_failed != failed)
			printf("    ^ %s: fsel 0x%" PRIx64 "\n", cpu->name,
			    tests[i / 2].a);
	}
}


/*
 *  fres and frsqrte: the special cases (chapter 8), and those where the estimate
 *  overflows or underflows. FR and FI are undefined, and XX isn't changed.
 */
#define	FRES		0xec801030
#define	FRSQRTE		0xfc801034
#define	ZX		0x04000000
#define	VXSQRT		0x00000200
static const struct {
	uint32_t	iword;
	uint64_t	b;
	uint32_t	old_fpscr;
	uint64_t	result;
	uint32_t	fpscr;
} estimate_tests[] = {
	{ FRES, INF, 0, 0, 0x2000 },
	{ FRES, MINUS_INF, 0, MINUS_0, 0x12000 },
	{ FRES, 0, 0, INF, FX | ZX | 0x5000 },
	{ FRES, MINUS_0, 0, MINUS_INF, FX | ZX | 0x9000 },
	{ FRES, 0, 0x4010, OLD_RD, FX | FEX | ZX | 0x4010 },
	{ FRES, QNAN2, 0, QNAN2, 0x11000 },
	{ FRES, SNAN, 0, QNAN | 1, FX | VX | VXSNAN | 0x11000 },
	{ FRES, SNAN, 0x4080, OLD_RD, FX | FEX | VX | VXSNAN | 0x4080 },
	{ FRES, ONE, 0x8, ONE, 0x4008 },
	{ FRES, TWO | MINUS_0, 0x02000000, 0xbfe0000000000000ULL, 0x02008000 },
	{ FRES, 0x37e0000000000000ULL, 0, INF, FX | OX | 0x5000 },
	{ FRES, 0x37e0000000000000ULL, 0x40, 0x3c00000000000000ULL,
	    FX | FEX | OX | 0x4040 },
	{ FRES, 0x4800000000000000ULL, 0, 0x37e0000000000000ULL, 0x14000 },
	{ FRSQRTE, INF, 0, 0, 0x2000 },
	{ FRSQRTE, MINUS_INF, 0, QNAN, FX | VX | VXSQRT | 0x11000 },
	{ FRSQRTE, ONE | MINUS_0, 0, QNAN, FX | VX | VXSQRT | 0x11000 },
	{ FRSQRTE, ONE | MINUS_0, 0x4080, OLD_RD,
	    FX | FEX | VX | VXSQRT | 0x4080 },
	{ FRSQRTE, 0, 0, INF, FX | ZX | 0x5000 },
	{ FRSQRTE, MINUS_0, 0, MINUS_INF, FX | ZX | 0x9000 },
	{ FRSQRTE, 0, 0x4010, OLD_RD, FX | FEX | ZX | 0x4010 },
	{ FRSQRTE, QNAN2, 0, QNAN2, 0x11000 },
	{ FRSQRTE, SNAN2, 0, QNAN2, FX | VX | VXSNAN | 0x11000 },
	{ FRSQRTE, SNAN2, 0x4080, OLD_RD, FX | FEX | VX | VXSNAN | 0x4080 },
	{ FRSQRTE, 0x4010000000000000ULL, 0x8, 0x3fe0000000000000ULL, 0x4008 },
};


static double to_double(uint64_t x)
{
	double d;

	memcpy(&d, &x, sizeof(d));
	return d;
}


static void test_estimate(void)
{
	const uint32_t undefined = 0x60000;	/*  FR, FI  */
	size_t i;

	for (i = 0; i < 2 * sizeof(estimate_tests) / sizeof(estimate_tests[0]);
	    i++) {
		int t = i / 2, rc = i & 1, failed = unit_n_failed;

		put(CODE, estimate_tests[t].iword | rc);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.fpr[2] = estimate_tests[t].b;
		cpu->cd.ppc.fpr[4] = OLD_RD;
		cpu->cd.ppc.fpscr = estimate_tests[t].old_fpscr;
		cpu->cd.ppc.cr = OLD_CR;
		run(CODE, PPC_MSR_FP);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.fpr[4], estimate_tests[t].result);
		CHECK_EQ(cpu->cd.ppc.fpscr & ~undefined,
		    estimate_tests[t].fpscr);
		CHECK_EQ(cpu->cd.ppc.cr, cr1(estimate_tests[t].fpscr, rc));

		if (unit_n_failed != failed)
			printf("    ^ %s: 0x%08x, 0x%" PRIx64 "\n", cpu->name,
			    (int) estimate_tests[t].iword | rc,
			    estimate_tests[t].b);
	}

	/*  The precision: 1/256 for fres, and 1/32 for frsqrte, in all rounding
	    modes. No exception is set, not even inexact.  */
	for (i = 0; i < 2000; i++) {
		int failed = unit_n_failed, sqrt = i & 1;
		uint64_t b = 0x3810000000000000ULL + i * 0x000fedcba9876543ULL /
		    8;
		double x = to_double(b), y, error;

		put(CODE, sqrt ? FRSQRTE : FRES);
		cpu->cd.ppc.fpr[2] = b;
		cpu->cd.ppc.fpscr = i >> 1 & 3;
		run(CODE, PPC_MSR_FP);
		y = to_double(cpu->cd.ppc.fpr[4]);

		/*  A relative error e of 1 / sqrt(x) is one of 2e of 1 / x.  */
		error = (sqrt ? y * y : y) * x - 1;
		CHECK(error < 1.0 / 256 && error > -1.0 / 256);
		CHECK(y > 0);
		CHECK_EQ(cpu->cd.ppc.fpscr & ~undefined, 0x4000 | (i >> 1 & 3));

		/*  Single precision:  */
		CHECK_EQ(cpu->cd.ppc.fpr[4] & 0x1fffffff, 0);

		if (unit_n_failed != failed) {
			printf("    ^ %s: %s 0x%" PRIx64 "\n", cpu->name,
			    sqrt ? "frsqrte" : "fres", b);
			break;
		}
	}
}


/*  VX and FEX, which depend on the other bits. (Table 2-4.)  */
static uint32_t fpscr_summary(uint32_t f)
{
	f &= ~(VX | FEX);
	if (f & 0x01f80700)
		f |= VX;
	/*  VX, OX, UX, ZX, XX, and VE, OE, UE, ZE, XE are in the same order:  */
	if ((f >> 22) & f & 0xf8)
		f |= FEX;
	return f;
}


static void test_fpscr_move(uint32_t iword, uint32_t old_fpscr, uint32_t fpscr,
	uint32_t cr)
{
	int failed = unit_n_failed;

	put(CODE, iword);
	put(CODE + 4, B_SELF);
	cpu->cd.ppc.fpscr = old_fpscr;
	cpu->cd.ppc.cr = OLD_CR;
	run(CODE, PPC_MSR_FP);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(cpu->cd.ppc.fpscr, fpscr);
	CHECK_EQ(cpu->cd.ppc.cr, cr);

	if (unit_n_failed != failed)
		printf("    ^ %s: 0x%08x (old fpscr 0x%x)\n", cpu->name,
		    (int) iword, (int) old_fpscr);
}


/*
 *  mcrfs, mtfsb0, mtfsb1, mtfsfi, and mtfsf with Rc = 1. (Chapter 8.)
 *
 *  FEX and VX can't be changed directly. Only mtfsb1 sets FX if it sets another
 *  exception bit which was 0. mcrfs clears the exception bits which it copies.
 */
static void test_fpscr_moves(void)
{
	const uint32_t exceptions = 0x1ff80700;		/*  without FX  */
	static const uint32_t old[] = { 0, 0xffffffff, 0x000000f8, 0x9ff80700,
	    0x81000080, 0x0007f0ff, 0x02000008, 0x55555555, 0xaaaaaaaa,
	    0x10000040, 0x00080080, 0x00000180 };
	size_t i;
	int j, rc, imm;

	for (i = 0; i < sizeof(old) / sizeof(old[0]); i++) {
		uint32_t f = fpscr_summary(old[i]), new;

		for (j = 0; j < 32; j++)
			for (rc = 0; rc <= 1; rc++) {
				uint32_t bit = 0x80000000U >> j;

				new = fpscr_summary(f & ~bit);
				test_fpscr_move(0xfc00008c | (j << 21) | rc, f,
				    new, cr1(new, rc));

				new = f | bit;
				if (bit & exceptions && !(f & bit))
					new |= FX;
				new = fpscr_summary(new);
				test_fpscr_move(0xfc00004c | (j << 21) | rc, f,
				    new, cr1(new, rc));
			}

		for (j = 0; j < 8; j++) {
			int shift = 28 - 4 * j, crf;

			for (imm = 0; imm < 32; imm++) {
				rc = imm & 1;
				new = f & ~(0xfU << shift);
				new |= (uint32_t)(imm >> 1) << shift;
				new = fpscr_summary(new);
				test_fpscr_move(0xfc00010c | (j << 23) |
				    ((imm >> 1) << 12) | rc, f, new,
				    cr1(new, rc));
			}

			for (crf = 0; crf < 8; crf++) {
				int cr_shift = 28 - 4 * crf;

				new = f & ~((exceptions | FX) & 0xfU << shift);
				test_fpscr_move(0xfc000080 | (crf << 23) |
				    (j << 18), f, fpscr_summary(new),
				    (OLD_CR & ~(0xfU << cr_shift)) |
				    ((f >> shift) & 0xf) << cr_shift);
			}
		}

		cpu->cd.ppc.fpr[2] = 0x90000003;
		new = fpscr_summary((f & 0x0ffffff0) | 0x90000003);
		test_fpscr_move(0xfd02158f, f, new, cr1(new, 1));
	}
}


/*  lfs[x] and stfs[x] convert the value, without an exception (C.6 and C.7).  */
static void test_single_loadstore(void)
{
	static const struct {
		uint32_t	word;
		uint64_t	d;
	} values[] = {
		{ 0, 0 }, { 0x80000000, MINUS_0 }, { 0x3f800000, ONE },
		{ 0xc0490fdb, 0xc00921fb60000000ULL },
		{ 0x7f7fffff, 0x47efffffe0000000ULL },
		{ 0x00800000, 0x3810000000000000ULL },
		{ 0x007fffff, 0x380fffffc0000000ULL },
		{ 0x80400000, 0xb800000000000000ULL },
		{ 0x00000001, 0x36a0000000000000ULL },
		{ 0x80000003, 0xb6b8000000000000ULL },
		{ 0x7f800000, INF }, { 0xff800000, MINUS_INF },
		{ 0x7fc12345, 0x7ff82468a0000000ULL },
		{ 0xff800001, 0xfff0000020000000ULL },	/*  signaling  */
	};
	size_t i;

	for (i = 0; i < 2 * sizeof(values) / sizeof(values[0]); i++) {
		int indexed = i & 1, failed = unit_n_failed;
		uint32_t word = values[i / 2].word;

		put(DATA, word);
		put(DATA + 4, 0);
		put(DATA + 8, 0);
		/*  lfs f1; stfs f2:  */
		put(CODE, indexed ? 0x7c242c2e : 0xc0240000);
		put(CODE + 4, indexed ? 0x7c46252e : 0xd0440004);
		put(CODE + 8, B_SELF);
		cpu->cd.ppc.gpr[4] = DATA;
		cpu->cd.ppc.gpr[5] = 0;
		cpu->cd.ppc.gpr[6] = 4;
		cpu->cd.ppc.fpr[1] = OLD_RD;
		cpu->cd.ppc.fpr[2] = values[i / 2].d;
		cpu->cd.ppc.fpscr = 0x20000;
		run(CODE, PPC_MSR_FP);
		CHECK_EQ(cpu->pc, CODE + 8);
		CHECK_EQ(cpu->cd.ppc.fpr[1], values[i / 2].d);
		CHECK_EQ(cpu->cd.ppc.fpr[2], values[i / 2].d);
		CHECK_EQ(get64(DATA), (uint64_t) word << 32 | word);
		CHECK_EQ(cpu->cd.ppc.fpscr, 0x20000);
		if (unit_n_failed != failed)
			printf("    ^ %s: lfs or stfs, 0x%08x\n", cpu->name,
			    (int) word);
	}
}


/*
 *  Floating-point loads and stores with update: rA is set to the address, in
 *  32-bit mode too, where a 64-bit CPU ignores its high half for the access.
 *  (4.2.4.3 and chapter 8.) And stfiwx, which stores the low half.
 */
static void test_fp_update(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		load;
		int		single;
		int		update;
	} ops[] = {
		{ "lfsu",	0xc4440010, 1, 1, 1 },
		{ "lfsux",	0x7c442c6e, 1, 1, 1 },
		{ "lfdu",	0xcc440010, 1, 0, 1 },
		{ "lfdux",	0x7c442cee, 1, 0, 1 },
		{ "stfsu",	0xd4440010, 0, 1, 1 },
		{ "stfsux",	0x7c442d6e, 0, 1, 1 },
		{ "stfdu",	0xdc440010, 0, 0, 1 },
		{ "stfdux",	0x7c442dee, 0, 0, 1 },
		{ "stfiwx",	0x7c442fae, 0, 0, 0 },
	};
	const uint64_t old = 0xc0490fdb01234567ULL;	/*  a float  */
	const uint64_t d = 0xc00921fb60000000ULL;	/*  the same, double  */
	size_t i;

	for (i = 0; i < 4 * sizeof(ops) / sizeof(ops[0]); i++) {
		int o = i / 4, mode64 = !cpu->is_32bit && i & 1;
		int failed = unit_n_failed;
		uint64_t ra = DATA + 8 - 16, expected;

		if (ops[o].iword == 0x7c442fae &&
		    cpu->cd.ppc.cpu_type.flags & PPC_601)
			continue;
		if (!mode64 && !cpu->is_32bit)
			ra |= 0x5a5a5a5a00000000ULL;

		put(DATA, 0x11111111);
		put(DATA + 4, 0x22222222);
		put(DATA + 8, old >> 32);
		put(DATA + 12, (uint32_t) old);
		put(DATA + 16, 0x33333333);
		put(CODE, ops[o].iword);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.gpr[RA] = ra;
		cpu->cd.ppc.gpr[RB] = 16;
		cpu->cd.ppc.fpr[2] = d | (ops[o].single ? 0 : 0x1234567);
		cpu->cd.ppc.fpscr = 0x20003;
		run(CODE, PPC_MSR_FP | (mode64 ? PPC_MSR_SF : 0));

		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.gpr[RA], ops[o].update ? ra + 16 : ra);
		CHECK_EQ(cpu->cd.ppc.gpr[RB], 16);
		CHECK_EQ(cpu->cd.ppc.fpscr, 0x20003);
		CHECK_EQ(cpu->cd.ppc.fpr[2], !ops[o].load ? d |
		    (ops[o].single ? 0 : 0x1234567) : ops[o].single ? d : old);
		expected = old;
		if (!ops[o].load && !ops[o].single)
			expected = ops[o].update ? d | 0x1234567 :
			    0x6123456701234567ULL;
		CHECK_EQ(get64(DATA + 8), expected);
		CHECK_EQ(get64(DATA), 0x1111111122222222ULL);
		CHECK_EQ(get64(DATA + 16) >> 32, 0x33333333);

		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->name, ops[o].name);
	}
}


/*  The condition register instructions, on all bits of the CR:  */
static void test_condition_register(void)
{
	static const struct {
		const char	*name;
		int		xo;
		int		result;	/*  bit 2*a+b is the result  */
	} ops[] = {
		{ "crand", 257, 0x8 }, { "crandc", 129, 0x4 },
		{ "creqv", 289, 0x9 }, { "cror", 449, 0xe },
		{ "crorc", 417, 0xd }, { "crnor", 33, 0x1 },
		{ "crxor", 193, 0x6 }, { "crnand", 225, 0x7 },
	};
	size_t i;
	int j, bt, ba, bb, failed;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
		for (j = 0, failed = unit_n_failed; j < 256; j++) {
			uint32_t cr = j & 1 ? 0x369cf05a : 0xc9630fa5, d;
			int a, b;

			bt = j >> 3;
			ba = (bt + j) & 31;	/*  sometimes the same bit  */
			bb = (3 * bt + (j & 7) * 5) & 31;
			a = cr >> (31 - ba) & 1;
			b = cr >> (31 - bb) & 1;
			d = 1U << (31 - bt);

			put(CODE, (19U << 26) | (bt << 21) | (ba << 16) |
			    (bb << 11) | (ops[i].xo << 1));
			put(CODE + 4, B_SELF);
			cpu->cd.ppc.cr = cr;
			run(CODE, 0);
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(cpu->cd.ppc.cr, (cr & ~d) |
			    (ops[i].result >> (2 * a + b) & 1 ? d : 0));

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s %i,%i,%i (cr 0x%x)\n",
				    cpu->name, ops[i].name, bt, ba, bb,
				    (int) cr);
				break;
			}
		}
}


/*  The integer compare instructions, with each field of the CR:  */
static void test_compare(void)
{
	static const struct {
		uint64_t	a;
		uint64_t	b;
		int		word, word_unsigned;	/*  results  */
		int		doubleword, doubleword_unsigned;
	} values[] = {
		{ 1, 2,			CR_LT, CR_LT, CR_LT, CR_LT },
		{ 7, 7,			CR_EQ, CR_EQ, CR_EQ, CR_EQ },
		{ 0xffffffffffffffffULL, 1, CR_LT, CR_GT, CR_LT, CR_GT },
		{ 0x80000000, 3,	CR_LT, CR_GT, CR_GT, CR_GT },
		{ 0x100000000ULL, 1,	CR_LT, CR_LT, CR_GT, CR_GT },
		{ 0x8000000000000005ULL, 5, CR_EQ, CR_EQ, CR_LT, CR_GT },
	};
	size_t i;
	int crf, so, logical, imm, l;

	for (i = 0; i < sizeof(values) / sizeof(values[0]) * 128; i++) {
		size_t v = i / 128;
		int failed = unit_n_failed, shift, c;
		uint32_t iword;

		crf = i & 7;
		so = i >> 3 & 1;
		logical = i >> 4 & 1;
		imm = i >> 5 & 1;
		l = i >> 6 & 1;

		/*  The 601 ignores L, and compares words (3.3.2 in its manual).
		    So does the emulator for the other 32-bit CPUs.  */
		shift = 28 - 4 * crf;
		c = l && !cpu->is_32bit ? (logical ? values[v].doubleword_unsigned :
		    values[v].doubleword) : (logical ?
		    values[v].word_unsigned : values[v].word);
		if (imm)
			iword = ((logical ? 10U : 11U) << 26) | values[v].b;
		else
			iword = (31U << 26) | (RB << 11) | (logical << 6);

		put(CODE, iword | (crf << 23) | (l << 21) | (RA << 16));
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.gpr[RA] = values[v].a;
		cpu->cd.ppc.gpr[RB] = values[v].b;
		cpu->cd.ppc.cr = 0x369cf05a;
		cpu->cd.ppc.spr[SPR_XER] = so ? XER_SO : 0;
		run(CODE, PPC_MSR_SF);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.cr, (0x369cf05a & ~(0xfU << shift)) |
		    ((uint32_t)(c | so) << shift));

		if (unit_n_failed != failed) {
			printf("    ^ %s: cmp%s%s%s cr%i, 0x%" PRIx64 ", 0x%"
			    PRIx64 "\n", cpu->name, logical ? "l" : "",
			    l ? "d" : "w", imm ? "i" : "", crf, values[v].a,
			    values[v].b);
			return;
		}
	}

	/*  mcrf, from each field to each field:  */
	for (i = 0; i < 64; i++) {
		int bf = 28 - 4 * (i >> 3), bfa = 28 - 4 * (i & 7);
		uint32_t cr = 0x9b3c5f8e;

		put(CODE, (19U << 26) | (i >> 3 << 23) | ((i & 7) << 18));
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.cr = cr;
		run(CODE, 0);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.cr, (cr & ~(0xfU << bf)) |
		    ((cr >> bfa & 15) << bf));
	}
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
    is valid. If rc is set, CR0 is compared with the result, or with its low half
    if the CPU is in 32-bit mode.  */
static void check_integer(uint64_t result, uint32_t xer, int rc)
{
	int mode32 = cpu->is_32bit || !(cpu->cd.ppc.msr & PPC_MSR_SF);
	int64_t r = mode32 ? (int32_t) result : (int64_t) result;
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


/*
 *  Rotate and mask, done one bit at a time as a reference. Bit 0 is the highest
 *  of n bits. The bits outside of the mask are those of old.
 */
static uint64_t rotate_and_mask(uint64_t s, int n, int sh, int mb, int me,
	uint64_t old)
{
	uint64_t result = old;
	int i = mb;

	for (;;) {
		uint64_t bit = 1ULL << (n - 1 - i);

		result &= ~bit;
		if (s >> (n - 1 - (i + sh) % n) & 1)
			result |= bit;
		if (i == me)
			break;
		i = (i + 1) % n;
	}

	return result;
}


/*
 *  The word rotates, with all shift amounts, and many masks. On a 64-bit CPU,
 *  the high half of the source is ignored.
 *
 *  A mask which wraps around isn't used there: the pseudocode in the manual
 *  extends it to the high half of the result, but the text says otherwise.
 */
static void test_rotate_word(void)
{
	static const char *names[] = { "rlwimi", "rlwinm", "rlwnm" };
	static const int opcodes[] = { 20, 21, 23 };
	int op, sh, m, failed;

	for (op = 0; op < 3; op++)
	    for (sh = 0, failed = unit_n_failed; sh < 32; sh++)
		for (m = sh; m < 1024; m += 13) {
			int mb = m & 31, me = m >> 5;
			uint64_t s = m & 1 ? 0x5a5aa5a581234567ULL :
			    0xffffffff7edcba98ULL;
			uint64_t old = op == 0 ? OLD_RD : 0;
			uint32_t iword = (opcodes[op] << 26) | (RA << 21) |
			    (RD << 16) | ((op == 2 ? RB : sh) << 11) |
			    (mb << 6) | (me << 1);

			if (mb > me && !cpu->is_32bit)
				continue;

			run_integer(iword | 1, s, sh | 0xffffffe0, 0,
			    PPC_MSR_SF);
			check_integer((old & 0xffffffff00000000ULL) |
			    rotate_and_mask((uint32_t) s, 32, sh, mb, me,
			    (uint32_t) old), 0, 1);

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s. 0x%" PRIx64 ", %i, %i, "
				    "%i\n", cpu->name, names[op], s, sh, mb, me);
				sh = m = 1024;
			}
		}
}


static const uint64_t rotate_values[] = { 0x8123456789abcdefULL,
    0x7edcba9876543210ULL, 1, 0x80000000 };


/*  The 64-bit rotate instructions, with all shift amounts and masks:  */
static void test_rotate_doubleword(void)
{
	static const char *names[] = { "rldicl", "rldicr", "rldimi" };
	static const int xos[] = { 0, 1, 3 };
	int op, sh, m, failed;

	/*  Examples, so that not everything depends on the reference:
	    srdi rD,rA,4; sldi rD,rA,8; insrdi rD,rA,16,32  */
	run_integer(0x78000000 | (RA << 21) | (RD << 16) | (28 << 11) | 2 |
	    (4 << 6), 0x8123456789abcdefULL, 0, 0, PPC_MSR_SF);
	check_integer(0x08123456789abcdeULL, 0, 0);
	run_integer(0x78000004 | (RA << 21) | (RD << 16) | (8 << 11) |
	    (23 << 6) | 0x20, 0x8123456789abcdefULL, 0, 0, PPC_MSR_SF);
	check_integer(0x23456789abcdef00ULL, 0, 0);
	run_integer(0x7800000c | (RA << 21) | (RD << 16) | (16 << 11) |
	    0x20, 0x5555aaaa1234fedcULL, 0, 0, PPC_MSR_SF);
	check_integer((OLD_RD & 0xffffffff0000ffffULL) | 0xfedc0000, 0, 0);

	for (op = 0; op < 3; op++)
	    for (sh = 0, failed = unit_n_failed; sh < 64; sh++)
		for (m = 0; m < 64; m++) {
			uint64_t s = rotate_values[(sh ^ m) & 3];
			uint32_t iword = (30U << 26) | (RA << 21) | (RD << 16) |
			    ((sh & 31) << 11) | ((m & 31) << 6) | (m & 32) |
			    (xos[op] << 2) | (sh >> 5 << 1) | 1;

			run_integer(iword, s, 0, XER_SO, PPC_MSR_SF);
			check_integer(rotate_and_mask(s, 64, sh,
			    op == 1 ? 0 : m,
			    op == 0 ? 63 : op == 1 ? m : 63 - sh,
			    op == 2 ? OLD_RD : 0), XER_SO, 1);

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s. 0x%" PRIx64 ", %i, %i\n",
				    cpu->name, names[op], s, sh, m);
				sh = m = 64;
			}
		}
}


/*
 *  Instructions which set the carry: each is the sum of two values, and of the
 *  old carry or a constant (64-bit edition, 4.2.1.1).
 */
#define	IMM		-1	/*  xo of those with an immediate value  */

enum { REG_B, MINUS_1, ZERO };

static const struct carry_test {
	const char	*name;
	int		opcode;
	int		xo;
	int		rc;
	int		complement;	/*  of rA  */
	int		b;
	int		carry_in;	/*  0, 1, or -1 for the old carry  */
} carry_tests[] = {
	{ "addic",   12, IMM, 0, 0, REG_B, 0 },
	{ "addic.",  13, IMM, 1, 0, REG_B, 0 },
	{ "subfic",   8, IMM, 0, 1, REG_B, 1 },
	{ "addc",    31,  10, 0, 0, REG_B, 0 },
	{ "addc.",   31,  10, 1, 0, REG_B, 0 },
	{ "adde",    31, 138, 0, 0, REG_B, -1 },
	{ "adde.",   31, 138, 1, 0, REG_B, -1 },
	{ "addme",   31, 234, 0, 0, MINUS_1, -1 },
	{ "addme.",  31, 234, 1, 0, MINUS_1, -1 },
	{ "addze",   31, 202, 0, 0, ZERO, -1 },
	{ "addze.",  31, 202, 1, 0, ZERO, -1 },
	{ "subfc",   31,   8, 0, 1, REG_B, 1 },
	{ "subfc.",  31,   8, 1, 1, REG_B, 1 },
	{ "subfe",   31, 136, 0, 1, REG_B, -1 },
	{ "subfe.",  31, 136, 1, 1, REG_B, -1 },
	{ "subfme",  31, 232, 0, 1, MINUS_1, -1 },
	{ "subfme.", 31, 232, 1, 1, MINUS_1, -1 },
	{ "subfze",  31, 200, 0, 1, ZERO, -1 },
	{ "subfze.", 31, 200, 1, 1, ZERO, -1 },
};


static void test_carry(const struct carry_test *t, uint64_t a, uint64_t b,
	uint32_t old_xer, uint64_t msr)
{
	uint32_t iword = ((uint32_t) t->opcode << 26) | (RD << 21) | (RA << 16);
	uint64_t x = t->complement ? ~a : a, y, lo, hi;
	int c = t->carry_in, carry, failed = unit_n_failed;

	if (t->xo == IMM) {
		iword |= b & 0xffff;
		b = (int64_t)(int16_t) b;
	} else
		iword |= (t->b == REG_B ? RB << 11 : 0) | (t->xo << 1) | t->rc;

	y = t->b == REG_B ? b : t->b == ZERO ? 0 : ~(uint64_t) 0;
	if (c < 0)
		c = (old_xer & XER_CA) != 0;

	/*  Add the halves, to get the carry out of both:  */
	lo = (uint64_t)(uint32_t) x + (uint32_t) y + c;
	hi = (x >> 32) + (y >> 32) + (lo >> 32);
	carry = !cpu->is_32bit && msr & PPC_MSR_SF ? hi >> 32 : lo >> 32;

	run_integer(iword, a, b, old_xer, msr);
	check_integer(hi << 32 | (uint32_t) lo,
	    (old_xer & XER_SO) | (carry ? XER_CA : 0), t->rc);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s 0x%" PRIx64 ", 0x%" PRIx64 " (xer 0x%x, "
		    "msr 0x%" PRIx64 ")\n", cpu->name, t->name, a, b,
		    (int) old_xer, msr);
}


static void test_all_carry(void)
{
	static const uint64_t values[] = {
		0, 1, 2, 0x7fff, 0x8000, 0x7fffffff, 0x80000000, 0xfffffffe,
		0xffffffff, 0x100000000ULL, 0x100000001ULL, 0x1ffffffffULL,
		0x7fffffffffffffffULL, 0x8000000000000000ULL,
		0xffffffff00000000ULL, 0xffffffff80000000ULL,
		0xfffffffffffffffeULL, 0xffffffffffffffffULL };
	const size_t n = sizeof(values) / sizeof(values[0]);
	size_t i, j;
	int k;

	for (i = 0; i < sizeof(carry_tests) / sizeof(carry_tests[0]); i++) {
		const struct carry_test *t = &carry_tests[i];
		int failed = unit_n_failed;

		/*  All pairs of values, with each combination of k's bits:  */
		for (j = 0; j < n * n && unit_n_failed == failed; j++)
			for (k = 0; k < 8 && unit_n_failed == failed; k++) {
				uint32_t xer = (k & 1 ? XER_SO : 0) |
				    (k & 2 ? XER_CA : 0);
				uint64_t msr = k & 4 ? PPC_MSR_SF : 0;

				if (cpu->is_32bit && msr != 0)
					continue;

				test_carry(t, values[j / n], values[j % n],
				    xer, msr);
			}
	}
}


/*
 *  Instructions with OE = 1. They do the same as those with OE = 0, and:
 *
 *  OV is set if the signed result doesn't fit into 64 bits, or into 32 bits in
 *  32-bit mode, and cleared otherwise. The word multiplication and divisions
 *  don't depend on the mode. SO is sticky, and CR0 gets its new value. (Table
 *  2-6, and 64-bit edition, 4.2.1.1.)
 */
static const struct overflow_test {
	const char	*name;
	int		xo;		/*  without the OE bit  */
	int		complement;	/*  of rA  */
	int		b;
	int		carry_in;	/*  0, 1, or -1 for the old carry  */
	int		sets_ca;
} overflow_tests[] = {
	{ "addo",    266, 0, REG_B, 0, 0 },
	{ "addco",    10, 0, REG_B, 0, 1 },
	{ "addeo",   138, 0, REG_B, -1, 1 },
	{ "addmeo",  234, 0, MINUS_1, -1, 1 },
	{ "addzeo",  202, 0, ZERO, -1, 1 },
	{ "subfo",    40, 1, REG_B, 1, 0 },
	{ "subfco",    8, 1, REG_B, 1, 1 },
	{ "subfeo",  136, 1, REG_B, -1, 1 },
	{ "subfmeo", 232, 1, MINUS_1, -1, 1 },
	{ "subfzeo", 200, 1, ZERO, -1, 1 },
	{ "nego",    104, 1, ZERO, 1, 0 },
};

#define	OE		0x400

/*  xer has the old value of the lowest bits too, which is the byte count of the
    string instructions.  */
static void test_overflow(const struct overflow_test *t, uint64_t a, uint64_t b,
	uint32_t old_xer, uint64_t msr, int rc)
{
	const int mode32 = cpu->is_32bit || !(msr & PPC_MSR_SF);
	uint64_t x = t->complement ? ~a : a, lo, hi;
	uint64_t y = t->b == REG_B ? b : t->b == ZERO ? 0 : ~(uint64_t) 0;
	int c = t->carry_in, carry, overflow, failed = unit_n_failed;
	uint32_t new_xer = old_xer & ~XER_OV;
	int64_t sum;

	if (c < 0)
		c = (old_xer & XER_CA) != 0;
	lo = (uint64_t)(uint32_t) x + (uint32_t) y + c;
	hi = (x >> 32) + (y >> 32) + (lo >> 32);
	carry = (mode32 ? lo : hi) >> 32;

	if (mode32) {
		sum = (int64_t)(int32_t) x + (int32_t) y + c;
		overflow = sum != (int32_t) sum;
	} else {
		/*  If both additions overflow, then the sum is correct:  */
		overflow = __builtin_add_overflow((int64_t) x, (int64_t) y,
		    &sum);
		overflow ^= __builtin_add_overflow(sum, c, &sum);
	}
	if (overflow)
		new_xer |= XER_OV | XER_SO;
	if (t->sets_ca)
		new_xer = (new_xer & ~XER_CA) | (carry ? XER_CA : 0);

	run_integer((31U << 26) | (RD << 21) | (RA << 16) |
	    (t->b == REG_B ? RB << 11 : 0) | OE | (t->xo << 1) | rc, a, b,
	    old_xer, msr);
	check_integer(hi << 32 | (uint32_t) lo, new_xer, rc);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s%s 0x%" PRIx64 ", 0x%" PRIx64 " (xer 0x%x, "
		    "msr 0x%" PRIx64 ")\n", cpu->name, t->name, rc ? "." : "",
		    a, b, (int) old_xer, msr);
}


static void test_all_overflow(void)
{
	static const uint64_t values[] = {
		0, 1, 2, 0x7ffffffe, 0x7fffffff, 0x80000000, 0x80000001,
		0xfffffffe, 0xffffffff, 0x100000000ULL,
		0x7ffffffffffffffeULL, 0x7fffffffffffffffULL,
		0x7fffffff80000000ULL, 0x8000000000000000ULL,
		0x8000000000000001ULL, 0x800000007fffffffULL,
		0xffffffff7fffffffULL, 0xffffffff80000000ULL,
		0xffffffffffffffffULL };
	const size_t n = sizeof(values) / sizeof(values[0]);
	size_t i, j;
	int k;

	for (i = 0; i < sizeof(overflow_tests) / sizeof(overflow_tests[0]);
	    i++) {
		int failed = unit_n_failed;

		for (j = 0; j < n * n && unit_n_failed == failed; j++)
			for (k = 0; k < 8 && unit_n_failed == failed; k++) {
				uint64_t msr = k & 4 ? PPC_MSR_SF : 0;

				if (cpu->is_32bit && msr != 0)
					continue;

				test_overflow(&overflow_tests[i], values[j / n],
				    values[j % n], (k & 1 ? XER_SO : 0) |
				    (k & 2 ? XER_CA : 0) |
				    ((j ^ k) & 1 ? XER_OV | 0x7f : 0), msr,
				    (j ^ (k >> 1)) & 1);
			}
	}

	/*  The target register can be a source too: addo. r6,r6,r6  */
	run_integer(0x7cc63615, 0, 0, 0, 0);
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD], (uint32_t)(2 * OLD_RD));
	CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], XER_OV | XER_SO);
}


/*  mullwo, divwo, and divwuo. The quotient is undefined if it overflows, and so
    is CR0 then, except for SO. The high half of the quotient is always undefined,
    and so is CR0 in 64-bit mode.  */
static void test_overflow_word(void)
{
	static const uint64_t values[] = { 0, 1, 2, 3, 0xffff, 0x10000, 0xb504,
	    0xb505, 0x7fffffff, 0x80000000, 0x80000001, 0xfffffffe, 0xffffffff,
	    0x5a5a5a5a00000000ULL, 0x5a5a5a5affffffffULL,
	    0xffffffff80000000ULL };
	static const struct {
		const char	*name;
		int		xo;
	} ops[] = { { "mullwo", 235 }, { "divwo", 491 }, { "divwuo", 459 } };
	const size_t n = sizeof(values) / sizeof(values[0]);
	size_t i, j;
	int k, failed;

	for (i = 0; i < 3; i++)
	    for (j = 0, failed = unit_n_failed; j < 32 * n * n &&
		unit_n_failed == failed; j++) {
		uint64_t a = values[j / 32 / n], b = values[j / 32 % n];
		int32_t sa = a, sb = b;
		int rc = j & 1, overflow = 0;
		uint32_t old_xer = (j & 2 ? XER_SO : 0) |
		    (j & 4 ? XER_OV | 0x7f : 0) | (j & 8 ? XER_CA : 0);
		uint32_t new_xer = old_xer & ~XER_OV;
		uint64_t msr = j & 16 ? PPC_MSR_SF : 0;
		int64_t result = 0;

		if (cpu->is_32bit && msr != 0)
			continue;

		switch (i) {
		case 0:	result = (int64_t) sa * sb;
			overflow = result != (int32_t) result;
			break;
		case 1:	overflow = sb == 0 || (sb == -1 &&
			    (uint32_t) a == 0x80000000);
			if (!overflow)
				result = sa / sb;
			break;
		case 2:	overflow = (uint32_t) b == 0;
			if (!overflow)
				result = (uint32_t) a / (uint32_t) b;
			break;
		}
		if (overflow)
			new_xer |= XER_OV | XER_SO;

		run_integer((31U << 26) | (RD << 21) | (RA << 16) |
		    (RB << 11) | OE | (ops[i].xo << 1) | rc, a, b, old_xer,
		    msr);
		if (i == 0)
			check_integer(result, new_xer, rc);
		else {
			k = (int32_t) result < 0 ? CR_LT : result != 0 ? CR_GT :
			    CR_EQ;
			if (new_xer & XER_SO)
				k |= CR_SO;
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], new_xer);
			if (!overflow)
				CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD],
				    (uint32_t) result);
			if (!rc)
				CHECK_EQ(cpu->cd.ppc.cr, 0x05555555);
			else if (!overflow && msr == 0)
				CHECK_EQ(cpu->cd.ppc.cr >> 28, k);
			else
				CHECK_EQ(cpu->cd.ppc.cr >> 28 & CR_SO,
				    k & CR_SO);
		}

		if (unit_n_failed != failed)
			printf("    ^ %s: %s%s 0x%" PRIx64 ", 0x%" PRIx64
			    " (xer 0x%x, msr 0x%" PRIx64 ")\n", cpu->name,
			    ops[i].name, rc ? "." : "", a, b, (int) old_xer,
			    msr);
	    }
}


static void test_multiply(void)
{
	static const uint64_t values[] = { 0, 1, 3, 0x7fff, 0x7fffffff,
	    0x80000000, 0xffffffff, 0x123456789ULL, 0xffffffff80000000ULL,
	    0xfffffffffffffff9ULL, 0x8000000000000001ULL,
	    0x5a5a5a5a12345678ULL };
	const size_t n = sizeof(values) / sizeof(values[0]);
	size_t i;
	int rc, failed;

	/*  -7 * 5, and 0x12345678 * 0x10, whose result needs 33 bits:  */
	run_integer(0x7c0001d6 | (RD << 21) | (RA << 16) | (RB << 11),
	    0xfffffff9, 5, 0, PPC_MSR_SF);
	check_integer((uint64_t) -35, 0, 0);
	run_integer(0x1c000010 | (RD << 21) | (RA << 16), 0x12345678, 0, 0,
	    PPC_MSR_SF);
	check_integer(0x123456780ULL, 0, 0);

	for (i = 0, failed = unit_n_failed; i < n * n; i++) {
		uint64_t a = values[i / n], b = values[i % n];

		/*  mullw: only the low halves are used, but the product has
		    64 bits  */
		for (rc = 0; rc <= 1; rc++) {
			run_integer(0x7c0001d6 | (RD << 21) | (RA << 16) |
			    (RB << 11) | rc, a, b, XER_SO, PPC_MSR_SF);
			check_integer((int64_t)(int32_t) a * (int32_t) b,
			    XER_SO, rc);
		}

		/*  mulli: a full 64-bit factor on a 64-bit CPU  */
		run_integer(0x1c000000 | (RD << 21) | (RA << 16) |
		    (b & 0xffff), a, 0, XER_CA, PPC_MSR_SF);
		check_integer(a * (uint64_t)(int64_t)(int16_t) b, XER_CA, 0);

		if (unit_n_failed != failed) {
			printf("    ^ %s: mullw or mulli, 0x%" PRIx64 ", 0x%"
			    PRIx64 "\n", cpu->name, a, b);
			return;
		}
	}
}


/*  divw and divwu use only the low halves. The high half of the result, and thus
    CR0 on a 64-bit CPU, is undefined.  */
static void test_divide_word(void)
{
	run_integer(0x7c0003d6 | (RD << 21) | (RA << 16) | (RB << 11),
	    0x12345678ffffff9cULL, 0xffffffff00000007ULL, XER_CA, PPC_MSR_SF);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD], (uint32_t) -14);
	CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], XER_CA);

	run_integer(0x7c000396 | (RD << 21) | (RA << 16) | (RB << 11),
	    0x12345678ffffff9cULL, 0xffffffff00000007ULL, 0, PPC_MSR_SF);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD], 0xffffff9cU / 7);
}


/*  The result of these divisions, and CR0, is undefined, but they don't cause an
    exception, and must not crash the emulator either.  */
static void test_divide_undefined(void)
{
	static const uint32_t values[][2] = { { 0x80000000, 0xffffffff },
	    { 0x80000000, 0 }, { 0xffffffff, 0 }, { 0, 0 }, { 5, 0 } };
	/*  divw[.] and divwu[.]:  */
	static const uint32_t iwords[] = { 0x7c0003d6, 0x7c0003d7, 0x7c000396,
	    0x7c000397 };
	size_t i, j;

	for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
		for (j = 0; j < sizeof(iwords) / sizeof(iwords[0]); j++) {
			run_integer(iwords[j] | (RD << 21) | (RA << 16) |
			    (RB << 11), values[i][0], values[i][1], XER_CA,
			    PPC_MSR_SF);
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], XER_CA);
			CHECK_EQ(cpu->cd.ppc.cr & 0x0fffffff, 0x05555555);
		}

	/*  The other division by -1 which is close to the limit:  */
	run_integer(0x7c0003d6 | (RD << 21) | (RA << 16) | (RB << 11),
	    0x80000001, 0xffffffff, 0, PPC_MSR_SF);
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD], 0x7fffffff);
}


/*  The version is what software uses to detect the CPU type.  */
static void test_pvr(uint32_t version)
{
	run_integer(0x7c1f42a6 | (RD << 21), 0, 0, 0, 0);	/*  mfpvr  */
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD] >> 16, version);
}


/*
 *  Runs a load or store of r6 (RD), with r4 (RA) + offset, or r4 + r5, as the
 *  address. result is what r6 should be afterwards, new_ra r4, and mem the
 *  doubleword at DATA.
 */
#define	OLD_DATA	0x89abcdef81234567ULL
static void test_loadstore(const char *name, uint32_t iword, uint64_t ra,
	uint64_t rb, uint64_t result, uint64_t new_ra, uint64_t mem)
{
	int i, failed = unit_n_failed;

	/*  The second time, the fast path of a 32-bit CPU knows the page:  */
	for (i = 0; i < 2; i++) {
		put(DATA - 8, 0x11111111);
		put(DATA - 4, 0x22222222);
		put(DATA, OLD_DATA >> 32);
		put(DATA + 4, (uint32_t) OLD_DATA);
		put(DATA + 8, 0x33333333);

		run_integer(iword | (RD << 21) | (RA << 16), ra, rb, 0,
		    PPC_MSR_SF);
		check_integer(result, 0, 0);
		CHECK_EQ(cpu->cd.ppc.gpr[RA], new_ra);
		CHECK_EQ(get64(DATA - 8), 0x1111111122222222ULL);
		CHECK_EQ(get64(DATA), mem);
		CHECK_EQ(get64(DATA + 8) >> 32, 0x33333333);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


static void test_all_loadstore(void)
{
	const uint32_t lwz = 0x80000000, lwbrx = 0x7c00042c | (RB << 11);
	const uint32_t ld = 0xe8000000, ldu = ld | 1, lwa = ld | 2;
	const uint32_t std = 0xf8000000, stdu = std | 1;
	const uint32_t ldx = 0x7c00002a | (RB << 11), ldux = ldx | 0x40;
	const uint32_t lwax = 0x7c0002aa | (RB << 11), lwaux = lwax | 0x40;
	const uint64_t d = DATA, old = OLD_DATA;

	/*  Words with the highest bit set are not sign-extended:  */
	test_loadstore("lwz", lwz, d, 0, old >> 32, d, old);
	test_loadstore("lwbrx", lwbrx, d - 4, 4, 0xefcdab89, d - 4, old);
	test_loadstore("lwbrx", lwbrx, d, 3, 0x452381ef, d, old);

	if (cpu->is_32bit)
		return;

	/*  The two lowest bits are not a part of the offset:  */
	test_loadstore("ld", ld, d, 0, old, d, old);
	test_loadstore("ld", ld | 0x10, d - 0x10, 0, old, d - 0x10, old);
	test_loadstore("ld", ld | 0xfff8, d + 8, 0, old, d + 8, old);
	test_loadstore("ldu", ldu, d, 0, old, d, old);
	test_loadstore("ldu", ldu | 0x10, d - 0x10, 0, old, d, old);
	test_loadstore("ldu", ldu | 0xfff8, d + 8, 0, old, d, old);

	/*  lwa sign-extends:  */
	test_loadstore("lwa", lwa, d, 0, 0xffffffff89abcdefULL, d, old);
	test_loadstore("lwa", lwa | 4, d, 0, 0xffffffff81234567ULL, d, old);
	test_loadstore("lwa", lwa | 0xfffc, d, 0, 0x22222222, d, old);

	/*  The same, indexed:  */
	test_loadstore("ldx", ldx, d - 8, 8, old, d - 8, old);
	test_loadstore("ldx", ldx, d + 8, -8, old, d + 8, old);
	test_loadstore("ldux", ldux, d - 0x12345678, 0x12345678, old, d, old);
	test_loadstore("lwax", lwax, d - 8, 8, 0xffffffff89abcdefULL, d - 8,
	    old);
	test_loadstore("lwax", lwax, d, -4, 0x22222222, d, old);
	test_loadstore("lwaux", lwaux, d, 4, 0xffffffff81234567ULL, d + 4, old);

	test_loadstore("std", std, d, 0, OLD_RD, d, OLD_RD);
	test_loadstore("std", std | 0xfff8, d + 8, 0, OLD_RD, d + 8, OLD_RD);
	test_loadstore("stdu", stdu, d, 0, OLD_RD, d, OLD_RD);
	test_loadstore("stdu", stdu | 0x10, d - 0x10, 0, OLD_RD, d, OLD_RD);
	test_loadstore("stdu", stdu | 0xfff8, d + 8, 0, OLD_RD, d, OLD_RD);
}


/*
 *  lmw and lswi: the high half of a 64-bit register is cleared, and so are the
 *  low bytes of the last register which lswi doesn't fill.
 */
static void test_load_multiple(void)
{
	static const uint32_t words[] = { 0x89abcdef, 0x01234567, 0xfedcba98,
	    0x70605040 };
	int i, n, failed = unit_n_failed;

	for (i = 0; i < 4; i++)
		put(DATA + 4 * i, words[i]);

	/*  lmw r28,4(r4)  */
	for (i = 0; i < 32; i++)
		cpu->cd.ppc.gpr[i] = OLD_RD;
	run_integer((46U << 26) | (28 << 21) | (RA << 16) | 4, DATA - 4, 0, 0,
	    PPC_MSR_SF);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(cpu->cd.ppc.gpr[27], OLD_RD);
	for (i = 0; i < 4; i++)
		CHECK_EQ(cpu->cd.ppc.gpr[28 + i], words[i]);

	/*  lswi r30,r4,n: the registers wrap around, to r0 and r1  */
	for (n = 1; n <= 16; n++) {
		for (i = 0; i < 32; i++)
			cpu->cd.ppc.gpr[i] = OLD_RD;
		run_integer(0x7c0004aa | (30 << 21) | (RA << 16) | (n << 11),
		    DATA, 0, 0, PPC_MSR_SF);
		CHECK_EQ(cpu->pc, CODE + 4);
		for (i = 0; i < 4; i++) {
			int left = n - 4 * i;	/*  bytes for this register  */

			CHECK_EQ(cpu->cd.ppc.gpr[(30 + i) & 31],
			    left <= 0 ? OLD_RD : left >= 4 ? words[i] :
			    words[i] & ~(0xffffffffU >> (8 * left)));
		}
		CHECK_EQ(cpu->cd.ppc.gpr[2], OLD_RD);
		CHECK_EQ(cpu->cd.ppc.gpr[29], OLD_RD);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: lmw or lswi\n", cpu->name);
}


/*  mcrxr: XER[0-3] is moved to a field of the CR, and cleared. The rest of the
    XER, which is the byte count, isn't changed.  */
static void test_mcrxr(void)
{
	int i, failed = unit_n_failed;

	for (i = 0; i < 128; i++) {
		int crf = i >> 4, shift = 28 - 4 * crf;
		uint32_t cr = i & 1 ? 0x369cf05a : 0xc9630fa5;

		put(CODE, 0x7c000400 | (crf << 23));
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.cr = cr;
		cpu->cd.ppc.spr[SPR_XER] = ((uint64_t)(i & 15) << 28) | 0x55;
		run(CODE, 0);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.cr, (cr & ~(0xfU << shift)) |
		    ((uint32_t)(i & 15) << shift));
		CHECK_EQ(cpu->cd.ppc.spr[SPR_XER], 0x55);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: mcrxr\n", cpu->name);
}


/*
 *  lswx and stswx: the byte count, 0 to 127, is in the XER. Each register has
 *  four bytes (the low half of a 64-bit one), and r0 follows r31. The bytes of the
 *  last register which lswx doesn't fill are cleared.
 *
 *  r4 and r5 are the address. The result is undefined if they are loaded too; the
 *  601 skips them, and so does the emulator. (601 manual, page 10-110.)
 */
#define	STRING_BYTE(i)	(((i) * 7 + 0x83) & 0xff)
static void test_string_indexed(void)
{
	unsigned char mem[160];
	uint64_t gpr[32];
	int i, j, n, first, offset, failed;

	for (n = 0; n < 128; n++)
	    for (first = 6; first < 32; first += 5)
		for (offset = 0; offset < 4; offset++) {
			uint64_t addr = DATA + 8 + offset;

			failed = unit_n_failed;

			/*  lswx  */
			for (i = 0; i < 160; i++)
				mem[i] = STRING_BYTE(i);
			cpu->memory_rw(cpu, cpu->mem, DATA, mem, 160, MEM_WRITE,
			    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
			for (i = 0; i < 32; i++)
				gpr[i] = OLD_RD + i;
			if (cpu->is_32bit)
				for (i = 0; i < 32; i++)
					gpr[i] = (uint32_t) gpr[i];
			gpr[RA] = addr + 0x10000;
			gpr[RB] = cpu->is_32bit ? 0xffff0000 :
			    0xffffffffffff0000ULL;
			memcpy(cpu->cd.ppc.gpr, gpr, sizeof(gpr));
			put(CODE, 0x7c04042a | (first << 21) | (RB << 11));
			put(CODE + 4, B_SELF);
			cpu->cd.ppc.spr[SPR_XER] = XER_SO | XER_CA | n;
			cpu->cd.ppc.cr = 0x05555555;
			run(CODE, PPC_MSR_SF);

			for (i = 0; i < n; i++) {
				j = (first + i / 4) & 31;
				if (j == RA || j == RB)
					continue;
				if (i % 4 == 0)
					gpr[j] = 0;
				gpr[j] |= (uint64_t) STRING_BYTE(8 + offset + i)
				    << (24 - 8 * (i % 4));
			}
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(cpu->cd.ppc.cr, 0x05555555);
			CHECK_EQ(cpu->cd.ppc.spr[SPR_XER], XER_SO | XER_CA | n);
			for (i = 0; i < 32; i++) {
				/*  Undefined (but not changed):  */
				if (n == 0 && i == first)
					continue;
				CHECK_EQ(cpu->cd.ppc.gpr[i], gpr[i]);
			}

			/*  stswx  */
			for (i = 0; i < 32; i++)
				gpr[i] = (i * 0x04040404 + 0x00010203) |
				    (cpu->is_32bit ? 0 : 0x5a5a5a5a00000000ULL);
			gpr[RA] = addr - 0x100;
			gpr[RB] = 0x100;
			memcpy(cpu->cd.ppc.gpr, gpr, sizeof(gpr));
			put(CODE, 0x7c04052a | (first << 21) | (RB << 11));
			run(CODE, PPC_MSR_SF);

			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(cpu->cd.ppc.spr[SPR_XER], XER_SO | XER_CA | n);
			for (i = 0; i < 32; i++)
				CHECK_EQ(cpu->cd.ppc.gpr[i], gpr[i]);
			for (i = 0; i < n; i++)
				mem[8 + offset + i] =
				    gpr[(first + i / 4) & 31] >>
				    (24 - 8 * (i % 4));
			for (i = 0; i < 160; i++) {
				unsigned char b;

				cpu->memory_rw(cpu, cpu->mem, DATA + i, &b, 1,
				    MEM_READ, CACHE_NONE | NO_EXCEPTIONS |
				    PHYSICAL);
				CHECK_EQ(b, mem[i]);
			}

			if (unit_n_failed != failed) {
				printf("    ^ %s: lswx or stswx r%i, %i bytes "
				    "at DATA + %i\n", cpu->name, first, n,
				    8 + offset);
				return;
			}
		}

	/*  If the field of rA is 0, then the address is rB, and r0 is loaded:
	    lswx r30,0,r5; stswx r30,0,r4  */
	put(DATA, 0x01020304);
	put(DATA + 4, 0x05060708);
	put(DATA + 8, 0x090a0b0c);
	put(CODE, 0x7fc02c2a);
	put(CODE + 4, 0x7fc0252a);
	put(CODE + 8, B_SELF);
	cpu->cd.ppc.gpr[0] = 0x55555555;
	cpu->cd.ppc.gpr[RA] = DATA + 0x20;
	cpu->cd.ppc.gpr[RB] = DATA;
	cpu->cd.ppc.spr[SPR_XER] = 12;
	run(CODE, PPC_MSR_SF);
	CHECK_EQ(cpu->pc, CODE + 8);
	CHECK_EQ(cpu->cd.ppc.gpr[30], 0x01020304);
	CHECK_EQ(cpu->cd.ppc.gpr[31], 0x05060708);
	CHECK_EQ(cpu->cd.ppc.gpr[0], 0x090a0b0c);
	CHECK_EQ(get64(DATA + 0x20), 0x0102030405060708ULL);
	CHECK_EQ(get64(DATA + 0x28) >> 32, 0x090a0b0c);
}


/*  mtsrin and mfsrin (only implemented for 32-bit CPUs):  */
static void test_segment_register(void)
{
	int i;

	for (i = 0; i < 16; i++) {
		uint32_t b = 0x01234567 | ((uint32_t) i << 28);

		cpu->cd.ppc.sr[i] = 0;
		put(CODE, 0x7c0001e4 | (RA << 21) | (RB << 11));
		put(CODE + 4, 0x7c000526 | (RD << 21) | (RB << 11));
		put(CODE + 8, B_SELF);
		cpu->cd.ppc.gpr[RA] = 0x123450 + i;
		cpu->cd.ppc.gpr[RB] = b;
		run(CODE, 0);
		CHECK_EQ(cpu->pc, CODE + 8);
		CHECK_EQ(cpu->cd.ppc.sr[i], 0x123450 + i);
		CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[RD], 0x123450 + i);
	}
}


/*
 *  A 64-bit CPU in 32-bit mode ignores the high half of effective addresses,
 *  except for the new rA of loads and stores with update. (64-bit edition,
 *  4.1.4.2.)
 */
#define	HIGH		0x5a5a5a5a00000000ULL
static void test_32bit_addresses(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		load;
		int		update;
		int		size;
	} ops[] = {
		{ "lwz",	0x80c40010, 1, 0, 4 },
		{ "lwzu",	0x84c40010, 1, 1, 4 },
		{ "lwzx",	0x7cc4282e, 1, 0, 4 },
		{ "lwzux",	0x7cc4286e, 1, 1, 4 },
		{ "ld",		0xe8c40010, 1, 0, 8 },
		{ "ldu",	0xe8c40011, 1, 1, 8 },
		{ "ldx",	0x7cc4282a, 1, 0, 8 },
		{ "ldux",	0x7cc4286a, 1, 1, 8 },
		{ "lwarx",	0x7cc42828, 1, 0, 4 },
		{ "ldarx",	0x7cc428a8, 1, 0, 8 },
		{ "stw",	0x90c40010, 0, 0, 4 },
		{ "stwu",	0x94c40010, 0, 1, 4 },
		{ "stwx",	0x7cc4292e, 0, 0, 4 },
		{ "stwux",	0x7cc4296e, 0, 1, 4 },
		{ "std",	0xf8c40010, 0, 0, 8 },
		{ "stdux",	0x7cc4296a, 0, 1, 8 },
		{ "stwcx.",	0x7cc4292d, 0, 0, 4 },
		{ "stdcx.",	0x7cc429ad, 0, 0, 8 },
	};
	const uint64_t data = 0x89abcdef01234567ULL;
	size_t i, j;
	int failed;

	for (i = 0; i < 2 * sizeof(ops) / sizeof(ops[0]); i++) {
		/*  With a wrap-around from the end to the start:  */
		uint64_t ra = HIGH | (i & 1 ? 0xfffffff8 : DATA);
		uint64_t ea = (uint32_t)(ra + 16);
		uint64_t old = OLD_DATA;

		j = i / 2;
		failed = unit_n_failed;
		put(ea, old >> 32);
		put(ea + 4, (uint32_t) old);
		put(CODE, ops[j].iword);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.gpr[RA] = ra;
		cpu->cd.ppc.gpr[RB] = 16;
		cpu->cd.ppc.gpr[RD] = data;
		cpu->cd.ppc.ll_bit = 1;
		cpu->cd.ppc.ll_addr = ea;
		run(CODE, 0);

		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.gpr[RA], ops[j].update ? ra + 16 : ra);
		if (ops[j].load) {
			CHECK_EQ(cpu->cd.ppc.gpr[RD], ops[j].size == 8 ? old :
			    old >> 32);
		} else
			CHECK_EQ(get64(ea), ops[j].size == 8 ? data :
			    (data << 32) | (uint32_t) old);

		if (unit_n_failed != failed)
			printf("    ^ %s: %s, 0x%" PRIx64 "\n", cpu->name,
			    ops[j].name, ra);
	}

	/*  Those which do more than one access: stmw r30, lmw r30, stswi r30,
	    and lswi r30 with 8 bytes, or stswx r30 and lswx r30 instead of the
	    last two, all from DATA, or from 0xfffffffc to 3; and dcbz.  */
	for (j = 0; j < 4; j++) {
		uint64_t ra = HIGH | (j & 1 ? 0xfffffffc : DATA);

		i = j & 1;

		failed = unit_n_failed;
		put(DATA, 0);
		put(DATA + 4, 0);
		put(CODE, 0xbfc40000);
		put(CODE + 4, 0xbbc40000);
		put(CODE + 8, j & 2 ? 0x7fc42d2a : 0x7fc445aa);
		put(CODE + 12, j & 2 ? 0x7fc42c2a : 0x7fc444aa);
		put(CODE + 16, B_SELF);
		cpu->cd.ppc.gpr[RA] = ra;
		cpu->cd.ppc.gpr[RB] = 0;
		cpu->cd.ppc.spr[SPR_XER] = 8;
		cpu->cd.ppc.gpr[30] = HIGH | 0x89abcdef;
		cpu->cd.ppc.gpr[31] = HIGH | 0x1234567;
		run(CODE, 0);
		CHECK_EQ(cpu->pc, CODE + 16);
		CHECK_EQ(cpu->cd.ppc.gpr[30], 0x89abcdef);
		CHECK_EQ(cpu->cd.ppc.gpr[31], 0x1234567);
		if (i == 0)
			CHECK_EQ(get64(DATA), 0x89abcdef01234567ULL);
		else
			CHECK_EQ(get64(0) >> 32, 0x1234567);

		put(CODE, 0x7c0027ec);		/*  dcbz 0,r4  */
		put(CODE + 4, B_SELF);
		run(CODE, 0);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(get64(i ? 0xfffffff8 : DATA), 0);
		if (unit_n_failed != failed)
			printf("    ^ %s: lmw etc., 0x%" PRIx64 "\n",
			    cpu->name, ra);
	}
}


/*
 *  Branches: the target, LR, and the next instruction wrap around at 32 bits
 *  in 32-bit mode, and only the low half of CTR is tested, but all of it is
 *  decremented. (64-bit edition, 4.1.4.2, and 4.2.4.2.)
 */
#define	TARGET		(CODE + 0x2000)
static void test_branches(uint64_t msr)
{
	const int mode32 = cpu->is_32bit || !(msr & PPC_MSR_SF);
	const uint64_t top = 0xfffffffc;
	uint64_t *spr = cpu->cd.ppc.spr;
	int i, failed = unit_n_failed;
	static const struct {
		uint32_t	iword;
		uint64_t	target;
		int		link;
	} dec[] = {
		{ 0x42000010, CODE + 16, 0 },		/*  bdnz .+16  */
		{ 0x42000011, CODE + 16, 1 },		/*  bdnzl .+16  */
		{ 0x42002000, TARGET, 0 },		/*  bdnz .+0x2000  */
		{ 0x42002001, TARGET, 1 },		/*  bdnzl .+0x2000  */
		{ 0x4e000020, TARGET, 0 },		/*  bdnzlr  */
		{ 0x4e000021, TARGET, 1 },		/*  bdnzlrl  */
	};

	put(TARGET, B_SELF);
	for (i = 0; i < 12; i++) {
		uint64_t ctr = i & 1 ? 0x200000001ULL : 0x200000002ULL;
		int taken = !(i & 1) || !mode32;

		put(CODE, dec[i / 2].iword);
		put(CODE + 4, B_SELF);
		put(CODE + 16, B_SELF);
		if (cpu->is_32bit)
			ctr = (uint32_t) ctr;
		spr[SPR_CTR] = ctr;
		spr[SPR_LR] = TARGET;
		run(CODE, msr);
		CHECK_EQ(cpu->pc, taken ? dec[i / 2].target : CODE + 4);
		CHECK_EQ(spr[SPR_CTR], ctr - 1);
		CHECK_EQ(spr[SPR_LR], dec[i / 2].link ? CODE + 4 : TARGET);
	}

	if (!mode32) {
		if (unit_n_failed != failed)
			printf("    ^ %s: branches\n", cpu->name);
		return;
	}

	/*  blr, blrl, bctr, bctrl, bnslr, with other bits in the high half,
	    and in the lowest two bits:  */
	for (i = 0; i < 5; i++) {
		static const uint32_t iwords[] = { 0x4e800020, 0x4e800021,
		    0x4e800420, 0x4e800421, 0x4c830020 };

		put(CODE, iwords[i]);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.cr = 0;
		spr[SPR_LR] = spr[SPR_CTR] = (cpu->is_32bit ? 0 : HIGH) |
		    TARGET | 3;
		run(CODE, msr);
		CHECK_EQ(cpu->pc, TARGET);
		if (i & 1)
			CHECK_EQ(spr[SPR_LR], CODE + 4);
	}

	/*  From the end of the address space to the start:  */
	put(0, B_SELF);
	put(8, B_SELF);
	put(top, NOP);
	run(top, msr);
	CHECK_EQ(cpu->pc, 0);
	put(top, 0x4800000d);				/*  bl .+12  */
	run(top, msr);
	CHECK_EQ(cpu->pc, 8);
	CHECK_EQ(spr[SPR_LR], 0);

	/*  To the end: b, bl, ba, bla, bc, and bcl  */
	for (i = 0; i < 6; i++) {
		static const uint32_t iwords[] = { 0x4bfffff0, 0x4bfffff1,
		    0x4bfffff2, 0x4bfffff3, 0x4280fff0, 0x4280fff1 };

		put(0, iwords[i]);
		put(0xfffffff0, B_SELF);
		spr[SPR_LR] = 0;
		run(0, msr);
		CHECK_EQ(cpu->pc, 0xfffffff0);
		CHECK_EQ(spr[SPR_LR], i & 1 ? 4 : 0);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: branches in 32-bit mode\n", cpu->name);
}


/*
 *  64-bit CPUs: conversions between integers and floating-point numbers, and
 *  square roots, f4 = op(f2). The expected results were calculated with exact
 *  integers and fractions, by a separate program. fctid[z] don't change FPRF, which
 *  is undefined.
 */
#define	FCFID		0xfc80169c
#define	FCTID		0xfc80165c
#define	FCTIDZ		0xfc80165e
#define	FSQRT		0xfc80102c
#define	FSQRTS		0xec80102c
#define	MAX64		0x7fffffffffffffffULL
#define	MIN64		0x8000000000000000ULL
static const struct {
	uint32_t	iword;
	uint64_t	b;
	uint32_t	old_fpscr;
	uint64_t	result;
	uint32_t	fpscr;
} fp64_tests[] = {
	{ FCFID, 0, 0, 0, 0x2000 },
	{ FCFID, 0, 3, 0, 0x2003 },

	/*  Too large, or not a number:  */
	{ FCTID, 0x43e0000000000000ULL, 0, MAX64, FX | VX | 0x100 },
	{ FCTID, 0xc3e0000000000001ULL, 0, MIN64, FX | VX | 0x100 },
	{ FCTID, 0x7fefffffffffffffULL, 2, MAX64, FX | VX | 0x102 },
	{ FCTID, INF, 0, MAX64, FX | VX | 0x100 },
	{ FCTID, MINUS_INF, 0, MIN64, FX | VX | 0x100 },
	{ FCTID, QNAN, 0, MIN64, FX | VX | 0x100 },
	{ FCTID, SNAN, 0x4000, MIN64, FX | VX | VXSNAN | 0x4100 },
	{ FCTID, INF, VE, OLD_RD, FX | FEX | VX | VE | 0x100 },
	{ FCTID, 0, 0x1f000, 0, 0x1f000 },
	{ FCTID, MINUS_0, 0x60000, 0, 0 },
	{ FCTIDZ, 0x43e0000000000000ULL, 0, MAX64, FX | VX | 0x100 },
	{ FCTIDZ, 0xc3e0000000000001ULL, 0, MIN64, FX | VX | 0x100 },
	{ FCTIDZ, MINUS_INF, 0, MIN64, FX | VX | 0x100 },
	{ FCTIDZ, SNAN2, 0, MIN64, FX | VX | VXSNAN | 0x100 },
	{ FCTIDZ, SNAN, VE, OLD_RD, FX | FEX | VX | VXSNAN | VE | 0x100 },

	{ FSQRT, 0, 0, 0, 0x2000 },
	{ FSQRT, MINUS_0, 0, MINUS_0, 0x12000 },
	{ FSQRT, INF, 0x60000, INF, 0x5000 },
	{ FSQRT, MINUS_INF, 0, QNAN, FX | VX | VXSQRT | 0x11000 },
	{ FSQRT, ONE | MINUS_0, 0, QNAN, FX | VX | VXSQRT | 0x11000 },
	{ FSQRT, MINUS_0 | 1, 0, QNAN, FX | VX | VXSQRT | 0x11000 },
	{ FSQRT, ONE | MINUS_0, VE | 0x4000, OLD_RD,
	    FX | FEX | VX | VXSQRT | VE | 0x4000 },
	{ FSQRT, QNAN2, 0, QNAN2, 0x11000 },
	{ FSQRT, SNAN, 0, QNAN | 1, FX | VX | VXSNAN | 0x11000 },
	{ FSQRT, SNAN, VE, OLD_RD, FX | FEX | VX | VXSNAN | VE },
	{ FSQRTS, 0, 0, 0, 0x2000 },
	{ FSQRTS, MINUS_0, 0, MINUS_0, 0x12000 },
	{ FSQRTS, INF, 0, INF, 0x5000 },
	{ FSQRTS, MINUS_INF, 0, QNAN, FX | VX | VXSQRT | 0x11000 },
	{ FSQRTS, QNAN, 0, QNAN, 0x11000 },
	{ FSQRTS, SNAN, VE, OLD_RD, FX | FEX | VX | VXSNAN | VE },

	/*  Enabled inexact exception:  */
	{ FSQRT, TWO, 8, 0x3ff6a09e667f3bcdULL, 0xc2064008 },
	{ FCFID, MAX64, 8, 0x43e0000000000000ULL, 0xc2064008 },

	{ FCFID, 0x1ULL, 0x0,
	    0x3ff0000000000000ULL, 0x4000 },
	{ FCFID, 0xffffffffffffffffULL, 0x0,
	    0xbff0000000000000ULL, 0x8000 },
	{ FCFID, 0x7fffffffffffffffULL, 0x0,
	    0x43e0000000000000ULL, 0x82064000 },
	{ FCFID, 0x8000000000000000ULL, 0x0,
	    0xc3e0000000000000ULL, 0x8000 },
	{ FCFID, 0x20000000000001ULL, 0x0,
	    0x4340000000000000ULL, 0x82024000 },
	{ FCFID, 0xffdfffffffffffffULL, 0x0,
	    0xc340000000000000ULL, 0x82028000 },
	{ FCFID, 0x20000000000003ULL, 0x0,
	    0x4340000000000002ULL, 0x82064000 },
	{ FCFID, 0x4000000000000200ULL, 0x0,
	    0x43d0000000000000ULL, 0x82024000 },
	{ FCFID, 0x4000000000000201ULL, 0x0,
	    0x43d0000000000001ULL, 0x82064000 },
	{ FCFID, 0xbffffffffffffa00ULL, 0x0,
	    0xc3d0000000000002ULL, 0x82068000 },
	{ FCFID, 0x3fffffffffffffULL, 0x0,
	    0x4350000000000000ULL, 0x82064000 },
	{ FSQRT, 0x4000000000000000ULL, 0x0,
	    0x3ff6a09e667f3bcdULL, 0x82064000 },
	{ FSQRT, 0x3ff0000000000001ULL, 0x0,
	    0x3ff0000000000000ULL, 0x82024000 },
	{ FSQRT, 0x3fefffffffffffffULL, 0x0,
	    0x3fefffffffffffffULL, 0x82024000 },
	{ FSQRT, 0x7fefffffffffffffULL, 0x0,
	    0x5fefffffffffffffULL, 0x82024000 },
	{ FSQRT, 0x1ULL, 0x0,
	    0x1e60000000000000ULL, 0x4000 },
	{ FSQRT, 0x2ULL, 0x0,
	    0x1e66a09e667f3bcdULL, 0x82064000 },
	{ FSQRT, 0x3ULL, 0x0,
	    0x1e6bb67ae8584caaULL, 0x82024000 },
	{ FSQRT, 0x10000000000000ULL, 0x0,
	    0x2000000000000000ULL, 0x4000 },
	{ FSQRT, 0xfffffffffffffULL, 0x0,
	    0x1fffffffffffffffULL, 0x82064000 },
	{ FSQRT, 0x4059000000000000ULL, 0x0,
	    0x4024000000000000ULL, 0x4000 },
	{ FSQRT, 0x3fd5555555555555ULL, 0x0,
	    0x3fe279a74590331cULL, 0x82024000 },
	{ FSQRT, 0x4340000000000001ULL, 0x0,
	    0x4196a09e667f3bcdULL, 0x82024000 },
	{ FSQRTS, 0x4000000000000000ULL, 0x0,
	    0x3ff6a09e60000000ULL, 0x82024000 },
	{ FSQRTS, 0x3ff0000020000001ULL, 0x0,
	    0x3ff0000000000000ULL, 0x82024000 },
	{ FSQRTS, 0x3ff0000040000001ULL, 0x0,
	    0x3ff0000020000000ULL, 0x82064000 },
	{ FSQRTS, 0x4010000000000000ULL, 0x0,
	    0x4000000000000000ULL, 0x4000 },
	{ FSQRTS, 0x7fefffffffffffffULL, 0x0,
	    0x7ff0000000000000ULL, 0x92025000 },
	{ FSQRTS, 0x1ULL, 0x0,
	    0x0ULL, 0x8a022000 },
	{ FSQRTS, 0x36a0000000000000ULL, 0x0,
	    0x3b46a09e60000000ULL, 0x82024000 },
	{ FSQRTS, 0x3690000000000001ULL, 0x0,
	    0x3b40000000000000ULL, 0x82024000 },
	{ FSQRTS, 0x10000000000000ULL, 0x0,
	    0x0ULL, 0x8a022000 },
	{ FSQRTS, 0x3700000000000001ULL, 0x0,
	    0x3b76a09e60000000ULL, 0x82024000 },
	{ FSQRTS, 0x3ff0000020000000ULL, 0x0,
	    0x3ff0000000000000ULL, 0x82024000 },
	{ FCTID, 0x4004000000000000ULL, 0x0,
	    0x2ULL, 0x82020000 },
	{ FCTIDZ, 0x4004000000000000ULL, 0x0,
	    0x2ULL, 0x82020000 },
	{ FCTID, 0xc004000000000000ULL, 0x0,
	    0xfffffffffffffffeULL, 0x82020000 },
	{ FCTIDZ, 0xc004000000000000ULL, 0x0,
	    0xfffffffffffffffeULL, 0x82020000 },
	{ FCTID, 0x3ff8000000000000ULL, 0x0,
	    0x2ULL, 0x82060000 },
	{ FCTIDZ, 0x3ff8000000000000ULL, 0x0,
	    0x1ULL, 0x82020000 },
	{ FCTID, 0x3fe0000000000000ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTIDZ, 0x3fe0000000000000ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTID, 0xbfe0000000000000ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTIDZ, 0xbfe0000000000000ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTID, 0x3fdfffffffffffffULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTIDZ, 0x3fdfffffffffffffULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTID, 0xbfe0000000000001ULL, 0x0,
	    0xffffffffffffffffULL, 0x82060000 },
	{ FCTIDZ, 0xbfe0000000000001ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTID, 0x1ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTIDZ, 0x1ULL, 0x0,
	    0x0ULL, 0x82020000 },
	{ FCTID, 0x4330000000000001ULL, 0x0,
	    0x10000000000001ULL, 0x0 },
	{ FCTIDZ, 0x4330000000000001ULL, 0x0,
	    0x10000000000001ULL, 0x0 },
	{ FCTID, 0x432fffffffffffffULL, 0x0,
	    0x10000000000000ULL, 0x82060000 },
	{ FCTIDZ, 0x432fffffffffffffULL, 0x0,
	    0xfffffffffffffULL, 0x82020000 },
	{ FCTID, 0xc32fffffffffffffULL, 0x0,
	    0xfff0000000000000ULL, 0x82060000 },
	{ FCTIDZ, 0xc32fffffffffffffULL, 0x0,
	    0xfff0000000000001ULL, 0x82020000 },
	{ FCTID, 0x43dfffffffffffffULL, 0x0,
	    0x7ffffffffffffc00ULL, 0x0 },
	{ FCTIDZ, 0x43dfffffffffffffULL, 0x0,
	    0x7ffffffffffffc00ULL, 0x0 },
	{ FCTID, 0xc3e0000000000000ULL, 0x0,
	    0x8000000000000000ULL, 0x0 },
	{ FCTIDZ, 0xc3e0000000000000ULL, 0x0,
	    0x8000000000000000ULL, 0x0 },
	{ FCTID, 0x41e0000000000000ULL, 0x0,
	    0x80000000ULL, 0x0 },
	{ FCTIDZ, 0x41e0000000000000ULL, 0x0,
	    0x80000000ULL, 0x0 },
	{ FCFID, 0x1ULL, 0x1,
	    0x3ff0000000000000ULL, 0x4001 },
	{ FCFID, 0xffffffffffffffffULL, 0x1,
	    0xbff0000000000000ULL, 0x8001 },
	{ FCFID, 0x7fffffffffffffffULL, 0x1,
	    0x43dfffffffffffffULL, 0x82024001 },
	{ FCFID, 0x8000000000000000ULL, 0x1,
	    0xc3e0000000000000ULL, 0x8001 },
	{ FCFID, 0x20000000000001ULL, 0x1,
	    0x4340000000000000ULL, 0x82024001 },
	{ FCFID, 0xffdfffffffffffffULL, 0x1,
	    0xc340000000000000ULL, 0x82028001 },
	{ FCFID, 0x20000000000003ULL, 0x1,
	    0x4340000000000001ULL, 0x82024001 },
	{ FCFID, 0x4000000000000200ULL, 0x1,
	    0x43d0000000000000ULL, 0x82024001 },
	{ FCFID, 0x4000000000000201ULL, 0x1,
	    0x43d0000000000000ULL, 0x82024001 },
	{ FCFID, 0xbffffffffffffa00ULL, 0x1,
	    0xc3d0000000000001ULL, 0x82028001 },
	{ FCFID, 0x3fffffffffffffULL, 0x1,
	    0x434fffffffffffffULL, 0x82024001 },
	{ FSQRT, 0x4000000000000000ULL, 0x1,
	    0x3ff6a09e667f3bccULL, 0x82024001 },
	{ FSQRT, 0x3ff0000000000001ULL, 0x1,
	    0x3ff0000000000000ULL, 0x82024001 },
	{ FSQRT, 0x3fefffffffffffffULL, 0x1,
	    0x3fefffffffffffffULL, 0x82024001 },
	{ FSQRT, 0x7fefffffffffffffULL, 0x1,
	    0x5fefffffffffffffULL, 0x82024001 },
	{ FSQRT, 0x1ULL, 0x1,
	    0x1e60000000000000ULL, 0x4001 },
	{ FSQRT, 0x2ULL, 0x1,
	    0x1e66a09e667f3bccULL, 0x82024001 },
	{ FSQRT, 0x3ULL, 0x1,
	    0x1e6bb67ae8584caaULL, 0x82024001 },
	{ FSQRT, 0x10000000000000ULL, 0x1,
	    0x2000000000000000ULL, 0x4001 },
	{ FSQRT, 0xfffffffffffffULL, 0x1,
	    0x1ffffffffffffffeULL, 0x82024001 },
	{ FSQRT, 0x4059000000000000ULL, 0x1,
	    0x4024000000000000ULL, 0x4001 },
	{ FSQRT, 0x3fd5555555555555ULL, 0x1,
	    0x3fe279a74590331cULL, 0x82024001 },
	{ FSQRT, 0x4340000000000001ULL, 0x1,
	    0x4196a09e667f3bcdULL, 0x82024001 },
	{ FSQRTS, 0x4000000000000000ULL, 0x1,
	    0x3ff6a09e60000000ULL, 0x82024001 },
	{ FSQRTS, 0x3ff0000020000001ULL, 0x1,
	    0x3ff0000000000000ULL, 0x82024001 },
	{ FSQRTS, 0x3ff0000040000001ULL, 0x1,
	    0x3ff0000000000000ULL, 0x82024001 },
	{ FSQRTS, 0x4010000000000000ULL, 0x1,
	    0x4000000000000000ULL, 0x4001 },
	{ FSQRTS, 0x7fefffffffffffffULL, 0x1,
	    0x47efffffe0000000ULL, 0x92024001 },
	{ FSQRTS, 0x1ULL, 0x1,
	    0x0ULL, 0x8a022001 },
	{ FSQRTS, 0x36a0000000000000ULL, 0x1,
	    0x3b46a09e60000000ULL, 0x82024001 },
	{ FSQRTS, 0x3690000000000001ULL, 0x1,
	    0x3b40000000000000ULL, 0x82024001 },
	{ FSQRTS, 0x10000000000000ULL, 0x1,
	    0x0ULL, 0x8a022001 },
	{ FSQRTS, 0x3700000000000001ULL, 0x1,
	    0x3b76a09e60000000ULL, 0x82024001 },
	{ FSQRTS, 0x3ff0000020000000ULL, 0x1,
	    0x3ff0000000000000ULL, 0x82024001 },
	{ FCTID, 0x4004000000000000ULL, 0x1,
	    0x2ULL, 0x82020001 },
	{ FCTID, 0xc004000000000000ULL, 0x1,
	    0xfffffffffffffffeULL, 0x82020001 },
	{ FCTID, 0x3ff8000000000000ULL, 0x1,
	    0x1ULL, 0x82020001 },
	{ FCTID, 0x3fe0000000000000ULL, 0x1,
	    0x0ULL, 0x82020001 },
	{ FCTID, 0xbfe0000000000000ULL, 0x1,
	    0x0ULL, 0x82020001 },
	{ FCTID, 0x3fdfffffffffffffULL, 0x1,
	    0x0ULL, 0x82020001 },
	{ FCTID, 0xbfe0000000000001ULL, 0x1,
	    0x0ULL, 0x82020001 },
	{ FCTID, 0x1ULL, 0x1,
	    0x0ULL, 0x82020001 },
	{ FCTID, 0x4330000000000001ULL, 0x1,
	    0x10000000000001ULL, 0x1 },
	{ FCTID, 0x432fffffffffffffULL, 0x1,
	    0xfffffffffffffULL, 0x82020001 },
	{ FCTID, 0xc32fffffffffffffULL, 0x1,
	    0xfff0000000000001ULL, 0x82020001 },
	{ FCTID, 0x43dfffffffffffffULL, 0x1,
	    0x7ffffffffffffc00ULL, 0x1 },
	{ FCTID, 0xc3e0000000000000ULL, 0x1,
	    0x8000000000000000ULL, 0x1 },
	{ FCTID, 0x41e0000000000000ULL, 0x1,
	    0x80000000ULL, 0x1 },
	{ FCFID, 0x1ULL, 0x2,
	    0x3ff0000000000000ULL, 0x4002 },
	{ FCFID, 0xffffffffffffffffULL, 0x2,
	    0xbff0000000000000ULL, 0x8002 },
	{ FCFID, 0x7fffffffffffffffULL, 0x2,
	    0x43e0000000000000ULL, 0x82064002 },
	{ FCFID, 0x8000000000000000ULL, 0x2,
	    0xc3e0000000000000ULL, 0x8002 },
	{ FCFID, 0x20000000000001ULL, 0x2,
	    0x4340000000000001ULL, 0x82064002 },
	{ FCFID, 0xffdfffffffffffffULL, 0x2,
	    0xc340000000000000ULL, 0x82028002 },
	{ FCFID, 0x20000000000003ULL, 0x2,
	    0x4340000000000002ULL, 0x82064002 },
	{ FCFID, 0x4000000000000200ULL, 0x2,
	    0x43d0000000000001ULL, 0x82064002 },
	{ FCFID, 0x4000000000000201ULL, 0x2,
	    0x43d0000000000001ULL, 0x82064002 },
	{ FCFID, 0xbffffffffffffa00ULL, 0x2,
	    0xc3d0000000000001ULL, 0x82028002 },
	{ FCFID, 0x3fffffffffffffULL, 0x2,
	    0x4350000000000000ULL, 0x82064002 },
	{ FSQRT, 0x4000000000000000ULL, 0x2,
	    0x3ff6a09e667f3bcdULL, 0x82064002 },
	{ FSQRT, 0x3ff0000000000001ULL, 0x2,
	    0x3ff0000000000001ULL, 0x82064002 },
	{ FSQRT, 0x3fefffffffffffffULL, 0x2,
	    0x3ff0000000000000ULL, 0x82064002 },
	{ FSQRT, 0x7fefffffffffffffULL, 0x2,
	    0x5ff0000000000000ULL, 0x82064002 },
	{ FSQRT, 0x1ULL, 0x2,
	    0x1e60000000000000ULL, 0x4002 },
	{ FSQRT, 0x2ULL, 0x2,
	    0x1e66a09e667f3bcdULL, 0x82064002 },
	{ FSQRT, 0x3ULL, 0x2,
	    0x1e6bb67ae8584cabULL, 0x82064002 },
	{ FSQRT, 0x10000000000000ULL, 0x2,
	    0x2000000000000000ULL, 0x4002 },
	{ FSQRT, 0xfffffffffffffULL, 0x2,
	    0x1fffffffffffffffULL, 0x82064002 },
	{ FSQRT, 0x4059000000000000ULL, 0x2,
	    0x4024000000000000ULL, 0x4002 },
	{ FSQRT, 0x3fd5555555555555ULL, 0x2,
	    0x3fe279a74590331dULL, 0x82064002 },
	{ FSQRT, 0x4340000000000001ULL, 0x2,
	    0x4196a09e667f3bceULL, 0x82064002 },
	{ FSQRTS, 0x4000000000000000ULL, 0x2,
	    0x3ff6a09e80000000ULL, 0x82064002 },
	{ FSQRTS, 0x3ff0000020000001ULL, 0x2,
	    0x3ff0000020000000ULL, 0x82064002 },
	{ FSQRTS, 0x3ff0000040000001ULL, 0x2,
	    0x3ff0000020000000ULL, 0x82064002 },
	{ FSQRTS, 0x4010000000000000ULL, 0x2,
	    0x4000000000000000ULL, 0x4002 },
	{ FSQRTS, 0x7fefffffffffffffULL, 0x2,
	    0x7ff0000000000000ULL, 0x92025002 },
	{ FSQRTS, 0x1ULL, 0x2,
	    0x36a0000000000000ULL, 0x8a074002 },
	{ FSQRTS, 0x36a0000000000000ULL, 0x2,
	    0x3b46a09e80000000ULL, 0x82064002 },
	{ FSQRTS, 0x3690000000000001ULL, 0x2,
	    0x3b40000020000000ULL, 0x82064002 },
	{ FSQRTS, 0x10000000000000ULL, 0x2,
	    0x36a0000000000000ULL, 0x8a074002 },
	{ FSQRTS, 0x3700000000000001ULL, 0x2,
	    0x3b76a09e80000000ULL, 0x82064002 },
	{ FSQRTS, 0x3ff0000020000000ULL, 0x2,
	    0x3ff0000020000000ULL, 0x82064002 },
	{ FCTID, 0x4004000000000000ULL, 0x2,
	    0x3ULL, 0x82060002 },
	{ FCTIDZ, 0x4004000000000000ULL, 0x2,
	    0x2ULL, 0x82020002 },
	{ FCTID, 0xc004000000000000ULL, 0x2,
	    0xfffffffffffffffeULL, 0x82020002 },
	{ FCTIDZ, 0xc004000000000000ULL, 0x2,
	    0xfffffffffffffffeULL, 0x82020002 },
	{ FCTID, 0x3ff8000000000000ULL, 0x2,
	    0x2ULL, 0x82060002 },
	{ FCTIDZ, 0x3ff8000000000000ULL, 0x2,
	    0x1ULL, 0x82020002 },
	{ FCTID, 0x3fe0000000000000ULL, 0x2,
	    0x1ULL, 0x82060002 },
	{ FCTIDZ, 0x3fe0000000000000ULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTID, 0xbfe0000000000000ULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTIDZ, 0xbfe0000000000000ULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTID, 0x3fdfffffffffffffULL, 0x2,
	    0x1ULL, 0x82060002 },
	{ FCTIDZ, 0x3fdfffffffffffffULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTID, 0xbfe0000000000001ULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTIDZ, 0xbfe0000000000001ULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTID, 0x1ULL, 0x2,
	    0x1ULL, 0x82060002 },
	{ FCTIDZ, 0x1ULL, 0x2,
	    0x0ULL, 0x82020002 },
	{ FCTID, 0x4330000000000001ULL, 0x2,
	    0x10000000000001ULL, 0x2 },
	{ FCTIDZ, 0x4330000000000001ULL, 0x2,
	    0x10000000000001ULL, 0x2 },
	{ FCTID, 0x432fffffffffffffULL, 0x2,
	    0x10000000000000ULL, 0x82060002 },
	{ FCTIDZ, 0x432fffffffffffffULL, 0x2,
	    0xfffffffffffffULL, 0x82020002 },
	{ FCTID, 0xc32fffffffffffffULL, 0x2,
	    0xfff0000000000001ULL, 0x82020002 },
	{ FCTIDZ, 0xc32fffffffffffffULL, 0x2,
	    0xfff0000000000001ULL, 0x82020002 },
	{ FCTID, 0x43dfffffffffffffULL, 0x2,
	    0x7ffffffffffffc00ULL, 0x2 },
	{ FCTIDZ, 0x43dfffffffffffffULL, 0x2,
	    0x7ffffffffffffc00ULL, 0x2 },
	{ FCTID, 0xc3e0000000000000ULL, 0x2,
	    0x8000000000000000ULL, 0x2 },
	{ FCTIDZ, 0xc3e0000000000000ULL, 0x2,
	    0x8000000000000000ULL, 0x2 },
	{ FCTID, 0x41e0000000000000ULL, 0x2,
	    0x80000000ULL, 0x2 },
	{ FCTIDZ, 0x41e0000000000000ULL, 0x2,
	    0x80000000ULL, 0x2 },
	{ FCFID, 0x1ULL, 0x3,
	    0x3ff0000000000000ULL, 0x4003 },
	{ FCFID, 0xffffffffffffffffULL, 0x3,
	    0xbff0000000000000ULL, 0x8003 },
	{ FCFID, 0x7fffffffffffffffULL, 0x3,
	    0x43dfffffffffffffULL, 0x82024003 },
	{ FCFID, 0x8000000000000000ULL, 0x3,
	    0xc3e0000000000000ULL, 0x8003 },
	{ FCFID, 0x20000000000001ULL, 0x3,
	    0x4340000000000000ULL, 0x82024003 },
	{ FCFID, 0xffdfffffffffffffULL, 0x3,
	    0xc340000000000001ULL, 0x82068003 },
	{ FCFID, 0x20000000000003ULL, 0x3,
	    0x4340000000000001ULL, 0x82024003 },
	{ FCFID, 0x4000000000000200ULL, 0x3,
	    0x43d0000000000000ULL, 0x82024003 },
	{ FCFID, 0x4000000000000201ULL, 0x3,
	    0x43d0000000000000ULL, 0x82024003 },
	{ FCFID, 0xbffffffffffffa00ULL, 0x3,
	    0xc3d0000000000002ULL, 0x82068003 },
	{ FCFID, 0x3fffffffffffffULL, 0x3,
	    0x434fffffffffffffULL, 0x82024003 },
	{ FSQRT, 0x4000000000000000ULL, 0x3,
	    0x3ff6a09e667f3bccULL, 0x82024003 },
	{ FSQRT, 0x3ff0000000000001ULL, 0x3,
	    0x3ff0000000000000ULL, 0x82024003 },
	{ FSQRT, 0x3fefffffffffffffULL, 0x3,
	    0x3fefffffffffffffULL, 0x82024003 },
	{ FSQRT, 0x7fefffffffffffffULL, 0x3,
	    0x5fefffffffffffffULL, 0x82024003 },
	{ FSQRT, 0x1ULL, 0x3,
	    0x1e60000000000000ULL, 0x4003 },
	{ FSQRT, 0x2ULL, 0x3,
	    0x1e66a09e667f3bccULL, 0x82024003 },
	{ FSQRT, 0x3ULL, 0x3,
	    0x1e6bb67ae8584caaULL, 0x82024003 },
	{ FSQRT, 0x10000000000000ULL, 0x3,
	    0x2000000000000000ULL, 0x4003 },
	{ FSQRT, 0xfffffffffffffULL, 0x3,
	    0x1ffffffffffffffeULL, 0x82024003 },
	{ FSQRT, 0x4059000000000000ULL, 0x3,
	    0x4024000000000000ULL, 0x4003 },
	{ FSQRT, 0x3fd5555555555555ULL, 0x3,
	    0x3fe279a74590331cULL, 0x82024003 },
	{ FSQRT, 0x4340000000000001ULL, 0x3,
	    0x4196a09e667f3bcdULL, 0x82024003 },
	{ FSQRTS, 0x4000000000000000ULL, 0x3,
	    0x3ff6a09e60000000ULL, 0x82024003 },
	{ FSQRTS, 0x3ff0000020000001ULL, 0x3,
	    0x3ff0000000000000ULL, 0x82024003 },
	{ FSQRTS, 0x3ff0000040000001ULL, 0x3,
	    0x3ff0000000000000ULL, 0x82024003 },
	{ FSQRTS, 0x4010000000000000ULL, 0x3,
	    0x4000000000000000ULL, 0x4003 },
	{ FSQRTS, 0x7fefffffffffffffULL, 0x3,
	    0x47efffffe0000000ULL, 0x92024003 },
	{ FSQRTS, 0x1ULL, 0x3,
	    0x0ULL, 0x8a022003 },
	{ FSQRTS, 0x36a0000000000000ULL, 0x3,
	    0x3b46a09e60000000ULL, 0x82024003 },
	{ FSQRTS, 0x3690000000000001ULL, 0x3,
	    0x3b40000000000000ULL, 0x82024003 },
	{ FSQRTS, 0x10000000000000ULL, 0x3,
	    0x0ULL, 0x8a022003 },
	{ FSQRTS, 0x3700000000000001ULL, 0x3,
	    0x3b76a09e60000000ULL, 0x82024003 },
	{ FSQRTS, 0x3ff0000020000000ULL, 0x3,
	    0x3ff0000000000000ULL, 0x82024003 },
	{ FCTID, 0x4004000000000000ULL, 0x3,
	    0x2ULL, 0x82020003 },
	{ FCTIDZ, 0x4004000000000000ULL, 0x3,
	    0x2ULL, 0x82020003 },
	{ FCTID, 0xc004000000000000ULL, 0x3,
	    0xfffffffffffffffdULL, 0x82060003 },
	{ FCTIDZ, 0xc004000000000000ULL, 0x3,
	    0xfffffffffffffffeULL, 0x82020003 },
	{ FCTID, 0x3ff8000000000000ULL, 0x3,
	    0x1ULL, 0x82020003 },
	{ FCTIDZ, 0x3ff8000000000000ULL, 0x3,
	    0x1ULL, 0x82020003 },
	{ FCTID, 0x3fe0000000000000ULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTIDZ, 0x3fe0000000000000ULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTID, 0xbfe0000000000000ULL, 0x3,
	    0xffffffffffffffffULL, 0x82060003 },
	{ FCTIDZ, 0xbfe0000000000000ULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTID, 0x3fdfffffffffffffULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTIDZ, 0x3fdfffffffffffffULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTID, 0xbfe0000000000001ULL, 0x3,
	    0xffffffffffffffffULL, 0x82060003 },
	{ FCTIDZ, 0xbfe0000000000001ULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTID, 0x1ULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTIDZ, 0x1ULL, 0x3,
	    0x0ULL, 0x82020003 },
	{ FCTID, 0x4330000000000001ULL, 0x3,
	    0x10000000000001ULL, 0x3 },
	{ FCTIDZ, 0x4330000000000001ULL, 0x3,
	    0x10000000000001ULL, 0x3 },
	{ FCTID, 0x432fffffffffffffULL, 0x3,
	    0xfffffffffffffULL, 0x82020003 },
	{ FCTIDZ, 0x432fffffffffffffULL, 0x3,
	    0xfffffffffffffULL, 0x82020003 },
	{ FCTID, 0xc32fffffffffffffULL, 0x3,
	    0xfff0000000000000ULL, 0x82060003 },
	{ FCTIDZ, 0xc32fffffffffffffULL, 0x3,
	    0xfff0000000000001ULL, 0x82020003 },
	{ FCTID, 0x43dfffffffffffffULL, 0x3,
	    0x7ffffffffffffc00ULL, 0x3 },
	{ FCTIDZ, 0x43dfffffffffffffULL, 0x3,
	    0x7ffffffffffffc00ULL, 0x3 },
	{ FCTID, 0xc3e0000000000000ULL, 0x3,
	    0x8000000000000000ULL, 0x3 },
	{ FCTIDZ, 0xc3e0000000000000ULL, 0x3,
	    0x8000000000000000ULL, 0x3 },
	{ FCTID, 0x41e0000000000000ULL, 0x3,
	    0x80000000ULL, 0x3 },
	{ FCTIDZ, 0x41e0000000000000ULL, 0x3,
	    0x80000000ULL, 0x3 },
};


static void test_fp64(void)
{
	size_t i;

	for (i = 0; i < 2 * sizeof(fp64_tests) / sizeof(fp64_tests[0]); i++) {
		int e = i / 2, rc = i & 1, failed = unit_n_failed;

		put(CODE, fp64_tests[e].iword | rc);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.fpr[2] = fp64_tests[e].b;
		cpu->cd.ppc.fpr[4] = OLD_RD;
		cpu->cd.ppc.fpscr = fp64_tests[e].old_fpscr;
		cpu->cd.ppc.cr = OLD_CR;
		run(CODE, PPC_MSR_FP);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.fpr[4], fp64_tests[e].result);
		CHECK_EQ(cpu->cd.ppc.fpr[2], fp64_tests[e].b);
		CHECK_EQ(cpu->cd.ppc.fpscr, fp64_tests[e].fpscr);
		CHECK_EQ(cpu->cd.ppc.cr, cr1(fp64_tests[e].fpscr, rc));

		if (unit_n_failed != failed)
			printf("    ^ %s: 0x%08x, 0x%" PRIx64 " (old fpscr "
			    "0x%x)\n", cpu->name, (int) fp64_tests[e].iword,
			    fp64_tests[e].b, (int) fp64_tests[e].old_fpscr);
	}
}


/*
 *  After run_integer() of an instruction whose destination is dst instead of r6:
 *  moves the result to r6, for check_integer().
 */
static void result_from(int dst)
{
	cpu->cd.ppc.gpr[RD] = cpu->cd.ppc.gpr[dst];
}


/*  srd, srad, sradi, and cntlzd, with all counts:  */
static void test_shift_doubleword(void)
{
	static const uint64_t values[] = { 0x8123456789abcdefULL, MIN64,
	    0x7edcba9876543210ULL, ~0ULL, 1, 0, 0xffffffff00000000ULL,
	    0x80000000ULL };
	int v, sh, k, failed;

	/*  Examples, so that not everything depends on the reference:  */
	run_integer(0x7c000436 | (RA << 21) | (RD << 16) | (RB << 11),
	    0x8123456789abcdefULL, 8, 0, PPC_MSR_SF);
	check_integer(0x008123456789abcdULL, 0, 0);
	run_integer(0x7c000634 | (RA << 21) | (RD << 16) | (RB << 11),
	    0x8123456789abcdefULL, 8, 0, PPC_MSR_SF);
	check_integer(0xff8123456789abcdULL, XER_CA, 0);

	for (v = 0; v < 8; v++)
	    for (sh = 0, failed = unit_n_failed; sh < 128; sh++)
		for (k = (v ^ sh) & 1; k < 8; k += 2) {
			uint64_t s = values[v], srd = 0, srad = 0;
			uint64_t msr = k & 1 ? PPC_MSR_SF : 0;
			uint32_t xer = k & 2 ? XER_SO | XER_CA : XER_OV;
			uint32_t new_xer = xer & ~XER_CA;
			uint32_t regs = (RA << 21) | (RB << 11) | (k >> 2);
			int i, dst = k == 5 ? RA : k == 6 ? RB : RD;

			/*  Bit by bit:  */
			for (i = 0; i < 64; i++) {
				if (i + sh < 64) {
					srd |= (s >> (i + sh) & 1) << i;
					srad |= (s >> (i + sh) & 1) << i;
				} else
					srad |= (s >> 63) << i;
				if (i < sh && s >> 63 && s >> i & 1)
					new_xer |= XER_CA;
			}

			/*  The other bits of rB are ignored:  */
			run_integer(0x7c000436 | regs | (dst << 16), s,
			    sh | 0xffffffffffffff80ULL, xer, msr);
			result_from(dst);
			check_integer(srd, xer, k >> 2);
			run_integer(0x7c000634 | regs | (dst << 16), s,
			    sh | 0x5a5a5a00, xer, msr);
			result_from(dst);
			check_integer(srad, new_xer, k >> 2);

			if (sh < 64) {
				run_integer(0x7c000674 | (RA << 21) |
				    (dst << 16) | ((sh & 31) << 11) |
				    (sh >> 5 << 1) | (k >> 2), s, 0, xer, msr);
				result_from(dst);
				check_integer(srad, new_xer, k >> 2);
			}

			/*  cntlzd of a number with this many zeroes:  */
			s = sh < 64 ? (values[v] | MIN64) >> sh : 0;
			run_integer(0x7c000074 | (RA << 21) | (dst << 16) |
			    (k >> 2), s, 0, xer, msr);
			result_from(dst);
			check_integer(sh < 64 ? sh : 64, xer, k >> 2);

			if (unit_n_failed != failed) {
				printf("    ^ %s: srd, srad, sradi, or cntlzd, "
				    "0x%" PRIx64 ", %i\n", cpu->name,
				    values[v], sh);
				sh = k = 128;
			}
		}
}


/*  rldic, rldcl, and rldcr, with all shift amounts and masks:  */
static void test_rotate_doubleword_2(void)
{
	static const char *names[] = { "rldic", "rldcl", "rldcr" };
	static const int bits[] = { 2 << 2, 8 << 1, 9 << 1 };
	int op, sh, m, failed;

	/*  Examples: rldic rD,rA,8,16; rldcl rD,rA,rB,56  */
	run_integer(0x78000008 | (RA << 21) | (RD << 16) | (8 << 11) |
	    (16 << 6), 0x8123456789abcdefULL, 0, 0, PPC_MSR_SF);
	check_integer(0x00006789abcdef00ULL, 0, 0);
	run_integer(0x78000010 | (RA << 21) | (RD << 16) | (RB << 11) |
	    (24 << 6) | 0x20, 0x8123456789abcdefULL, 16, 0, PPC_MSR_SF);
	check_integer(0x23, 0, 0);

	for (op = 0; op < 3; op++)
	    for (sh = 0, failed = unit_n_failed; sh < 64; sh++)
		for (m = sh % 5; m < 64; m += 5) {
			uint64_t s = rotate_values[(sh ^ m) & 3];
			int rc = m & 1;
			uint32_t iword = (30U << 26) | (RA << 21) | (RD << 16) |
			    ((m & 31) << 6) | (m & 32) | bits[op] | rc;

			if (op == 0)
				iword |= ((sh & 31) << 11) | (sh >> 5 << 1);
			else
				iword |= RB << 11;

			run_integer(iword, s, sh | 0xffffffffffffffc0ULL,
			    XER_SO, PPC_MSR_SF);
			check_integer(rotate_and_mask(s, 64, sh,
			    op == 2 ? 0 : m,
			    op == 0 ? 63 - sh : op == 1 ? 63 : m, 0), XER_SO,
			    rc);

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s 0x%" PRIx64 ", %i, %i\n",
				    cpu->name, names[op], s, sh, m);
				sh = m = 64;
			}
		}
}


/*
 *  mulld, mulhd, mulhdu, divd, and divdu, in both modes. OV is that of the 64-bit
 *  result. The expected results are from a separate program.
 */
static const struct {
	uint64_t	a, b, mulld, mulhd, mulhdu;
	int		mulld_ov;
	uint64_t	divd, divdu;
} int64_tests[] = {
	{ 0x3ULL, 0x5ULL, 0xfULL, 0x0ULL,
	    0x0ULL, 0, 0x0ULL, 0x0ULL },
	{ 0xfffffffffffffff9ULL, 0x5ULL, 0xffffffffffffffddULL, 0xffffffffffffffffULL,
	    0x4ULL, 0, 0xffffffffffffffffULL, 0x3333333333333331ULL },
	{ 0x7fffffffffffffffULL, 0x2ULL, 0xfffffffffffffffeULL, 0x0ULL,
	    0x0ULL, 1, 0x3fffffffffffffffULL, 0x3fffffffffffffffULL },
	{ 0x7fffffffffffffffULL, 0x7fffffffffffffffULL, 0x1ULL, 0x3fffffffffffffffULL,
	    0x3fffffffffffffffULL, 1, 0x1ULL, 0x1ULL },
	{ 0x8000000000000000ULL, 0x1ULL, 0x8000000000000000ULL, 0xffffffffffffffffULL,
	    0x0ULL, 0, 0x8000000000000000ULL, 0x8000000000000000ULL },
	{ 0x8000000000000000ULL, 0x2ULL, 0x0ULL, 0xffffffffffffffffULL,
	    0x1ULL, 1, 0xc000000000000000ULL, 0x4000000000000000ULL },
	{ 0x8000000000000000ULL, 0x8000000000000000ULL, 0x0ULL, 0x4000000000000000ULL,
	    0x4000000000000000ULL, 1, 0x1ULL, 0x1ULL },
	{ 0xffffffffffffffffULL, 0xffffffffffffffffULL, 0x1ULL, 0x0ULL,
	    0xfffffffffffffffeULL, 0, 0x1ULL, 0x1ULL },
	{ 0x100000000ULL, 0x100000000ULL, 0x0ULL, 0x1ULL,
	    0x1ULL, 1, 0x1ULL, 0x1ULL },
	{ 0x100000000ULL, 0x80000000ULL, 0x8000000000000000ULL, 0x0ULL,
	    0x0ULL, 1, 0x2ULL, 0x2ULL },
	{ 0x100000000ULL, 0x7fffffffULL, 0x7fffffff00000000ULL, 0x0ULL,
	    0x0ULL, 0, 0x2ULL, 0x2ULL },
	{ 0xffffffff00000000ULL, 0x80000000ULL, 0x8000000000000000ULL, 0xffffffffffffffffULL,
	    0x7fffffffULL, 0, 0xfffffffffffffffeULL, 0x1fffffffeULL },
	{ 0xffffffff00000000ULL, 0x80000001ULL, 0x7fffffff00000000ULL, 0xffffffffffffffffULL,
	    0x80000000ULL, 1, 0xffffffffffffffffULL, 0x1fffffffaULL },
	{ 0x123456789abcdef0ULL, 0xfedcba9876543210ULL, 0x236d88fe5618cf00ULL, 0xffeb49923cc09532ULL,
	    0x121fa00ad77d7422ULL, 1, 0xfffffffffffffff1ULL, 0x0ULL },
	{ 0x0ULL, 0x123456789abcdefULL, 0x0ULL, 0x0ULL,
	    0x0ULL, 0, 0x0ULL, 0x0ULL },
	{ 0x8000000000000001ULL, 0xffffffffffffffffULL, 0x7fffffffffffffffULL, 0x0ULL,
	    0x8000000000000000ULL, 0, 0x7fffffffffffffffULL, 0x0ULL },
	{ 0xffffffff80000000ULL, 0xffffffffffffffffULL, 0x80000000ULL, 0x0ULL,
	    0xffffffff7fffffffULL, 0, 0x80000000ULL, 0x0ULL },
	{ 0x123456789abcdefULL, 0x12345ULL, 0x6666666666652e6bULL, 0x14bULL,
	    0x14bULL, 1, 0x100005b0020ULL, 0x100005b0020ULL },
	{ 0x5ULL, 0x123456789ULL, 0x5b05b05adULL, 0x0ULL,
	    0x0ULL, 0, 0x0ULL, 0x0ULL },
};

static void test_doubleword_op(const char *name, int xo, uint64_t a, uint64_t b,
	uint64_t result, int ov)
{
	int k, failed = unit_n_failed;

	/*  ov is -1 if there is no OE bit:  */
	for (k = 0; k < 48; k++) {
		int rc = k & 1, oe = k >> 1 & 1, dst = RA + k / 16;
		uint64_t msr = k & 4 ? PPC_MSR_SF : 0;
		uint32_t xer = k & 8 ? XER_SO | XER_CA : XER_OV | 0x7f;
		uint32_t new_xer = xer;

		if (oe && ov < 0)
			continue;
		if (oe)
			new_xer = (xer & ~XER_OV) | (ov ? XER_OV | XER_SO : 0);

		run_integer((31U << 26) | (dst << 21) | (RA << 16) |
		    (RB << 11) | (oe << 10) | (xo << 1) | rc, a, b, xer, msr);
		result_from(dst);
		check_integer(result, new_xer, rc);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s 0x%" PRIx64 ", 0x%" PRIx64 "\n", cpu->name,
		    name, a, b);
}

static void test_doubleword_arithmetic(void)
{
	static const uint64_t undefined[][2] = { { MIN64, ~0ULL }, { MIN64, 0 },
	    { ~0ULL, 0 }, { 0, 0 }, { 5, 0 } };
	size_t i;
	int k;

	for (i = 0; i < sizeof(int64_tests) / sizeof(int64_tests[0]); i++) {
		uint64_t a = int64_tests[i].a, b = int64_tests[i].b;

		test_doubleword_op("mulld", 233, a, b, int64_tests[i].mulld,
		    int64_tests[i].mulld_ov);
		test_doubleword_op("mulhd", 73, a, b, int64_tests[i].mulhd, -1);
		test_doubleword_op("mulhdu", 9, a, b, int64_tests[i].mulhdu,
		    -1);
		test_doubleword_op("divd", 489, a, b, int64_tests[i].divd, 0);
		test_doubleword_op("divdu", 457, a, b, int64_tests[i].divdu, 0);
	}
	test_doubleword_op("divdu", 457, MIN64, ~0ULL, 0, 0);

	/*  The result and CR0 are undefined, but not OV and SO, and there is no
	    exception:  */
	for (i = 0; i < sizeof(undefined) / sizeof(undefined[0]); i++)
		for (k = 0; k < 8; k++) {
			int divdu = k >> 1 & 1, oe = k >> 2;

			if (divdu && undefined[i][1] != 0)
				continue;
			run_integer((31U << 26) | (RD << 21) | (RA << 16) |
			    (RB << 11) | (oe << 10) |
			    ((divdu ? 457 : 489) << 1) | (k & 1),
			    undefined[i][0], undefined[i][1], XER_CA,
			    PPC_MSR_SF);
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(cpu->cd.ppc.spr[SPR_XER], XER_CA |
			    (oe ? XER_OV | XER_SO : 0));
			CHECK_EQ(cpu->cd.ppc.cr & 0x0fffffff, 0x05555555);
		}
}


/*
 *  601: POWER arithmetic. compare_mq is 1 if CR0 is that of MQ. (601 manual,
 *  chapter 10.) The expected results are from a separate program.
 */
static const struct {
	const char	*name;
	int		xo;
	uint32_t	a, b, old_mq, result, mq;
	int		ov;
	int		compare_mq;
} power_tests[] = {
	{ "abs", 360, 0x0, 0x5, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "nabs", 488, 0x0, 0x5, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "abs", 360, 0x1, 0x5, 0x89abcdef,
	    0x1, 0x89abcdef, 0, 0 },
	{ "nabs", 488, 0x1, 0x5, 0x89abcdef,
	    0xffffffff, 0x89abcdef, 0, 0 },
	{ "abs", 360, 0x7fffffff, 0x5, 0x89abcdef,
	    0x7fffffff, 0x89abcdef, 0, 0 },
	{ "nabs", 488, 0x7fffffff, 0x5, 0x89abcdef,
	    0x80000001, 0x89abcdef, 0, 0 },
	{ "abs", 360, 0x80000000, 0x5, 0x89abcdef,
	    0x80000000, 0x89abcdef, 1, 0 },
	{ "nabs", 488, 0x80000000, 0x5, 0x89abcdef,
	    0x80000000, 0x89abcdef, 0, 0 },
	{ "abs", 360, 0x80000001, 0x5, 0x89abcdef,
	    0x7fffffff, 0x89abcdef, 0, 0 },
	{ "nabs", 488, 0x80000001, 0x5, 0x89abcdef,
	    0x80000001, 0x89abcdef, 0, 0 },
	{ "abs", 360, 0xffffffff, 0x5, 0x89abcdef,
	    0x1, 0x89abcdef, 0, 0 },
	{ "nabs", 488, 0xffffffff, 0x5, 0x89abcdef,
	    0xffffffff, 0x89abcdef, 0, 0 },
	{ "abs", 360, 0x12345678, 0x5, 0x89abcdef,
	    0x12345678, 0x89abcdef, 0, 0 },
	{ "nabs", 488, 0x12345678, 0x5, 0x89abcdef,
	    0xedcba988, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x0, 0x0, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x3, 0x5, 0x89abcdef,
	    0x2, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x5, 0x3, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0xffffffff, 0x5, 0x89abcdef,
	    0x6, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x5, 0xffffffff, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0xfffffffb, 0xfffffffd, 0x89abcdef,
	    0x2, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0xfffffffd, 0xfffffffb, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x80000000, 0x7fffffff, 0x89abcdef,
	    0xffffffff, 0x89abcdef, 1, 0 },
	{ "doz", 264, 0xffffffff, 0x7fffffff, 0x89abcdef,
	    0x80000000, 0x89abcdef, 1, 0 },
	{ "doz", 264, 0xfffffffe, 0x7ffffffd, 0x89abcdef,
	    0x7fffffff, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x7fffffff, 0x80000000, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x80000000, 0xffffffff, 0x89abcdef,
	    0x7fffffff, 0x89abcdef, 0, 0 },
	{ "doz", 264, 0x80000000, 0x0, 0x89abcdef,
	    0x80000000, 0x89abcdef, 1, 0 },
	{ "doz", 264, 0x80000000, 0x80000000, 0x89abcdef,
	    0x0, 0x89abcdef, 0, 0 },
	{ "mul", 107, 0x3, 0x5, 0x89abcdef,
	    0x0, 0xf, 0, 1 },
	{ "mul", 107, 0xfffffffd, 0x5, 0x89abcdef,
	    0xffffffff, 0xfffffff1, 0, 1 },
	{ "mul", 107, 0x0, 0xffffffff, 0x89abcdef,
	    0x0, 0x0, 0, 1 },
	{ "mul", 107, 0x7fffffff, 0x7fffffff, 0x89abcdef,
	    0x3fffffff, 0x1, 1, 1 },
	{ "mul", 107, 0x80000000, 0x80000000, 0x89abcdef,
	    0x40000000, 0x0, 1, 1 },
	{ "mul", 107, 0x80000000, 0xffffffff, 0x89abcdef,
	    0x0, 0x80000000, 1, 1 },
	{ "mul", 107, 0x10000, 0x8000, 0x89abcdef,
	    0x0, 0x80000000, 1, 1 },
	{ "mul", 107, 0x10000, 0x10000, 0x89abcdef,
	    0x1, 0x0, 1, 1 },
	{ "mul", 107, 0xffff0000, 0x8000, 0x89abcdef,
	    0xffffffff, 0x80000000, 0, 1 },
	{ "mul", 107, 0xffff0000, 0x8001, 0x89abcdef,
	    0xffffffff, 0x7fff0000, 1, 1 },
	{ "mul", 107, 0x12345678, 0xf89abcdf, 0x89abcdef,
	    0xff795e36, 0x8f477288, 1, 1 },
	{ "mul", 107, 0x10000, 0x7fff, 0x89abcdef,
	    0x0, 0x7fff0000, 0, 1 },
	{ "div", 331, 0x0, 0x5, 0x11,
	    0x3, 0x2, 0, 1 },
	{ "div", 331, 0xffffffff, 0x5, 0xffffffef,
	    0xfffffffd, 0xfffffffe, 0, 1 },
	{ "div", 331, 0x0, 0xfffffffb, 0x11,
	    0xfffffffd, 0x2, 0, 1 },
	{ "div", 331, 0xffffffff, 0xfffffffb, 0xffffffef,
	    0x3, 0xfffffffe, 0, 1 },
	{ "div", 331, 0x0, 0x5, 0xf,
	    0x3, 0x0, 0, 1 },
	{ "div", 331, 0xffffffff, 0x5, 0xfffffff1,
	    0xfffffffd, 0x0, 0, 1 },
	{ "div", 331, 0xffffffff, 0x5, 0xfffffffd,
	    0x0, 0xfffffffd, 0, 1 },
	{ "div", 331, 0x0, 0xfffffffb, 0x3,
	    0x0, 0x3, 0, 1 },
	{ "div", 331, 0x1234567, 0x7fffffff, 0x89abcdef,
	    0x2468acf, 0xbf258be, 0, 1 },
	{ "div", 331, 0x3fffffff, 0x80000000, 0xffffffff,
	    0x80000001, 0x7fffffff, 0, 1 },
	{ "div", 331, 0x3fffffff, 0x80000000, 0xffffffff,
	    0x80000001, 0x7fffffff, 0, 1 },
	{ "div", 331, 0xfffffe0b, 0x3e8, 0xfffffc19,
	    0x80000000, 0xfffffc19, 0, 1 },
	{ "div", 331, 0x1f3, 0x3e8, 0xffffffff,
	    0x7fffffff, 0x3e7, 0, 1 },
	{ "div", 331, 0xffffffff, 0x1, 0x80000000,
	    0x80000000, 0x0, 0, 1 },
	{ "div", 331, 0x0, 0xffffffff, 0x7fffffff,
	    0x80000001, 0x0, 0, 1 },
	{ "div", 331, 0x1, 0x3, 0x0,
	    0x55555555, 0x1, 0, 1 },
	{ "div", 331, 0xfffffffe, 0x7, 0xffffffff,
	    0xdb6db6dc, 0xfffffffb, 0, 1 },
	{ "div", 331, 0xffffffff, 0xffffffff, 0x80000000,
	    0x80000000, 0x0, 1, 1 },
	{ "divs", 363, 0x11, 0x5, 0x89abcdef,
	    0x3, 0x2, 0, 1 },
	{ "divs", 363, 0xffffffef, 0x5, 0x89abcdef,
	    0xfffffffd, 0xfffffffe, 0, 1 },
	{ "divs", 363, 0x11, 0xfffffffb, 0x89abcdef,
	    0xfffffffd, 0x2, 0, 1 },
	{ "divs", 363, 0xffffffef, 0xfffffffb, 0x89abcdef,
	    0x3, 0xfffffffe, 0, 1 },
	{ "divs", 363, 0xf, 0x5, 0x89abcdef,
	    0x3, 0x0, 0, 1 },
	{ "divs", 363, 0xfffffff1, 0x5, 0x89abcdef,
	    0xfffffffd, 0x0, 0, 1 },
	{ "divs", 363, 0xfffffffd, 0x5, 0x89abcdef,
	    0x0, 0xfffffffd, 0, 1 },
	{ "divs", 363, 0x3, 0xfffffffb, 0x89abcdef,
	    0x0, 0x3, 0, 1 },
	{ "divs", 363, 0x0, 0x7, 0x89abcdef,
	    0x0, 0x0, 0, 1 },
	{ "divs", 363, 0x80000000, 0x1, 0x89abcdef,
	    0x80000000, 0x0, 0, 1 },
	{ "divs", 363, 0x80000000, 0x3, 0x89abcdef,
	    0xd5555556, 0xfffffffe, 0, 1 },
	{ "divs", 363, 0x80000000, 0x80000000, 0x89abcdef,
	    0x1, 0x0, 0, 1 },
	{ "divs", 363, 0x7fffffff, 0xffffffff, 0x89abcdef,
	    0x80000001, 0x0, 0, 1 },
	{ "divs", 363, 0x80000001, 0xffffffff, 0x89abcdef,
	    0x7fffffff, 0x0, 0, 1 },
	{ "divs", 363, 0x5, 0x80000000, 0x89abcdef,
	    0x0, 0x5, 0, 1 },
	{ "divs", 363, 0x80000000, 0xffffffff, 0x89abcdef,
	    0x80000000, 0x0, 1, 1 },
};

static void test_power_arithmetic(void)
{
	/*  dividend (high half), divisor, MQ:  */
	static const uint32_t overflows[][3] = {
	    { 0, 0, 5 }, { 5, 0, 0 }, { 0x80000000, 0, 0 },
	    { 0x80000000, 0xffffffff, 0 }, { 0x80000000, 1, 0 },
	    { 1, 1, 0 }, { 0, 1, 0x80000000 }, { 0x7fffffff, 1, 0xffffffff } };
	size_t i;
	int k;

	for (i = 0; i < sizeof(power_tests) / sizeof(power_tests[0]); i++) {
		int failed = unit_n_failed;

		for (k = 0; k < 24; k++) {
			int rc = k & 1, oe = k >> 1 & 1, dst = RA + k / 8;
			uint32_t xer = k & 4 ? XER_SO | XER_CA : XER_OV;
			uint32_t new_xer = xer;

			if (oe)
				new_xer = (xer & ~XER_OV) |
				    (power_tests[i].ov ? XER_OV | XER_SO : 0);
			cpu->cd.ppc.spr[SPR_MQ] = power_tests[i].old_mq;
			run_integer((31U << 26) | (dst << 21) | (RA << 16) |
			    (RB << 11) | (oe << 10) | (power_tests[i].xo << 1) |
			    rc, power_tests[i].a, power_tests[i].b, xer, 0);

			CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[dst],
			    power_tests[i].result);
			CHECK_EQ(cpu->cd.ppc.spr[SPR_MQ], power_tests[i].mq);
			result_from(dst);
			if (power_tests[i].compare_mq)
				cpu->cd.ppc.gpr[RD] = power_tests[i].mq;
			check_integer(power_tests[i].compare_mq ?
			    power_tests[i].mq : power_tests[i].result, new_xer,
			    rc);
		}

		if (unit_n_failed != failed)
			printf("    ^ %s: %s 0x%x, 0x%x (mq 0x%x)\n", cpu->name,
			    power_tests[i].name, (int) power_tests[i].a,
			    (int) power_tests[i].b, (int) power_tests[i].old_mq);
	}

	/*  dozi has neither OE nor Rc:  */
	for (i = 0; i < sizeof(power_tests) / sizeof(power_tests[0]); i++) {
		uint32_t b = power_tests[i].b;

		if (power_tests[i].xo != 264 || b != (uint32_t)(int16_t) b)
			continue;
		run_integer((9U << 26) | (RD << 21) | (RA << 16) | (b & 0xffff),
		    power_tests[i].a, 0, XER_OV, 0);
		check_integer(power_tests[i].result, XER_OV, 0);
	}

	/*  The other quotients which don't fit: only OV and SO are defined.  */
	for (i = 0; i < sizeof(overflows) / sizeof(overflows[0]); i++)
		for (k = 0; k < 8; k++) {
			int divs = k & 1, oe = k >> 2;

			if (divs && overflows[i][1] != 0)
				continue;
			cpu->cd.ppc.spr[SPR_MQ] = overflows[i][2];
			run_integer((31U << 26) | (RD << 21) | (RA << 16) |
			    (RB << 11) | (oe << 10) |
			    ((divs ? 363 : 331) << 1) | (k >> 1 & 1),
			    overflows[i][0], overflows[i][1], XER_CA, 0);
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], XER_CA |
			    (oe ? XER_OV | XER_SO : 0));
			CHECK_EQ(cpu->cd.ppc.cr & 0x0fffffff, 0x05555555);
		}

	/*  clcs: 64 for all valid values, which are 12 to 15 (page 10-24):  */
	for (i = 12; i < 16; i++) {
		cpu->cd.ppc.gpr[i] = i;
		run_integer(0x7c000426 | (RD << 21) | (i << 16), 0, 0, XER_CA,
		    0);
		check_integer(64, XER_CA, 0);
	}
}


/*
 *  601: the shifts with MQ, as they are described in chapter 10 of its manual (and
 *  for sllq, in table 3-9). The immediate forms have the count in the instruction.
 */
enum { SH_ZERO, SH_MQ, SH_SIGN, SH_LONG };

static const struct {
	const char	*name;
	int		xo;
	int		right;
	int		fill;		/*  which bits are shifted in  */
	int		count_bits;	/*  bits of rB which are used  */
	int		immediate;
} mq_shifts[] = {
	{ "sle",   153, 0, SH_ZERO, 5, 0 },
	{ "sleq",  217, 0, SH_MQ,   5, 0 },
	{ "sliq",  184, 0, SH_ZERO, 5, 1 },
	{ "slliq", 248, 0, SH_MQ,   5, 1 },
	{ "slq",   152, 0, SH_ZERO, 6, 0 },
	{ "sllq",  216, 0, SH_LONG, 6, 0 },
	{ "sre",   665, 1, SH_ZERO, 5, 0 },
	{ "sreq",  729, 1, SH_MQ,   5, 0 },
	{ "sriq",  696, 1, SH_ZERO, 5, 1 },
	{ "srliq", 760, 1, SH_MQ,   5, 1 },
	{ "srq",   664, 1, SH_ZERO, 6, 0 },
	{ "srlq",  728, 1, SH_LONG, 6, 0 },
	{ "srea",  921, 1, SH_SIGN, 5, 0 },
	{ "sraiq", 952, 1, SH_SIGN, 5, 1 },
	{ "sraq",  920, 1, SH_SIGN, 6, 0 },
};

static void run_mq_shift(int op, uint32_t s, int count, uint32_t mq, int rc,
	int dst, uint32_t xer)
{
	cpu->cd.ppc.spr[SPR_MQ] = mq;
	run_integer((31U << 26) | (RA << 21) | (dst << 16) |
	    ((mq_shifts[op].immediate ? count : RB) << 11) |
	    (mq_shifts[op].xo << 1) | rc, s, count | 0xffffffc0, xer, 0);
}

static void test_mq_shifts(void)
{
	static const uint32_t values[] = { 0x81234567, 0x7edcba98, 0xffffffff,
	    0x80000000, 1, 0 };
	int op, sh, k, failed;

	/*  Examples:  */
	run_mq_shift(1, 0x12345678, 8, 0xaabbccdd, 0, RD, 0);	/*  sleq  */
	check_integer(0x345678dd, 0, 0);
	CHECK_EQ(cpu->cd.ppc.spr[SPR_MQ], 0x34567812);
	run_mq_shift(9, 0x12345678, 8, 0xaabbccdd, 0, RD, 0);	/*  srliq  */
	check_integer(0xaa123456, 0, 0);
	CHECK_EQ(cpu->cd.ppc.spr[SPR_MQ], 0x78123456);
	run_mq_shift(12, 0x92345678, 8, 0xaabbccdd, 0, RD, 0);	/*  srea  */
	check_integer(0xff923456, XER_CA, 0);
	CHECK_EQ(cpu->cd.ppc.spr[SPR_MQ], 0x78923456);

	for (op = 0; op < 15; op++)
	    for (sh = 0, failed = unit_n_failed; sh < 64; sh++)
		for (k = sh % 5; k < 36; k += 5) {
			uint32_t s = values[k / 6], mq = 0x5a69c3f0;
			uint32_t xer = k & 1 ? XER_SO : XER_OV | XER_CA;
			uint32_t result = 0, rotated = 0, new_xer = xer;
			int i, rc = k >> 1 & 1, dst = RA + k % 3;
			int n = sh & 31, bits = mq_shifts[op].count_bits;
			int count = sh & ((1 << bits) - 1);
			int fill = mq_shifts[op].fill;

			if (mq_shifts[op].immediate && sh >= 32)
				continue;
			if (fill == SH_SIGN)
				new_xer &= ~XER_CA;

			/*  Bit by bit, where bit 0 is the lowest one here:  */
			for (i = 0; i < 32; i++) {
				int from = mq_shifts[op].right ? i + n : i - n;
				int valid = from >= 0 && from < 32, bit;

				bit = s >> (from & 31) & 1;
				rotated |= (uint32_t) bit << i;

				if (fill == SH_SIGN && s >> 31 &&
				    (!valid || count >= 32) && bit)
					new_xer |= XER_CA;

				if (fill == SH_LONG && count >= 32)
					bit = valid ? mq >> i & 1 : 0;
				else if (!valid || count >= 32)
					bit = fill == SH_ZERO ? 0 :
					    fill == SH_SIGN ? s >> 31 :
					    mq >> i & 1;
				result |= (uint32_t) bit << i;
			}

			run_mq_shift(op, s, sh, mq, rc, dst, xer);
			result_from(dst);
			check_integer(result, new_xer, rc);
			CHECK_EQ(cpu->cd.ppc.spr[SPR_MQ], fill == SH_LONG ? mq :
			    rotated);

			if (unit_n_failed != failed) {
				printf("    ^ %s: %s 0x%x, %i\n", cpu->name,
				    mq_shifts[op].name, (int) s, sh);
				sh = k = 64;
			}
		}
}


/*
 *  601: what these shifts are made for, which is to shift two words. The first
 *  instruction leaves the bits for the second one in MQ.
 */
static void test_mq_long_shifts(void)
{
	const uint64_t value = 0x8123456789abcdefULL;
	int sh, failed = unit_n_failed;

	for (sh = 0; sh < 64; sh++) {
		int i;

		for (i = 0; i < 3; i++) {
			static const uint32_t ops[3][2] = {
			    /*  slq r7,r5,r3; sllq r6,r4,r3  */
			    { 0x7ca71930, 0x7c8619b0 },
			    /*  srq r6,r4,r3; srlq r7,r5,r3  */
			    { 0x7c861d30, 0x7ca71db0 },
			    /*  sraq r6,r4,r3; srlq r7,r5,r3. This is only for
				counts below 32, since srlq shifts zeroes in.  */
			    { 0x7c861f30, 0x7ca71db0 } };
			uint64_t result = i == 0 ? value << sh : value >> sh;

			if (i == 2 && sh >= 32)
				continue;
			if (i == 2 && sh > 0)
				result |= ~0ULL << (64 - sh);

			put(CODE, ops[i][0]);
			put(CODE + 4, ops[i][1]);
			put(CODE + 8, B_SELF);
			cpu->cd.ppc.gpr[3] = sh;
			cpu->cd.ppc.gpr[4] = value >> 32;
			cpu->cd.ppc.gpr[5] = (uint32_t) value;
			run(CODE, 0);
			CHECK_EQ(cpu->pc, CODE + 8);
			CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[6], result >> 32);
			CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[7],
			    (uint32_t) result);

			if (unit_n_failed != failed) {
				printf("    ^ %s: long shift %i, %i\n",
				    cpu->name, i, sh);
				return;
			}
		}
	}
}


/*  601: maskg, maskir, rrib, and rlmi (table 3-8, and chapter 10)  */
static void test_masks(void)
{
	const uint32_t old = (uint32_t) OLD_RD;
	int i, m, failed = unit_n_failed;

	/*  A mask of all ones, but only of one bit if both are equal:  */
	run_integer(0x7c00003a | (RA << 21) | (RD << 16) | (RB << 11), 8, 7, 0,
	    0);
	check_integer(0xffffffff, 0, 0);
	run_integer(0x7c00003a | (RA << 21) | (RD << 16) | (RB << 11), 8, 8, 0,
	    0);
	check_integer(0x00800000, 0, 0);

	for (i = 0; i < 1024; i++) {
		int mb = i & 31, me = i >> 5, rc = (mb ^ me) & 1;
		uint32_t regs = (RA << 21) | (RB << 11) | rc;
		uint32_t s = i & 1 ? 0x81234567 : 0x7edcba98;
		int dst = RA + i % 3;

		run_integer(0x7c00003a | regs | (dst << 16), mb | 0xffffffe0,
		    me | 0x5a5a5a40, XER_SO, 0);
		result_from(dst);
		check_integer(rotate_and_mask(0xffffffff, 32, 0, mb, me, 0),
		    XER_SO, rc);

		run_integer(0x7c000432 | regs | (RD << 16), mb & 1 ? s : ~s,
		    me | 0xffffffe0, XER_SO, 0);
		check_integer((old & ~(0x80000000U >> me)) |
		    ((mb & 1 ? s : ~s) & 0x80000000U) >> me, XER_SO, rc);

		for (m = i % 13; m < 32; m += 13) {
			run_integer((22U << 26) | regs | (RD << 16) | (mb << 6)
			    | (me << 1), s, m | 0xffffffe0, XER_SO, 0);
			check_integer(rotate_and_mask(s, 32, m, mb, me, old),
			    XER_SO, rc);
		}

		if (unit_n_failed != failed) {
			printf("    ^ %s: maskg, rrib, or rlmi, %i, %i\n",
			    cpu->name, mb, me);
			return;
		}
	}

	for (i = 0; i < 2; i++) {
		run_integer(0x7c00043a | (RA << 21) | (RD << 16) | (RB << 11) |
		    i, 0x12345678, 0xff00f00f, XER_CA, 0);
		check_integer((old & ~0xff00f00f) | 0x12005008, XER_CA, i);
	}
	if (unit_n_failed != failed)
		printf("    ^ %s: maskir\n", cpu->name);
}


/*
 *  601: lscbx is lswx, but it ends after the byte in XER[16-23]. The registers
 *  after that, and the rest of the last one, are undefined. rA and rB aren't
 *  loaded. (601 manual, page 10-106.)
 */
static void test_lscbx(void)
{
	const uint32_t byte = 0xa7, high = XER_SO | XER_CA | (byte << 8);
	int n, match, first, i, failed = unit_n_failed;

	for (n = 0; n < 128; n += 1 + n / 12)
	    for (match = 0; match < 140; match += 1 + match / 5)
		for (first = 1; first < 32; first += 15) {
			int rc = (n ^ match) & 1, loaded = match < n ? match + 1
			    : n;
			uint32_t cr = 0x05555555, xer = high | n;

			for (i = 0; i < 160; i += 4)
				put(DATA + i, 0x01020304 * (i / 4 % 41 + 1));
			/*  At DATA + 1 + match, and another one after it:  */
			for (i = 0; i < 2; i++) {
				unsigned char b = byte;

				cpu->memory_rw(cpu, cpu->mem, DATA + 1 + match +
				    3 * i, &b, 1, MEM_WRITE,
				    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
			}

			for (i = 0; i < 32; i++)
				cpu->cd.ppc.gpr[i] = 0x55000000 + i;
			run_integer(0x7c00022a | (first << 21) | (RA << 16) |
			    (RB << 11) | rc, DATA + 0x101, -0x100, xer, 0);

			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER],
			    high | loaded);
			if (rc)
				cr |= (match < n ? 0x30000000 : 0x10000000);
			if (n > 0 || !rc)
				CHECK_EQ(cpu->cd.ppc.cr, cr);

			for (i = 0; i < 128; i++) {
				int r = (first + i / 4) & 31;
				unsigned char b;

				if (r == RA || r == RB) {
					CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[r],
					    r == RA ? DATA + 0x101 :
					    (uint32_t) -0x100);
				} else if (i < loaded) {
					cpu->memory_rw(cpu, cpu->mem,
					    DATA + 1 + i, &b, 1, MEM_READ,
					    CACHE_NONE | NO_EXCEPTIONS |
					    PHYSICAL);
					CHECK_EQ(cpu->cd.ppc.gpr[r] >>
					    (24 - 8 * (i & 3)) & 0xff, b);
				} else if (i / 4 >= (n + 3) / 4 && r != RD)
					CHECK_EQ(cpu->cd.ppc.gpr[r],
					    0x55000000U + r);
			}

			if (unit_n_failed != failed) {
				printf("    ^ %s: lscbx%s r%i, %i bytes, match "
				    "%i\n", cpu->name, rc ? "." : "", first, n,
				    match);
				return;
			}
		}

	/*  If the field of rA is 0, then the address is rB, and r0 is loaded:  */
	put(DATA, 0x01020304);
	put(DATA + 4, 0x05060708);
	cpu->cd.ppc.gpr[0] = 0x100;
	run_integer(0x7fe02a2a, 0, DATA, 0xff08, 0);	/*  lscbx r31,0,r5  */
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[31], 0x01020304);
	CHECK_EQ((uint32_t) cpu->cd.ppc.gpr[0], 0x05060708);
	CHECK_EQ((uint32_t) cpu->cd.ppc.spr[SPR_XER], 0xff08);
	if (unit_n_failed != failed)
		printf("    ^ %s: lscbx r31,0,r5\n", cpu->name);
}


/*  Checks that the disassembly of iword contains text:  */
static void test_disassemble(uint32_t iword, const char *text)
{
	unsigned char instr[4];
	char buf[200];
	FILE *f = tmpfile();
	size_t n;
	int old_stdout = dup(1);

	if (f == NULL || old_stdout < 0) {
		CHECK(!"can't redirect stdout");
		return;
	}

	memory_writemax64(cpu, instr, 4, iword);
	fflush(stdout);
	dup2(fileno(f), 1);
	cpu->cpu_family->disassemble_instr(cpu, instr, 0, CODE);
	fflush(stdout);
	dup2(old_stdout, 1);
	close(old_stdout);

	rewind(f);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);

	CHECK(strstr(buf, text) != NULL);
	if (strstr(buf, text) == NULL)
		printf("    ^ \"%s\" isn't in: %s\n", text, buf);
}


static void test_all_disassemble(void)
{
	/*  The highest bit is set in all of these:  */
	test_disassemble(0x80c40008, ": 80c40008");
	test_disassemble(0x80c40008, "lwz\tr6,8(r4)");
	test_disassemble(0xe8c40010, "ld\tr6,16(r4)");
	test_disassemble(0xe8c40011, "ldu\tr6,16(r4)");
	test_disassemble(0xe8c4fff6, "lwa\tr6,-12(r4)");
	test_disassemble(0xf8c4fff8, "std\tr6,-8(r4)");
	test_disassemble(0xf8c4fff9, "stdu\tr6,-8(r4)");
}


int main(void)
{
	static const char *cpus[] = { "PPC601", "PPC750", "PPC970" };
	static const uint32_t versions[] = { 0x0001, 0x0008, 0x0039 };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		if (!ppc_new_cpu(cpus[i]))
			break;

		test_pvr(versions[i]);
		test_all_fcmp();
		test_all_mtfsf();
		test_all_frsp();
		test_arithmetic();
		test_fp_moves();
		test_fpscr_moves();
		if (!(cpu->cd.ppc.cpu_type.flags & PPC_601)) {
			test_fsel();
			test_estimate();
		}
		test_single_loadstore();
		test_fp_update();
		test_condition_register();
		test_compare();
		test_all_shifts();
		test_rotate_word();
		if (!cpu->is_32bit) {
			test_rotate_doubleword();
			test_rotate_doubleword_2();
			test_shift_doubleword();
			test_doubleword_arithmetic();
			test_fp64();
		}
		if (cpu->cd.ppc.cpu_type.flags & PPC_601) {
			test_power_arithmetic();
			test_mq_shifts();
			test_mq_long_shifts();
			test_masks();
			test_lscbx();
		}
		test_all_carry();
		test_all_overflow();
		test_overflow_word();
		test_multiply();
		test_divide_word();
		test_divide_undefined();
		test_all_loadstore();
		test_load_multiple();
		test_mcrxr();
		test_string_indexed();
		if (cpu->is_32bit)
			test_segment_register();
		test_all_disassemble();

		/*  Memory at the end of the 32-bit address space:  */
		dev_ram_init(cpu->machine, 0xffff0000, 0x10000, DEV_RAM_RAM, 0,
		    NULL);
		test_branches(0);
		if (!cpu->is_32bit) {
			test_branches(PPC_MSR_SF);
			test_32bit_addresses();
		}
	}

	return unit_result();
}
