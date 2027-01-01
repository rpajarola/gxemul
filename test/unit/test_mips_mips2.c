/*
 *  Unit test of MIPS II and III instructions, and of reserved ones
 *  (src/cpus/cpu_mips_instr.c and cpu_mips_coproc.c):
 *
 *  o)  tgei, tgeiu, tlti, tltiu, teqi, and tnei.
 *  o)  Register traps, sync, movz, and movn, which not all CPUs have.
 *  o)  Branches likely.
 *  o)  Reserved and unimplemented SPECIAL and REGIMM instructions.
 *  o)  round, trunc, ceil, and floor, to .w and .l, and cvt.l.
 *  o)  Reserved and unimplemented COP1 instructions.
 *  o)  64-bit values in the register pair 31 and 0.
 *  o)  ldc1 and sdc1.
 *  o)  Paired-single, 64-bit fixed-point without FR, a nonzero ft field, and
 *      COP1X instructions.
 *  o)  Instructions that the R5900 and TX79 don't have.
 *  o)  Moves from a coprocessor to $0.
 *  o)  Rotates, and the Allegrex's own instructions.
 *  o)  ll, sc, lld, and scd, also with two CPUs.
 *  o)  mult and multu with rd, and the VR5432's multiply-accumulate.
 *  o)  64-bit instructions on 32-bit CPUs, and others that a CPU doesn't have.
 *  o)  pref, dins, dinsm, and dinsu.
 *  o)  mfc0, dmfc0, cfc0, mtc0, and dmtc0 in user mode, and the reads to $0.
 *  o)  Coprocessor 0 instructions which not all CPUs have, and those in user
 *      mode; ei, di, bc0f, and bc0t.
 *  o)  wait, with a code; rfe, eret, and deret.
 *  o)  cache and synci, and their exceptions.
 *  o)  Loads and stores of coprocessors 2 and 3, other undefined opcodes, and
 *      undefined SPECIAL2 functions; instructions of a coprocessor 3.
 *  o)  Undefined SPECIAL3 functions.
 *  o)  rdhwr and HWREna.
 *  o)  Instructions of a coprocessor 2.
 *  o)  Undefined MMI functions of the R5900 and TX79.
 *  o)  The VR5432's debug instructions.
 *  o)  lwc3 and lwu.
 *  o)  ext, dext, dextm, and dextu.
 *  o)  LLAddr, and TLB exceptions of an sc or scd that fails.
 *  o)  madd, maddu, and mul in SPECIAL2.
 *  o)  div and ddiv of the lowest number by -1.
 *
 *  Small programs are run on emulated CPUs. Each program, and the exception
 *  handler, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 *
 *  References: MIPS IV Instruction Set, rev 3.2 ("ISA"), and MIPS R4000
 *  Microprocessor User's Manual, 2nd ed. ("R4000").
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cop0.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "mips_cpu_types.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	KSEG0		0xffffffff80000000ULL
#define	CODE		(KSEG0 + 0x20000)

#define	NOP		0x00000000
#define	B_SELF		0x1000ffff	/*  b .  */
#define	B_3		0x10000003	/*  b .+16  */

#define	RS		4

#define	CU0		0x10000000	/*  in the Status register  */
#define	CU1		0x20000000
#define	CU2		0x40000000
#define	CU3		0x80000000

extern struct settings *global_settings;
extern bool emul_executing;
extern bool about_to_enter_single_step;

static struct cpu *cpu;


static uint64_t sign_extend(uint64_t x)
{
	return (int64_t) (int32_t) x;
}


/*  Registers of a 32-bit CPU have only 32 valid bits.  */
static uint64_t regval(uint64_t x)
{
	return cpu->is_32bit ? (uint32_t) x : x;
}


static void put(uint64_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr - KSEG0, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static void put_loop(uint64_t addr)
{
	put(addr, B_SELF);
	put(addr + 4, NOP);
}


/*  Returns true if the CPU is in the (two-instruction) loop at addr.  */
static int in_loop(uint64_t addr)
{
	return regval(cpu->pc) == regval(addr) ||
	    regval(cpu->pc) == regval(addr + 4);
}


static void run(uint64_t pc, uint32_t status)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;

	cop0[COP0_STATUS] = status;
	cop0[COP0_CAUSE] = 0;
	cop0[COP0_EPC] = 0;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->delay_slot = 0;
	cpu->running = true;

	/*  Errors stop the CPU, instead of ending this program:  */
	emul_executing = true;
	cpu->run_instr(cpu);
	emul_executing = false;
	about_to_enter_single_step = false;
}


/*
 *  Runs an instruction at addr, or in the delay slot of a branch there, and
 *  checks that it causes an exception, or none if exccode is -1. pc is another
 *  virtual address for addr, or addr itself.
 */
static void test_exception_at(const char *name, uint32_t iword, uint64_t addr,
	uint64_t pc, int bd, uint32_t status, int exccode)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t handler = KSEG0 +
	    (cpu->cd.mips.cpu_type.exc_model == EXC3K ? 0x80 : 0x180);
	int failed = unit_n_failed;

	put(addr, bd ? B_3 : iword);
	put(addr + 4, bd ? iword : NOP);
	put_loop(addr + 8);
	put_loop(addr + 16);
	run(pc, status);

	CHECK(cpu->running);
	if (exccode >= 0) {
		CHECK(in_loop(handler));
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_EXCCODE_MASK)
		    >> CAUSE_EXCCODE_SHIFT, exccode);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_BD) != 0, bd);
		CHECK_EQ(regval(cop0[COP0_EPC]), regval(pc));
	} else {
		CHECK(in_loop(pc + (bd ? 16 : 8)));
		CHECK_EQ(cop0[COP0_CAUSE] & (CAUSE_EXCCODE_MASK | CAUSE_BD), 0);
		CHECK_EQ(cop0[COP0_EPC], 0);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s (0x%08" PRIx32 "), rs = 0x%" PRIx64
		    ", delay slot: %i\n", cpu->cd.mips.cpu_type.name, name,
		    iword, cpu->cd.mips.gpr[RS], bd);
}


static void test_exception(const char *name, uint32_t iword, uint64_t addr,
	int bd, uint32_t status, int exccode)
{
	test_exception_at(name, iword, addr, addr, bd, status, exccode);
}


/*  Not in a delay slot, in one, and both at the end of a page.  */
static void test_exceptions(const char *name, uint32_t iword, int exccode)
{
	int bd;

	for (bd = 0; bd <= 1; bd++) {
		test_exception(name, iword, CODE + 0x100, bd, 0, exccode);
		test_exception(name, iword, CODE + 0xffc, bd, 0, exccode);
	}
}


/*  Returns true if the CPU is in the list, which has spaces around names.  */
static int cpu_in(const char *cpus)
{
	char name[32];

	snprintf(name, sizeof(name), " %s ", cpu->cd.mips.cpu_type.name);
	return strstr(cpus, name) != NULL;
}


/*  The immediate traps (ISA, table A-18, and table A-38 for the encoding):  */
#define	TGEI		8
#define	TGEIU		9
#define	TLTI		10
#define	TLTIU		11
#define	TEQI		12
#define	TNEI		14

static void test_immediate_traps(void)
{
	static const struct {
		const char	*name;
		int		rt;
	} instrs[] = {
		{ "tgei", TGEI }, { "tgeiu", TGEIU }, { "tlti", TLTI },
		{ "tltiu", TLTIU }, { "teqi", TEQI }, { "tnei", TNEI }
	};
	static const struct {
		uint64_t	rs;
		int		imm;
		int		only64;
		int		lt, ltu, eq;
	} values[] = {
		{ 5,  5, 0,  0, 0, 1 },
		{ 4,  5, 0,  1, 1, 0 },
		{ 6,  5, 0,  0, 0, 0 },
		{ 0,  0, 0,  0, 0, 1 },
		{ -1, 1, 0,  1, 0, 0 },
		{ 1, -1, 0,  0, 1, 0 },
		{ -1, -1, 0,  0, 0, 1 },
		{ -2, -1, 0,  1, 1, 0 },
		{ 0x7fffffff, 0x7fff, 0,  0, 0, 0 },
		{ 0x7fffffff, -0x8000, 0,  0, 1, 0 },
		{ 0xffffffff80000000ULL, -0x8000, 0,  1, 1, 0 },
		{ 0xffffffff80000000ULL, 0x7fff, 0,  1, 0, 0 },
		{ 0x100000005ULL, 5, 1,  0, 0, 0 },
		{ 0x8000000000000005ULL, 5, 1,  1, 0, 0 },
	};
	size_t i, j;

	for (i = 0; i < sizeof(instrs) / sizeof(instrs[0]); i++)
		for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
			int trap = 0;

			if (values[j].only64 && cpu->is_32bit)
				continue;

			switch (instrs[i].rt) {
			case TGEI:	trap = !values[j].lt; break;
			case TGEIU:	trap = !values[j].ltu; break;
			case TLTI:	trap = values[j].lt; break;
			case TLTIU:	trap = values[j].ltu; break;
			case TEQI:	trap = values[j].eq; break;
			case TNEI:	trap = !values[j].eq; break;
			}

			cpu->cd.mips.gpr[RS] = values[j].rs;
			test_exceptions(instrs[i].name, (1 << 26) |
			    (RS << 21) | (instrs[i].rt << 16) |
			    (values[j].imm & 0xffff),
			    cpu->cd.mips.cpu_type.isa_level < 2 ?
			    EXCEPTION_RI : trap ? EXCEPTION_TR : -1);
		}
}


/*
 *  Runs an instruction which the CPU has but the emulator doesn't implement,
 *  and checks that the emulation stops, instead of an exception for a reserved
 *  one.
 */
static void test_stop(const char *name, uint32_t iword, uint32_t status)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	int failed = unit_n_failed, exccode;

	put(CODE, iword);
	put_loop(CODE + 4);

	run(CODE, status);

	CHECK(!cpu->running);
	exccode = (cop0[COP0_CAUSE] & CAUSE_EXCCODE_MASK) >>
	    CAUSE_EXCCODE_SHIFT;
	CHECK(exccode != EXCEPTION_RI && exccode != EXCEPTION_FPE);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s (0x%08" PRIx32 ") should stop\n",
		    cpu->cd.mips.cpu_type.name, name, iword);
}


/*
 *  Instructions that were added after MIPS I (ISA, table A-41): the traps and
 *  sync in MIPS II, movz and movn in MIPS IV. Some CPUs have a few of them,
 *  though they are of a lower level.
 */
static void test_added_instructions(void)
{
	static const char *traps[8] = {
	    "tge", "tgeu", "tlt", "tltu", "teq", NULL, "tne", NULL };
	int level = cpu->cd.mips.cpu_type.isa_level;
	int has_movz = level >= 4 || cpu_in(" R5900 TX7901 Allegrex ");
	uint64_t *gpr = cpu->cd.mips.gpr;
	int i;

	/*  With two equal registers; tge, tgeu, and teq trap:  */
	for (i = 0; i < 8; i++)
		if (traps[i] != NULL)
			test_exceptions(traps[i], (RS << 21) | (RS << 16) |
			    0x30 | i, level < 2 ? EXCEPTION_RI :
			    i < 2 || i == 4 ? EXCEPTION_TR : -1);

	test_exceptions("sync", 0x0000000f,
	    level >= 2 || cpu_in(" TX3920 ") ? -1 : EXCEPTION_RI);

	/*  movz and movn, $5,rs,$0; and movn $0:  */
	gpr[RS] = 42;
	gpr[5] = 1;
	test_exceptions("movz", (RS << 21) | (5 << 11) | 0x0a,
	    has_movz ? -1 : EXCEPTION_RI);
	CHECK_EQ(regval(gpr[5]), has_movz ? 42 : 1);
	gpr[5] = 1;
	test_exceptions("movn", (RS << 21) | (5 << 11) | 0x0b,
	    has_movz ? -1 : EXCEPTION_RI);
	CHECK_EQ(regval(gpr[5]), 1);
	test_exceptions("movn", (RS << 21) | 0x0b,
	    has_movz ? -1 : EXCEPTION_RI);
}


/*
 *  The branches likely are MIPS II (ISA, tables A-41 and B-27), and on a TX39.
 *  Those here jump over the loop after the delay slot, to addr + 16.
 */
static void test_branch_likely(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
	} branches[] = {
		{ "beql",	0x50000003 },
		{ "bnel",	0x54000003 | (RS << 21) },
		{ "blezl",	0x58000003 },
		{ "bgtzl",	0x5c000003 | (RS << 21) },
		{ "bltzl",	0x04020003 | (5 << 21) },
		{ "bgezl",	0x04030003 },
		{ "bltzall",	0x04120003 | (5 << 21) },
		{ "bgezall",	0x04130003 },
		{ "bc1fl",	0x45020003 },
	};
	int has_likely = cpu->cd.mips.cpu_type.isa_level >= 2 ||
	    cpu_in(" TX3920 ");
	size_t i;

	for (i = 0; i < sizeof(branches) / sizeof(branches[0]); i++) {
		int failed = unit_n_failed;
		int is_cop1 = branches[i].iword >> 26 == 0x11;

		if (is_cop1 && cpu->cd.mips.cpu_type.flags & NOFPU)
			continue;

		cpu->cd.mips.gpr[RS] = 1;
		cpu->cd.mips.gpr[5] = sign_extend(0x80000000);
		if (is_cop1)
			cpu->cd.mips.coproc[1]->fcr[MIPS_FPU_FCSR] = 0;

		if (!has_likely) {
			test_exception(branches[i].name, branches[i].iword,
			    CODE, 0, CU1, EXCEPTION_RI);
			continue;
		}

		put(CODE, branches[i].iword);
		put(CODE + 4, NOP);
		put_loop(CODE + 8);
		put_loop(CODE + 16);
		run(CODE, CU1);
		CHECK(in_loop(CODE + 16));
		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->cd.mips.cpu_type.name,
			    branches[i].name);
	}
}


/*
 *  Instructions of the SPECIAL and REGIMM classes that the emulator doesn't
 *  implement: they are a Reserved Instruction exception (R4000, p. 139) except
 *  on the CPUs that have them. SPECIAL is 0..0x3f here, and REGIMM 0x40 + rt.
 *
 *  See the manuals listed at mips_has_instruction().
 */
#define	REGIMM(rt)	(0x40 + (rt))

static const struct {
	int		code;
	const char	*cpus;		/*  CPUs that have it  */
} unimplemented[] = {
	/*  movf, movt:  */
	{ 0x01, " R5000 R10000 VR5432 RM5200 RM7000 4Kc 4KEc 24KEc 5KE SB1 "
	    "SR7100 " },
	{ 0x0e, " TX3920 " },				/*  sdbbp  */
	{ 0x28, " R5900 TX7901 VR4121 VR4181 " },	/*  mfsa, macc  */
	{ 0x29, " R5900 TX7901 VR4121 VR4181 " },	/*  mtsa, dmacc  */
	{ 0x05, "" }, { 0x15, "" }, { 0x35, "" }, { 0x37, "" },
	{ 0x39, "" }, { 0x3d, "" },

	{ REGIMM(0x18), " R5900 TX7901 " },		/*  mtsab  */
	{ REGIMM(0x19), " R5900 TX7901 " },		/*  mtsah  */
	{ REGIMM(0x1c), " 24KEc " },			/*  bposge32  */
	{ REGIMM(0x04), "" }, { REGIMM(0x05), "" }, { REGIMM(0x06), "" },
	{ REGIMM(0x07), "" }, { REGIMM(0x0d), "" }, { REGIMM(0x0f), "" },
	{ REGIMM(0x14), "" }, { REGIMM(0x15), "" }, { REGIMM(0x16), "" },
	{ REGIMM(0x17), "" }, { REGIMM(0x1a), "" }, { REGIMM(0x1b), "" },
	{ REGIMM(0x1d), "" }, { REGIMM(0x1e), "" },
};


static void test_unimplemented(void)
{
	size_t i;
	int j;

	for (i = 0; i < sizeof(unimplemented) / sizeof(unimplemented[0]); i++) {
		int code = unimplemented[i].code;
		uint32_t mask = code < 0x40 ? 0x03ffffc0 : 0x03e0ffff;
		uint32_t iword = code < 0x40 ? (uint32_t) code :
		    (1U << 26) | ((code & 0x1f) << 16);
		char name[20];

		snprintf(name, sizeof(name), "%s 0x%02x",
		    code < 0x40 ? "special" : "regimm", code & 0x3f);

		/*  The other fields don't matter:  */
		for (j = 0; j < 2; j++, iword |= mask)
			if (cpu_in(unimplemented[i].cpus))
				test_stop(name, iword, 0);
			else
				test_exceptions(name, iword, EXCEPTION_RI);
	}
}


#define	FS		4
#define	FD		6
#define	OLD_WORD	0x12345678

#define	FMT_S		16
#define	FMT_D		17
#define	FMT_W		20

/*  FCSR bits:  */
#define	CAUSE_E		0x20000
#define	CAUSE_I		0x01000
#define	ENABLE_I	0x00080
#define	FLAG_I		0x00004

#define	F_CVT_W		0x24
#define	F_CVT_L		0x25

/*  The functions are 8 (.l) or 12 (.w) + the rounding mode (R4000, p. B-62,
    and Table 6-4).  */
static const char *fp_names[4] = { "round", "trunc", "ceil", "floor" };

#define	TWO31		2147483648.0
#define	TWO52		4503599627370496.0
#define	TWO63		9223372036854775808.0
#define	NO		INT64_MIN	/*  not representable in .l  */

static const struct {
	double		value;
	int64_t		result[4];	/*  round, trunc, ceil, floor  */
} fp_tests[] = {
	{ 0.0,			{ 0, 0, 0, 0 } },
	{ -0.0,			{ 0, 0, 0, 0 } },
	{ 5.0,			{ 5, 5, 5, 5 } },
	{ -5.0,			{ -5, -5, -5, -5 } },
	{ 0.25,			{ 0, 0, 1, 0 } },
	{ -0.25,		{ 0, 0, 0, -1 } },
	{ 1.25,			{ 1, 1, 2, 1 } },
	{ -1.25,		{ -1, -1, -1, -2 } },
	{ 1.75,			{ 2, 1, 2, 1 } },
	{ -1.75,		{ -2, -1, -1, -2 } },

	/*  Halfway, to the even one:  */
	{ 0.5,			{ 0, 0, 1, 0 } },
	{ -0.5,			{ 0, 0, 0, -1 } },
	{ 1.5,			{ 2, 1, 2, 1 } },
	{ -1.5,			{ -2, -1, -1, -2 } },
	{ 2.5,			{ 2, 2, 3, 2 } },
	{ -2.5,			{ -2, -2, -2, -3 } },
	{ 3.5,			{ 4, 3, 4, 3 } },
	{ -3.5,			{ -4, -3, -3, -4 } },

	/*  Near the limits of .w. The rounded value has to fit:  */
	{ TWO31 - 1,		{ 0x7fffffff, 0x7fffffff,
				  0x7fffffff, 0x7fffffff } },
	{ TWO31 - 0.75,		{ 0x7fffffff, 0x7fffffff,
				  0x80000000LL, 0x7fffffff } },
	{ TWO31 - 0.5,		{ 0x80000000LL, 0x7fffffff,
				  0x80000000LL, 0x7fffffff } },
	{ TWO31,		{ 0x80000000LL, 0x80000000LL,
				  0x80000000LL, 0x80000000LL } },
	{ -TWO31,		{ -0x80000000LL, -0x80000000LL,
				  -0x80000000LL, -0x80000000LL } },
	{ -TWO31 - 0.5,		{ -0x80000000LL, -0x80000000LL,
				  -0x80000000LL, -0x80000001LL } },
	{ -TWO31 - 1,		{ -0x80000001LL, -0x80000001LL,
				  -0x80000001LL, -0x80000001LL } },

	/*  Only for .l:  */
	{ TWO52 - 0.5,		{ 1LL << 52, (1LL << 52) - 1,
				  1LL << 52, (1LL << 52) - 1 } },
	{ -TWO52 + 1.5,		{ -(1LL << 52) + 2, -(1LL << 52) + 2,
				  -(1LL << 52) + 2, -(1LL << 52) + 1 } },
	{ TWO63 / 2,		{ 1LL << 62, 1LL << 62, 1LL << 62, 1LL << 62 } },
	{ -TWO63 / 2,		{ -(1LL << 62), -(1LL << 62),
				  -(1LL << 62), -(1LL << 62) } },

	/*  For neither:  */
	{ TWO63,		{ NO, NO, NO, NO } },
	{ -TWO63 * 2,		{ NO, NO, NO, NO } },
	{ INFINITY,		{ NO, NO, NO, NO } },
	{ -INFINITY,		{ NO, NO, NO, NO } },
	{ NAN,			{ NO, NO, NO, NO } },
};


/*
 *  Checks that a COP1 instruction is reserved: an unimplemented operation, or a
 *  Reserved Instruction exception on MIPS32/64 (and if ri is set). Without CU1,
 *  it is a Coprocessor Unusable exception.
 */
static void test_cop1_reserved(const char *name, uint32_t iword, int ri)
{
	struct mips_coproc *fpu = cpu->cd.mips.coproc[1];
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	int level = cpu->cd.mips.cpu_type.isa_level;
	int failed = unit_n_failed;
	uint64_t regs[32];
	int bd;

	ri |= level >= 32;
	memcpy(regs, fpu->reg, sizeof(regs));

	for (bd = 0; bd <= 1; bd++) {
		fpu->fcr[MIPS_FPU_FCSR] = 1;

		/*  (On MIPS I, an unimplemented operation is hardware interrupt
		    5, which isn't enabled here.)  */
		test_exception(name, iword, CODE, bd, CU1,
		    ri ? EXCEPTION_RI : level >= 2 ? EXCEPTION_FPE : -1);
		CHECK_EQ(fpu->fcr[MIPS_FPU_FCSR], ri ? 1 : CAUSE_E | 1);
		if (!ri && level < 2)
			CHECK_EQ(cop0[COP0_CAUSE] & 0x8000, 0x8000);

		test_exception(name, iword, CODE, bd, 0, EXCEPTION_CPU);
	}

	CHECK(memcmp(regs, fpu->reg, sizeof(regs)) == 0);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s (0x%08" PRIx32 ") is reserved\n",
		    cpu->cd.mips.cpu_type.name, name, iword);
}


/*
 *  Runs a conversion of the 64-bit value v in fs. expected is the result, if
 *  cause (in the FCSR) has no enabled exception and isn't "unimplemented
 *  operation"; otherwise, there is an exception, and fd isn't changed.
 */
static void test_convert(const char *name, int fmt, int func, uint64_t v,
	int fr, uint32_t fcsr, uint32_t cause, int64_t expected)
{
	struct mips_coproc *fpu = cpu->cd.mips.coproc[1];
	int mips1 = cpu->cd.mips.cpu_type.isa_level < 2;
	int to_l = func < 12 || func == F_CVT_L;
	int exception = cause & CAUSE_E || cause & (fcsr << 5);
	int failed = unit_n_failed;
	char s[80];

	fpu->reg[FS] = fr ? v : sign_extend(v);
	fpu->reg[FS + 1] = sign_extend(v >> 32);
	fpu->reg[FD] = fpu->reg[FD + 1] = OLD_WORD;
	fpu->fcr[MIPS_FPU_FCSR] = fcsr;

	snprintf(s, sizeof(s), "%s.%c.%c", name, to_l ? 'l' : 'w',
	    fmt == FMT_S ? 's' : fmt == FMT_D ? 'd' : 'w');

	/*  The FPU of a MIPS I CPU signals its exceptions with an interrupt
	    (hardware interrupt 5), which isn't enabled here.  */
	test_exception(s, (0x11U << 26) | (fmt << 21) | (FS << 11) |
	    (FD << 6) | func, CODE, 0, CU1 | (fr ? STATUS_FR : 0),
	    exception && !mips1 ? EXCEPTION_FPE : -1);

	if (mips1)
		CHECK_EQ(cpu->cd.mips.coproc[0]->reg[COP0_CAUSE],
		    exception ? 0x8000 : 0);

	CHECK_EQ(fpu->fcr[MIPS_FPU_FCSR], fcsr | cause |
	    (exception ? 0 : cause >> 10));
	if (exception) {
		CHECK_EQ(fpu->reg[FD], OLD_WORD);
		CHECK_EQ(fpu->reg[FD + 1], OLD_WORD);
	} else if (to_l && fr) {
		CHECK_EQ(fpu->reg[FD], (uint64_t) expected);
		CHECK_EQ(fpu->reg[FD + 1], OLD_WORD);
	} else {
		CHECK_EQ(fpu->reg[FD], sign_extend(expected));
		CHECK_EQ(fpu->reg[FD + 1], to_l ?
		    sign_extend((uint64_t) expected >> 32) : OLD_WORD);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s 0x%" PRIx64 ", fr = %i, old fcsr = 0x%x\n",
		    cpu->cd.mips.cpu_type.name, s, v, fr, (int) fcsr);
}


/*  Converts a double, and also a float if it has the same value.  */
static void test_convert_value(const char *name, int func, double value,
	int fr, uint32_t fcsr, uint32_t cause, int64_t expected)
{
	float f = value;
	uint64_t d_bits;
	uint32_t f_bits;

	memcpy(&d_bits, &value, sizeof(d_bits));
	memcpy(&f_bits, &f, sizeof(f_bits));
	test_convert(name, FMT_D, func, d_bits, fr, fcsr, cause, expected);
	if (f == value || isnan(value))
		test_convert(name, FMT_S, func, f_bits, fr, fcsr, cause,
		    expected);
}


/*  MIPS III, but not release 1 of MIPS32 (R4000, table B-1; MIPS32, vol. I, rev
    0.95, table A-12):  */
static int has_long(void)
{
	int level = cpu->cd.mips.cpu_type.isa_level;

	return level >= 3 &&
	    (level != 32 || cpu->cd.mips.cpu_type.isa_revision >= 2);
}


/*  Release 2 needs FR = 1 for them (MIPS32, vol. II-A, rev 3.02, p. 288).  */
static int is_release2(void)
{
	return cpu->cd.mips.cpu_type.isa_level >= 32 &&
	    cpu->cd.mips.cpu_type.isa_revision >= 2;
}


static uint32_t cop1(int fmt, int ft, int function)
{
	return (0x11U << 26) | (fmt << 21) | (ft << 16) | (FS << 11) |
	    (FD << 6) | function;
}


static void test_directed_converts(void)
{
	int level = cpu->cd.mips.cpu_type.isa_level;
	int func, fr, rm;
	size_t i;

	for (func = 8; func < 16; func++) {
		if (func < 12 ? !has_long() : level < 2)
			test_cop1_reserved(fp_names[func & 3],
			    cop1(FMT_D, 0, func), 0);

		/*  The source can't be fixed-point:  */
		test_cop1_reserved(fp_names[func & 3], cop1(FMT_W, 0, func), 0);
	}

	for (i = 0; i < sizeof(fp_tests) / sizeof(fp_tests[0]); i++)
	for (func = has_long() ? 8 : 12; func < 16 && level >= 2; func++)
	for (fr = func < 12 && is_release2(); fr <= (level >= 3 &&
	    (level != 32 || is_release2())); fr++)
	for (rm = 0; rm < 4; rm++) {
		const char *name = fp_names[func & 3];
		double value = fp_tests[i].value;
		int64_t result = fp_tests[i].result[func & 3];
		uint32_t inexact = result != value ? CAUSE_I : 0;

		/*
		 *  Values which don't fit are left to the operating system
		 *  (R4000, table 7-2):
		 */
		if (result == NO || (func >= 12 && result != (int32_t) result)) {
			test_convert_value(name, func, value, fr, rm,
			    CAUSE_E, 0);
			continue;
		}

		test_convert_value(name, func, value, fr, rm, inexact, result);
		test_convert_value(name, func, value, fr, rm | ENABLE_I,
		    inexact, result);
	}

	/*  In contrast, cvt.w uses the FCSR's rounding mode:  */
	for (rm = 0; rm < 4; rm++) {
		static const int up[4] = { 4, 3, 4, 3 };
		static const int down[4] = { -2, -2, -2, -3 };

		test_convert_value("cvt", F_CVT_W, 3.5, 0, rm, CAUSE_I, up[rm]);
		test_convert_value("cvt", F_CVT_W, -2.5, 0, rm, CAUSE_I,
		    down[rm]);
	}
}


/*
 *  Without FR, a 64-bit value is in two registers. An odd fd isn't valid then
 *  (R4000, p. 156), but it must not write outside of the registers.
 */
#define	F_ADD		0x00
#define	F_MOV		0x06
#define	HI6_LDC1	0x35
#define	HI6_SDC1	0x3d

static void test_last_register_pair(void)
{
	static const uint64_t values[] = { 0xc000000000000000ULL,
	    0x3ff0000080000000ULL, 0xbff0000080000000ULL };
	struct mips_coproc *fpu = cpu->cd.mips.coproc[1];
	struct mips_tlb *after = fpu->tlbs;
	size_t i;

	for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
		uint64_t v = values[i];
		int func;

		for (func = F_ADD; func <= F_MOV; func += F_MOV - F_ADD) {
			fpu->reg[FS] = sign_extend(v);
			fpu->reg[FS + 1] = sign_extend(v >> 32);
			fpu->reg[8] = fpu->reg[9] = 0;
			fpu->reg[31] = fpu->reg[0] = OLD_WORD;
			fpu->fcr[MIPS_FPU_FCSR] = 0;

			/*  What comes after the last register:  */
			fpu->tlbs = (struct mips_tlb *) (size_t) 0x80000000;

			test_exception("fd = 31", (0x11U << 26) |
			    (FMT_D << 21) | ((func == F_ADD ? 8 : 0) << 16) |
			    (FS << 11) | (31 << 6) | func, CODE, 0, CU1, -1);
			CHECK_EQ(fpu->reg[31], sign_extend(v));
			CHECK_EQ(fpu->reg[0], sign_extend(v >> 32));
			CHECK((size_t) fpu->tlbs == 0x80000000);
		}

		if (cpu->cd.mips.cpu_type.isa_level < 2)
			continue;

		/*  sdc1 $f31,0(rs), and ldc1 $f31,0(rs):  */
		cpu->cd.mips.gpr[RS] = KSEG0 + 0x30000;
		fpu->reg[31] = sign_extend(v);
		fpu->reg[0] = sign_extend(v >> 32);
		fpu->tlbs = (struct mips_tlb *) (size_t) 0x80000000;
		test_exception("sdc1 $f31", ((uint32_t) HI6_SDC1 << 26) |
		    (RS << 21) | (31 << 16), CODE, 0, CU1, -1);
		fpu->reg[31] = fpu->reg[0] = OLD_WORD;
		test_exception("ldc1 $f31", ((uint32_t) HI6_LDC1 << 26) |
		    (RS << 21) | (31 << 16), CODE, 0, CU1, -1);
		CHECK_EQ(fpu->reg[31], sign_extend(v));
		CHECK_EQ(fpu->reg[0], sign_extend(v >> 32));
		CHECK((size_t) fpu->tlbs == 0x80000000);
	}
	fpu->tlbs = after;
}


/*
 *  ldc1 and sdc1 (MIPS II), both the first access to a page, which is slow, and
 *  later ones. An ldc1 that causes an exception doesn't change the register.
 */
static void test_double_loadstore(void)
{
	static const uint64_t v = 0x89abcdef01234567ULL;
	static const uint64_t old = 0xdeadbeefcafef00dULL;
	struct mips_coproc *fpu = cpu->cd.mips.coproc[1];
	uint32_t ldc1 = ((uint32_t) HI6_LDC1 << 26) | (RS << 21) | (FD << 16);
	uint32_t sdc1 = ((uint32_t) HI6_SDC1 << 26) | (RS << 21) | (FS << 16);
	int fr, i, bd;

	for (fr = 0; fr <= 1; fr++) {
		uint32_t status = CU1 | (fr ? STATUS_FR : 0);
		uint64_t old_lo = fr ? old : sign_extend(old);
		uint64_t old_hi = sign_extend(old >> 32);
		int failed = unit_n_failed;

		for (i = 0; i < 4; i++) {
			uint64_t addr = KSEG0 + 0x30000 + i * 8;
			unsigned char buf[8];

			memset(buf, 0x55, sizeof(buf));
			cpu->memory_rw(cpu, cpu->mem, addr - KSEG0, buf, 8,
			    MEM_WRITE, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);

			fpu->reg[FS] = fr ? v : sign_extend(v);
			fpu->reg[FS + 1] = sign_extend(v >> 32);
			cpu->cd.mips.gpr[RS] = addr;

			/*  Slow accesses are the first and the third:  */
			if (!(i & 1))
				cpu->invalidate_translation_caches(cpu, 0,
				    INVALIDATE_ALL);
			test_exception("sdc1", sdc1, CODE, 0, status, -1);
			cpu->memory_rw(cpu, cpu->mem, addr - KSEG0, buf, 8,
			    MEM_READ, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
			CHECK_EQ(memory_readmax64(cpu, buf, 8), v);

			fpu->reg[FD] = fpu->reg[FD + 1] = OLD_WORD;
			if (!(i & 1))
				cpu->invalidate_translation_caches(cpu, 0,
				    INVALIDATE_ALL);
			test_exception("ldc1", ldc1, CODE, 0, status, -1);
			CHECK_EQ(fpu->reg[FD], fr ? v : sign_extend(v));
			CHECK_EQ(fpu->reg[FD + 1], fr ? OLD_WORD :
			    sign_extend(v >> 32));
		}

		/*  An unaligned address, and coprocessor 1 not usable:  */
		cpu->cd.mips.gpr[RS] = KSEG0 + 0x30004;
		fpu->reg[FD] = old_lo;
		fpu->reg[FD + 1] = old_hi;
		for (bd = 0; bd <= 1; bd++) {
			test_exception("unaligned ldc1", ldc1, CODE, bd,
			    status, EXCEPTION_ADEL);
			test_exception("ldc1 without CU1", ldc1, CODE, bd,
			    status & ~CU1, EXCEPTION_CPU);
			test_exception("unaligned sdc1", sdc1, CODE, bd,
			    status, EXCEPTION_ADES);
		}
		CHECK_EQ(fpu->reg[FD], old_lo);
		CHECK_EQ(fpu->reg[FD + 1], old_hi);

		if (unit_n_failed != failed)
			printf("    ^ %s: ldc1 and sdc1, fr = %i\n",
			    cpu->cd.mips.cpu_type.name, fr);
	}
}


/*  cvt.l (R4000, p. B-28) rounds as the FCSR says:  */
static void test_cvt_l(void)
{
	int level = cpu->cd.mips.cpu_type.isa_level;
	int fr, rm;
	size_t i;

	/*  The source can't be fixed-point:  */
	test_cop1_reserved("cvt.l.w", cop1(FMT_W, 0, F_CVT_L), 0);

	if (!has_long()) {
		test_cop1_reserved("cvt.l", cop1(FMT_D, 0, F_CVT_L), 0);
		return;
	}

	for (i = 0; i < sizeof(fp_tests) / sizeof(fp_tests[0]); i++)
	for (fr = is_release2(); fr <= (level != 32 || is_release2()); fr++)
	for (rm = 0; rm < 4; rm++) {
		double value = fp_tests[i].value;
		int64_t result = fp_tests[i].result[rm];
		uint32_t cause = result != value ? CAUSE_I : 0;

		if (result == NO) {
			cause = CAUSE_E;
			result = 0;
		}

		test_convert_value("cvt", F_CVT_L, value, fr, rm, cause,
		    result);
		test_convert_value("cvt", F_CVT_L, value, fr, rm | ENABLE_I,
		    cause, result);
	}
}


/*
 *  Other COP1 instructions, all of which are reserved except on some CPUs,
 *  where the emulator doesn't implement them. See mips_has_instruction() again.
 */
#define	FMT_L		21
#define	FMT_PS		22
#define	MIPS4		" R5000 R10000 VR5432 RM5200 RM7000 "
#define	MIPS3D		" SB1 SR7100 "
#define	MIPS64		" 5KE " MIPS3D

static const struct {
	int		fmt;
	int		func;
	const char	*cpus;		/*  CPUs that have it  */
} cop1_unimplemented[] = {
	/*  movcf, movz, movn, recip, rsqrt, cvt.ps:  */
	{ FMT_S, 0x11, MIPS4 MIPS64 " 4Kc 4KEc 24KEc " },
	{ FMT_S, 0x12, MIPS4 MIPS64 " 4Kc 4KEc 24KEc " },
	{ FMT_D, 0x13, MIPS4 MIPS64 " 4Kc 4KEc 24KEc " },
	{ FMT_S, 0x15, MIPS4 MIPS64 " 4KEc 24KEc " },
	{ FMT_S, 0x16, MIPS4 MIPS64 " 4KEc 24KEc R5900 " },
	{ FMT_D, 0x16, MIPS4 MIPS64 " 4KEc 24KEc " },
	{ FMT_D, 0x26, "" },

	/*  adda, suba, mula, and madd, msub, madda, msuba, or MIPS-3D:  */
	{ FMT_S, 0x18, " R5900 " }, { FMT_S, 0x19, " R5900 " },
	{ FMT_S, 0x1a, " R5900 " }, { FMT_S, 0x1b, "" },
	{ FMT_S, 0x1c, " R5900 " MIPS3D }, { FMT_S, 0x1d, " R5900 " MIPS3D },
	{ FMT_S, 0x1e, " R5900 " MIPS3D }, { FMT_S, 0x1f, " R5900 " MIPS3D },
	{ FMT_D, 0x18, "" }, { FMT_D, 0x1c, MIPS3D }, { FMT_D, 0x1f, MIPS3D },

	/*  max, min:  */
	{ FMT_S, 0x28, " R5900 " }, { FMT_S, 0x29, " R5900 " },
	{ FMT_D, 0x28, "" },

	{ FMT_S, 0x10, "" }, { FMT_S, 0x14, "" }, { FMT_S, 0x17, "" },
	{ FMT_S, 0x20, "" }, { FMT_D, 0x21, "" },
	{ FMT_S, 0x22, "" }, { FMT_S, 0x23, "" }, { FMT_S, 0x27, "" },
	{ FMT_S, 0x2a, "" }, { FMT_S, 0x2b, "" }, { FMT_S, 0x2c, "" },
	{ FMT_S, 0x2d, "" }, { FMT_S, 0x2e, "" }, { FMT_S, 0x2f, "" },

	/*  Fixed-point can only be converted:  */
	{ FMT_W, 0x00, "" }, { FMT_W, 0x04, "" }, { FMT_W, 0x05, "" },
	{ FMT_W, 0x06, "" }, { FMT_W, 0x11, "" }, { FMT_W, 0x24, "" },
	{ FMT_W, 0x32, "" }, { FMT_W, 0x26, MIPS3D },
};


/*
 *  Paired-single is MIPS64 and release 2 of MIPS32. The emulator doesn't
 *  implement it.
 */
static void test_paired_single(void)
{
	/*  add, sub, mul, abs, mov, neg, cvt.s.pu, cvt.s.pl, pll, and c.eq; and
	    addr, cvt.pw (MIPS-3D):  */
	static const int funcs[] = { 0x00, 0x01, 0x02, 0x05, 0x06, 0x07, 0x20,
	    0x28, 0x2c, 0x32, 0x18, 0x24 };
	int has_ps = cpu_in(MIPS64 " 4KEc 24KEc ");
	size_t i;

	for (i = 0; i < sizeof(funcs) / sizeof(funcs[0]); i++) {
		int func = funcs[i];
		uint32_t iword = cop1(FMT_PS, 8, func);

		if (has_ps && ((func != 0x18 && func != 0x24) ||
		    cpu_in(MIPS3D)))
			test_stop("paired single", iword, CU1 | STATUS_FR);
		else
			test_cop1_reserved("paired single", iword,
			    cpu_in(" R5900 "));
	}

	if (has_ps)
		test_stop("cvt.ps.s", cop1(FMT_S, 8, 0x26), CU1 | STATUS_FR);
	else
		test_cop1_reserved("cvt.ps.s", cop1(FMT_S, 8, 0x26), 0);
}


/*
 *  The instructions with one operand ignore the ft field. (A guess, except for
 *  mov, which always did.)
 */
static void test_nonzero_ft(void)
{
	static const struct {
		const char	*name;
		int		fmt;
		int		func;
		double		value;
		uint64_t	expected;	/*  as a double, or .w, or .l  */
	} tests[] = {
		{ "sqrt.d",	FMT_D, 0x04, 6.25, 0x4004000000000000ULL },
		{ "abs.d",	FMT_D, 0x05, -2.5, 0x4004000000000000ULL },
		{ "mov.d",	FMT_D, 0x06, -2.5, 0xc004000000000000ULL },
		{ "neg.d",	FMT_D, 0x07, -2.5, 0x4004000000000000ULL },
		{ "round.l.d",	FMT_D, 0x08, 2.75, 3 },
		{ "trunc.w.d",	FMT_D, 0x0d, 2.75, 2 },
		{ "cvt.s.d",	FMT_D, 0x20, 2.5, 0x40200000 },
		{ "cvt.d.s",	FMT_S, 0x21, 2.5, 0x4004000000000000ULL },
		{ "cvt.w.d",	FMT_D, 0x24, 3.0, 3 },
		{ "cvt.l.d",	FMT_D, 0x25, 3.0, 3 },
	};
	struct mips_coproc *fpu = cpu->cd.mips.coproc[1];
	int level = cpu->cd.mips.cpu_type.isa_level;
	int fr = is_release2();
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int func = tests[i].func;
		int is_long = (func >= 8 && func < 12) || func == F_CVT_L;
		int is_64bit = is_long || func < 8 || func == 0x21;
		uint64_t e = tests[i].expected, v;
		float f = tests[i].value;
		uint32_t f_bits;

		if ((is_long && !has_long()) || (level < 2 &&
		    (func == 0x04 || func == 0x0d)))
			continue;
		if (cpu_in(" R5900 "))		/*  no double precision  */
			continue;

		memcpy(&f_bits, &f, sizeof(f_bits));
		memcpy(&v, &tests[i].value, sizeof(v));
		if (tests[i].fmt == FMT_S)
			v = f_bits;
		fpu->reg[FS] = fr ? v : sign_extend(v);
		fpu->reg[FS + 1] = sign_extend(v >> 32);
		fpu->reg[FD] = fpu->reg[FD + 1] = OLD_WORD;
		fpu->reg[31] = fpu->reg[0] = 0x3f800000;
		fpu->fcr[MIPS_FPU_FCSR] = 0;
		test_exception(tests[i].name, cop1(tests[i].fmt, 31, func),
		    CODE, 0, CU1 | (fr ? STATUS_FR : 0), -1);
		CHECK_EQ(fpu->reg[FD], is_64bit && fr ? e : sign_extend(e));
		CHECK_EQ(fpu->reg[FD + 1], is_64bit && !fr ?
		    sign_extend(e >> 32) : OLD_WORD);
	}
}


/*
 *  COP1X instructions (ISA, table B-27; MIPS32, vol. II-A, rev 3.02, table
 *  A.20) use coprocessor 1. The emulator doesn't implement them. On other CPUs,
 *  this opcode is for coprocessor 3, which they don't have, or reserved in MIPS III
 *  (ISA, p. A-176 and table A-39; R4000, p. A-181; EE Core Instruction Set Manual, p.
 *  396; TX79 Core Architecture User's Manual, p. A-141).
 */
static void test_cop1x(void)
{
	static const struct {
		int		func;
		const char	*cpus;		/*  CPUs that have it  */
	} tests[] = {
		/*  lwxc1, ldxc1, swxc1, sdxc1, prefx, luxc1, suxc1, alnv.ps:  */
		{ 0x00, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x01, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x08, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x09, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x0f, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x05, MIPS64 " 4KEc 24KEc " },
		{ 0x0d, MIPS64 " 4KEc 24KEc " },
		{ 0x1e, MIPS64 " 4KEc 24KEc " },
		/*  madd.s, msub.d, nmadd.s, nmsub.d, madd.ps, nmsub.ps:  */
		{ 0x20, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x29, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x30, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x39, MIPS4 MIPS64 " 4KEc 24KEc " },
		{ 0x26, MIPS64 " 4KEc 24KEc " },
		{ 0x3e, MIPS64 " 4KEc 24KEc " },
		{ 0x02, "" }, { 0x07, "" }, { 0x10, "" }, { 0x1f, "" },
		{ 0x22, "" }, { 0x2f, "" }, { 0x3f, "" },
	};
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	int has_cop1x = cpu_in(MIPS4 MIPS64 " 4KEc 24KEc ");
	int is_mips3 = cpu->cd.mips.cpu_type.isa_level == 3;
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		uint32_t iword = (0x13U << 26) | (RS << 21) | (5 << 16) |
		    tests[i].func;

		if (is_mips3) {
			test_exceptions("cop3", iword, EXCEPTION_RI);
			test_exception("cop3", iword, CODE, 0, CU1 | CU3,
			    EXCEPTION_RI);
			continue;
		}

		/*  Coprocessor 1, or 3, unusable:  */
		test_exception("cop1x", iword, CODE, 1, 0, EXCEPTION_CPU);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >> CAUSE_CE_SHIFT,
		    has_cop1x ? 1 : 3);

		if (!has_cop1x)
			test_exception("cop1x", iword, CODE, 0, CU1,
			    EXCEPTION_CPU);
		else if (cpu_in(tests[i].cpus))
			test_stop("cop1x", iword, CU1 | STATUS_FR);
		else
			test_exception("cop1x", iword, CODE, 0,
			    CU1 | STATUS_FR, EXCEPTION_RI);

		if (is_release2())
			test_exception("cop1x", iword, CODE, 0, CU1,
			    EXCEPTION_RI);
	}
}


static void test_cop1_unimplemented(void)
{
	/*  round.l, trunc.l, ceil.l, floor.l, cvt.l, cvt.s.l, cvt.d.l, cvt.ps.s,
	    and add.ps are reserved without FR in release 2:  */
	static const uint32_t needs_fr[] = {
		0x46202188, 0x46002189, 0x4620218a, 0x4600218b, 0x462021a5,
		0x460021a5, 0x46a021a0, 0x46a021a1, 0x460821a6, 0x46c82180 };

	/*  mfhc1, mthc1, bc1any2, bc1any4, and undefined ones:  */
	static const struct {
		int		rs;
		const char	*cpus;
	} rs_tests[] = {
		{ 0x03, " 4KEc 24KEc 5KE " }, { 0x07, " 4KEc 24KEc 5KE " },
		{ 0x09, MIPS3D }, { 0x0a, MIPS3D },
		{ 0x0b, "" }, { 0x0f, "" }, { 0x12, "" }, { 0x13, "" },
		{ 0x17, "" }, { 0x18, "" }, { 0x1f, "" },
	};
	int level = cpu->cd.mips.cpu_type.isa_level;
	size_t i;

	for (i = 0; i < sizeof(cop1_unimplemented) /
	    sizeof(cop1_unimplemented[0]); i++) {
		uint32_t iword = cop1(cop1_unimplemented[i].fmt, 0,
		    cop1_unimplemented[i].func);

		if (cpu_in(cop1_unimplemented[i].cpus))
			test_stop("cop1", iword, CU1);
		else
			test_cop1_reserved("cop1", iword, cpu_in(" R5900 ") &&
			    cop1_unimplemented[i].fmt == FMT_D);
	}

	for (i = 0; i < sizeof(rs_tests) / sizeof(rs_tests[0]); i++) {
		int rs = rs_tests[i].rs;

		if (cpu_in(rs_tests[i].cpus))
			test_stop("cop1 rs", cop1(rs, 0, 0), CU1);
		else
			test_cop1_reserved("cop1 rs", cop1(rs, 0, 0),
			    cpu_in(" R5900 ") ||
			    (cpu_in(" TX7901 R4650 ") && rs < 0x10));
	}

	if (level < 2)
		test_cop1_reserved("sqrt.d", cop1(FMT_D, 0, 0x04), 0);

	/*  mfc1 with a nonzero field was an add of the format 0:  */
	test_stop("mfc1", cop1(0x00, 5, 0x00), CU1);

	test_paired_single();
	if (!has_long())
		test_cop1_reserved("cvt.s.l", cop1(FMT_L, 0, 0x20), 0);
	if (is_release2())
		for (i = 0; i < sizeof(needs_fr) / sizeof(needs_fr[0]); i++)
			test_cop1_reserved("without FR", needs_fr[i], 1);

	/*  bc1f, bc1t, and c.cond with condition code 1 are MIPS IV (ISA, p.
	    B-40):  */
	if (level < 4) {
		test_cop1_reserved("c.eq.s 1", 0x46082132, 0);
		test_cop1_reserved("c.lt.s 7", 0x4608273c, 0);
		if (!cpu_in(" R5900 "))
			test_cop1_reserved("c.eq.d 1", 0x46282132, 0);
		test_cop1_reserved("bc1f 1", 0x45040003, 1);
		test_cop1_reserved("bc1t 7", 0x451d0003, 1);
	} else {
		uint64_t *fcr = cpu->cd.mips.coproc[1]->fcr;

		/*  c.eq.s with equal registers:  */
		fcr[MIPS_FPU_FCSR] = 0;
		test_exception("c.eq.s 1", 0x46042132, CODE, 0, CU1, -1);
		CHECK_EQ(fcr[MIPS_FPU_FCSR], 1 << MIPS_FCSR_FCC1_SHIFT);
	}
}


/*
 *  The lowest number divided by -1 overflows: the quotient is the lowest number
 *  again, and the remainder 0 (EE Core Instruction Set Manual, p. 51; the TX79
 *  manual has the same for its divisions).
 */
static void test_divide_overflow(void)
{
	static const uint64_t min64 = 0x8000000000000000ULL;
	uint64_t *gpr = cpu->cd.mips.gpr;
	uint64_t *lo = &cpu->cd.mips.lo, *hi = &cpu->cd.mips.hi;
	uint32_t div = (RS << 21) | (5 << 16) | 0x1a, ddiv = div + 4;

	gpr[RS] = sign_extend(0x80000000);
	gpr[5] = -1;
	*lo = *hi = OLD_WORD;
	test_exception("div", div, CODE, 0, 0, -1);
	CHECK_EQ(regval(*lo), regval(sign_extend(0x80000000)));
	CHECK_EQ(regval(*hi), 0);

	gpr[RS] = -7;
	gpr[5] = 2;
	test_exception("div", div, CODE, 0, 0, -1);
	CHECK_EQ(regval(*lo), regval(-3));
	CHECK_EQ(regval(*hi), regval(-1));

	if (cpu->is_32bit || cpu_in(" R5900 TX7901 "))
		return;

	gpr[RS] = min64;
	gpr[5] = -1;
	*lo = *hi = OLD_WORD;
	test_exception("ddiv", ddiv, CODE, 0, 0, -1);
	CHECK_EQ(*lo, min64);
	CHECK_EQ(*hi, 0);

	gpr[RS] = min64;
	gpr[5] = 3;
	test_exception("ddiv", ddiv, CODE, 0, 0, -1);
	CHECK_EQ(*lo, (uint64_t) ((int64_t) min64 / 3));
	CHECK_EQ(*hi, (uint64_t) ((int64_t) min64 % 3));
}


/*
 *  The R5900 and TX79 have no dmult, dmultu, ddiv, ddivu, ll, sc, lld, or scd
 *  (EE Core Instruction Set Manual, p. 396 to 398; TX79 Core Architecture
 *  User's Manual, p. A-141, A-142).
 */
static void test_r5900_reserved(void)
{
	static const uint32_t iwords[] = {
		0x0085001c, 0x0085001d, 0x0085001e, 0x0085001f,
		0xc0850000, 0xd0850000, 0xe0850000, 0xf0850000 };
	static const uint32_t no_double[] = {
		0xd4850000, 0xf4850000,		/*  ldc1, sdc1  */
		0x44252000, 0x44a52000,		/*  dmfc1, dmtc1  */
		0x46282180, 0x46282181,		/*  add.d, sub.d  */
		0x46202186, 0x46202180 | 0x20,	/*  mov.d, cvt.s.d  */
		0x4620218d, 0x46282032,		/*  trunc.w.d, c.eq.d  */
		0x46a021a0,			/*  cvt.s.l  */
	};
	static const int undefined[] = {	/*  .s functions  */
		0x08, 0x0c, 0x0d, 0x0f, 0x11, 0x12, 0x15, 0x21, 0x25, 0x31,
		0x33, 0x35, 0x37, 0x38, 0x3f };
	struct mips_coproc *fpu = cpu->cd.mips.coproc[1];
	uint64_t *gpr = cpu->cd.mips.gpr;
	int reserved = cpu_in(" R5900 TX7901 ");
	size_t i;

	if (cpu->is_32bit || cpu_in(" VR4121 VR4181 "))
		return;

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++) {
		gpr[RS] = KSEG0 + 0x30000;
		gpr[5] = OLD_WORD;
		cpu->cd.mips.lo = cpu->cd.mips.hi = OLD_WORD;
		test_exceptions("r5900", iwords[i],
		    reserved ? EXCEPTION_RI : -1);
		if (reserved) {
			CHECK_EQ(gpr[5], OLD_WORD);
			CHECK_EQ(cpu->cd.mips.lo, OLD_WORD);
			CHECK_EQ(cpu->cd.mips.hi, OLD_WORD);
		}
	}

	if (!cpu_in(" R5900 "))
		return;

	for (i = 0; i < sizeof(no_double) / sizeof(no_double[0]); i++)
		test_exception("double", no_double[i], CODE, 0, CU1,
		    EXCEPTION_RI);
	for (i = 0; i < sizeof(undefined) / sizeof(undefined[0]); i++)
		test_cop1_reserved("undefined", cop1(FMT_S, 0, undefined[i]),
		    0);
	test_cop1_reserved("cvt.d.w", cop1(FMT_W, 0, 0x21), 0);

	/*  sqrt.s of ft (p. 376), not fs:  */
	fpu->reg[FS] = 0x40800000;
	fpu->reg[8] = 0x41800000;
	fpu->fcr[MIPS_FPU_FCSR] = 0;
	test_exception("sqrt.s", 0x46080004 | (FD << 6), CODE, 0, CU1, -1);
	CHECK_EQ(fpu->reg[FD], 0x40800000);

	/*  Instructions that it has:  */
	fpu->reg[FS] = 0x40000000;
	test_exception("add.s", cop1(FMT_S, 8, 0x00), CODE, 0, CU1, -1);
	CHECK_EQ(fpu->reg[FD], 0x41900000);
	test_exception("c.lt.s", 0x46080034 | (FS << 11), CODE, 0, CU1, -1);
	CHECK(fpu->fcr[MIPS_FPU_FCSR] & (1 << MIPS_FCSR_FCC0_SHIFT));
	fpu->reg[FS] = 3;
	test_exception("cvt.s.w", cop1(FMT_W, 0, 0x20), CODE, 0, CU1, -1);
	CHECK_EQ(fpu->reg[FD], 0x40400000);
}


/*  Runs op $6,$4,$5, etc. and returns $6; none may cause an exception.  */
static uint64_t result_of(const char *name, uint32_t iword, uint64_t r4,
	uint64_t r5)
{
	uint64_t *gpr = cpu->cd.mips.gpr;

	gpr[4] = r4;
	gpr[5] = r5;
	gpr[6] = OLD_WORD;
	test_exception(name, iword, CODE, 0, 0, -1);
	CHECK_EQ(gpr[0], 0);
	gpr[0] = 0;
	return regval(gpr[6]);
}


/*
 *  Rotates are in release 2 of MIPS32/64, and on the VR5432 (User's Manual,
 *  vol. 2, p. 406 to 408, 502, 503) and the Allegrex. The others don't have
 *  them.
 */
static void test_rotates(void)
{
	static const uint64_t v = 0x0123456789abcdefULL;
	static const uint64_t word = 0xffffffff89abcdefULL;
	static const struct {
		const char	*name;
		uint32_t	iword;		/*  $6,$4,amount (or $5)  */
		int		only64;
		uint64_t	amount;		/*  $5  */
		uint64_t	expected;
	} tests[] = {
		{ "ror 0",	0x00243002, 0, 0, 0xffffffff89abcdefULL },
		{ "ror 4",	0x00243102, 0, 0, 0xfffffffff89abcdeULL },
		{ "ror 31",	0x002437c2, 0, 0, 0x0000000013579bdfULL },
		{ "rorv 0",	0x00a43046, 0, 0, 0xffffffff89abcdefULL },
		{ "rorv 8",	0x00a43046, 0, 8, 0xffffffffef89abcdULL },
		{ "rorv 32",	0x00a43046, 0, 32, 0xffffffff89abcdefULL },
		{ "rorv -28",	0x00a43046, 0, -28, 0xfffffffff89abcdeULL },
		{ "dror 0",	0x0024303a, 1, 0, 0x0123456789abcdefULL },
		{ "dror 4",	0x0024313a, 1, 0, 0xf0123456789abcdeULL },
		{ "dror32 0",	0x0024303e, 1, 0, 0x89abcdef01234567ULL },
		{ "dror32 28",	0x0024373e, 1, 0, 0x123456789abcdef0ULL },
		{ "drorv 0",	0x00a43056, 1, 64, 0x0123456789abcdefULL },
		{ "drorv 8",	0x00a43056, 1, 8, 0xef0123456789abcdULL },
	};
	int has_rotate = is_release2() || cpu_in(" VR5432 Allegrex ");
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int failed = unit_n_failed;

		if (!has_rotate || (tests[i].only64 && cpu->is_32bit)) {
			/*  (On the Allegrex, this one is a clz.)  */
			if (cpu_in(" Allegrex ") &&
			    (tests[i].iword & 0x3f) == 0x16)
				continue;
			test_exceptions(tests[i].name, tests[i].iword,
			    EXCEPTION_RI);
			continue;
		}

		CHECK_EQ(result_of(tests[i].name, tests[i].iword,
		    tests[i].only64 ? v : word, tests[i].amount),
		    regval(tests[i].expected));

		/*  To $0:  */
		result_of(tests[i].name, tests[i].iword & ~0xf800,
		    tests[i].only64 ? v : word, 1);

		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->cd.mips.cpu_type.name,
			    tests[i].name);
	}

	/*  Not a rotate:  */
	CHECK_EQ(result_of("srl", 0x00043102, word, 0), 0x089abcde);
	CHECK_EQ(result_of("srlv", 0x00a43006, word, 36), 0x089abcde);
	if (!cpu->is_32bit) {
		CHECK_EQ(result_of("dsll", 0x00043138, 0x89abcdef01234567ULL,
		    0), 0x9abcdef012345670ULL);
		CHECK_EQ(result_of("dsll32", 0x0004313c, 0x89abcdef01234567ULL,
		    0), 0x1234567000000000ULL);
	}
}


/*
 *  The instructions of the Allegrex which aren't in MIPS II. (There is no
 *  manual; the encodings are those of the PSP homebrew toolchain.)
 */
static void test_allegrex(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		uint32_t	r4, r5;
		uint32_t	expected;	/*  $6  */
	} tests[] = {
		/*  clz and clo $6,$4:  */
		{ "clz",	0x00803016, 0x00012345, 0, 15 },
		{ "clz",	0x00803016, 0, 0, 32 },
		{ "clz",	0x00803016, 0x80000000, 0, 0 },
		{ "clo",	0x00803017, 0xfffe0000, 0, 15 },
		{ "clo",	0x00803017, 0xffffffff, 0, 32 },

		/*  max and min $6,$4,$5:  */
		{ "max",	0x0085302c, 5, 0xffffffff, 5 },
		{ "max",	0x0085302c, 0x80000000, 0x7fffffff,
		    0x7fffffff },
		{ "min",	0x0085302d, 5, 0xffffffff, 0xffffffff },
		{ "min",	0x0085302d, 0x80000000, 0x7fffffff,
		    0x80000000 },

		/*  seb, seh, wsbh, wsbw, bitrev $6,$5:  */
		{ "seb",	0x7c053420, 0, 0x12345680, 0xffffff80 },
		{ "seh",	0x7c053620, 0, 0x12348680, 0xffff8680 },
		{ "wsbh",	0x7c0530a0, 0, 0x12345678, 0x34127856 },
		{ "wsbw",	0x7c0530e0, 0, 0x12345678, 0x78563412 },
		{ "bitrev",	0x7c053520, 0, 0x12345678, 0x1e6a2c48 },

		/*  ext and ins $6,$4,4,8:  */
		{ "ext",	0x7c863900, 0x89abcdef, 0, 0xde },
		{ "ins",	0x7c865904, 0x000000ab, 0, 0x12345ab8 },

		/*  addu $6,$4,$5 and slt:  */
		{ "addu",	0x00853021, 3, 4, 7 },
		{ "slt",	0x0085302a, 3, 4, 1 },
	};
	static const struct {
		const char	*name;
		uint32_t	iword;		/*  $4,$5  */
		uint64_t	expected;	/*  hi and lo  */
	} accumulate[] = {
		/*  1:00000005 + -2 * 3, - -2 * 3, + 0xfffffffe * 3, and -  */
		{ "madd",	0x0085001c, 0x00000000ffffffffULL },
		{ "maddu",	0x0085001d, 0x00000003ffffffffULL },
		{ "msub",	0x0085002e, 0x000000010000000bULL },
		{ "msubu",	0x0085002f, 0xfffffffe0000000bULL },
	};
	static const uint32_t reserved[] = {
		0x00053038, 0x0005303a,			/*  dsll, dsrl  */
		0x70853002, 0x70803020,			/*  mul, clz  */
		0x7c863903, 0x7c0530a4, 0x7c06003b,	/*  dext, dsbh, rdhwr */
		0x7c053420 | (1 << 6),
	};
	static const uint32_t stop[] = { 0x70000000, 0x70060024, 0x70060026 };
	uint64_t *lo = &cpu->cd.mips.lo, *hi = &cpu->cd.mips.hi;
	size_t i;

	if (!cpu_in(" Allegrex ")) {
		/*  Release 2 doesn't have wsbw and bitrev:  */
		for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
			if (tests[i].iword == 0x7c0530e0 ||
			    tests[i].iword == 0x7c053520) {
				if (!cpu_in(" R5900 TX7901 "))
					test_exceptions(tests[i].name,
					    tests[i].iword, EXCEPTION_RI);
			}
		return;
	}

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int failed = unit_n_failed;
		int is_ext = (tests[i].iword >> 26) == 0x1f &&
		    (tests[i].iword & 0x3f) != 0x20;

		CHECK_EQ(result_of(tests[i].name, tests[i].iword, tests[i].r4,
		    tests[i].r5), tests[i].expected);
		/*  To $0:  */
		result_of(tests[i].name, tests[i].iword &
		    ~(is_ext ? 0x1f0000 : 0xf800), 0x123, 0x456);
		if (unit_n_failed != failed)
			printf("    ^ %s\n", tests[i].name);
	}

	for (i = 0; i < sizeof(accumulate) / sizeof(accumulate[0]); i++) {
		int failed = unit_n_failed;

		*hi = 1;
		*lo = 5;
		result_of(accumulate[i].name, accumulate[i].iword, -2, 3);
		CHECK_EQ((*hi << 32) | (uint32_t) *lo, accumulate[i].expected);
		if (unit_n_failed != failed)
			printf("    ^ %s\n", accumulate[i].name);
	}

	for (i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++)
		test_exceptions("reserved", reserved[i], EXCEPTION_RI);
	for (i = 0; i < sizeof(stop) / sizeof(stop[0]); i++)
		test_stop("halt, mfic, mtic", stop[i], 0);
}


/*
 *  Moves from coprocessors 0 and 1 to $0: it stays 0, but they still cause an
 *  exception if coprocessor 1 isn't usable.
 */
static void test_moves_to_zero(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;		/*  to $0  */
		int		cop;
		int		is_64bit;
	} tests[] = {
		{ "mfc1",	0x44002000, 1, 0 },	/*  $f4  */
		{ "dmfc1",	0x44202000, 1, 1 },
		{ "cfc1",	0x4440f800, 1, 0 },	/*  $31  */
		{ "mfc0",	0x40006000, 0, 0 },	/*  status  */
		{ "mfc0 count",	0x40004800, 0, 0 },
		{ "dmfc0",	0x40206000, 0, 1 },
		{ "cfc0",	0x40406000, 0, 0 },
	};
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int has_fpu = !(cpu->cd.mips.cpu_type.flags & NOFPU);
	size_t i;
	int bd;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
	for (bd = 0; bd <= 1; bd++) {
		int failed = unit_n_failed;
		uint32_t iword = tests[i].iword;

		if (tests[i].is_64bit && (cpu->is_32bit ||
		    cpu_in(" R5900 TX7901 ")))
			continue;
		if (strcmp(tests[i].name, "cfc0") == 0 &&
		    !cpu_in(" Allegrex "))
			continue;

		if (tests[i].cop == 1) {
			test_exception(tests[i].name, iword, CODE, bd, 0,
			    EXCEPTION_CPU);
			CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >>
			    CAUSE_CE_SHIFT, 1);
			CHECK_EQ(gpr[0], 0);
			gpr[0] = 0;
			if (!has_fpu)
				continue;
			cpu->cd.mips.coproc[1]->reg[FS] = OLD_WORD;
			cpu->cd.mips.coproc[1]->fcr[MIPS_FPU_FCSR] = 3;
		}

		test_exception(tests[i].name, iword, CODE, bd, CU1, -1);
		CHECK_EQ(gpr[0], 0);
		gpr[0] = 0;

		/*  The same to $5:  */
		if (tests[i].cop == 1) {
			gpr[5] = 0;
			test_exception(tests[i].name, iword | (5 << 16), CODE,
			    bd, CU1, -1);
			CHECK_EQ(regval(gpr[5]),
			    (iword & 0xf800) == 0xf800 ? 3 : OLD_WORD);
		}

		if (unit_n_failed != failed)
			printf("    ^ %s: %s to $0, delay slot: %i\n",
			    cpu->cd.mips.cpu_type.name, tests[i].name, bd);
	}
}


/*  Physical memory at addr (in kseg0), as one value of len bytes.  */
static uint64_t get_mem(uint64_t addr, int len)
{
	unsigned char buf[8];

	cpu->memory_rw(cpu, cpu->mem, addr - KSEG0, buf, len, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, len);
}


static void put_mem(uint64_t addr, int len, uint64_t value)
{
	unsigned char buf[8];

	memory_writemax64(cpu, buf, len, value);
	cpu->memory_rw(cpu, cpu->mem, addr - KSEG0, buf, len, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*
 *  Load linked and store conditional (ISA, p. A-89 to A-92, and A-120 to A-125).
 *  $0 stays 0, also if it is the register which sc writes its result to.
 */
static void test_ll_sc(void)
{
	static const uint64_t v = 0x89abcdef01234567ULL;
	static const uint64_t old = 0x5555555566666666ULL;
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	uint64_t addr = KSEG0 + 0x30010;
	int is_64bit, bd, ofs, linked;

	/*  The VR4100 series doesn't have them (VR4100 Series Architecture User's
	    Manual, p. 33 and 383), like the R5900 and TX79:  */
	if (cpu->cd.mips.cpu_type.isa_level < 2 ||
	    cpu_in(" R5900 TX7901 VR4121 VR4181 ")) {
		static const uint32_t iwords[] = {
			0xc0850000, 0xd0850000, 0xe0850000, 0xf0850000 };
		size_t i;

		gpr[RS] = addr;
		gpr[5] = OLD_WORD;
		put_mem(addr, 8, v);
		for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++)
			test_exceptions("ll, lld, sc, scd", iwords[i],
			    EXCEPTION_RI);
		CHECK_EQ(gpr[5], OLD_WORD);
		CHECK_EQ(get_mem(addr, 8), v);
		return;
	}

	for (is_64bit = 0; is_64bit <= !cpu->is_32bit; is_64bit++) {
		const char *ll_name = is_64bit ? "lld" : "ll";
		const char *sc_name = is_64bit ? "scd" : "sc";
		/*  ll $5,0(rs) and sc $5,0(rs):  */
		uint32_t ll = (is_64bit ? 0xd0050000 : 0xc0050000) | (RS << 21);
		uint32_t sc = (is_64bit ? 0xf0050000 : 0xe0050000) | (RS << 21);
		uint32_t to_zero = ~(5 << 16);
		int len = is_64bit ? 8 : 4, failed = unit_n_failed;
		uint64_t mem = is_64bit ? v : (uint32_t) v;
		uint64_t mem_old = is_64bit ? old : (uint32_t) old;

		gpr[RS] = addr;
		put_mem(addr, len, mem);
		gpr[5] = 0;
		test_exception(ll_name, ll, CODE, 0, 0, -1);
		CHECK_EQ(regval(gpr[5]), regval(mem));

		/*  A store which succeeds, and one without an ll:  */
		gpr[5] = old;
		test_exception(sc_name, sc, CODE, 0, 0, -1);
		CHECK_EQ(regval(gpr[5]), 1);
		CHECK_EQ(get_mem(addr, len), mem_old);
		gpr[5] = v;
		test_exception(sc_name, sc, CODE, 0, 0, -1);
		CHECK_EQ(regval(gpr[5]), 0);
		CHECK_EQ(get_mem(addr, len), mem_old);

		/*  ll to $0 is an ll, too, and sc $0 stores 0:  */
		for (bd = 0; bd <= 1; bd++) {
			put_mem(addr, len, mem);
			test_exception(ll_name, ll & to_zero, CODE, bd, 0, -1);
			CHECK_EQ(gpr[0], 0);
			gpr[0] = 0;
			gpr[5] = old;
			test_exception(sc_name, sc, CODE, bd, 0, -1);
			CHECK_EQ(regval(gpr[5]), 1);
			CHECK_EQ(get_mem(addr, len), mem_old);

			test_exception(ll_name, ll, CODE, bd, 0, -1);
			test_exception(sc_name, sc & to_zero, CODE, bd, 0, -1);
			CHECK_EQ(gpr[0], 0);
			gpr[0] = 0;
			CHECK_EQ(get_mem(addr, len), 0);
		}

		/*  Unaligned addresses:  */
		for (linked = 0; linked <= 1; linked++)
		for (ofs = 1; ofs < len; ofs++)
		for (bd = 0; bd <= 1; bd++) {
			gpr[RS] = addr;
			put_mem(addr, 8, v);
			put_mem(addr + 8, 8, v);
			if (linked)
				test_exception(ll_name, ll, CODE, 0, 0, -1);
			else
				cpu->cd.mips.rmw = 0;

			gpr[RS] = addr + ofs;
			gpr[5] = OLD_WORD;
			cop0[COP0_BADVADDR] = 0;
			test_exception(sc_name, sc, CODE, bd, 0,
			    EXCEPTION_ADES);
			CHECK_EQ(regval(cop0[COP0_BADVADDR]),
			    regval(addr + ofs));
			CHECK_EQ(gpr[5], OLD_WORD);

			cop0[COP0_BADVADDR] = 0;
			test_exception(ll_name, ll, CODE, bd, 0,
			    EXCEPTION_ADEL);
			CHECK_EQ(regval(cop0[COP0_BADVADDR]),
			    regval(addr + ofs));
			CHECK_EQ(gpr[5], OLD_WORD);
			CHECK_EQ(get_mem(addr, 8), v);
			CHECK_EQ(get_mem(addr + 8, 8), v);
		}
		cpu->cd.mips.rmw = 0;

		if (unit_n_failed != failed)
			printf("    ^ %s: %s and %s\n",
			    cpu->cd.mips.cpu_type.name, ll_name, sc_name);
	}
}


/*
 *  mult and multu with a nonzero rd also write lo to it on the R5900 and TX79
 *  (TX79 Core Architecture User's Manual, p. B-23, B-25) and the TX39 (TX39
 *  Family Core Architecture User's Manual, p. 166, 167). The VR5432 has other
 *  instructions in the same place (User's Manual, vol. 2, p. 459 to 462, 473 to
 *  476, 484 to 490, and 497). All are op $6,$4,$5 here.
 */
static void test_mult_rd(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		vr5432;
		int		hi;		/*  rd is hi, not lo  */
		uint64_t	expected;	/*  hi and lo  */
	} tests[] = {
		/*  -2 * 3, or 0xfffffffe * 3; hi and lo are 1:00000005  */
		{ "mult",	0x00853018, 0, 0, 0xfffffffffffffffaULL },
		{ "multu",	0x00853019, 0, 0, 0x00000002fffffffaULL },
		{ "mul",	0x00853058, 1, 0, 0xfffffffffffffffaULL },
		{ "mulu",	0x00853059, 1, 0, 0x00000002fffffffaULL },
		{ "mulhi",	0x00853258, 1, 1, 0xfffffffffffffffaULL },
		{ "mulhiu",	0x00853259, 1, 1, 0x00000002fffffffaULL },
		{ "muls",	0x008530d8, 1, 0, 0x0000000000000006ULL },
		{ "mulsu",	0x008530d9, 1, 0, 0xfffffffd00000006ULL },
		{ "mulshi",	0x008532d8, 1, 1, 0x0000000000000006ULL },
		{ "mulshiu",	0x008532d9, 1, 1, 0xfffffffd00000006ULL },
		{ "macc",	0x00853158, 1, 0, 0x00000000ffffffffULL },
		{ "maccu",	0x00853159, 1, 0, 0x00000003ffffffffULL },
		{ "macchi",	0x00853358, 1, 1, 0x00000000ffffffffULL },
		{ "macchiu",	0x00853359, 1, 1, 0x00000003ffffffffULL },
		{ "msac",	0x008531d8, 1, 0, 0x000000010000000bULL },
		{ "msacu",	0x008531d9, 1, 0, 0xfffffffe0000000bULL },
		{ "msachi",	0x008533d8, 1, 1, 0x000000010000000bULL },
		{ "msachiu",	0x008533d9, 1, 1, 0xfffffffe0000000bULL },
	};
	uint64_t *lo = &cpu->cd.mips.lo, *hi = &cpu->cd.mips.hi;
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		uint64_t e_lo = sign_extend(tests[i].expected);
		uint64_t e_hi = sign_extend(tests[i].expected >> 32);
		int failed = unit_n_failed;
		uint64_t rd;

		if (!cpu_in(tests[i].vr5432 ? " VR5432 " :
		    " R5900 TX7901 TX3920 "))
			continue;

		*hi = 1;
		*lo = 5;
		rd = result_of(tests[i].name, tests[i].iword, -2, 3);
		CHECK_EQ(rd, regval(tests[i].hi ? e_hi : e_lo));
		CHECK_EQ(regval(*hi), regval(e_hi));
		CHECK_EQ(regval(*lo), regval(e_lo));

		/*  To $0:  */
		*hi = 1;
		*lo = 5;
		result_of(tests[i].name, tests[i].iword & ~0xf800, -2, 3);
		CHECK_EQ(regval(*hi), regval(e_hi));
		CHECK_EQ(regval(*lo), regval(e_lo));

		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->cd.mips.cpu_type.name,
			    tests[i].name);
	}

	/*  The accumulator is only the low halves of hi and lo:  */
	if (cpu_in(" VR5432 ")) {
		*hi = 0x1234567800000001ULL;
		*lo = 0x9abcdef0ffffffffULL;
		CHECK_EQ(result_of("macchi", 0x00853358, 1, 1), 2);
		CHECK_EQ(*hi, 2);
		CHECK_EQ(*lo, 0);
	}

	/*  Without rd:  */
	result_of("mult", 0x00850018, -2, 3);
	CHECK_EQ(regval(*lo), regval(-6));
	CHECK_EQ(regval(*hi), regval(-1));
}


/*
 *  Instructions which are only for 64-bit registers: in release 2 of MIPS64, but
 *  not of MIPS32, dext, dextm, dextu, dsbh, and dshd (MIPS32, vol. II-A, rev
 *  3.02, table A.6), and in MIPS64, dclz and dclo (table A.5).
 */
static void test_64bit_only(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;	/*  to $6; $4 and $5 are the same  */
		int		release2;
		uint64_t	value;
		uint64_t	expected;
	} tests[] = {
		/*  $6,$4,pos,size:  4,8;  4,40;  36,8:  */
		{ "dext",	0x7c863903, 1, 0x0123456789abcdefULL, 0xde },
		{ "dextm",	0x7c863901, 1, 0x0123456789abcdefULL,
		    0x56789abcdeULL },
		{ "dextu",	0x7c863902, 1, 0x0123456789abcdefULL, 0x56 },
		{ "dsbh",	0x7c0530a4, 1, 0x0123456789abcdefULL,
		    0x23016745ab89efcdULL },
		{ "dshd",	0x7c053164, 1, 0x0123456789abcdefULL,
		    0xcdef89ab45670123ULL },
		{ "dclz",	0x70863024, 0, 0x0000000100000000ULL, 31 },
		{ "dclo",	0x70863025, 0, 0xfffffffe00000000ULL, 31 },
	};
	int level = cpu->cd.mips.cpu_type.isa_level;
	size_t i;

	if (level < 32)
		return;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int failed = unit_n_failed;
		/*  (The register is rt for dext, etc.)  */
		int is_ext = (tests[i].iword >> 26) == 0x1f &&
		    (tests[i].iword & 0x3f) < 0x20;
		uint32_t to_zero = tests[i].iword &
		    ~(is_ext ? 0x1f0000 : 0xf800);

		if (level == 32 || (tests[i].release2 && !is_release2())) {
			cpu->cd.mips.gpr[6] = OLD_WORD;
			test_exceptions(tests[i].name, tests[i].iword,
			    EXCEPTION_RI);
			test_exceptions(tests[i].name, to_zero, EXCEPTION_RI);
			CHECK_EQ(cpu->cd.mips.gpr[6], OLD_WORD);
		} else {
			CHECK_EQ(result_of(tests[i].name, tests[i].iword,
			    tests[i].value, tests[i].value),
			    tests[i].expected);
			result_of(tests[i].name, to_zero, tests[i].value,
			    tests[i].value);
		}

		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->cd.mips.cpu_type.name,
			    tests[i].name);
	}
}


/*
 *  dmfc0 and dmtc0 aren't on the R5900 and TX79 (EE Core Instruction Set Manual,
 *  p. 404; TX79 Core Architecture User's Manual, p. C-41), nor on 32-bit CPUs
 *  (MIPS32, vol. II-A, rev 3.02, table A.11).
 */
static void test_dmfc0(void)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int reserved = cpu->is_32bit || cpu_in(" R5900 TX7901 ");
	int i, failed = unit_n_failed;

	for (i = 0; i <= 1; i++) {
		/*  dmtc0 $5,context and dmfc0 $5,context, and also to $0:  */
		uint32_t dmfc0 = 0x40202000 | (i ? 0 : 5 << 16);

		gpr[5] = 0;
		cop0[COP0_CONTEXT] = 0;
		test_exceptions("dmtc0", 0x40a52000, reserved ?
		    EXCEPTION_RI : -1);
		gpr[5] = 0xffffffffff800000ULL;
		test_exceptions("dmtc0", 0x40a52000, reserved ?
		    EXCEPTION_RI : -1);
		CHECK_EQ(cop0[COP0_CONTEXT] != 0, !reserved);

		gpr[5] = OLD_WORD;
		cop0[COP0_CONTEXT] = 0xffffffffff800000ULL;
		test_exceptions("dmfc0", dmfc0, reserved ? EXCEPTION_RI : -1);
		CHECK_EQ(gpr[5], reserved || i ? OLD_WORD :
		    0xffffffffff800000ULL);
		CHECK_EQ(gpr[0], 0);
		cop0[COP0_CONTEXT] = 0;
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: dmfc0 and dmtc0\n",
		    cpu->cd.mips.cpu_type.name);
}


/*
 *  pref: MIPS IV, and on the R5900 and TX79 (EE Core Instruction Set Manual, p.
 *  96; TX79 Core Architecture User's Manual, p. A-91). It does nothing here, and
 *  causes no exception for any address.
 *
 *  Before that, the opcode is lwc3 in MIPS I and II, which is Coprocessor
 *  Unusable, and reserved in MIPS III (ISA, tables A-37 to A-39) and on the TX39
 *  (TX39 Family Core Architecture User's Manual, p. 71 and 196).
 */
static void test_pref(void)
{
	static const uint64_t addrs[] = { KSEG0 + 0x30000, KSEG0 + 0x30001,
	    0x1234 };
	size_t i;

	if (cpu->cd.mips.cpu_type.isa_level < 4 &&
	    !cpu_in(" R5900 TX7901 ")) {
		uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
		int is_lwc3 = cpu_in(" R3000 R6000 ");

		cpu->cd.mips.gpr[RS] = addrs[0];
		cpu->cd.mips.gpr[5] = OLD_WORD;
		test_exceptions("lwc3", 0xcc850000,
		    is_lwc3 ? EXCEPTION_CPU : EXCEPTION_RI);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >> CAUSE_CE_SHIFT,
		    is_lwc3 ? 3 : 0);
		CHECK_EQ(cpu->cd.mips.gpr[5], OLD_WORD);
		return;
	}

	for (i = 0; i < sizeof(addrs) / sizeof(addrs[0]); i++) {
		cpu->cd.mips.gpr[RS] = addrs[i];
		cpu->cd.mips.gpr[5] = OLD_WORD;
		test_exceptions("pref", 0xcc850000, -1);
		CHECK_EQ(cpu->cd.mips.gpr[5], OLD_WORD);
	}
}


/*
 *  dins, dinsm, and dinsu, for all bit fields (MIPS64 Architecture For
 *  Programmers, vol. II, rev 2.50, p. 140 to 145).
 */
static void test_dins(void)
{
	static const uint64_t rs = 0x0123456789abcdefULL;
	static const uint64_t rt = 0xfedcba9876543210ULL;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int level = cpu->cd.mips.cpu_type.isa_level;
	int msb, lsb, i;

	if (level < 32)
		return;

	if (level == 32 || !is_release2()) {
		gpr[6] = OLD_WORD;
		test_exceptions("dinsm", 0x7c863905, EXCEPTION_RI);
		test_exceptions("dinsu", 0x7c863906, EXCEPTION_RI);
		test_exceptions("dins", 0x7c863907, EXCEPTION_RI);
		CHECK_EQ(gpr[6], OLD_WORD);
		return;
	}

	for (msb = 0; msb < 64; msb++)
		for (lsb = 0; lsb <= msb; lsb++) {
			/*  dins $6,$4,...  */
			uint32_t iword = 0x7c860000 | (msb & 31) << 11 |
			    (lsb & 31) << 6 | (msb < 32 ? 7 : lsb < 32 ? 5 : 6);
			uint64_t expected = rt;

			for (i = lsb; i <= msb; i++) {
				expected &= ~(1ULL << i);
				expected |= ((rs >> (i - lsb)) & 1) << i;
			}

			gpr[RS] = rs;
			gpr[6] = rt;
			test_exception("dins", iword, CODE, 0, 0, -1);
			CHECK_EQ(gpr[6], expected);
		}

	/*  To $0, and lsb > msb, which is "unpredictable":  */
	test_exception("dins", 0x7c803907, CODE, 0, 0, -1);
	test_exception("dins", 0x7c860fc7, CODE, 0, 0, -1);
	test_exception("dinsu", 0x7c8607c6, CODE, 0, 0, -1);
	CHECK_EQ(gpr[0], 0);
}


/*
 *  Virtual addresses for the pages of CODE and DATA. In the TLB, only those
 *  mapped with these functions are valid. (run() removes old translations.)
 */
#define	USER_CODE	0x400000
#define	DATA		(KSEG0 + 0x30000)
#define	USER_DATA	0x500000

static void clear_tlb(void)
{
	struct mips_coproc *cp0 = cpu->cd.mips.coproc[0];

	memset(cp0->tlbs, 0, cp0->nr_of_tlbs * sizeof(cp0->tlbs[0]));
}


static void map_page(int entry, uint64_t vaddr, uint64_t paddr, int valid,
	int dirty)
{
	struct mips_tlb *tlb = &cpu->cd.mips.coproc[0]->tlbs[entry];
	uint64_t flags = (valid ? ENTRYLO_V : 0) | (dirty ? ENTRYLO_D : 0);

	tlb->hi = vaddr;
	if (cpu->cd.mips.cpu_type.mmu_model == MMU3K)
		tlb->lo0 = paddr | (valid ? R2K3K_ENTRYLO_V : 0) |
		    (dirty ? R2K3K_ENTRYLO_D : 0) | R2K3K_ENTRYLO_G;
	else if (cpu->cd.mips.cpu_type.rev == MIPS_R4100) {
		/*  4 KB pages; the PFN is for 1 KB:  */
		tlb->mask = 0x1800;
		tlb->lo0 = (paddr >> 10) << 6 | flags | ENTRYLO_G;
		tlb->lo1 = tlb->lo0;
	} else {
		tlb->hi |= TLB_G;
		tlb->lo0 = (paddr >> 12) << 6 | flags;
		tlb->lo1 = tlb->lo0;
	}
}


static void map_user_code(void)
{
	clear_tlb();
	map_page(1, USER_CODE, CODE - KSEG0, 1, 0);
}


static uint32_t user_mode(void)
{
	return cpu->cd.mips.cpu_type.exc_model == EXC3K ? MIPS1_SR_KU_CUR :
	    KSU_USER << STATUS_KSU_SHIFT;
}


/*
 *  Coprocessor 0 is usable in kernel mode, or if CU0 is set in Status (R4000, p.
 *  140, A-61, and A-109; IDT R30xx Family Software Reference Manual, p. 3-5 and
 *  3-6). A read to $0 does everything but the write to the register.
 */
static void test_cop0_usable(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		is_64bit;
	} tests[] = {
		{ "mfc0 $5,status",	0x40056000, 0 },
		{ "mfc0 $5,count",	0x40054800, 0 },
		{ "mfc0 $5,random",	0x40050800, 0 },
		{ "mfc0 $5,config,1",	0x40058001, 0 },
		{ "dmfc0 $5,status",	0x40256000, 1 },
		{ "dmfc0 $5,count",	0x40254800, 1 },
		{ "dmfc0 $5,config,1",	0x40258001, 1 },
		{ "cfc0 $5,$12",	0x40456000, 0 },
		{ "mtc0 $5,context",	0x40852000, 0 },
		{ "dmtc0 $5,context",	0x40a52000, 1 },
	};
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int is_r3k = cpu->cd.mips.cpu_type.exc_model == EXC3K;
	uint32_t user = user_mode();
	int no_dmfc0 = cpu->is_32bit || cpu_in(" R5900 TX7901 ");
	uint64_t old;
	size_t i;
	int bd, to_zero;

	map_user_code();

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
	for (to_zero = 0; to_zero <= 1; to_zero++)
	for (bd = 0; bd <= 1; bd++) {
		const char *name = tests[i].name;
		uint32_t iword = tests[i].iword;
		int ok = (tests[i].is_64bit && no_dmfc0) ||
		    (tests[i].iword == 0x40456000 && !cpu_in(" Allegrex ")) ?
		    EXCEPTION_RI : -1;

		if (to_zero)
			iword &= ~0x1f0000;

		/*  User mode:  */
		gpr[5] = OLD_WORD;
		cop0[COP0_CONTEXT] = 0;
		cpu->cd.mips.count_register_read_count = 0;
		test_exception_at(name, iword, CODE, USER_CODE, bd, user | CU1,
		    EXCEPTION_CPU);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >> CAUSE_CE_SHIFT,
		    0);
		CHECK_EQ(gpr[5], OLD_WORD);
		CHECK_EQ(cop0[COP0_CONTEXT], 0);
		CHECK_EQ(cpu->cd.mips.count_register_read_count, 0);

		/*  User mode with CU0:  */
		test_exception_at(name, iword, CODE, USER_CODE, bd, user | CU0,
		    ok);

		/*  Kernel mode, also with a program in kuseg:  */
		test_exception(name, iword, CODE, bd, 0, ok);
		test_exception_at(name, iword, CODE, USER_CODE, bd, 0, ok);

		/*  KSU is user, but it is kernel mode because of EXL:  */
		if (!is_r3k && ok == -1) {
			put(CODE, iword);
			put_loop(CODE + 4);
			run(CODE, user | STATUS_EXL);
			CHECK(cpu->running);
			CHECK(in_loop(CODE + 4));
		}

		CHECK_EQ(gpr[0], 0);
		gpr[0] = 0;
	}

	/*  Reads with a side effect in the emulator:  (On the others, run_instr()
	    sets Count itself.)  */
	if (is_r3k) {
		cpu->cd.mips.count_register_read_count = 0;
		test_exception("mfc0 $0,count", 0x40004800, CODE, 0, 0, -1);
		CHECK_EQ(cpu->cd.mips.count_register_read_count, 1);

		old = cop0[COP0_RANDOM];
		test_exception("mfc0 $0,random", 0x40000800, CODE, 0, 0, -1);
		CHECK(cop0[COP0_RANDOM] != old);
	}

	/*  Registers that the emulator doesn't have, to $0:  */
	test_exception("mfc0 $0,$7", 0x40003800, CODE, 0, 0, -1);
	test_exception("mfc0 $0,$31,7", 0x4000f807, CODE, 0, 0, -1);
	test_exception("mfc0 $0,config,5", 0x40008005, CODE, 0, 0, -1);
}


/*  An instruction in user mode, without and then with CU0.  */
static void test_user_mode(const char *name, uint32_t iword, int bd,
	int exccode_with_cu0)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;

	test_exception_at(name, iword, CODE, USER_CODE, bd, user_mode() | CU1,
	    EXCEPTION_CPU);
	CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >> CAUSE_CE_SHIFT, 0);
	if (exccode_with_cu0 != 0)
		test_exception_at(name, iword, CODE, USER_CODE, bd,
		    user_mode() | CU0, exccode_with_cu0);
}


/*
 *  wait is in MIPS32/64, and on the R5000 (VR5000/VR10000 Instruction manual, p.
 *  207), R4650 (IDT79R4640/R4650 Hardware User's Manual, p. A-151), RM7000 (RM7000A
 *  data sheet, section 4.36), and RM5200.
 */
static int has_wait(void)
{
	return cpu->cd.mips.cpu_type.isa_level >= 32 ||
	    cpu_in(" R5000 R4650 RM7000 RM5200 ");
}


/*
 *  Coprocessor 0 instructions that a CPU doesn't have, or the emulator doesn't.
 *  In user mode, all are Coprocessor Unusable. The others are reserved (R4000, p.
 *  A-48, A-50, A-181, and A-182; MIPS32, vol. II-A, rev 3.02, tables A.11 and
 *  A.12; VR4100 Series Architecture User's Manual, p. 384; TX79 Core
 *  Architecture User's Manual, p. C-41, C-42).
 *
 *  bc0f and bc0t: reserved on the R5000 and R10000 (VR5000/VR10000 Instruction
 *  manual, p. 13), and not in MIPS32.
 */
#define	RELEASE2	" 4KEc 24KEc 5KE "
#define	HAS_BC0		" R4400 VR4121 VR4181 R5900 TX7901 R4650 VR5432 R6000 " \
			"Allegrex "

static void test_cop0_opcodes(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		const char	*ok;	/*  CPUs where it works,  */
		const char	*stop;	/*  or stops the emulator  */
	} tests[] = {
		{ "cfc0",	0x40456000, " Allegrex ", "" },
		{ "ctc0",	0x40c56000, "", " Allegrex " },
		{ "ctc0 $0",	0x40c06000, "", " Allegrex " },
		{ "rs = 3",	0x40656000, "", "" },
		{ "rs = 7",	0x40e56000, "", "" },
		{ "rs = 9",	0x41256000, "", "" },
		{ "rdpgpr",	0x41452800, "", RELEASE2 },
		{ "dmt",	0x41650bc1, "", RELEASE2 },
		{ "rs = 12",	0x41856000, "", "" },
		{ "rs = 13",	0x41a56000, "", "" },
		{ "wrpgpr",	0x41c52800, "", RELEASE2 },
		{ "rs = 15",	0x41e56000, "", "" },
		{ "bc0f",	0x41000003, " R3000 TX3920 ", HAS_BC0 },
		{ "bc0fl",	0x41020003, " TX3920 ", HAS_BC0 },
		{ "bc0 rt = 4",	0x41040003, "", "" },
		{ "bc0 rt = 8",	0x41080003, "", "" },
		{ "function 0",	0x42000000, "", "" },
		{ "suspend",	0x42000022, "", " VR4121 VR4181 " },
		{ "hibernate",	0x42000023, "", " VR4121 VR4181 " },
		{ "ei (R5900)",	0x42000038, " R5900 ", " TX7901 " },
		{ "di (R5900)",	0x42000039, " R5900 ", " TX7901 " },
		{ "0x3f",	0x4200003f, "", "" },
	};
	uint64_t *gpr = cpu->cd.mips.gpr;
	size_t i;
	int bd;

	map_user_code();

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		const char *name = tests[i].name;
		uint32_t iword = tests[i].iword;
		int ok = cpu_in(tests[i].ok), stop = cpu_in(tests[i].stop);

		gpr[5] = OLD_WORD;
		for (bd = 0; bd <= 1; bd++) {
			/*  (A branch in a delay slot isn't implemented.)  */
			if (bd && ok && (iword >> 21 & 31) == 8)
				continue;
			test_user_mode(name, iword, bd,
			    ok || stop ? 0 : EXCEPTION_RI);
			if (!ok && !stop)
				test_exception(name, iword, CODE, bd, 0,
				    EXCEPTION_RI);
		}
		CHECK_EQ(gpr[5], OLD_WORD);
		if (stop)
			test_stop(name, iword, 0);
	}

	/*  wait and standby would really wait:  */
	for (bd = 0; bd <= 1; bd++) {
		test_user_mode("wait", 0x42000020, bd, 0);
		test_user_mode("standby", 0x42000021, bd, 0);
		if (!has_wait())
			test_exception("wait", 0x42000020, CODE, bd, 0,
			    EXCEPTION_RI);
		if (!cpu_in(" VR4121 VR4181 "))
			test_exception("standby", 0x42000021, CODE, bd, 0,
			    EXCEPTION_RI);
	}
}


/*
 *  ei and di (MIPS32, vol. II-A, rev 3.02, p. 115 and 121).
 */
static void test_ei_di(void)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int bd, ei, ie, to_zero;

	map_user_code();

	for (ei = 0; ei <= 1; ei++)
	for (ie = 0; ie <= 1; ie++)
	for (to_zero = 0; to_zero <= 1; to_zero++)
	for (bd = 0; bd <= 1; bd++) {
		const char *name = ei ? "ei" : "di";
		uint32_t iword = 0x41606000 | (ei ? 0x20 : 0) |
		    (to_zero ? 0 : 5 << 16);
		uint32_t status = CU1 | (ie ? STATUS_IE : 0);

		gpr[5] = OLD_WORD;
		if (!is_release2()) {
			test_user_mode(name, iword, bd, EXCEPTION_RI);
			test_exception(name, iword, CODE, bd, 0, EXCEPTION_RI);
			CHECK_EQ(gpr[5], OLD_WORD);
			continue;
		}

		test_exception_at(name, iword, CODE, USER_CODE, bd,
		    user_mode() | status, EXCEPTION_CPU);
		CHECK_EQ(cop0[COP0_STATUS] & STATUS_IE, ie ? STATUS_IE : 0);
		CHECK_EQ(gpr[5], OLD_WORD);

		test_exception(name, iword, CODE, bd, status, -1);
		CHECK_EQ(cop0[COP0_STATUS] & STATUS_IE, ei ? STATUS_IE : 0);
		CHECK_EQ(gpr[5], to_zero ? OLD_WORD : status);
		CHECK_EQ(gpr[0], 0);

		test_exception_at(name, iword, CODE, USER_CODE, bd,
		    user_mode() | CU0 | status, -1);
		CHECK_EQ(cop0[COP0_STATUS] & STATUS_IE, ei ? STATUS_IE : 0);
	}
}


/*
 *  bc0f and bc0t on MIPS I: the condition is always true here. They jump over the
 *  loop after the delay slot, as in test_branch_likely(). An R2020's "bc0f ." is
 *  on other CPUs, too.
 */
static void test_bc0(void)
{
	static const uint32_t statuses[] = { 0, CU0 };
	size_t i;

	map_user_code();

	if (cpu_in(" R3000 TX3920 R4400 "))
		for (i = 0; i <= 1; i++)
			test_user_mode("bc0f .", 0x4100ffff, i, -1);

	if (!cpu_in(" R3000 TX3920 "))
		return;

	test_user_mode("bc0f", 0x41000003, 0, -1);
	test_exception("bc0f", 0x41000003, CODE, 0, 0, -1);
	test_user_mode("bc0t", 0x41010003, 0, 0);

	for (i = 0; i <= 1; i++) {
		uint64_t pc = i ? USER_CODE : CODE;

		put(CODE, 0x41010003);
		put(CODE + 4, 0x24050001);	/*  addiu $5,$0,1  */
		put_loop(CODE + 8);
		put_loop(CODE + 16);
		cpu->cd.mips.gpr[5] = 0;
		run(pc, statuses[i] | (i ? user_mode() : 0));
		CHECK(in_loop(pc + 16));
		CHECK_EQ(regval(cpu->cd.mips.gpr[5]), 1);
	}
}


/*
 *  wait has a code in bits 24..6 (MIPS32, vol. II-A, rev 3.02, p. 282), and the
 *  coprocessor 0 function is in bits 5..0 only (table A.12). The CPU is halted at
 *  the instruction, except on the SB-1, where it is a nop (SB-1 Core User Manual, p.
 *  13-178).
 */
static void test_wait_code(void)
{
	static const uint32_t codes[] = { 0, 1, 2, 3, 4, 0x40000, 0x7ffff };
	size_t i;

	map_user_code();

	for (i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
		uint32_t wait = 0x42000020 | (codes[i] << 6);
		uint32_t tlbp = 0x42000008 | (codes[i] << 6);

		test_user_mode("wait", wait, 0, has_wait() ? 0 : EXCEPTION_RI);
		if (cpu_in(" SB1 ")) {
			test_exceptions("wait", wait, -1);
			CHECK(!cpu->is_halted);
		} else if (has_wait()) {
			put(CODE, wait);
			put_loop(CODE + 4);
			cpu->is_halted = false;
			run(CODE, 0);
			CHECK(cpu->running);
			CHECK(cpu->is_halted);
			CHECK_EQ(regval(cpu->pc), regval(CODE));
			cpu->is_halted = false;
		} else
			test_exception("wait", wait, CODE, 0, 0, EXCEPTION_RI);

		test_exception("tlbp", tlbp, CODE, 0, 0, -1);
	}
}


/*
 *  rfe is reserved since MIPS III (R4000, p. A-182; VR10000 Series User's Manual,
 *  p. 327; MIPS32, vol. II-A, rev 3.02, table A.12), and eret on the TX39 (TX39
 *  Family Core Architecture User's Manual, p. 197). deret is on the TX39, and not
 *  in MIPS32 without EJTAG.
 */
static void test_rfe_eret(void)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	int has_rfe = cpu_in(" R3000 R6000 TX3920 "), bd;

	map_user_code();

	for (bd = 0; bd <= 1; bd++) {
		test_user_mode("rfe", 0x42000010, bd,
		    has_rfe ? 0 : EXCEPTION_RI);
		test_exception("rfe", 0x42000010, CODE, bd, 0x3c,
		    has_rfe ? -1 : EXCEPTION_RI);
		if (has_rfe)
			CHECK_EQ(cop0[COP0_STATUS] & 0xf, 0xf);

		test_user_mode("eret", 0x42000018, bd,
		    has_rfe ? EXCEPTION_RI : 0);
		if (has_rfe)
			test_exception("eret", 0x42000018, CODE, bd, 0,
			    EXCEPTION_RI);

		test_user_mode("deret", 0x4200001f, bd,
		    cpu_in(" TX3920 ") ? 0 : EXCEPTION_RI);
		if (!cpu_in(" TX3920 "))
			test_exception("deret", 0x4200001f, CODE, bd, 0,
			    EXCEPTION_RI);
	}
	if (cpu_in(" TX3920 "))
		test_stop("deret", 0x4200001f, 0);

	if (!has_rfe) {
		cpu->cd.mips.gpr[5] = CODE + 16;
		put(CODE, 0x40857000);		/*  mtc0 $5,epc  */
		put(CODE + 4, 0x42000018);	/*  eret  */
		put_loop(CODE + 8);
		put_loop(CODE + 16);
		run(CODE, STATUS_EXL);
		CHECK(in_loop(CODE + 16));
		CHECK_EQ(cop0[COP0_STATUS] & STATUS_EXL, 0);
	}
}


/*
 *  cache is Coprocessor Unusable in user mode (VR5000/VR10000 Instruction manual,
 *  p. 72; TX39 Family Core Architecture User's Manual, p. 133). It is reserved in
 *  MIPS I (ISA, table A-37), but not on the TX39 (p. 196). When it does nothing,
 *  it doesn't break the link of an ll, either. The address may be unaligned (MIPS32,
 *  vol. II-A, rev 3.02, p. 92).
 */
static void test_cache(void)
{
	static const uint32_t iwords[] = { 0xbc800000, 0xbc810000, 0xbc950010,
	    0xbc950001 };
	int bd, has_cache = !cpu_in(" R3000 ");
	size_t i;

	map_user_code();
	map_page(2, USER_DATA, DATA - KSEG0, 1, 0);
	cpu->cd.mips.gpr[RS] = USER_DATA;

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++)
	for (bd = 0; bd <= 1; bd++) {
		cpu->cd.mips.rmw = 1;
		if (has_cache)
			test_user_mode("cache", iwords[i], bd, 0);
		else
			test_exception_at("cache", iwords[i], CODE, USER_CODE,
			    bd, user_mode(), EXCEPTION_RI);
		CHECK_EQ(cpu->cd.mips.rmw, 1);

		test_exception("cache", iwords[i], CODE, bd, 0,
		    has_cache ? -1 : EXCEPTION_RI);
		CHECK_EQ(cpu->cd.mips.rmw, !has_cache);
		test_exception_at("cache", iwords[i], CODE, USER_CODE, bd,
		    user_mode() | CU0, has_cache ? -1 : EXCEPTION_RI);
	}
	cpu->cd.mips.rmw = 0;
}


/*
 *  Address and TLB exceptions of cache are those of a load, for index operations,
 *  too, and never TLB Modified (R4000, p. A-43; VR5000/VR10000 Instruction manual,
 *  p. 72; MIPS32, vol. II-A, rev 3.02, p. 92 and 96). But on the R5900 and TX79,
 *  only some operations cause them (EE Core Instruction Set Manual, p. 294 to 313),
 *  on the SB-1 only the hit operations of the data cache cause TLB exceptions (SB-1 Core
 *  User Manual, p. 6-101 to 6-106), and on the TX39 none (TX39 Family Core Architecture User's
 *  Manual, p. 133 and 134).
 */
static const struct address_test {
	const char	*name;
	uint64_t	addr;
	int		mapped, valid, user;
	int		exccode;
} address_tests[] = {
	{ "refill",	USER_DATA, 0, 0, 0, EXCEPTION_TLBL },
	{ "invalid",	USER_DATA, 1, 0, 0, EXCEPTION_TLBL },
	{ "not dirty",	USER_DATA, 1, 1, 0, -1 },
	{ "unaligned",	USER_DATA + 5, 1, 1, 0, -1 },
	{ "user, ok",	USER_DATA, 1, 1, 1, -1 },
	{ "user, kseg0", DATA, 1, 1, 1, EXCEPTION_ADEL },
};
#define	N_ADDRESS_TESTS	(sizeof(address_tests) / sizeof(address_tests[0]))

/*  Runs an instruction whose offset field is -16, and base register RS:  */
static void test_address(const char *name, uint32_t iword,
	const struct address_test *t, int bd, uint32_t user_status, int exccode)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	int failed = unit_n_failed;

	map_user_code();
	if (t->mapped)
		map_page(2, USER_DATA, DATA - KSEG0, t->valid, 0);

	cpu->cd.mips.gpr[RS] = t->addr + 16;
	cop0[COP0_BADVADDR] = 0;
	if (!t->mapped && exccode >= 0) {
		/*  This one has a handler of its own:  */
		put(CODE, bd ? B_3 : iword);
		put(CODE + 4, bd ? iword : NOP);
		put_loop(CODE + 8);
		put_loop(CODE + 16);
		run(CODE, 0);
		CHECK(in_loop(KSEG0));
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_EXCCODE_MASK) >>
		    CAUSE_EXCCODE_SHIFT, exccode);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_BD) != 0, bd);
		CHECK_EQ(regval(cop0[COP0_EPC]), regval(CODE));
	} else
		test_exception_at(name, iword, CODE,
		    t->user ? USER_CODE : CODE, bd,
		    t->user ? user_mode() | user_status : 0, exccode);

	CHECK_EQ(regval(cop0[COP0_BADVADDR]),
	    exccode >= 0 ? regval(t->addr) : 0);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s 0x%08" PRIx32 ", %s, delay slot: %i\n",
		    cpu->cd.mips.cpu_type.name, name, iword, t->name, bd);
}

static void test_cache_exceptions(void)
{
	int op, bd, none = cpu_in(" R3000 TX3920 R6000 Allegrex ");
	size_t i;

	if (cpu_in(" R3000 "))
		return;

	for (op = 0; op < 32; op++)
	for (i = 0; i < N_ADDRESS_TESTS; i++)
	for (bd = 0; bd <= 1; bd++) {
		int exccode = address_tests[i].exccode;

		if (none || (cpu_in(" R5900 TX7901 ") && op != 0x0b &&
		    op != 0x0e && op != 0x12 && op != 0x18 && op != 0x1a &&
		    op != 0x1c) || (cpu_in(" SB1 ") && op != 0x11 &&
		    op != 0x15 && op != 0x19 && exccode != EXCEPTION_ADEL))
			exccode = -1;

		/*  cache op,-16($4)  */
		cpu->cd.mips.rmw = 1;
		test_address("cache", 0xbc80fff0 | (op << 16),
		    &address_tests[i], bd, CU0, exccode);
		CHECK_EQ(cpu->cd.mips.rmw, exccode >= 0);
	}
	cpu->cd.mips.rmw = 0;

	/*  The same in 64-bit user mode: cache 0,0($4)  */
	if (!cpu_in(" SB1 "))
		return;
	map_user_code();
	cpu->cd.mips.gpr[RS] = 0xffffffffffULL;
	test_exception_at("cache, xuseg", 0xbc800000, CODE, USER_CODE, 0,
	    user_mode() | CU0 | STATUS_UX, -1);
	cpu->cd.mips.gpr[RS] = 0x8000000000000000ULL;
	test_exception_at("cache, xkphys", 0xbc800000, CODE, USER_CODE, 0,
	    user_mode() | CU0 | STATUS_UX, EXCEPTION_ADEL);
}


/*
 *  synci, in release 2. It doesn't need coprocessor 0, and its address is that of a
 *  load (MIPS32, vol. II-A, rev 3.02, p. 259 and 260).
 */
static void test_synci(void)
{
	uint64_t *gpr = cpu->cd.mips.gpr;
	size_t i;
	int bd;

	if (!is_release2()) {
		test_exceptions("synci", 0x049ffff0, EXCEPTION_RI);
		return;
	}

	for (i = 0; i < N_ADDRESS_TESTS; i++)
		for (bd = 0; bd <= 1; bd++)
			test_address("synci", 0x049ffff0, &address_tests[i],
			    bd, 0, address_tests[i].exccode);

	/*  Code which changes itself, after it has been executed:  */
	put(CODE, 0x24050001);		/*  addiu $5,$0,1  */
	put(CODE + 4, 0x14c00005);	/*  bne $6,$0,CODE+0x1c  */
	put(CODE + 8, 0x24060001);	/*  addiu $6,$0,1  */
	put(CODE + 12, 0xac870000);	/*  sw $7,0($4)  */
	put(CODE + 16, 0x049f0000);	/*  synci 0($4)  */
	put(CODE + 20, 0x1000fffa);	/*  b CODE  */
	put(CODE + 24, NOP);
	put_loop(CODE + 28);
	gpr[RS] = CODE;
	gpr[5] = gpr[6] = 0;
	gpr[7] = 0x24050002;		/*  addiu $5,$0,2  */
	run(CODE, 0);
	CHECK(in_loop(CODE + 28));
	CHECK_EQ(regval(gpr[5]), 2);
}


/*  An exception in kernel and in user mode. For coproc, see below.  */
static void test_undefined(const char *name, uint32_t iword, int coproc)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	int bd;

	for (bd = 0; bd <= 1; bd++) {
		test_exception(name, iword, CODE, bd, 0,
		    coproc ? EXCEPTION_CPU : EXCEPTION_RI);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >> CAUSE_CE_SHIFT,
		    coproc);
		test_exception_at(name, iword, CODE, USER_CODE, bd,
		    user_mode(), coproc ? EXCEPTION_CPU : EXCEPTION_RI);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_CE_MASK) >> CAUSE_CE_SHIFT,
		    coproc);
	}
}


/*
 *  Loads and stores of coprocessors that don't exist are Coprocessor Unusable,
 *  where the opcode is one (ISA, tables A-37 to A-40, and p. A-190; VR4100 Series
 *  Architecture User's Manual, p. 383; TX39 Family Core Architecture User's
 *  Manual, p. 71 and 196; TX79 Core Architecture User's Manual, p. A-141; EE Core
 *  Instruction Set Manual, p. 396). ldc3 and sdc3 are only in MIPS II; they are ld
 *  and sd in MIPS III, and reserved in MIPS I. Others are reserved, such as jalx
 *  without MIPS16 (VR4100, p. 57), and SPECIAL2 functions in MIPS32 (vol. II-A,
 *  rev 3.02, tables A.2 and A.5), also sdbbp without EJTAG.
 */
static void test_undefined_opcodes(void)
{
	int level = cpu->cd.mips.cpu_type.isa_level;
	int has_cop3 = cpu_in(" R3000 R6000 ");
	int no_lwc2 = cpu_in(" TX3920 TX7901 R5900 ");
	int no_ldc2 = level < 2 || cpu_in(" TX7901 ");
	uint64_t *gpr = cpu->cd.mips.gpr;
	int f, i;

	map_user_code();
	gpr[RS] = DATA;
	put_mem(DATA, 8, 0x89abcdef01234567ULL);

	test_undefined("lwc2", 0xc8850000, no_lwc2 ? 0 : 2);
	test_undefined("swc2", 0xe8850000, no_lwc2 ? 0 : 2);
	test_undefined("ldc2", 0xd8850000, no_ldc2 ? 0 : 2);
	test_undefined("sdc2", 0xf8850000, no_ldc2 ? 0 : 2);
	test_undefined("swc3", 0xec850000, has_cop3 ? 3 : 0);
	test_undefined("0x1d", 0x74850000, 0);
	if (cpu->is_32bit) {
		test_undefined("ldc3", 0xdc850000, cpu_in(" R6000 ") ? 3 : 0);
		test_undefined("sdc3", 0xfc850000, cpu_in(" R6000 ") ? 3 : 0);
	}
	if (cpu_in(" R5900 TX7901 ")) {
		test_stop("lq", 0x78850000, 0);
		test_stop("sq", 0x7c850000, 0);
	} else
		test_undefined("0x1e", 0x78850000, 0);

	CHECK_EQ(get_mem(DATA, 8), 0x89abcdef01234567ULL);

	if (level < 32)
		return;

	for (f = 0; f < 0x40; f++) {
		/*  madd, maddu, mul, msub, msubu, clz, clo, dclz, and dclo:  */
		if ((f < 6 && f != 3) || (f >= 0x20 && f < 0x26 &&
		    f != 0x22 && f != 0x23))
			continue;

		/*  The other fields don't matter:  */
		for (i = 0; i <= 1; i++) {
			gpr[6] = OLD_WORD;
			test_undefined("special2", 0x70000000 |
			    (i ? 0x3ffffc0 : 0x853000) | f, 0);
			CHECK_EQ(gpr[6], OLD_WORD);
		}
	}
}


/*
 *  COP2 is reserved on the TX79 (User's Manual, p. A-141). The R10000 has a CU2 bit
 *  in Status, but no coprocessor 2: if it is set, all of its instructions are
 *  reserved (VR10000 Series User's Manual, p. 225 and 327). On the R4400, COP2
 *  instructions are nops then, also branches (p. 327).
 */
static void test_cop2(void)
{
	/*  mfc2, ctc2, bc2f, and another; lwc2, ldc2, swc2, and sdc2:  */
	static const uint32_t iwords[] = { 0x48051000, 0x48c51000, 0x49000003,
	    0x4a000001, 0xc8850000, 0xd8850000, 0xe8850000, 0xf8850000 };
	size_t i;
	int bd;

	map_user_code();
	cpu->cd.mips.gpr[RS] = DATA;

	for (i = 0; i < 4; i++)
		test_undefined("cop2", iwords[i], cpu_in(" TX7901 ") ? 0 : 2);

	if (cpu_in(" R4400 ")) {
		cpu->cd.mips.gpr[5] = OLD_WORD;
		for (i = 0; i < 4; i++)
			for (bd = 0; bd <= 1; bd++) {
				test_exception("cop2 with CU2", iwords[i], CODE,
				    bd, CU2, -1);
				test_exception_at("cop2 with CU2", iwords[i],
				    CODE, USER_CODE, bd, user_mode() | CU2, -1);
			}
		CHECK_EQ(cpu->cd.mips.gpr[5], OLD_WORD);
	}

	if (!cpu_in(" R10000 "))
		return;

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++)
		for (bd = 0; bd <= 1; bd++) {
			test_exception("cop2 with CU2", iwords[i], CODE, bd,
			    CU2, EXCEPTION_RI);
			test_exception_at("cop2 with CU2", iwords[i], CODE,
			    USER_CODE, bd, user_mode() | CU2, EXCEPTION_RI);
		}
}


/*
 *  Undefined SPECIAL3 functions in release 2 (MIPS64, vol. II, rev 2.50, tables
 *  A-6 and A-13; the others are "reserved"), and rdhwr (MIPS32, vol. II-A, rev
 *  3.02, p. 211). The 24KE has the DSP ASE (MIPS32, vol. IV-e, rev 1.00, tables
 *  5-3 and 5-5 to 5-11), which isn't implemented; its strings here are the rows of
 *  those tables, for sa = 0..31.
 */
static void test_special3(void)
{
	static const struct {
		int		function;
		const char	*ops;
	} dsp[] = {
		{ 0x0a, "x...x.x." "........" "........" "........" },
		{ 0x0c, "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" "xxxxxxxx" },
		{ 0x10, "xx..xxxx" "..xx..xx" "xxx.x.xx" "....xx.x" },
		{ 0x11, "xxxxxxx." "xxxxx.xx" "....xx.." "........" },
		{ 0x12, "..xxxxxx" ".xxxxx.." ".x......" "...xxxxx" },
		{ 0x13, "xxxx...." "xxxxxxxx" "....xxxx" "........" },
		{ 0x30, "...xxxxx" "...xxx.x" "x.x.x.x." "........" },
		{ 0x38, "xxxxxxxx" "..xx..xx" "..xx...." "..xx...x" },
	};
	uint64_t *gpr = cpu->cd.mips.gpr;
	int f, sa, rd;
	size_t i;

	if (!is_release2())
		return;

	map_user_code();
	gpr[RS] = DATA;
	gpr[5] = gpr[6] = OLD_WORD;

	for (f = 0x08; f < 0x40; f++)
	for (sa = 0; sa < 32; sa++) {
		uint32_t iword = 0x7c853000 | (sa << 6) | f;
		int stop = 0;

		/*  wsbh, seb, and seh; dsbh and dshd; rdhwr:  */
		if ((f == 0x20 && (sa == 2 || sa == 16 || sa == 24)) ||
		    (f == 0x24 && (sa == 2 || sa == 5)) || f == 0x3b)
			continue;

		if (cpu_in(" 24KEc "))
			for (i = 0; i < sizeof(dsp) / sizeof(dsp[0]); i++)
				if (f == dsp[i].function)
					stop = dsp[i].ops[sa] == 'x';

		if (stop)
			test_stop("special3", iword, 0);
		else
			test_undefined("special3", iword, 0);
	}

	/*  The rs field of these isn't decoded:  */
	for (i = 0; i <= 1; i++) {
		uint32_t rs = i ? 31 << 21 : 0;

		gpr[5] = 0x12348680;
		test_exceptions("wsbh", 0x7c0530a0 | rs, -1);
		CHECK_EQ(regval(gpr[6]), 0x34128086);
		test_exceptions("seb", 0x7c053420 | rs, -1);
		CHECK_EQ(regval(gpr[6]), regval(sign_extend(0xffffff80)));
		test_exceptions("seh", 0x7c053620 | rs, -1);
		CHECK_EQ(regval(gpr[6]), regval(sign_extend(0xffff8680)));
		test_exceptions("dsbh", 0x7c0530a4 | rs,
		    cpu->is_32bit ? EXCEPTION_RI : -1);
		if (!cpu->is_32bit)
			CHECK_EQ(gpr[6], 0x34128086);
		test_exceptions("dshd", 0x7c053164 | rs,
		    cpu->is_32bit ? EXCEPTION_RI : -1);
		if (!cpu->is_32bit)
			CHECK_EQ(gpr[6], 0x8680123400000000ULL);
	}
	gpr[5] = gpr[6] = OLD_WORD;

	for (rd = 4; rd < 32; rd++) {
		test_undefined("rdhwr $5", 0x7c05003b | (rd << 11), 0);
		test_undefined("rdhwr $0", 0x7c00003b | (rd << 11), 0);
	}
	CHECK_EQ(gpr[5], OLD_WORD);
	CHECK_EQ(gpr[6], OLD_WORD);
}


/*
 *  rdhwr (MIPS32, vol. II-A, rev 3.02, p. 211 and 212), and the HWREna register,
 *  which permits it in user mode without CU0 (MIPS64, vol. III, rev 3.12, p. 127).
 */
static void test_rdhwr(void)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	uint32_t config1 = cpu->cd.mips.cop0_config_select1;
	uint32_t il = 2 << ((config1 >> 19) & 7), dl = 2 << ((config1 >> 10) & 7);
	uint32_t user = user_mode();
	uint32_t expected[4] = { 0, il < dl ? il : dl, 0, 1 };
	int nr, mask, bd;

	if (!is_release2())
		return;

	map_user_code();
	CHECK_EQ(expected[1], cpu_in(" 4KEc ") ? 16 : 32);

	/*  Bits of registers that don't exist can't be set:  */
	gpr[5] = -1;
	test_exception("mtc0 $5,$7", 0x40853800, CODE, 0, 0, -1);
	test_exception("mfc0 $6,$7", 0x40063800, CODE, 0, 0, -1);
	CHECK_EQ(gpr[6], 0xf);
	gpr[5] = 0;
	test_exception("mtc0 $5,$7,1", 0x40853801, CODE, 0, 0, -1);
	test_exception("mfc0 $6,$7", 0x40063800, CODE, 0, 0, -1);
	CHECK_EQ(gpr[6], 0xf);

	for (nr = 0; nr < 4; nr++)
	for (mask = 0; mask < 16; mask++)
	for (bd = 0; bd <= 1; bd++) {
		uint32_t iword = 0x7c05003b | (nr << 11);
		int ok = mask >> nr & 1, i;

		gpr[5] = mask;
		test_exception("mtc0 $5,$7", 0x40853800, CODE, 0, 0, -1);

		gpr[5] = OLD_WORD;
		test_exception_at("rdhwr $5", iword, CODE, USER_CODE, bd, user,
		    ok ? -1 : EXCEPTION_RI);
		if (!ok)
			CHECK_EQ(gpr[5], OLD_WORD);
		test_exception_at("rdhwr $0", 0x7c00003b | (nr << 11), CODE,
		    USER_CODE, bd, user, ok ? -1 : EXCEPTION_RI);
		CHECK_EQ(gpr[0], 0);

		/*  Kernel mode, and CU0:  */
		for (i = 0; i <= 1; i++) {
			gpr[5] = OLD_WORD;
			test_exception_at("rdhwr $5", iword, CODE,
			    i ? USER_CODE : CODE, bd, i ? user | CU0 : 0, -1);
			if (nr == 2)	/*  CC  */
				CHECK(gpr[5] != OLD_WORD);
			else
				CHECK_EQ(gpr[5], expected[nr]);
		}
	}

	/*  CCRes, if count runs at half the speed of the CPU:  */
	cpu->cd.mips.count_half_speed = true;
	test_exception("rdhwr $5,$3", 0x7c05183b, CODE, 0, 0, -1);
	CHECK_EQ(gpr[5], 2);
	cpu->cd.mips.count_half_speed = false;

	/*  A reset clears HWREna:  */
	CHECK_EQ(cop0[7], 0xf);
	mips_cpu_reset(cpu);
	CHECK_EQ(cop0[7], 0);
}


/*
 *  A DECstation has a coprocessor 3, a write buffer. Instructions for it are
 *  Coprocessor Unusable without CU3 in Status (ISA, p. A-190), also in kernel mode
 *  (IDT R30xx Family Software Reference Manual, p. 3-5 and 3-6). With CU3, bc3f and
 *  bc3t work, as in test_bc0(), and the others aren't implemented. With an R4400,
 *  they are reserved.
 */
static void test_cop3(void)
{
	static const uint32_t iwords[] = { 0x4c056000, 0x4c856000, 0x4e000001,
	    0x4d000003, 0x4d010003, 0x4d00ffff };
	uint64_t *gpr = cpu->cd.mips.gpr;
	size_t i;
	int j;

	if (!cpu_in(" R3000 R4400 "))
		return;

	map_user_code();
	cpu->cd.mips.coproc[3] = mips_coproc_new(cpu, 3);

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++) {
		if (cpu_in(" R4400 ")) {
			test_undefined("cop3", iwords[i], 0);
			continue;
		}
		test_undefined("cop3", iwords[i], 3);
		if (i < 3)
			test_stop("cop3", iwords[i], CU3);
	}

	/*  bc3t at the end of a page, too; in kernel and user mode:  */
	for (i = 0; i < 4 && cpu_in(" R3000 "); i++) {
		uint64_t addr = CODE + (i & 1 ? 0xffc : 0x100);
		uint64_t pc = i & 2 ? addr - CODE + USER_CODE : addr;
		uint32_t status = CU3 | (i & 2 ? user_mode() : 0);

		if (i & 1)
			map_page(2, USER_CODE + 0x1000, CODE - KSEG0 + 0x1000,
			    1, 0);
		for (j = 0; j <= 1; j++) {
			test_exception_at("bc3f .", 0x4d00ffff, addr, pc, j,
			    status, -1);
			test_exception_at("bc3f", 0x4d000003, addr, pc, j,
			    status, -1);
		}

		put(addr, 0x4d010003);
		put(addr + 4, 0x24a50001);	/*  addiu $5,$5,1  */
		put_loop(addr + 8);
		put_loop(addr + 16);
		gpr[5] = 0;
		run(pc, status);
		CHECK(in_loop(pc + 16));
		CHECK_EQ(regval(gpr[5]), 1);
	}

	free(cpu->cd.mips.coproc[3]);
	cpu->cd.mips.coproc[3] = NULL;
}


/*
 *  The VR5432's dbreak is reserved unless DME is set in Status, and then enters
 *  Debug mode, which isn't implemented. mfdr, mtdr, and dret are reserved outside
 *  of Debug mode (User's Manual, vol. 2, p. 393, 744, 745, and 747).
 */
static void test_vr5432_debug(void)
{
	static const uint32_t dbreak = 0x7000003f;
	static const uint32_t iwords[] = {
	    0x7005083d, 0x7085083d, 0x7000003e };	/*  mfdr, mtdr, dret  */
	uint32_t dme = 0x01000000;
	size_t i;

	if (!cpu_in(" VR5432 "))
		return;

	map_user_code();
	cpu->cd.mips.gpr[5] = OLD_WORD;

	test_undefined("dbreak", dbreak, 0);
	test_stop("dbreak", dbreak, dme);
	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++) {
		test_undefined("mfdr, mtdr, dret", iwords[i], 0);
		test_exception("mfdr, mtdr, dret", iwords[i], CODE, 0, dme,
		    EXCEPTION_RI);
	}
	CHECK_EQ(cpu->cd.mips.gpr[5], OLD_WORD);
}


/*
 *  lwu is a 64-bit instruction (ISA, p. A-104, and table A-41).
 */
static void test_lwu(void)
{
	uint64_t *gpr = cpu->cd.mips.gpr;

	put_mem(DATA, 4, 0x89abcdef);
	gpr[RS] = DATA;
	gpr[5] = OLD_WORD;
	test_exceptions("lwu", 0x9c850000, cpu->is_32bit ? EXCEPTION_RI : -1);
	CHECK_EQ(gpr[5], cpu->is_32bit ? OLD_WORD : 0x89abcdef);
	test_exceptions("lwu $0", 0x9c800000,
	    cpu->is_32bit ? EXCEPTION_RI : -1);
	CHECK_EQ(gpr[0], 0);
}


/*
 *  ext, dext, dextm, and dextu, for all bit fields. Where a field ends after the
 *  last bit, the result is "unpredictable" (MIPS32, vol. II-A, rev 3.02, p. 123);
 *  the emulator gives 0 for the missing bits.
 */
static void test_ext(void)
{
	static const uint64_t rs = 0x89abcdef87654321ULL;
	int is_64bit, msbd, lsb;

	if (!is_release2() && !cpu_in(" Allegrex "))
		return;

	for (is_64bit = 0; is_64bit <= !cpu->is_32bit; is_64bit++) {
		int n = is_64bit ? 64 : 32;

		for (msbd = 0; msbd < n; msbd++)
		for (lsb = 0; lsb < n; lsb++) {
			/*  ext $6,$4,...  */
			uint32_t iword = 0x7c860000 | (msbd & 31) << 11 |
			    (lsb & 31) << 6 | (!is_64bit ? 0 :
			    msbd >= 32 ? 1 : lsb >= 32 ? 2 : 3);
			uint64_t expected = 0;
			int i;

			/*  (There is no instruction for both.)  */
			if (msbd >= 32 && lsb >= 32)
				continue;

			for (i = 0; i <= msbd && lsb + i < n; i++)
				expected |= ((rs >> (lsb + i)) & 1) << i;
			if (!is_64bit)
				expected = sign_extend(expected);

			CHECK_EQ(result_of("ext", iword, is_64bit ? rs :
			    sign_extend(rs), 0), regval(expected));
		}
	}
}


/*
 *  ll and lld write the physical address to LLAddr (R4000, p. 93; SB-1 User's
 *  Manual, p. 127), but not on the R10000, where it is a scratch register (VR10000
 *  Series User's Manual, p. 231).
 */
static void test_lladdr(void)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t paddr = DATA - KSEG0 + 0x120;
	uint64_t expected = cpu_in(" R10000 ") ? 0x1234 :
	    cpu_in(" SB1 ") ? paddr : paddr >> 4;
	int is_64bit, mapped;

	if (!cpu_in(" R4400 R10000 R5000 4KEc 5KE SB1 "))
		return;

	clear_tlb();
	map_page(2, USER_DATA, DATA - KSEG0, 1, 0);

	for (is_64bit = 0; is_64bit <= !cpu->is_32bit; is_64bit++)
	for (mapped = 0; mapped <= 1; mapped++) {
		cpu->cd.mips.gpr[RS] = (mapped ? USER_DATA : DATA) + 0x120;
		cop0[COP0_LLADDR] = 0x1234;
		test_exception("ll", is_64bit ? 0xd0850000 : 0xc0850000, CODE,
		    0, 0, -1);
		CHECK_EQ(regval(cop0[COP0_LLADDR]), expected);
	}
}


/*
 *  sc and scd translate the address first, so they can cause a TLB exception also
 *  if they fail (ISA, p. A-121 and A-124).
 */
static void test_sc_tlb(void)
{
	static const uint64_t old = 0x89abcdef01234567ULL;
	static const struct {
		const char	*name;
		int		mapped, valid, dirty;
		int		exccode;
	} tests[] = {
		{ "refill",	0, 0, 0, EXCEPTION_TLBS },
		{ "invalid",	1, 0, 0, EXCEPTION_TLBS },
		{ "modified",	1, 1, 0, EXCEPTION_MOD },
		{ "none",	1, 1, 1, -1 },
	};
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int is_64bit, bd, other_ll;
	size_t i;

	if (cpu->cd.mips.cpu_type.isa_level < 2 ||
	    cpu_in(" R5900 TX7901 VR4121 VR4181 "))
		return;

	for (is_64bit = 0; is_64bit <= !cpu->is_32bit; is_64bit++)
	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
	for (other_ll = 0; other_ll <= 1; other_ll++)
	for (bd = 0; bd <= 1; bd++) {
		uint32_t sc = is_64bit ? 0xf0850000 : 0xe0850000;
		int failed = unit_n_failed;

		clear_tlb();
		if (tests[i].mapped)
			map_page(2, USER_DATA, DATA - KSEG0, tests[i].valid,
			    tests[i].dirty);
		put_mem(DATA, 8, old);

		/*  Without an ll, or after one from another address:  */
		cpu->cd.mips.rmw = 0;
		gpr[RS] = DATA + 16;
		if (other_ll)
			test_exception("ll", 0xc0850000, CODE, 0, 0, -1);

		gpr[RS] = USER_DATA;
		gpr[5] = OLD_WORD;
		cop0[COP0_BADVADDR] = 0;
		if (!tests[i].mapped) {
			/*  This one has a handler of its own:  */
			put(CODE, bd ? B_3 : sc);
			put(CODE + 4, bd ? sc : NOP);
			put_loop(CODE + 8);
			put_loop(CODE + 16);
			run(CODE, 0);
			CHECK(in_loop(KSEG0));
			CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_EXCCODE_MASK) >>
			    CAUSE_EXCCODE_SHIFT, EXCEPTION_TLBS);
			CHECK_EQ(regval(cop0[COP0_EPC]), regval(CODE));
		} else
			test_exception("sc", sc, CODE, bd, 0,
			    tests[i].exccode);

		CHECK_EQ(cop0[COP0_BADVADDR],
		    tests[i].exccode >= 0 ? USER_DATA : 0);
		CHECK_EQ(gpr[5], tests[i].exccode >= 0 ? OLD_WORD : 0);
		CHECK_EQ(get_mem(DATA, 8), old);

		if (unit_n_failed != failed)
			printf("    ^ %s: failing %s, TLB exception: %s, "
			    "delay slot: %i\n", cpu->cd.mips.cpu_type.name,
			    is_64bit ? "scd" : "sc", tests[i].name, bd);
	}
	cpu->cd.mips.rmw = 0;
}


/*
 *  Multiplications in SPECIAL2 (op $6,$4,$5): in MIPS32/64; madd and maddu, which
 *  also write lo to rd, on the TX39 (TX39 Family Core Architecture User's Manual,
 *  p. 155, 156, and 197), R5900, and TX79; and mad, madu, and mul on the R4650
 *  (IDT79R4640/R4650 Hardware User's Manual, p. A-89, A-90, A-99, and A-154),
 *  RM5200, and RM7000 (RM7000A data sheet, p. 17 to 19).
 */
static void test_special2_mult(void)
{
	static const uint32_t values[][2] = {
		{ -2, 3 }, { 7, 9 }, { 0x7fffffff, 0x7fffffff },
		{ 0x80000000, 0x80000000 }, { 0xffffffff, 0xffffffff },
		{ 0x80000000, 0x7fffffff }, { 0x12345678, 0x9abcdef0 } };
	static const uint64_t accumulators[] = {
		0x0000000100000005ULL, 0x7fffffffffffffffULL,
		0x8000000000000000ULL, 0xffffffffffffffffULL };
	static const char *names[] = { "madd", "maddu", "mul", NULL, "msub",
		"msubu" };
	uint64_t *lo = &cpu->cd.mips.lo, *hi = &cpu->cd.mips.hi;
	int is_mips32 = cpu->cd.mips.cpu_type.isa_level >= 32;
	int has_mad = cpu_in(" R4650 RM5200 RM7000 ");
	int is_r5900 = cpu_in(" R5900 TX7901 ");
	int madd_writes_rd = is_r5900 || cpu_in(" TX3920 ");
	int f;
	size_t i, j;

	/*  (For the MMI instructions, see below.)  */
	if (cpu_in(" Allegrex "))
		return;

	for (f = 0; f < 6; f++) {
		int ok = is_mips32 || (has_mad && f <= 2) ||
		    (madd_writes_rd && f <= 1);

		if (names[f] == NULL || (is_r5900 && !ok))
			continue;
		if (!ok) {
			cpu->cd.mips.gpr[6] = *hi = *lo = OLD_WORD;
			test_exceptions(names[f], 0x70853000 | f,
			    EXCEPTION_RI);
			CHECK_EQ(cpu->cd.mips.gpr[6], OLD_WORD);
			CHECK_EQ(*lo, OLD_WORD);
			CHECK_EQ(*hi, OLD_WORD);
			continue;
		}

		for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
		for (j = 0; j < sizeof(accumulators) /
		    sizeof(accumulators[0]); j++) {
			uint64_t a = sign_extend(values[i][0]);
			uint64_t b = sign_extend(values[i][1]);
			uint64_t acc = accumulators[j], expected_rd;
			int failed = unit_n_failed, to_zero;

			if (f & 1)
				acc += (f & 4 ? -1ULL : 1) * ((uint64_t)
				    values[i][0] * values[i][1]);
			else if (f != 2)
				acc += (f & 4 ? -1ULL : 1) * (a * b);
			expected_rd = f == 2 ? sign_extend(a * b) :
			    madd_writes_rd ? sign_extend(acc) : OLD_WORD;

			for (to_zero = 0; to_zero <= 1; to_zero++) {
				uint64_t rd;

				*hi = sign_extend(accumulators[j] >> 32);
				*lo = sign_extend(accumulators[j]);
				rd = result_of(names[f], (to_zero ?
				    0x70850000 : 0x70853000) | f, a, b);
				CHECK_EQ(rd, to_zero ? OLD_WORD :
				    regval(expected_rd));
				/*  (After mul, hi and lo are undefined on the
				    R4650. They are unchanged here.)  */
				CHECK_EQ(regval(*hi),
				    regval(sign_extend(acc >> 32)));
				CHECK_EQ(regval(*lo),
				    regval(sign_extend(acc)));
			}

			if (unit_n_failed != failed)
				printf("    ^ %s: %s\n",
				    cpu->cd.mips.cpu_type.name, names[f]);
		}
	}

	/*  The rest of SPECIAL2, such as clz, is MIPS32:  */
	if (!is_mips32 && !is_r5900)
		test_exceptions("clz", 0x70803020, EXCEPTION_RI);
}


/*
 *  The R5900 and TX79 have MMI in the place of SPECIAL2 (EE Core Instruction Set
 *  Manual, p. 399 to 403; TX79 Core Architecture User's Manual, p. B-163 to B-165).
 *  The strings are the rows of the tables there. Most of the instructions stop the
 *  emulator; the others are reserved.
 */
static void test_mmi(void)
{
	/*  Bits 5..0:  */
	static const char mmi[] = "xx..x..." "xx......" "xxxx...." "xxxx...."
	    "xx......" "xx......" "xx..x.xx" "....x.xx";
	/*  Bits 10..6:  */
	static const struct {
		int		function;
		const char	*ops;
	} classes[] = {
		{ 0x08, "xxxx" "xxxx" "xxx." "...." "xxxx" "xxxx" "xxxx" "..xx" },
		{ 0x28, ".xxx" "xxxx" "..x." "...." "xxx." "xxx." "xxxx" "...." },
		{ 0x09, "x.xx" "x..." "xxx." "xxx." "xxxx" "xx.." "..xx" "xxxx" },
		{ 0x29, "x..x" "...." "xxx." "xxx." "..xx" "...." "..xx" "..x." },
		/*  pmfhl and pmthl (TX79, p. 5-22, B-102, and B-116):  */
		{ 0x30, "xxxx" "x..." "...." "...." "...." "...." "...." "...." },
		{ 0x31, "x..." "...." "...." "...." "...." "...." "...." "...." },
	};
	uint64_t *gpr = cpu->cd.mips.gpr;
	int f, sa;
	size_t i;

	if (!cpu_in(" R5900 TX7901 "))
		return;

	map_user_code();
	gpr[RS] = 0x0000000200000001ULL;
	gpr[5] = 0x0000000400000003ULL;

	for (f = 0; f < 0x40; f++)
	for (sa = 0; sa < 32; sa++) {
		uint32_t iword = 0x70853000 | (sa << 6) | f;
		int has = mmi[f] == 'x';

		for (i = 0; i < sizeof(classes) / sizeof(classes[0]); i++)
			if (f == classes[i].function)
				has = classes[i].ops[sa] == 'x';

		gpr[6] = OLD_WORD;
		if (!has) {
			test_undefined("mmi", iword, 0);
			CHECK_EQ(gpr[6], OLD_WORD);
		} else if (f == 0x08 && sa == 0x12) {
			test_exceptions("pextlw", iword, -1);
			CHECK_EQ(gpr[6], 0x0000000100000003ULL);
			CHECK_EQ(cpu->cd.mips.gpr_quadhi[6],
			    0x0000000200000004ULL);
		} else if (f == 0x29 && sa == 0x12) {
			test_exceptions("por", iword, -1);
			CHECK_EQ(gpr[6], 0x0000000600000003ULL);
		} else if (f > 1)	/*  (not madd and maddu)  */
			test_stop("mmi", iword, 0);
	}
}


/*
 *  An sc breaks the links of other CPUs to the same block of physical memory (ISA,
 *  p. A-120 and A-123), not to the same virtual address.
 */
static void test_two_cpus(struct machine *m)
{
	static const uint64_t old = 0x89abcdef01234567ULL;
	static const struct {
		const char	*name;
		uint64_t	addr0, addr1;	/*  on CPU 0 and 1  */
		uint64_t	paddr1;		/*  of USER_DATA on CPU 1  */
		int		breaks;
	} tests[] = {
		{ "same address",	DATA, DATA, 0, 1 },
		{ "same line",		DATA, DATA + 8, 0, 1 },
		{ "other line",		DATA, DATA + 0x400, 0, 0 },
		{ "kseg0 and kseg1",	DATA, DATA + 0x20000000, 0, 1 },
		{ "kseg0 and mapped",	DATA, USER_DATA, 0x30000, 1 },
		{ "mapped and kseg0",	USER_DATA, DATA, 0x34000, 1 },
		{ "same page, twice",	USER_DATA, USER_DATA, 0x30000, 1 },
		{ "other page",		USER_DATA, USER_DATA, 0x34000, 0 },
	};
	int is_64bit;
	size_t i;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
	for (is_64bit = 0; is_64bit <= !m->cpus[0]->is_32bit; is_64bit++) {
		uint32_t ll = is_64bit ? 0xd0850000 : 0xc0850000;
		uint32_t sc = is_64bit ? 0xf0850000 : 0xe0850000;
		int failed = unit_n_failed, j;

		for (j = 1; j >= 0; j--) {
			cpu = m->cpus[j];
			clear_tlb();
			map_page(2, USER_DATA, j ? tests[i].paddr1 :
			    DATA - KSEG0, 1, 1);
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
			cpu->cd.mips.gpr[RS] = j ? tests[i].addr1 :
			    tests[i].addr0;
		}
		put_mem(DATA, 8, old);

		/*  CPU 0 starts, then CPU 1 does all of its own:  */
		test_exception("ll", ll, CODE, 0, 0, -1);
		cpu = m->cpus[1];
		test_exception("ll", ll, CODE, 0, 0, -1);
		cpu->cd.mips.gpr[5] = 1;
		test_exception("sc", sc, CODE, 0, 0, -1);
		CHECK_EQ(cpu->cd.mips.gpr[5], 1);

		cpu = m->cpus[0];
		put_mem(DATA, 8, old);
		cpu->cd.mips.gpr[5] = 0;
		test_exception("sc", sc, CODE, 0, 0, -1);
		CHECK_EQ(cpu->cd.mips.gpr[5], !tests[i].breaks);
		CHECK_EQ(get_mem(DATA, 4), tests[i].breaks ? old >> 32 : 0);

		if (unit_n_failed != failed)
			printf("    ^ %s: two CPUs, %s: %s\n",
			    cpu->cd.mips.cpu_type.name,
			    is_64bit ? "scd" : "sc", tests[i].name);
	}
}


/*  Returns a new machine, or NULL.  */
static struct machine *new_machine(struct emul *emul, const char *cpu_name,
	int ncpus)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	static char type[] = "baremips";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);
	int i;

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return NULL;
	}
	m->cpu_name = strdup(cpu_name);
	m->ncpus = ncpus;

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return NULL;
	}

	for (i = 0; i < ncpus; i++) {
		cpu = m->cpus[i];
		put_loop(KSEG0);
		put_loop(KSEG0 + 0x80);
		put_loop(KSEG0 + 0x180);
	}
	cpu = m->cpus[0];

	return m;
}


/*
 *  The emulator has no machine setup for some of its CPU types. "as" says which
 *  one it is, or NULL; it is tested as a cpu_name with the same instructions.
 */
static void test_cpu(struct emul *emul, const char *cpu_name, const char *as)
{
	static const struct mips_cpu_type_def types[] = MIPS_CPU_TYPE_DEFS;
	static int tested[32], n_tested = 0;
	int i, level;

	if (new_machine(emul, cpu_name, 1) == NULL)
		return;
	if (as != NULL) {
		const struct mips_cpu_type_def *t = types;

		while (strcmp(t->name, as) != 0)
			t++;
		cpu->cd.mips.cpu_type.name = t->name;
		cpu->cd.mips.cpu_type.rev = t->rev;
		cpu->cd.mips.cpu_type.isa_level = t->isa_level;
		cpu->cd.mips.cpu_type.isa_revision = t->isa_revision;
	}

	test_immediate_traps();
	test_added_instructions();
	test_branch_likely();
	test_unimplemented();
	test_divide_overflow();
	test_moves_to_zero();
	test_ll_sc();
	test_lladdr();
	test_mult_rd();
	test_64bit_only();
	test_dmfc0();
	test_pref();
	test_dins();
	test_cop0_usable();
	test_cop0_opcodes();
	test_ei_di();
	test_bc0();
	test_wait_code();
	test_rfe_eret();
	test_cache();
	test_cache_exceptions();
	test_synci();
	test_undefined_opcodes();
	test_special3();
	test_rdhwr();
	test_cop2();
	test_cop3();
	test_vr5432_debug();
	test_lwu();
	test_ext();
	test_sc_tlb();
	test_special2_mult();
	test_mmi();
	test_rotates();
	test_allegrex();
	if (cpu->cd.mips.cpu_type.flags & NOFPU)
		return;

	test_cop1_unimplemented();
	test_nonzero_ft();
	test_cop1x();
	test_r5900_reserved();
	if (cpu_in(" R5900 "))
		return;

	test_last_register_pair();
	if (cpu->cd.mips.cpu_type.isa_level >= 2)
		test_double_loadstore();

	/*  Many values, so only once for each ISA level and release:  */
	level = cpu->cd.mips.cpu_type.isa_level * 16 +
	    cpu->cd.mips.cpu_type.isa_revision;
	for (i = 0; i < n_tested; i++)
		if (tested[i] == level)
			return;
	tested[n_tested++] = level;

	test_directed_converts();
	test_cvt_l();
}


int main(void)
{
	static const char *mp_cpus[] = { "R4400", "R10000", "4KEc" };
	struct emul *emul;
	struct machine *m;
	size_t i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);

	test_cpu(emul, "R3000", NULL);	/*  MIPS I  */
	test_cpu(emul, "R4400", NULL);	/*  MIPS III  */
	test_cpu(emul, "R5000", NULL);	/*  MIPS IV  */
	test_cpu(emul, "R10000", NULL);
	test_cpu(emul, "4Kc", NULL);	/*  MIPS32  */
	test_cpu(emul, "5KE", NULL);	/*  MIPS64  */

	/*  CPUs with instructions of their own:  */
	test_cpu(emul, "VR4121", NULL);
	test_cpu(emul, "VR4181", NULL);
	test_cpu(emul, "R5900", NULL);
	test_cpu(emul, "R5900", "TX7901");
	test_cpu(emul, "R4400", "R4650");
	test_cpu(emul, "R5000", "VR5432");
	test_cpu(emul, "R5000", "RM5200");
	test_cpu(emul, "R5000", "RM7000");
	test_cpu(emul, "4KEc", NULL);
	test_cpu(emul, "24KEc", NULL);
	test_cpu(emul, "5KE", "SB1");
	test_cpu(emul, "5KE", "SR7100");

	test_cpu(emul, "R3000", "TX3920");	/*  MIPS I, and more  */
	test_cpu(emul, "R3000", "R6000");	/*  MIPS II  */
	test_cpu(emul, "R3000", "Allegrex");

	for (i = 0; i < sizeof(mp_cpus) / sizeof(mp_cpus[0]); i++)
		if ((m = new_machine(emul, mp_cpus[i], 2)) != NULL)
			test_two_cpus(m);

	return unit_result();
}
