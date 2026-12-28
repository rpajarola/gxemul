/*
 *  Unit test of the SFU1 (floating point) precise exceptions of the M88K
 *  (src/cpus/cpu_m88k_instr.c): the exception registers, and r0 as the
 *  destination, which the MC88100 doesn't allow, but the MC88110 does. And of
 *  fcmp and fcmpu, and of the floating point control registers.
 *
 *  The page and section numbers are those of the MC88100 RISC Microprocessor
 *  User's Manual (2nd edition, 1990) and, where noted, of the MC88110 Second
 *  Generation RISC Microprocessor User's Manual (1991).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000

#define	BR_SELF		0xc0000000

/*  Bits 15 to 5 of an instruction: the opcode, and the sizes of S1, S2, and D
    (0 = single, 1 = double precision)  */
#define	OP(op,t1,t2,td)	(((op) << 11) | ((t1) << 9) | ((t2) << 7) | ((td) << 5))
#define	FMUL		0x00
#define	FCVT		0x01
#define	FLT		0x04
#define	FADD		0x05
#define	FSUB		0x06
#define	FCMP		0x07
#define	INT		0x09
#define	NINT		0x0a
#define	TRNC		0x0b
#define	FDIV		0x0e
#define	HAS_S1(op)	((op) != FCVT && (op) != FLT && (op) != INT && \
			    (op) != NINT && (op) != TRNC)

#define	RA		2		/*  source 1, or r2:r3  */
#define	RB		4		/*  source 2, or r4:r5  */

#define	PSR		M88K_PSR_IND
#define	SFD1		M88K_PSR_SFD1
#define	SFU1		M88K_EXCEPTION_SFU1_PRECISE

#define	FPECR		0
#define	FPSR		62
#define	FPCR		63

extern struct settings *global_settings;

static struct cpu *cpu;

struct test {
	const char	*name;
	uint32_t	op;
	uint32_t	a[2], b[2];
	uint32_t	fpcr;

	/*  FPHS1, FPLS1, FPHS2, FPLS2 (6.8.1.4 to 6.8.1.7). An operand which
	    the instruction doesn't have isn't checked.  */
	uint32_t	operands[4];

	/*  The bit of FPECR for a destination other than r0, or 0 if there is
	    no exception then:  */
	uint32_t	cause;
};

/*  1.5, 3.0, 0.1, and -2.5:  */
#define	S_1_5		{ 0x3fc00000, 0x11111111 }
#define	S_3		{ 0x40400000, 0x22222222 }
#define	S_0_1		{ 0x3dcccccd, 0x11111111 }
#define	S_M2_5		{ 0xc0200000, 0x22222222 }
#define	D_1_5		{ 0x3ff80000, 0 }
#define	D_0_1		{ 0x3fb99999, 0x9999999a }

static const struct test tests[] = {
	{ "fadd.sss", OP(FADD,0,0,0), S_1_5, S_3, 0,
	    { 0x07f80000, 0, 0x78080000, 0 }, 0 },
	{ "fadd.ddd", OP(FADD,1,1,1), D_1_5, D_0_1, 0,
	    { 0x3ff80000, 0, 0x3fb99999, 0x9999999a }, 0 },
	{ "fadd.dsd", OP(FADD,0,1,1), S_0_1, D_0_1, 0,
	    { 0x07b99999, 0xa0000000, 0x3fb99999, 0x9999999a }, 0 },
	{ "fsub.sss", OP(FSUB,0,0,0), S_0_1, S_M2_5, 0,
	    { 0x07b99999, 0xa0000000, 0xf8040000, 0 }, 0 },
	{ "fsub.sds", OP(FSUB,1,0,0), D_0_1, S_M2_5, 0,
	    { 0x3fb99999, 0x9999999a, 0xf8040000, 0 }, 0 },
	{ "fmul.sss", OP(FMUL,0,0,0), S_1_5, S_3, 0,
	    { 0x07f80000, 0, 0x78080000, 0 }, 0 },
	{ "fmul.dss", OP(FMUL,0,0,1), S_1_5, S_3, 0,
	    { 0x07f80000, 0, 0x78080000, 0 }, 0 },
	{ "fmul.ddd", OP(FMUL,1,1,1), D_1_5, D_0_1, 0,
	    { 0x3ff80000, 0, 0x3fb99999, 0x9999999a }, 0 },
	{ "fdiv.sss", OP(FDIV,0,0,0), S_1_5, S_3, 0,
	    { 0x07f80000, 0, 0x78080000, 0 }, 0 },
	{ "fdiv.ddd", OP(FDIV,1,1,1), D_1_5, D_0_1, 0,
	    { 0x3ff80000, 0, 0x3fb99999, 0x9999999a }, 0 },
	{ "fcmp.sss", OP(FCMP,0,0,0), S_1_5, S_3, 0,
	    { 0x07f80000, 0, 0x78080000, 0 }, 0 },
	{ "fcmp.sdd", OP(FCMP,1,1,0), D_1_5, D_0_1, 0,
	    { 0x3ff80000, 0, 0x3fb99999, 0x9999999a }, 0 },

	/*  The source of flt is an integer, which is in FPLS2:  */
	{ "flt.ss", OP(FLT,0,0,0), { 0, 0 }, { -5u, 0x22222222 }, 0,
	    { 0, 0, 0, -5u }, 0 },
	{ "flt.ds", OP(FLT,0,0,1), { 0, 0 }, { 0x12345678, 0x22222222 }, 0,
	    { 0, 0, 0, 0x12345678 }, 0 },

	{ "int.ss", OP(INT,0,0,0), { 0, 0 }, S_M2_5, 0,
	    { 0, 0, 0xf8040000, 0 }, 0 },
	{ "int.sd", OP(INT,0,1,0), { 0, 0 }, D_1_5, 0,
	    { 0, 0, 0x3ff80000, 0 }, 0 },
	{ "nint.ss", OP(NINT,0,0,0), { 0, 0 }, S_0_1, 0,
	    { 0, 0, 0x07b99999, 0xa0000000 }, 0 },
	{ "nint.sd", OP(NINT,0,1,0), { 0, 0 }, D_0_1, 0,
	    { 0, 0, 0x3fb99999, 0x9999999a }, 0 },
	{ "trnc.ss", OP(TRNC,0,0,0), { 0, 0 }, S_M2_5, 0,
	    { 0, 0, 0xf8040000, 0 }, 0 },
	{ "trnc.sd", OP(TRNC,0,1,0), { 0, 0 }, D_0_1, 0,
	    { 0, 0, 0x3fb99999, 0x9999999a }, 0 },
};

/*  Exceptions which are enabled in FPCR:  */
static const struct test tests_88100[] = {
	{ "fdiv.sss by 0", OP(FDIV,0,0,0), S_1_5, { 0, 0 }, 0x1f,
	    { 0x07f80000, 0, 0, 0 }, 0x08 },
	{ "fsub.sss inf-inf", OP(FSUB,0,0,0), { 0x7f800000, 0x11111111 },
	    { 0x7f800000, 0x22222222 }, 0x1f,
	    { 0x7ff00000, 0, 0x7ff00000, 0 }, 0x10 },
	{ "fcmp.sdd NaN", OP(FCMP,1,1,0), D_1_5, { 0x7ff80000, 0 }, 0x1f,
	    { 0x3ff80000, 0, 0x7ff80000, 0 }, 0x10 },
	{ "trnc.ss overflow", OP(TRNC,0,0,0), { 0, 0 }, { 0x7f000000, 0 }, 0x1f,
	    { 0, 0, 0x7fe00000, 0 }, 0x80 },

	/*  Not an instruction of the MC88100 (table 3-4 and 3-10):  */
	{ "fcvt.sd", OP(FCVT,0,1,0), { 0, 0 }, D_0_1, 0,
	    { 0, 0, 0x3fb99999, 0x9999999a }, M88K_FPECR_FUNIMP },
	{ "fcvt.ds", OP(FCVT,0,0,1), { 0, 0 }, S_0_1, 0,
	    { 0, 0, 0x07b99999, 0xa0000000 }, M88K_FPECR_FUNIMP },

	/*  Reserved sizes; the upper bit of each isn't in FPPT (6.8.1.8):  */
	{ "fadd size 2", OP(FADD,2,2,2), S_1_5, S_3, 0,
	    { 0x07f80000, 0, 0x78080000, 0 }, M88K_FPECR_FUNIMP },
	{ "fadd size 3", OP(FADD,3,3,3), D_1_5, D_0_1, 0,
	    { 0x3ff80000, 0, 0x3fb99999, 0x9999999a }, M88K_FPECR_FUNIMP },
	{ "fmul d size 2", OP(FMUL,0,1,2), S_1_5, D_0_1, 0,
	    { 0x07f80000, 0, 0x3fb99999, 0x9999999a }, M88K_FPECR_FUNIMP },
};

/*  Only on the MC88110:  */
static const struct test tests_88110[] = {
	{ "fcvt.sd", OP(FCVT,0,1,0), { 0, 0 }, D_0_1, 0, { 0 }, 0 },
	{ "fcvt.ds", OP(FCVT,0,0,1), { 0, 0 }, S_0_1, 0, { 0 }, 0 },
};

#define	N(tests)	(sizeof(tests) / sizeof(tests[0]))


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  Runs the instruction with destination register d.  */
static void run(const struct test *t, int d, uint32_t psr)
{
	uint32_t *r = cpu->cd.m88k.r, *cr = cpu->cd.m88k.cr;
	uint32_t *fcr = cpu->cd.m88k.fcr;
	int i;

	for (i = 0; i < N_M88K_REGS; i++)
		r[i] = 0x01010101 * (uint32_t) i;
	r[RA] = t->a[0];
	r[RA + 1] = t->a[1];
	r[RB] = t->b[0];
	r[RB + 1] = t->b[1];

	cr[M88K_CR_PSR] = psr;
	cr[M88K_CR_VBR] = VBR;
	cr[M88K_CR_SXIP] = cr[M88K_CR_SNIP] = cr[M88K_CR_SFIP] = 0;
	memset(fcr, 0, 9 * sizeof(fcr[0]));
	fcr[FPSR] = 0;
	fcr[FPCR] = t->fpcr;

	put(CODE, (0x21u << 26) | ((uint32_t) d << 21) |
	    ((HAS_S1(t->op >> 11) ? RA : 0) << 16) | t->op | RB);
	put(CODE + 4, BR_SELF);
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = CODE;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
}


static void check_exception(uint32_t psr)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * SFU1);
	CHECK_EQ(cr[M88K_CR_EPSR], psr);
	CHECK(cr[M88K_CR_PSR] & M88K_PSR_SFD1);
	CHECK_EQ(cr[M88K_CR_SXIP] & ~3, CODE);
	if (cpu->cd.m88k.cpu_type.type == 88100) {
		CHECK_EQ(cr[M88K_CR_SNIP] & ~3, CODE + 4);
		CHECK_EQ(cr[M88K_CR_SFIP] & ~3, CODE + 8);
	}
}


/*  The general registers, and the zero register after r31 (see cpu_m88k.h),
    except for registers which are at most rd and rd+1:  */
static void check_registers(const struct test *t, int d, int n)
{
	uint32_t *r = cpu->cd.m88k.r;
	int i;

	for (i = 0; i < N_M88K_REGS; i++) {
		uint32_t old = 0x01010101 * (uint32_t) i;
		if (i == RA || i == RA + 1)
			old = t->a[i - RA];
		if (i == RB || i == RB + 1)
			old = t->b[i - RB];
		if (i == 0 || i < d || i >= d + n)
			CHECK_EQ(r[i], old);
	}
	CHECK_EQ(r[N_M88K_REGS], 0);
}


/*  The exception registers of the MC88100:  */
static void check_fp_registers(const struct test *t, int d, uint32_t cause)
{
	uint32_t *fcr = cpu->cd.m88k.fcr;
	int op = t->op >> 11;

	CHECK_EQ(fcr[FPECR], cause);
	if (HAS_S1(op)) {
		CHECK_EQ(fcr[1], t->operands[0]);
		CHECK_EQ(fcr[2], t->operands[1]);
	}
	if (op != FLT)
		CHECK_EQ(fcr[3], t->operands[2]);
	CHECK_EQ(fcr[4], t->operands[3]);
	CHECK_EQ(fcr[5], (t->op & ~OP(0,2,2,2)) | (uint32_t) d);  /*  6.8.1.8  */
}


static void run_test(const struct test *t)
{
	uint32_t *r = cpu->cd.m88k.r, *fcr = cpu->cd.m88k.fcr;
	uint32_t result;
	int is_88100 = cpu->cd.m88k.cpu_type.type == 88100;
	int failed = unit_n_failed;
	int n = ((t->op >> 5) & 3) + 1;		/*  registers written  */

	run(t, 0, PSR);
	if (is_88100) {
		/*  Table 3-4 and 6.8.4.3. No result, and no flags:  */
		check_exception(PSR);
		check_registers(t, 0, 0);
		CHECK_EQ(fcr[FPSR], 0);

		/*  If FUNIMP is set, the other bits of FPECR are undefined
		    (6.8.1.1); the emulator doesn't set them.  */
		check_fp_registers(t, 0, M88K_FPECR_FUNIMP);
	} else {
		/*  No such exception (MC88110 manual, table 4-5, 7.5.4.1). r0
		    isn't modified, but r1 is by a double precision result.  */
		CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.m88k.cr[M88K_CR_PSR], PSR);
		check_registers(t, 0, n);
		CHECK_EQ(fcr[FPECR], 0);
		if (n == 2) {
			result = r[1];
			run(t, 6, PSR);
			CHECK_EQ(r[7], result);
		}
	}

	/*  Any other destination is allowed:  */
	run(t, 6, PSR);
	if (t->cause != 0) {
		check_exception(PSR);
		check_registers(t, 6, 0);
		check_fp_registers(t, 6, t->cause);
	} else {
		CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
		check_registers(t, 6, n);
		CHECK(r[6] != 0x06060606);
	}

	/*  If SFU1 is disabled, r0 makes no difference (6.8.4.1):  */
	run(t, 0, PSR | SFD1);
	check_exception(PSR | SFD1);
	check_registers(t, 0, 0);

	if (unit_n_failed != failed)
		printf("    ^ %s on the %s\n", t->name, cpu->name);
}


/*
 *  On the MC88110, a double precision operand in an odd-numbered register pair
 *  causes a floating point unimplemented exception. (MC88110 manual, 2.3.2,
 *  table 4-5, and 7.5.4.1.) It has none of the registers fcr1 to fcr61 (table
 *  2-2).
 *
 *  The MC88100 has no such exception.
 */
static void test_register_pairs(void)
{
	static const struct {
		const char	*name;
		uint32_t	op;
		int		d, s1, s2;
		int		odd;
	} pairs[] = {
		{ "fadd.ddd", OP(FADD,1,1,1), 6, 2, 4, 0 },
		{ "fadd.ddd odd d", OP(FADD,1,1,1), 7, 2, 4, 1 },
		{ "fadd.ddd odd s1", OP(FADD,1,1,1), 6, 3, 4, 1 },
		{ "fadd.ddd odd s2", OP(FADD,1,1,1), 6, 2, 5, 1 },
		{ "fadd.sss odd", OP(FADD,0,0,0), 7, 3, 5, 0 },
		{ "fsub.dss odd d", OP(FSUB,0,0,1), 7, 2, 4, 1 },
		{ "fsub.dss odd s1", OP(FSUB,0,0,1), 6, 3, 4, 0 },
		{ "fmul.sds odd s1", OP(FMUL,1,0,0), 6, 3, 4, 1 },
		{ "fmul.sds odd d", OP(FMUL,1,0,0), 7, 2, 5, 0 },
		{ "fdiv.ssd odd s2", OP(FDIV,0,1,0), 6, 2, 5, 1 },

		/*  The results of these, and the source of flt, are single
		    registers:  */
		{ "fcmp.sdd odd d", OP(FCMP,1,1,0), 7, 2, 4, 0 },
		{ "fcmp.sdd odd s1", OP(FCMP,1,1,0), 6, 3, 4, 1 },
		{ "int.sd odd d", OP(INT,0,1,0), 7, 0, 4, 0 },
		{ "int.sd odd s2", OP(INT,0,1,0), 6, 0, 5, 1 },
		{ "nint.sd odd s2", OP(NINT,0,1,0), 6, 0, 5, 1 },
		{ "trnc.sd odd s2", OP(TRNC,0,1,0), 6, 0, 5, 1 },
		{ "flt.ds odd s2", OP(FLT,0,0,1), 6, 0, 5, 0 },
		{ "flt.ds odd d", OP(FLT,0,0,1), 7, 0, 4, 1 },
	};
	uint32_t *r = cpu->cd.m88k.r, *fcr = cpu->cd.m88k.fcr;
	int is_88110 = cpu->cd.m88k.cpu_type.type == 88110;
	size_t i;
	int j;

	for (i = 0; i < N(pairs); i++) {
		int failed = unit_n_failed;

		/*  Any operands will do; these are normalized numbers.  */
		for (j = 0; j < N_M88K_REGS; j++)
			r[j] = j == 0 ? 0 : 0x3f800000 + (uint32_t) j;
		for (j = 1; j < 9; j++)
			fcr[j] = 0x100 + j;
		fcr[FPECR] = 0;
		fcr[FPCR] = 0;
		cpu->cd.m88k.cr[M88K_CR_PSR] = PSR;
		cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;

		put(CODE, (0x21u << 26) | ((uint32_t) pairs[i].d << 21) |
		    (pairs[i].s1 << 16) | pairs[i].op | pairs[i].s2);
		put(CODE + 4, BR_SELF);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		cpu->pc = CODE;
		cpu->delay_slot = 0;
		cpu->run_instr(cpu);

		if (is_88110 && pairs[i].odd) {
			check_exception(PSR);
			CHECK_EQ(fcr[FPECR], M88K_FPECR_FUNIMP);
			for (j = 1; j < N_M88K_REGS; j++)
				CHECK_EQ(r[j], 0x3f800000 + (uint32_t) j);
		} else {
			CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
			CHECK_EQ(fcr[FPECR], 0);
		}
		for (j = 1; j < 9; j++)
			CHECK_EQ(fcr[j], 0x100 + (uint32_t) j);

		if (unit_n_failed != failed)
			printf("    ^ %s on the %s\n", pairs[i].name, cpu->name);
	}
}


/*  Converts a normalized number, or a NaN, which stays signaling, or quiet.  */
static void to_double(uint32_t w, uint32_t *pair)
{
	uint32_t exponent = (w >> 23) & 0xff;

	exponent = exponent == 0xff ? 0x7ff : exponent - 127 + 1023;
	pair[0] = (w & 0x80000000) | (exponent << 20) | ((w >> 3) & 0xfffff);
	pair[1] = w << 29;
}


/*
 *  The result of fcmp and fcmpu, and what a NaN does. In the emulator, an invalid
 *  operation only causes an exception if that is enabled in FPCR.
 *
 *  The MC88110 has bits 17 to 12, which the MC88100 doesn't have (MC88110 manual,
 *  pages 10-24 and 10-27; MC88100 manual, page 3-51). fcmpu is an instruction of the
 *  MC88110 only. It is an fcmp for which a quiet NaN isn't an invalid operation (page
 *  10-26).
 */
static void test_compare(void)
{
	/*  Bits of the result:  */
	enum { UN = 1, LEG = 2, EQ = 4, NE = 8, GT = 0x10, LE = 0x20, LT = 0x40,
	    GE = 0x80, OU = 0x100, IB = 0x200, IN = 0x400, OB = 0x800,
	    UE = 0x1000, LG = 0x2000, UG = 0x4000, ULE = 0x8000, UL = 0x10000,
	    UGE = 0x20000 };
	static const uint32_t qnan = 0x7fc00000, snan = 0x7f800001;
	static const struct {
		uint32_t	a, b;
		uint32_t	res, high;	/*  bits 11 to 0, and 17 to 12  */
	} compares[] = {
		/*  1.5 and 1.5, 1.5 and 3, 3 and 1.5, 1.5 and -1.5:  */
		{ 0x3fc00000, 0x3fc00000, LEG | EQ | LE | GE | IB | OB,
		    UE | ULE | UGE },
		{ 0x3fc00000, 0x40400000, LEG | NE | LE | LT | IB | IN,
		    LG | ULE | UL },
		{ 0x40400000, 0x3fc00000, LEG | NE | GT | GE | OU | OB,
		    LG | UG | UGE },
		{ 0x3fc00000, 0xbfc00000, LEG | NE | GT | GE, LG | UG | UGE },
		{ qnan, 0x3fc00000, UN | NE, 0 },
		{ 0x3fc00000, qnan, UN | NE, 0 },
		{ snan, 0x3fc00000, UN | NE, 0 },
		{ 0x3fc00000, snan, UN | NE, 0 },
		{ snan, qnan, UN | NE, 0 },
		{ qnan, 0xbfc00000, UN | NE, 0 },
	};
	uint32_t *r = cpu->cd.m88k.r, *fcr = cpu->cd.m88k.fcr;
	int is_88110 = cpu->cd.m88k.cpu_type.type == 88110;
	int unordered, enabled;
	uint32_t type;
	size_t i;

	for (i = 0; i < N(compares); i++)
	    for (type = 0; type < 4; type++)
		for (unordered = 0; unordered <= is_88110; unordered++)
		    for (enabled = 0; enabled <= 0x10; enabled += 0x10) {
			uint32_t a = compares[i].a, b = compares[i].b;
			uint32_t res = compares[i].res | compares[i].high;
			int nan = compares[i].res & UN;
			int invalid = nan && (!unordered || a == snan || b == snan);
			int failed = unit_n_failed;

			if (!is_88110)
				res = compares[i].res;
			else if (nan)
				res |= UE | UG | ULE | UL | UGE |
				    (b & 0x80000000 ? 0 : OU | OB);

			memset(r, 0, N_M88K_REGS * sizeof(r[0]));
			r[RA] = a;
			r[RB] = b;
			r[6] = 0x12345678;

			if (type & 1)
				to_double(a, &r[RA]);
			if (type & 2)
				to_double(b, &r[RB]);

			cpu->cd.m88k.cr[M88K_CR_PSR] = PSR;
			cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;
			fcr[FPECR] = fcr[FPSR] = 0;
			fcr[FPCR] = enabled;
			put(CODE, (0x21u << 26) | (6u << 21) | (RA << 16) |
			    OP(FCMP, type & 1, type >> 1, unordered) | RB);
			put(CODE + 4, BR_SELF);
			cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
			cpu->pc = CODE;
			cpu->delay_slot = 0;
			cpu->run_instr(cpu);

			CHECK_EQ(fcr[FPSR], invalid ? 0x10 : 0);
			if (invalid && enabled) {
				check_exception(PSR);
				CHECK_EQ(fcr[FPECR], 0x10);
				CHECK_EQ(r[6], 0x12345678);
			} else {
				CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
				CHECK_EQ(r[6], res);
			}

			if (unit_n_failed != failed)
				printf("    ^ fcmp%s of 0x%08x and 0x%08x, types "
				    "%i, FPCR 0x%x, on the %s\n", unordered ? "u" :
				    "", (unsigned) a, (unsigned) b, (int) type,
				    enabled, cpu->name);
		    }
}


/*
 *  fldcr, fstcr, and fxcr, which may have r0 as the destination (table 3-4).
 *
 *  MC88100: fcr1 to fcr8 are read-only, and writing the unimplemented fcr9 to fcr61
 *  does nothing; they are read as zero (pages 3-59 and 3-61).
 *
 *  MC88110: fcr1 to fcr61 are unimplemented. Using them is a floating point
 *  unimplemented exception in supervisor mode (MC88110 manual, 7.5.4.1, and pages
 *  10-34, 10-39, and 10-42).
 *
 *  In user mode, there is a privilege violation for all but FPSR and FPCR.
 */
static void test_control_register(int fcr, uint32_t psr, int d)
{
	const uint32_t iwords[] = {
		0x80004800 | ((uint32_t) d << 21),		/*  fldcr  */
		0x80008800 | (RA << 16) | RA,			/*  fstcr  */
		0x8000c800 | ((uint32_t) d << 21) | (RA << 16) | RA, /*  fxcr  */
	};
	const uint32_t old_fcr = fcr >= 9 && fcr <= 61 ? 0 : 0x15;
	const uint32_t old_rd = d == 0 ? 0 : 0x12345678;
	uint32_t *r = cpu->cd.m88k.r;
	uint32_t cause = 0;
	size_t i;

	if (fcr < 62 && !(psr & M88K_PSR_MODE))
		cause = 0x20;					/*  FPRV  */
	else if (fcr >= 1 && fcr < 62 && cpu->cd.m88k.cpu_type.type == 88110)
		cause = M88K_FPECR_FUNIMP;

	for (i = 0; i < N(iwords); i++) {
		uint32_t expected_fcr = old_fcr;
		int failed = unit_n_failed;

		if (i > 0 && (fcr < 1 || fcr > 61))
			expected_fcr = 0x0a;
		if (cause != 0 && fcr == 0)
			expected_fcr = cause;

		cpu->cd.m88k.cr[M88K_CR_PSR] = psr;
		cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;
		cpu->cd.m88k.fcr[FPECR] = 0;
		cpu->cd.m88k.fcr[fcr] = old_fcr;
		r[RA] = 0x0a;
		r[d] = old_rd;
		put(CODE, iwords[i] | ((uint32_t) fcr << 5));
		put(CODE + 4, BR_SELF);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		cpu->pc = CODE;
		cpu->delay_slot = 0;
		cpu->run_instr(cpu);

		if (cause != 0) {
			check_exception(psr);
			CHECK_EQ(cpu->cd.m88k.fcr[FPECR], cause);
		} else
			CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.m88k.fcr[fcr], expected_fcr);
		CHECK_EQ(r[0], 0);
		CHECK_EQ(r[RA], 0x0a);
		CHECK_EQ(r[d], cause != 0 || i == 1 || d == 0 ? old_rd : old_fcr);

		if (unit_n_failed != failed)
			printf("    ^ %s of fcr%i, r%i, PSR 0x%08x, on the %s\n",
			    i == 0 ? "fldcr" : i == 1 ? "fstcr" : "fxcr", fcr, d,
			    (unsigned) psr, cpu->name);
	}
}


static void test_control_registers(void)
{
	static const int fcrs[] = { 0, 1, 2, 5, 6, 8, 9, 40, 61, FPSR, FPCR };
	size_t i;
	int d;

	for (i = 0; i < N(fcrs); i++)
		for (d = 0; d <= 6; d += 6) {
			test_control_register(fcrs[i], PSR, d);
			test_control_register(fcrs[i], PSR | M88K_PSR_MODE, d);
		}
}


static void test_cpu(const char *cpu_name)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);
	size_t i;

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return;
	}
	m->cpu_name = strdup(cpu_name);

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return;
	}
	cpu = m->cpus[0];

	for (i = 0; i < 512; i++)
		put(VBR + 8 * i, BR_SELF);

	for (i = 0; i < N(tests); i++)
		run_test(&tests[i]);
	if (cpu->cd.m88k.cpu_type.type == 88100)
		for (i = 0; i < N(tests_88100); i++)
			run_test(&tests_88100[i]);
	else
		for (i = 0; i < N(tests_88110); i++)
			run_test(&tests_88110[i]);

	test_register_pairs();
	test_compare();
	test_control_registers();
}


/*
 *  Only one machine can be set up in a process (without a configuration file),
 *  so each CPU is tested in a process of its own.
 */
static void test_cpu_in_child(const char *cpu_name)
{
	pid_t pid;
	int status = 0;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		test_cpu(cpu_name);
		exit(unit_result());
	}

	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	CHECK_EQ(WIFSIGNALED(status) ? WTERMSIG(status) : 0, 0);
	CHECK_EQ(WIFEXITED(status) ? WEXITSTATUS(status) : 0, 0);
}


int main(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	test_cpu_in_child("88100");
	test_cpu_in_child("88110");

	return unit_result();
}
