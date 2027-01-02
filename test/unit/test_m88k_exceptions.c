/*
 *  Unit test of the shadow instruction pointers SXIP, SNIP, and SFIP after
 *  MC88100 exceptions (src/cpus/cpu_m88k.c), in and outside of delay slots, and
 *  of returning with rte.
 *
 *  Small programs are run on an emulated CPU. Each program, and each exception
 *  vector, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 *
 *  The sections are those of the MC88100 RISC Microprocessor User's Manual (2nd
 *  edition, 1990).
 */

#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/m8820x.h"
#include "thirdparty/m8820x_pte.h"
#include "thirdparty/m88k_dmt.h"

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000
#define	DATA		0x30000
#define	RTE_CODE	0x40000
#define	SEGMENT_TABLE	0x50000
#define	PAGE_TABLE	0x51000
#define	DEVICE		0x70000000

/*  Bits 9 to 4 of the PSR are always set (pages 2-13 and 2-14).  */
#define	SFD		(M88K_PSR_SFD | M88K_PSR_SFD2)
#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND | SFD)
#define	USER		(M88K_PSR_IND | SFD)
#define	SUPER_INTERRUPT	(M88K_PSR_MODE | SFD)
#define	V		2	/*  the valid bit of SXIP, SNIP, and SFIP  */
#define	E		1	/*  the exception bit  */

/*  Instruction encodings:  */
#define	BR_SELF		0xc0000000
#define	RTE		0xf400fc00
#define	IMM(op,d,s1,imm)	(((uint32_t)(op)<<26) | ((uint32_t)(d)<<21) | \
				    ((s1)<<16) | ((imm) & 0xffff))
#define	REG(d,s1,func,s2)	(IMM(0x3d, d, s1, func) | (s2))
#define	CR(d,s1,func,cr)	(IMM(0x20, d, s1, func) | ((cr)<<5) | (s1))
#define	TRAP(b5,s1,func,vec)	(IMM(0x3c, b5, s1, func) | (vec))
#define	TB0		0xd000
#define	TB1		0xd800
#define	TCND		0xe800

/*  The registers used by the programs:  */
#define	RD		6	/*  ... and the next one  */
#define	RA		2	/*  an address  */
#define	RMAX		3	/*  the largest signed number  */
#define	RONE		4
#define	RJ		8
#define	RPSR		9
#define	RMIN		10	/*  the smallest signed number  */

#define	OLD_RD		0x01234567

extern struct settings *global_settings;

static struct cpu *cpu;
static int n_failed_before;

struct test {
	const char	*name;
	uint32_t	iword;
	uint32_t	psr;
	int		vector;
};

static const struct test tests[] = {
	/*  6.5.2:  */
	{ "ld.d",     IMM(0x04, RD, RA, 4), SUPER, 4 },
	{ "ld.d",     IMM(0x04, RD, RA, 4), USER,  4 },
	{ "ld.d r0",  IMM(0x04,  0, RA, 4), USER,  4 },
	{ "ld.d reg", REG(RD, RA, 0x1000, RONE), USER, 4 },
	{ "st.d",     IMM(0x08, RD, RA, 4), USER,  4 },
	{ "ld",       IMM(0x05, RD, RA, 2), USER,  4 },
	{ "st",       IMM(0x09, RD, RA, 1), USER,  4 },
	{ "ld.hu",    IMM(0x02, RD, RA, 1), USER,  4 },
	{ "st.h",     IMM(0x0a, RD, RA, 3), USER,  4 },
	{ "xmem",     IMM(0x01, RD, RA, 2), USER,  4 },

	/*  6.5.3:  */
	{ "(unimplemented)", 0xfc000000, USER, 5 },
	{ "illop1",   0xf400fc01, USER, 5 },

	/*  Instructions for SFU2 to SFU7 don't cause that, but the precise exception
	    of the SFU (6.5.3, table 6-1, and page 3-5). Those for SFU2 are the
	    graphics instructions of the MC88110.  */
	{ "padd (SFU2)", IMM(0x22, RD, RA, 0x2060), USER, 116 },
	{ "(SFU3)",   IMM(0x23, RD, RA, 0), USER, 118 },
	{ "(SFU7)",   IMM(0x27, 0, 0, 0), SUPER, 126 },
	{ "ldcr from SFU2", CR(RD, 0, 0x5000, 0), SUPER, 116 },
	{ "stcr to SFU6", CR(0, RD, 0xb000, 1), SUPER, 124 },
	{ "xcr with SFU7", CR(RD, RD, 0xf800, 2), SUPER, 126 },

	/*  6.5.4:  */
	{ "ld.usr",   REG(RD, RA, 0x1500, 0), USER, 6 },
	{ "st.usr",   REG(RD, RA, 0x2500, 0), USER, 6 },
	{ "ldcr",     CR(RD, 0, 0x4000, M88K_CR_EPSR), USER, 6 },
	{ "stcr",     CR(0, RD, 0x8000, M88K_CR_EPSR), USER, 6 },
	{ "xcr",      CR(RD, RD, 0xc000, M88K_CR_EPSR), USER, 6 },
	{ "tb0",      TRAP(0, 0, TB0, 127), USER, 6 },
	{ "tb1",      TRAP(0, 0, TB1, 127), USER, 6 },
	{ "tcnd",     TRAP(2, 0, TCND, 127), USER, 6 },

	/*  6.5.5:  */
	{ "tb0",      TRAP(0, 0, TB0, 128), USER, 128 },
	{ "tb0",      TRAP(0, 0, TB0, 450), USER, 450 },
	{ "tb1",      TRAP(0, RONE, TB1, 511), SUPER, 511 },
	{ "tcnd",     TRAP(2, 0, TCND, 128), USER, 128 },
	{ "tb0 vector 1", TRAP(0, 0, TB0, 1), SUPER, 1 },
	{ "tb0 vector 2", TRAP(0, 0, TB0, 2), SUPER, 2 },

	/*  6.5.6:  */
	{ "tbnd",     IMM(0x3e, 0, RMAX, 1), USER, 7 },
	{ "tbnd reg", REG(0, RMAX, 0xf800, RONE), USER, 7 },

	/*  6.8.3:  */
	{ "div",      IMM(0x1e, RD, RMAX, 0), USER, 8 },
	{ "divu",     IMM(0x1a, RD, RMAX, 0), USER, 8 },
	{ "div reg",  REG(RD, RMAX, 0x7800, 0), USER, 8 },
	{ "divu reg", REG(RD, RMAX, 0x6800, 0), USER, 8 },

	/*  6.6:  */
	{ "add",      IMM(0x1c, RD, RMAX, 1), USER, 9 },
	{ "add reg",  REG(RD, RMAX, 0x7000, RMAX), USER, 9 },
	{ "add.co",   REG(RD, RMAX, 0x7100, RONE), USER, 9 },
	{ "add r0",   IMM(0x1c, 0, RMAX, 1), USER, 9 },
	{ "add reg r0", REG(0, RMAX, 0x7000, RMAX), USER, 9 },
	{ "sub",      IMM(0x1d, RD, RMIN, 1), USER, 9 },
	{ "sub r0",   IMM(0x1d, 0, RMIN, 1), USER, 9 },
	{ "sub reg r0", REG(0, RMIN, 0x7400, RONE), USER, 9 },

	/*  6.8.4.1 (FPU disabled) and 6.8.4.4:  */
	{ "mul",      IMM(0x1b, RD, RMAX, 3), USER | M88K_PSR_SFD1, 114 },
	{ "div",      IMM(0x1e, RD, RMAX, 3), USER | M88K_PSR_SFD1, 114 },
	{ "fadd.sss", 0x84002800 | (RD << 21), USER | M88K_PSR_SFD1, 114 },
	{ "fldcr",    CR(RD, 0, 0x4800, 0), USER, 114 },
	{ "fldcr r0", CR(0, 0, 0x4800, 61), USER, 114 },
	{ "fstcr",    CR(0, RD, 0x8800, 0), USER, 114 },
	{ "fxcr",     CR(RD, RD, 0xc800, 0), USER, 114 },
};

#define	N_TESTS		(sizeof(tests) / sizeof(tests[0]))


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static void set_registers(uint32_t psr, uint32_t target)
{
	cpu->cd.m88k.r[RA] = DATA;
	cpu->cd.m88k.r[RMAX] = 0x7fffffff;
	cpu->cd.m88k.r[RMIN] = 0x80000000;
	cpu->cd.m88k.r[RONE] = 1;
	cpu->cd.m88k.r[RD] = cpu->cd.m88k.r[RD + 1] = OLD_RD;
	cpu->cd.m88k.r[RJ] = target;
	cpu->cd.m88k.cr[M88K_CR_PSR] = psr;
	cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;
	cpu->cd.m88k.cr[M88K_CR_SXIP] = 0;
	cpu->cd.m88k.cr[M88K_CR_SNIP] = 0;
	cpu->cd.m88k.cr[M88K_CR_SFIP] = 0;
	cpu->cd.m88k.fcr[0] = 0;
}


static void run(uint32_t pc)
{
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
}


/*
 *  Check the state in the exception handler. xip is the address of the
 *  instruction, and nip and fip are those which rte should return to.
 */
static void check_exception(int vector, uint32_t psr, uint32_t xip,
	uint32_t nip, uint32_t fip)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * vector);
	CHECK_EQ(cr[M88K_CR_EPSR], psr);
	CHECK_EQ(cr[M88K_CR_PSR], psr | M88K_PSR_MODE | M88K_PSR_SFD1 |
	    M88K_PSR_IND | M88K_PSR_SFRZ);
	CHECK_EQ(cr[M88K_CR_SXIP], xip | V);
	CHECK_EQ(cr[M88K_CR_SNIP], nip | V);
	CHECK_EQ(cr[M88K_CR_SFIP], fip | V);
}


/*
 *  Run the instruction of a test, at addr, in a program which starts at pc.
 *  next is the address of the instruction that comes after it.
 */
static void run_test(const struct test *t, uint32_t pc, uint32_t addr,
	uint32_t next)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int failed = unit_n_failed;

	put(addr, t->iword);
	put(next, BR_SELF);
	set_registers(t->psr, next);
	run(pc);

	/*  These are precise exceptions: SXIP is the instruction itself, and
	    SNIP and SFIP are the next two, which come after the branch if the
	    instruction is in its delay slot (6.4.3.1.2 to 6.4.3.1.4).  */
	check_exception(t->vector, t->psr, addr, next, next + 4);
	CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD);
	CHECK_EQ(cpu->cd.m88k.r[RD + 1], OLD_RD);
	CHECK_EQ(cpu->cd.m88k.r[0], 0);

	/*  fldcr, fstcr, and fxcr: FPRV is set in FPECR (6.8.1.1).  */
	if (t->vector == 114 && t->iword >> 26 == 0x20)
		CHECK_EQ(cpu->cd.m88k.fcr[0], 0x20);

	/*  A handler which emulates or skips the instruction just returns:  */
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, next);
	CHECK_EQ(cr[M88K_CR_PSR], t->psr);

	/*  One which wants to run it again backs up the pipeline first. Then
	    the instruction causes the same exception.  */
	set_registers(t->psr, next);
	run(pc);
	cr[M88K_CR_SFIP] = cr[M88K_CR_SNIP];
	cr[M88K_CR_SNIP] = cr[M88K_CR_SXIP];
	run(RTE_CODE);
	check_exception(t->vector, t->psr, addr, next, next + 4);

	if (unit_n_failed != failed)
		printf("    ^ %s (vector %i, pc 0x%x, instruction at 0x%x, "
		    "next 0x%x)\n", t->name, t->vector, (int) pc, (int) addr,
		    (int) next);
}


/*
 *  Interrupts are taken between instructions, and also by tb0 and tb1, which
 *  may be in a delay slot. The instruction at addr (a trap) hasn't been
 *  executed then, so rte should return to it, and go on at next after it.
 *
 *  SXIP is the last instruction which was executed (6.4.3.1.4): the one before
 *  addr, also if that is a branch with addr in its delay slot.
 */
static void run_interrupt(uint32_t pc, uint32_t addr, uint32_t next)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int failed = unit_n_failed;

	/*  Interrupts are enabled by the first instruction:  */
	put(pc - 4, CR(0, RPSR, 0x8000, M88K_CR_PSR));
	put(addr, TRAP(0, RONE, TB1, 128));
	put(next, BR_SELF);
	set_registers(SUPER, next);
	cpu->cd.m88k.r[RPSR] = SUPER_INTERRUPT;
	cpu->cd.m88k.irq_asserted = true;
	run(pc - 4);
	cpu->cd.m88k.irq_asserted = false;

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INTERRUPT);
	CHECK_EQ(cr[M88K_CR_EPSR], SUPER_INTERRUPT);
	CHECK_EQ(cr[M88K_CR_SXIP], (addr - 4) | V);
	CHECK_EQ(cr[M88K_CR_SNIP], addr | V);
	CHECK_EQ(cr[M88K_CR_SFIP], next | V);

	run(RTE_CODE);
	check_exception(128, SUPER_INTERRUPT, addr, next, next + 4);
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, next);

	if (unit_n_failed != failed)
		printf("    ^ interrupt (pc 0x%x, instruction at 0x%x, next "
		    "0x%x)\n", (int) pc, (int) addr, (int) next);
}


/*  t is NULL for an interrupt. After a failure, the rest of the programs with
    the same instruction are skipped, to keep the output short.  */
static void test_one(const struct test *t, uint32_t pc, uint32_t addr,
	uint32_t next)
{
	if (unit_n_failed != n_failed_before)
		return;

	if (t != NULL)
		run_test(t, pc, addr, next);
	else
		run_interrupt(pc, addr, next);
}


/*  In the delay slot of a branch to target, if taken.  */
static void test_delayslot(const struct test *t, uint32_t pc, uint32_t branch,
	uint32_t target, int taken)
{
	put(pc, branch);
	put(target, taken ? BR_SELF : RTE);
	test_one(t, pc, pc + 4, taken ? target : pc + 8);
}


static void test_branches(const struct test *t, uint32_t pc)
{
	/*  Targets on the same page, and on another one:  */
	static const int offsets[] = { 0x20, 0x1800 };
	size_t i;

	for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		int imm = offsets[i] / 4;
		uint32_t target = pc + offsets[i];

		/*  br.n, bsr.n, bb0.n, bb1.n:  */
		test_delayslot(t, pc, 0xc4000000 | imm, target, 1);
		test_delayslot(t, pc, 0xcc000000 | imm, target, 1);
		test_delayslot(t, pc, IMM(0x35, 0, 0, imm), target, 1);
		test_delayslot(t, pc, IMM(0x35, 0, RONE, imm), target, 0);
		test_delayslot(t, pc, IMM(0x37, 0, RONE, imm), target, 1);
		test_delayslot(t, pc, IMM(0x37, 0, 0, imm), target, 0);

		/*  bcnd.n eq0, ne0, and with unusual conditions:  */
		test_delayslot(t, pc, IMM(0x3b, 2, 0, imm), target, 1);
		test_delayslot(t, pc, IMM(0x3b, 13, 0, imm), target, 0);
		test_delayslot(t, pc, IMM(0x3b, 15, 0, imm), target, 1);
		test_delayslot(t, pc, IMM(0x3b, 9, 0, imm), target, 0);

		/*  jmp.n, jsr.n:  */
		test_delayslot(t, pc, REG(0, 0, 0xc400, RJ), target, 1);
		test_delayslot(t, pc, REG(0, 0, 0xcc00, RJ), target, 1);
	}
}


static void test_all(const struct test *t)
{
	n_failed_before = unit_n_failed;

	test_one(t, CODE + 0x100, CODE + 0x100, CODE + 0x104);

	/*  The last instruction on a page:  */
	test_one(t, CODE + 0xffc, CODE + 0xffc, CODE + 0x1000);

	/*  In a delay slot, which may be on the next page:  */
	test_branches(t, CODE + 0x100);
	test_branches(t, CODE + 0xffc);
}


/*
 *  Memory access exceptions, without the CMMUs. A data access isn't retried
 *  by rte (6.7.3), so SNIP must not be the instruction itself.
 */
static void test_memory_access(void)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int delayed;

	for (delayed = 0; delayed <= 1; delayed++) {
		uint32_t pc = CODE + 0x100;
		uint32_t next = delayed ? CODE + 0x1800 : pc + 4;

		set_registers(USER, 0);
		cpu->pc = pc;
		cpu->cd.m88k.delay_target = next;
		cpu->delay_slot = delayed ? TO_BE_DELAYED : NOT_DELAYED;
		m88k_exception(cpu, M88K_EXCEPTION_DATA_ACCESS, 0);
		check_exception(3, USER, pc, next, next + 4);

		/*  SNIP and SFIP are the following two instructions (6.7.1),
		    and the E bit is only set in SXIP (6.4.3.1.4):  */
		set_registers(USER, 0);
		cpu->pc = pc;
		cpu->cd.m88k.delay_target = next;
		cpu->delay_slot = delayed ? TO_BE_DELAYED : NOT_DELAYED;
		m88k_exception(cpu, M88K_EXCEPTION_INSTRUCTION_ACCESS, 0);
		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * 2);
		CHECK_EQ(cr[M88K_CR_SXIP], pc | V | E);
		CHECK_EQ(cr[M88K_CR_SNIP], next | V);
		CHECK_EQ(cr[M88K_CR_SFIP], (next + 4) | V);
	}
}


/*
 *  Run a program in user mode, at pc, with the CMMUs. The page of the
 *  instruction at addr isn't valid, so fetching that causes an instruction
 *  access exception. The handler makes the page valid, and does what 6.7.1
 *  says. Then the program should go on, first at addr, and then at next.
 */
static void run_fetch(uint32_t pc, uint32_t addr, uint32_t next, int use_rte)
{
	static struct m8820x_cmmu cmmu[2];	/*  instruction, data  */
	uint32_t *cr = cpu->cd.m88k.cr;
	uint32_t page_descriptor = PAGE_TABLE + (addr >> 12) * 4;
	int failed = unit_n_failed, i;

	put(SEGMENT_TABLE, PAGE_TABLE | SG_V);
	for (i = 0; i < 0x100; i++)
		put(PAGE_TABLE + i * 4, (uint32_t) i << 12 | PG_V);
	put(page_descriptor, 0);

	/*  An addu to a register, to see that it is executed once:  */
	put(addr, IMM(0x18, RD, RD, 1));
	put(next, BR_SELF);

	memset(cmmu, 0, sizeof(cmmu));
	cmmu[0].reg[CMMU_UAPR] = cmmu[1].reg[CMMU_UAPR] = SEGMENT_TABLE | APR_V;
	cpu->cd.m88k.cmmu[0] = &cmmu[0];
	cpu->cd.m88k.cmmu[1] = &cmmu[1];
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	set_registers(USER, next);
	if (use_rte) {
		cr[M88K_CR_PSR] = SUPER;
		cr[M88K_CR_EPSR] = USER;
		cr[M88K_CR_SNIP] = addr | V;
		cr[M88K_CR_SFIP] = next | V;
		run(RTE_CODE);
	} else
		run(pc);

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INSTRUCTION_ACCESS);
	CHECK_EQ(cr[M88K_CR_EPSR], USER);
	CHECK_EQ(cr[M88K_CR_SXIP], addr | V | E);
	CHECK_EQ(cr[M88K_CR_SNIP], next | V);
	CHECK_EQ(cr[M88K_CR_SFIP], (next + 4) | V);
	CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD);

	put(page_descriptor, (addr & ~0xfffu) | PG_V);
	cr[M88K_CR_SFIP] = cr[M88K_CR_SNIP];
	cr[M88K_CR_SNIP] = cr[M88K_CR_SXIP] & ~E;
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, next);
	CHECK_EQ(cr[M88K_CR_PSR], USER);
	CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD + 1);

	if (unit_n_failed != failed)
		printf("    ^ instruction access (pc 0x%x, instruction at 0x%x, "
		    "next 0x%x, rte %i)\n", (int) pc, (int) addr, (int) next,
		    use_rte);

	cpu->cd.m88k.cmmu[0] = cpu->cd.m88k.cmmu[1] = NULL;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void test_instruction_access(void)
{
	/*  The next instruction is on the next page:  */
	put(CODE + 0xffc, IMM(0x18, RJ, RJ, 0));
	run_fetch(CODE + 0xffc, CODE + 0x1000, CODE + 0x1004, 0);

	/*  The target of a branch:  */
	put(CODE + 0x100, 0xc0000000 | (0x1800 / 4));		/*  br  */
	run_fetch(CODE + 0x100, CODE + 0x1900, CODE + 0x1904, 0);

	/*  The delay slot of a branch:  */
	put(CODE + 0xffc, 0xc4000000 | (0x2000 / 4));		/*  br.n  */
	run_fetch(CODE + 0xffc, CODE + 0x1000, CODE + 0x2ffc, 0);
	put(CODE + 0xffc, REG(0, 0, 0xc400, RJ));		/*  jmp.n  */
	run_fetch(CODE + 0xffc, CODE + 0x1000, CODE + 0x2ffc, 0);

	/*  The first instruction after rte, also in a delay slot:  */
	run_fetch(0, CODE + 0x1000, CODE + 0x1004, 1);
	run_fetch(0, CODE + 0x1000, CODE + 0x2ffc, 1);
	run_fetch(0, CODE + 0x1100, CODE + 0x100, 1);
}


/*
 *  The E bits of SNIP and SFIP: if rte is executed with one of them set, then the
 *  instruction that it belongs to isn't executed, but causes an instruction access
 *  exception (6.4.3.1.2, 6.4.3.1.3, and 6.7.2).
 */
static void rte_e(uint32_t psr, uint32_t snip, uint32_t sfip)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	set_registers(SUPER, CODE + 0x800);
	cr[M88K_CR_EPSR] = psr;
	cr[M88K_CR_SNIP] = snip;
	cr[M88K_CR_SFIP] = sfip;
	run(RTE_CODE);
}


static void check_e(uint32_t psr, uint32_t sxip, uint32_t snip, uint32_t sfip,
	int n_executed)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INSTRUCTION_ACCESS);
	CHECK_EQ(cr[M88K_CR_EPSR], psr);
	CHECK_EQ(cr[M88K_CR_SXIP], sxip | V | E);
	CHECK_EQ(cr[M88K_CR_SNIP], snip);
	CHECK_EQ(cr[M88K_CR_SFIP], sfip);
	CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD + n_executed);
}


static void test_e_bits(uint32_t pc)
{
	static const struct {
		uint32_t	branch;		/*  to pc + 0x800  */
		int		taken;
	} branches[] = {
		{ 0xc0000000 | 0x200, 1 },			/*  br  */
		{ 0xc8000000 | 0x200, 1 },			/*  bsr  */
		{ IMM(0x34, 0, RONE, 0x200), 0 },		/*  bb0  */
		{ IMM(0x36, 0, RONE, 0x200), 1 },		/*  bb1  */
		{ IMM(0x3a, 2, 0, 0x200), 1 },			/*  bcnd eq0  */
		{ IMM(0x3a, 13, 0, 0x200), 0 },			/*  bcnd ne0  */
		{ IMM(0x3a, 9, 0, 0x200), 0 },
		{ REG(0, 0, 0xc000, RJ), 1 },			/*  jmp  */
		{ REG(0, 0, 0xc800, RJ), 1 },			/*  jsr  */
	};
	const uint32_t inc = IMM(0x18, RD, RD, 1), target = CODE + 0x800;
	const uint32_t psr = USER;
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;
	size_t i;
	int failed = unit_n_failed, translated;

	put(pc, inc);
	put(pc + 4, inc);
	put(pc + 8, inc);
	put(pc + 12, BR_SELF);
	put(target, inc);
	put(target + 4, BR_SELF);

	/*  SNIP: that instruction isn't executed. If SFIP isn't the next one, SNIP
	    is in a delay slot.  */
	rte_e(psr, pc | V | E, (pc + 4) | V);
	check_e(psr, pc, (pc + 4) | V, (pc + 8) | V, 0);
	rte_e(psr, pc | V | E, target | V);
	check_e(psr, pc, target | V, (target + 4) | V, 0);

	/*  Both: SFIP's E bit moves to SNIP with its instruction.  */
	rte_e(psr, pc | V | E, (pc + 4) | V | E);
	check_e(psr, pc, (pc + 4) | V | E, (pc + 8) | V, 0);

	/*  SFIP: the instruction at SNIP is executed first, if it is valid.  */
	rte_e(psr, pc | V, (pc + 4) | V | E);
	check_e(psr, pc + 4, (pc + 8) | V, (pc + 12) | V, 1);
	rte_e(psr, pc | V, target | V | E);
	check_e(psr, target, (target + 4) | V, (target + 8) | V, 1);
	rte_e(psr, pc, (pc + 4) | V | E);
	check_e(psr, pc + 4, (pc + 8) | V, (pc + 12) | V, 0);

	/*  An E bit without the V bit is ignored:  */
	rte_e(psr, pc | V, (pc + 4) | V);
	CHECK_EQ((uint32_t) cpu->pc, pc + 12);
	rte_e(psr, pc | E, (pc + 4) | V);
	CHECK_EQ((uint32_t) cpu->pc, pc + 12);
	CHECK_EQ(r[RD], OLD_RD + 2);

	/*  Tracing, as in 6.7.2: one instruction at a time.  */
	rte_e(psr, pc | V, (pc + 4) | V | E);
	for (i = 1; i < 3; i++) {
		check_e(psr, pc + 4 * i, (pc + 4 * i + 4) | V,
		    (pc + 4 * i + 8) | V, i);
		cr[M88K_CR_SFIP] = cr[M88K_CR_SNIP] | E;
		cr[M88K_CR_SNIP] = cr[M88K_CR_SXIP] & ~E;
		run(RTE_CODE);
	}
	check_e(psr, pc + 12, (pc + 16) | V, (pc + 20) | V, 3);

	/*  While the shadow registers are frozen, it is an error exception:  */
	rte_e(SUPER | M88K_PSR_SFRZ, pc | V, (pc + 4) | V | E);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_ERROR);
	CHECK_EQ(cr[M88K_CR_SNIP], pc | V);
	CHECK_EQ(r[RD], OLD_RD + 1);

	/*  If the instruction at SNIP causes an exception, then SFIP's E bit has
	    moved to SNIP (6.4.3.1.3), except after a trap instruction, which clears
	    the V bit (6.7.2).  */
	put(pc, IMM(0x1c, RD, RMAX, 1));		/*  integer overflow  */
	rte_e(psr, pc | V, (pc + 4) | V | E);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INTEGER_OVERFLOW);
	CHECK_EQ(cr[M88K_CR_SXIP], pc | V);
	CHECK_EQ(cr[M88K_CR_SNIP], (pc + 4) | V | E);
	CHECK_EQ(cr[M88K_CR_SFIP], (pc + 8) | V);
	run(RTE_CODE);
	check_e(psr, pc + 4, (pc + 8) | V, (pc + 12) | V, 0);
	put(pc, TRAP(0, 0, TB0, 128));
	rte_e(psr, pc | V, (pc + 4) | V | E);
	check_exception(128, psr, pc, pc + 4, pc + 8);
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, pc + 12);

	/*  tb0 also takes pending interrupts. It is not executed then:  */
	set_registers(SUPER, 0);
	cr[M88K_CR_EPSR] = SUPER_INTERRUPT;
	cr[M88K_CR_SNIP] = pc | V;
	cr[M88K_CR_SFIP] = (pc + 4) | V | E;
	cpu->cd.m88k.irq_asserted = true;
	run(RTE_CODE);
	cpu->cd.m88k.irq_asserted = false;
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INTERRUPT);
	CHECK_EQ(cr[M88K_CR_SNIP], pc | V);
	CHECK_EQ(cr[M88K_CR_SFIP], (pc + 4) | V | E);

	/*  If it is a branch without a delay slot, which is taken, then the
	    instruction at SFIP isn't executed, and its E bit is ignored.
	    Otherwise, that instruction may be in a delay slot.  */
	for (i = 0; i < 2 * sizeof(branches) / sizeof(branches[0]); i++) {
		uint32_t branch = branches[i / 2].branch;
		int taken = branches[i / 2].taken, n = i & 1;
		int is_jmp = branch >> 26 == 0x3d;
		uint32_t to = is_jmp ? target : pc + 0x800;

		if (n)
			branch |= is_jmp ? 0x400 : 0x04000000;
		put(pc, branch);
		put(to, inc);
		put(to + 4, BR_SELF);

		/*  Also when the code has already been translated:  */
		for (translated = 0; translated <= 1; translated++) {
			rte_e(psr, pc | V, (pc + 4) | V | E);
			if (translated) {
				set_registers(SUPER, target);
				cr[M88K_CR_EPSR] = psr;
				cr[M88K_CR_SNIP] = pc | V;
				cr[M88K_CR_SFIP] = (pc + 4) | V | E;
				cpu->pc = RTE_CODE;
				cpu->run_instr(cpu);
			}

			if (n && taken)
				check_e(psr, pc + 4, to | V, (to + 4) | V, 0);
			else if (!taken)
				check_e(psr, pc + 4, (pc + 8) | V, (pc + 12) | V,
				    0);
			else {
				CHECK_EQ((uint32_t) cpu->pc, to + 4);
				CHECK_EQ(r[RD], OLD_RD + 1);
				CHECK_EQ(cr[M88K_CR_PSR], psr);
			}
		}

		/*  The program still works afterwards:  */
		cr[M88K_CR_PSR] = psr;
		r[RD] = OLD_RD;
		cpu->pc = pc;
		cpu->delay_slot = 0;
		cpu->run_instr(cpu);
		CHECK_EQ((uint32_t) cpu->pc, taken ? to + 4 : pc + 12);
		CHECK_EQ(r[RD], OLD_RD + (taken ? 1 + n : 2));

		if (unit_n_failed != failed) {
			printf("    ^ E bits, pc 0x%x, branch 0x%x\n", (int) pc,
			    (int) branch);
			break;
		}
	}
}


/*
 *  Branches to the next instruction, which is also the one at SFIP. If the branch
 *  is taken, then that instruction is fetched again, without the E bit of SFIP, and
 *  also if the V bit was clear (6.4.3.1.3 and 6.7.2). With a delay slot, the
 *  instruction at SFIP is in the slot, and the one after it is the target.
 */
static void test_branch_to_next(uint32_t pc)
{
	static const struct {
		uint32_t	branch;
		int		taken;
	} branches[] = {
		{ 0xc0000001, 1 },				/*  br  */
		{ 0xc8000001, 1 },				/*  bsr  */
		{ IMM(0x34, 0, 0, 1), 1 },			/*  bb0  */
		{ IMM(0x34, 0, RONE, 1), 0 },
		{ IMM(0x36, 0, RONE, 1), 1 },			/*  bb1  */
		{ IMM(0x36, 31, RMIN, 1), 1 },
		{ IMM(0x36, 0, 0, 1), 0 },
		{ IMM(0x3a, 2, 0, 1), 1 },			/*  bcnd  */
		{ IMM(0x3a, 13, 0, 1), 0 },
		{ IMM(0x3a, 8, RMIN, 1), 1 },
		{ IMM(0x3a, 7, RMIN, 1), 0 },
		{ REG(0, 0, 0xc000, RJ), 1 },			/*  jmp  */
		{ REG(0, 0, 0xc800, RJ), 1 },			/*  jsr  */
	};
	const uint32_t inc = IMM(0x18, RD, RD, 1), psr = USER;
	uint32_t *cr = cpu->cd.m88k.cr;
	size_t i;

	put(pc + 4, inc);
	put(pc + 8, BR_SELF);

	for (i = 0; i < 4 * sizeof(branches) / sizeof(branches[0]); i++) {
		uint32_t branch = branches[i / 4].branch;
		int taken = branches[i / 4].taken, n = i & 1, e = i & 2;
		int failed = unit_n_failed;

		if (n)		/*  .n, to pc + 8  */
			branch = branch >> 26 == 0x3d ? branch | 0x400 :
			    (branch | 0x04000000) + 1;
		put(pc, branch);
		set_registers(SUPER, pc + (n ? 8 : 4));
		cr[M88K_CR_EPSR] = psr;
		cr[M88K_CR_SNIP] = pc | V;
		cr[M88K_CR_SFIP] = (pc + 4) | (e ? V | E : 0);
		run(RTE_CODE);
		if (e && (n || !taken))
			check_e(psr, pc + 4, (pc + 8) | V, (pc + 12) | V, 0);
		else {
			CHECK_EQ((uint32_t) cpu->pc, pc + 8);
			CHECK_EQ(cr[M88K_CR_PSR], psr);
			CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD + (taken && !n));
		}

		/*  The program still works afterwards:  */
		cr[M88K_CR_PSR] = psr;
		cpu->cd.m88k.r[RD] = OLD_RD;
		cpu->pc = pc;
		cpu->delay_slot = 0;
		cpu->run_instr(cpu);
		CHECK_EQ((uint32_t) cpu->pc, pc + 8);
		CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD + 1);

		if (unit_n_failed != failed)
			printf("    ^ branch 0x%x to the next instruction, "
			    "pc 0x%x, E bit %i\n", (int) branch, (int) pc,
			    e != 0);
	}
}


/*
 *  If the V bit of SFIP is clear, then the instruction that it points to is a no
 *  operation: rte goes on with the one at SNIP, and then with the one after SFIP.
 *  (6.4.3.1.2 and figure 6-4.)
 */
static void test_invalid_sfip(uint32_t pc)
{
	const uint32_t target = CODE + 0x800, psr = USER;
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;
	int i, failed = unit_n_failed, translated;

	for (i = 0; i < 4; i++) {
		put(pc + 4 * i, IMM(0x18, RD, RD, 1 << i));
		put(target + 4 * i, IMM(0x18, RD, RD, 0x10 << i));
	}
	put(pc + 16, BR_SELF);
	put(target + 16, BR_SELF);

	/*  Consecutive, and also if the E bit is set, which is ignored then:  */
	rte_e(psr, pc | V, pc + 4);
	CHECK_EQ((uint32_t) cpu->pc, pc + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xd);
	CHECK_EQ(cr[M88K_CR_PSR], psr);
	rte_e(psr, pc | V, (pc + 4) | E);
	CHECK_EQ(r[RD], OLD_RD + 0xd);

	/*  SNIP in the delay slot of a branch to SFIP:  */
	rte_e(psr, pc | V, target);
	CHECK_EQ((uint32_t) cpu->pc, target + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xe1);

	/*  Both are invalid:  */
	rte_e(psr, pc, pc + 4);
	CHECK_EQ((uint32_t) cpu->pc, pc + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xc);
	rte_e(psr, pc, target);
	CHECK_EQ((uint32_t) cpu->pc, target + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xe0);

	/*  Only SNIP is invalid:  */
	rte_e(psr, pc, (pc + 4) | V);
	CHECK_EQ((uint32_t) cpu->pc, pc + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xe);

	/*  The E bit of SNIP. SFIP is still invalid in the handler, and after
	    that if it returns with it (6.4.3.1.3):  */
	rte_e(psr, pc | V | E, pc + 4);
	check_e(psr, pc, pc + 4, (pc + 8) | V, 0);
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, pc + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xc);

	/*  The same if the instruction at SNIP causes an exception, or a trap:  */
	put(pc, IMM(0x1c, RD, RMAX, 1));		/*  integer overflow  */
	rte_e(psr, pc | V, pc + 4);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INTEGER_OVERFLOW);
	CHECK_EQ(cr[M88K_CR_SXIP], pc | V);
	CHECK_EQ(cr[M88K_CR_SNIP], pc + 4);
	CHECK_EQ(cr[M88K_CR_SFIP], (pc + 8) | V);
	put(pc, TRAP(0, 0, TB0, 128));
	rte_e(psr, pc | V, target);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * 128);
	CHECK_EQ(cr[M88K_CR_SNIP], target);
	CHECK_EQ(cr[M88K_CR_SFIP], (target + 4) | V);
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, target + 16);
	CHECK_EQ(r[RD], OLD_RD + 0xe0);

	/*  An interrupt before the instruction at SNIP (see test_e_bits):  */
	set_registers(SUPER, 0);
	cr[M88K_CR_EPSR] = SUPER_INTERRUPT;
	cr[M88K_CR_SNIP] = pc | V;
	cr[M88K_CR_SFIP] = pc + 4;
	cpu->cd.m88k.irq_asserted = true;
	run(RTE_CODE);
	cpu->cd.m88k.irq_asserted = false;
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INTERRUPT);
	CHECK_EQ(cr[M88K_CR_SNIP], pc | V);
	CHECK_EQ(cr[M88K_CR_SFIP], pc + 4);

	/*  A branch at SNIP. With a delay slot, that is SFIP: the instruction in it
	    isn't executed. Also when the code has already been translated:  */
	for (i = 0; i < 4; i++)
		for (translated = 0; translated <= 1; translated++) {
			int taken = i & 1, n = i & 2;

			put(pc, IMM(n ? 0x37 : 0x36, 0, taken ? RONE : 0, 0x200));
			put(pc + 0x800, IMM(0x18, RD, RD, 0x100));
			put(pc + 0x804, BR_SELF);
			set_registers(SUPER, 0);
			cr[M88K_CR_EPSR] = psr;
			cr[M88K_CR_SNIP] = pc | V;
			cr[M88K_CR_SFIP] = pc + 4;
			cpu->pc = RTE_CODE;
			cpu->run_instr(cpu);
			CHECK_EQ((uint32_t) cpu->pc, pc + (taken ? 0x804 : 16));
			CHECK_EQ(r[RD], OLD_RD + (taken ? 0x100 : 0xc));

			/*  The program still works afterwards:  */
			r[RD] = OLD_RD;
			cpu->pc = pc;
			cpu->run_instr(cpu);
			CHECK_EQ(r[RD], OLD_RD + (!taken ? 0xe :
			    n ? 0x102 : 0x100));
		}

	if (unit_n_failed != failed)
		printf("    ^ SFIP is invalid, pc 0x%x\n", (int) pc);
}


/*
 *  The emulator combines the instructions of idle loops. With the E bit of SFIP set,
 *  only the first one may be executed.
 */
static void test_e_bit_idle(uint32_t pc)
{
	int i;

	for (i = 0; i <= 1; i++) {
		/*  A loop, with (i = 1) or without a tb1:  */
		uint32_t ld = pc + 4 * i;
		int round;

		put(pc, TRAP(1, 0, TB1, 0xff));
		put(ld, IMM(0x05, RD, RA, 0));
		put(ld + 4, IMM(0x3a, 2, RD, -1 - i));	/*  bcnd eq0  */
		put(ld + 8, BR_SELF);

		for (round = 0; round < 3; round++) {
			/*  Run the loop, so that it is translated:  */
			put(DATA, round & 1);
			set_registers(SUPER, 0);
			if (round == 0)
				cpu->invalidate_code_translation(cpu, 0,
				    INVALIDATE_ALL);
			cpu->pc = pc;
			cpu->delay_slot = 0;
			cpu->run_instr(cpu);
			CHECK_EQ((uint32_t) cpu->pc, round & 1 ? ld + 8 : pc);

			set_registers(SUPER, 0);
			cpu->cd.m88k.cr[M88K_CR_EPSR] = SUPER;
			cpu->cd.m88k.cr[M88K_CR_SNIP] = pc | V;
			cpu->cd.m88k.cr[M88K_CR_SFIP] = (pc + 4) | V | E;
			cpu->pc = RTE_CODE;
			cpu->run_instr(cpu);
			CHECK_EQ((uint32_t) cpu->pc, VBR + 8 *
			    M88K_EXCEPTION_INSTRUCTION_ACCESS);
			CHECK_EQ(cpu->cd.m88k.cr[M88K_CR_SXIP], (pc + 4) | V | E);
			CHECK_EQ(cpu->cd.m88k.r[RD], i == 0 ? round & 1 : OLD_RD);
		}
	}
}


/*
 *  The instruction in the delay slot of a branch, and the ones after that, are
 *  executed once, whether the branch is taken or not.
 */
static void test_delay_slots(uint32_t pc)
{
	uint32_t condition, value;
	int taken, i;

	for (condition = 0; condition < 16; condition++)
		for (value = 0; value < 4; value++) {
			/*  Which bit of the condition is it for this number?
			    (Page 3-36.)  */
			static const uint32_t numbers[] = { 5, 0, -5u, 0x80000000 };
			int failed = unit_n_failed;

			taken = (condition >> value) & 1;
			put(pc, IMM(0x3b, condition, RJ, 0x40 / 4));
			for (i = 1; i <= 2; i++) {
				put(pc + 4 * i, IMM(0x18, RD, RD, i));
				put(pc + 0x40 + 4 * (i - 1),
				    IMM(0x18, RD, RD, 0x10 * i));
			}
			put(pc + 12, BR_SELF);
			put(pc + 0x48, BR_SELF);
			set_registers(SUPER, numbers[value]);
			run(pc);
			CHECK_EQ((uint32_t) cpu->pc, pc + (taken ? 0x48 : 12));
			CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD + (taken ? 0x31 : 3));

			if (unit_n_failed != failed)
				printf("    ^ bcnd.n 0x%x of 0x%x at 0x%x\n",
				    (int) condition, (int) numbers[value], (int) pc);
		}
}


/*  xcr with r0 as the destination only writes the control register.  */
static void test_xcr_r0(void)
{
	put(CODE, CR(0, RMAX, 0xc000, M88K_CR_SR0));
	put(CODE + 4, IMM(0x1d, 0, 0, 0));			/*  sub r0,r0,0  */
	put(CODE + 8, REG(RD, 0, 0x5800, 0));			/*  or rd,r0,r0  */
	put(CODE + 12, BR_SELF);
	set_registers(SUPER, 0);
	cpu->cd.m88k.cr[M88K_CR_SR0] = 0x12345678;
	run(CODE);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
	CHECK_EQ(cpu->cd.m88k.cr[M88K_CR_SR0], 0x7fffffff);
	CHECK_EQ(cpu->cd.m88k.r[0], 0);
	CHECK_EQ(cpu->cd.m88k.r[RD], 0);

	/*  Don't let the other tests fail, too:  */
	cpu->cd.m88k.r[0] = 0;
	cpu->running = true;
}


/*  SXIP is read-only (page 6-13), but SNIP and SFIP aren't (6-11 and 6-12).  */
static void test_shadow_registers(void)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int i;

	for (i = M88K_CR_SXIP; i <= M88K_CR_SFIP; i++) {
		int read_only = i == M88K_CR_SXIP;

		put(CODE, CR(0, RMAX, 0x8000, i));		/*  stcr  */
		put(CODE + 4, CR(RD, RONE, 0xc000, i));		/*  xcr  */
		put(CODE + 8, BR_SELF);
		set_registers(SUPER, 0);
		cr[i] = 0x12345678;
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, CODE + 8);
		CHECK_EQ(cpu->cd.m88k.r[RD], read_only ? 0x12345678 : 0x7fffffff);
		CHECK_EQ(cr[i], read_only ? 0x12345678 : 1);
	}
}


/*
 *  Of the PSR, only bits 31 to 28 and 3 to 0 can be modified. Bits 27 to 10 are always
 *  read as zero, and bits 9 to 4 as ones (pages 2-13 and 2-14). The EPSR has the same
 *  format (page 6-7).
 */
static void test_psr(void)
{
	static const uint32_t values[] = {
		M88K_PSR_MODE | M88K_PSR_IND, 0xbfffffff, 0x8ffffc0e, 0xb000000e
	};
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;
	size_t i;
	int n;

	/*  The CPU has been set up, but nothing has been executed yet:  */
	CHECK_EQ(cr[M88K_CR_PSR], SUPER);
	CHECK_EQ(cr[M88K_CR_EPSR] & SFD, SFD);

	for (n = M88K_CR_PSR; n <= M88K_CR_EPSR; n++)
		for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
			uint32_t expected = (values[i] & 0xf000000f) | 0x3f0;

			put(CODE, CR(0, RPSR, 0x8000, n));		/*  stcr  */
			put(CODE + 4, CR(RD, 0, 0x4000, n));		/*  ldcr  */
			put(CODE + 8, CR(RD + 1, RPSR, 0xc000, n));	/*  xcr  */
			put(CODE + 12, BR_SELF);
			set_registers(SUPER, 0);
			r[RPSR] = values[i];
			run(CODE);
			CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
			CHECK_EQ(r[RD], expected);
			CHECK_EQ(r[RD + 1], expected);
			CHECK_EQ(cr[n], expected);
		}

	/*  rte:  */
	set_registers(SUPER, 0);
	cr[M88K_CR_EPSR] = M88K_PSR_MODE | M88K_PSR_IND;
	cr[M88K_CR_SNIP] = (CODE + 12) | V;
	cr[M88K_CR_SFIP] = (CODE + 16) | V;
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
	CHECK_EQ(cr[M88K_CR_PSR], SUPER);

	/*  After a reset, MODE, SFD1, MXM, IND, and SFRZ are set, and the other bits
	    are clear, except for bits 9 to 4 (table 6-8):  */
	m88k_cpu_reset(cpu);
	CHECK_EQ(cr[M88K_CR_PSR], 0x800003ff);
}


/*
 *  The vectors are on one page, so the lower 12 bits of VBR are always read as zero,
 *  and aren't part of a vector's address (pages 6-4
 *  and 6-5).
 */
static void test_vbr(void)
{
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;

	put(CODE, CR(0, RMAX, 0x8000, M88K_CR_VBR));		/*  stcr  */
	put(CODE + 4, CR(RD, 0, 0x4000, M88K_CR_VBR));		/*  ldcr  */
	put(CODE + 8, CR(RD + 1, RMIN, 0xc000, M88K_CR_VBR));	/*  xcr  */
	put(CODE + 12, CR(RJ, 0, 0x4000, M88K_CR_VBR));
	put(CODE + 16, BR_SELF);
	set_registers(SUPER, 0);
	r[RMAX] = 0xffffffff;
	r[RMIN] = 0x12345678;
	run(CODE);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 16);
	CHECK_EQ(r[RD], 0xfffff000);
	CHECK_EQ(r[RD + 1], 0xfffff000);
	CHECK_EQ(r[RJ], 0x12345000);

	put(CODE + 4, TRAP(0, 0, TB0, 128));
	set_registers(SUPER, 0);
	r[RMAX] = VBR + 0xff8;
	run(CODE);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * 128);
	CHECK_EQ(cr[M88K_CR_VBR], VBR);
}


/*
 *  Writing to any other control register doesn't cause an exception, and doesn't stop
 *  the emulator. PID is read-only (page 2-11). Reserved bits are read as zero (pages
 *  2-11, 6-22, and 6-25). The registers after cr20 don't exist.
 */
static void test_control_registers(void)
{
	static const uint32_t values[] = { 0xffffffff, 0x12345678, 0 };
	uint32_t *r = cpu->cd.m88k.r;
	uint32_t pid = cpu->cd.m88k.cr[M88K_CR_PID];
	size_t i;
	int cr;

	CHECK(pid != 0);

	for (cr = 0; cr < N_M88K_CONTROL_REGS; cr++) {
		int failed = unit_n_failed;
		uint32_t mask = 0xffffffff;

		if (cr >= M88K_CR_PSR && cr <= M88K_CR_VBR)
			continue;

		if (cr == M88K_CR_PID || cr > M88K_CR_SR3)
			mask = 0;
		else if (cr == M88K_CR_DMT0 || cr == M88K_CR_DMT1 ||
		    cr == M88K_CR_DMT2)
			mask = 0xffff;
		else if (cr == M88K_CR_DMA0 || cr == M88K_CR_DMA1 ||
		    cr == M88K_CR_DMA2)
			mask = 0xfffffffc;

		for (i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
			uint32_t expected = cr == M88K_CR_PID ? pid :
			    values[i] & mask;

			put(CODE, CR(0, RMAX, 0x8000, cr));		/*  stcr  */
			put(CODE + 4, CR(RD, 0, 0x4000, cr));		/*  ldcr  */
			put(CODE + 8, CR(RD + 1, RMIN, 0xc000, cr));	/*  xcr  */
			put(CODE + 12, CR(RJ, 0, 0x4000, cr));
			put(CODE + 16, BR_SELF);
			set_registers(SUPER, 0);
			r[RMAX] = values[i];
			r[RMIN] = ~values[i];
			run(CODE);
			CHECK_EQ((uint32_t) cpu->pc, CODE + 16);
			CHECK_EQ(r[RD], expected);
			CHECK_EQ(r[RD + 1], expected);
			CHECK_EQ(r[RJ], cr == M88K_CR_PID ? pid :
			    ~values[i] & mask);
			cpu->running = true;	/*  (or else the others fail, too)  */
		}

		if (unit_n_failed != failed)
			printf("    ^ cr%i\n", cr);
	}
}


/*  A trap doesn't modify the shadow registers if they are frozen (6.5.5).  */
static void test_frozen_trap(void)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int vector;

	/*  A trap doesn't modify the shadow registers if they are frozen (6.5.5).  */
	for (vector = 0; vector <= 2; vector++) {
		put(CODE, TRAP(0, 0, TB0, (uint32_t) vector));
		set_registers(SUPER | M88K_PSR_SFRZ, 0);
		cr[M88K_CR_SXIP] = 0x1002;
		cr[M88K_CR_SNIP] = 0x2002;
		cr[M88K_CR_SFIP] = 0x3002;
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * vector);
		CHECK(cpu->running);
		CHECK_EQ(cr[M88K_CR_SXIP], 0x1002);
		CHECK_EQ(cr[M88K_CR_SNIP], 0x2002);
		CHECK_EQ(cr[M88K_CR_SFIP], 0x3002);
	}
}


/*
 *  Supervisor trap to vector 0 (e.g. tcnd eq0, r0, 0 used by OMRON LUNA-88K
 *  ROMs to enter the monitor) vectors to VBR + 0 instead of halting the CPU.
 */
static void test_trap_vector_0(void)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	put(CODE, TRAP(2, 0, TCND, 0));
	put(CODE + 4, BR_SELF);
	set_registers(SUPER, 0);
	run(CODE);
	CHECK(cpu->running);
	check_exception(0, SUPER, CODE, CODE + 4, CODE + 8);

	/*  Returning with rte resumes at CODE + 4.  */
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
	CHECK_EQ(cr[M88K_CR_PSR], SUPER);
}


/*
 *  MC88100 imprecise Data Access Exception (6.7.3) with a valid DMT0:
 *  when the next instruction does not read the load's destination register,
 *  SXIP has advanced to NIP | V; when NIP stalls on the load's scoreboard
 *  bit, SXIP stays at PC with V = 0.
 */
static void test_data_access_sxip(void)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	uint32_t pc = CODE + 0x100;

	/*  Case 1: ld r6,r2,0 followed by an unrelated instruction (or r8,r0,0).
	    No scoreboard stall -> SXIP = (pc + 4) | V.  DMA2 retains the
	    faulting address from DMA0 while DMT2 remains 0 (invalid).  */
	put(pc, IMM(0x05, RD, RA, 0));
	put(pc + 4, IMM(0x16, RJ, 0, 0));
	set_registers(SUPER, 0);
	cpu->pc = pc;
	cpu->delay_slot = NOT_DELAYED;
	cpu->cd.m88k.dmt[0] = DMT_VALID | ((uint32_t) RD << 7);
	cpu->cd.m88k.dma[0] = 0xfe800000U;
	m88k_exception(cpu, M88K_EXCEPTION_DATA_ACCESS, 0);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_DATA_ACCESS);
	CHECK_EQ(cr[M88K_CR_SXIP], (pc + 4) | V);
	CHECK_EQ(cr[M88K_CR_SNIP], (pc + 4) | V);
	CHECK_EQ(cr[M88K_CR_SFIP], (pc + 8) | V);
	CHECK_EQ(cr[M88K_CR_DMA0], 0xfe800000U);
	CHECK_EQ(cr[M88K_CR_DMA2], 0xfe800000U);
	CHECK_EQ(cr[M88K_CR_DMT2], 0U);

	/*  Case 2: ld r6,r2,0 followed by cmp r8,r6,r4 (reads r6).
	    Scoreboard stall on r6 -> SXIP = pc (V = 0).  */
	put(pc, IMM(0x05, RD, RA, 0));
	put(pc + 4, REG(RJ, RD, 0x7c00, RONE));
	set_registers(SUPER, 0);
	cpu->pc = pc;
	cpu->delay_slot = NOT_DELAYED;
	cpu->cd.m88k.dmt[0] = DMT_VALID | ((uint32_t) RD << 7);
	m88k_exception(cpu, M88K_EXCEPTION_DATA_ACCESS, 0);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_DATA_ACCESS);
	CHECK_EQ(cr[M88K_CR_SXIP], pc);
	CHECK_EQ(cr[M88K_CR_SNIP], (pc + 4) | V);
	CHECK_EQ(cr[M88K_CR_SFIP], (pc + 8) | V);

	/*  Case 3: store fault (DMT_WRITE set) never scoreboard-stalls NIP.  */
	put(pc, IMM(0x09, RD, RA, 0));
	put(pc + 4, REG(RJ, RD, 0x7c00, RONE));
	set_registers(SUPER, 0);
	cpu->pc = pc;
	cpu->delay_slot = NOT_DELAYED;
	cpu->cd.m88k.dmt[0] = DMT_VALID | DMT_WRITE |
	    ((uint32_t) RD << 7);
	m88k_exception(cpu, M88K_EXCEPTION_DATA_ACCESS, 0);
	CHECK_EQ(cr[M88K_CR_SXIP], (pc + 4) | V);
	CHECK_EQ(cr[M88K_CR_SNIP], (pc + 4) | V);
	CHECK_EQ(cr[M88K_CR_SFIP], (pc + 8) | V);
	cpu->cd.m88k.dmt[0] = 0;
}


/*
 *  jsr (r1) and jsr.n (r1) must read the jump target from r1 before writing
 *  the return address into r1 (MC88100 User's Manual, Section 3.3).
 */
static void test_jsr_r1(void)
{
	uint32_t pc = CODE + 0x200;
	uint32_t target = CODE + 0x300;

	/*  jsr (r1) at pc, jumping to target where br . waits:  */
	put(pc, 0xf400c801);		/*  jsr (r1)  */
	put(pc + 4, BR_SELF);
	put(target, BR_SELF);

	set_registers(USER, 0);
	cpu->cd.m88k.r[1] = target;
	run(pc);
	CHECK_EQ((uint32_t) cpu->pc, target);
	CHECK_EQ(cpu->cd.m88k.r[1], pc + 4);

	/*  jsr.n (r1) with delay slot updating r2:  */
	put(pc, 0xf400cc01);		/*  jsr.n (r1)  */
	put(pc + 4, IMM(0x16, 2, 0, 0x42));	/*  or r2,r0,0x42  */
	put(pc + 8, BR_SELF);
	put(target, BR_SELF);

	set_registers(USER, 0);
	cpu->cd.m88k.r[1] = target;
	cpu->cd.m88k.r[2] = 0;
	run(pc);
	CHECK_EQ((uint32_t) cpu->pc, target);
	CHECK_EQ(cpu->cd.m88k.r[1], pc + 8);
	CHECK_EQ(cpu->cd.m88k.r[2], 0x42U);
}


/*
 *  A program in a device whose reads may have side effects: the instructions which
 *  decide what an exception and rte do must be read anyway.
 */
static uint32_t device_code[2];

static int device_access(struct cpu *c, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len, int writeflag,
	void *extra)
{
	size_t i;

	/*  (The second half fails.)  */
	if (writeflag != MEM_READ || relative_addr >= 0x1000)
		return 0;

	for (i = 0; i < len; i++) {
		uint64_t a = relative_addr + i;
		uint32_t iword = a < sizeof(device_code) ?
		    device_code[a / 4] : BR_SELF;

		data[i] = iword >> (24 - 8 * (a & 3));
	}
	return 1;
}

static void test_device_code(void)
{
	static const struct {
		uint32_t	iword;
		bool		reads_rd;
	} t[] = {
		{ REG(RJ, RD, 0x7c00, RONE), true },	/*  cmp  */
		{ IMM(0x16, RJ, 0, 0), false },		/*  or  */
		{ REG(RJ, RONE, 0x7c00, RD), true },
		{ REG(RJ, RONE, 0x7c00, RONE), false },
	};
	uint32_t *cr = cpu->cd.m88k.cr;
	unsigned char buf[4];
	size_t i;

	memory_device_register(cpu->mem, "test", DEVICE, 0x2000, device_access,
	    NULL, DM_DEFAULT, NULL);

	/*  An instruction is either read, or the caller is told:  */
	device_code[0] = 0x12345678;
	memset(buf, 0x55, sizeof(buf));
	CHECK_EQ(cpu->memory_rw(cpu, cpu->mem, DEVICE, buf, 4, MEM_READ,
	    CACHE_INSTRUCTION | NO_EXCEPTIONS), MEMORY_ACCESS_OK);
	CHECK_EQ(memory_readmax64(cpu, buf, 4), 0x12345678);
	CHECK_EQ(cpu->memory_rw(cpu, cpu->mem, DEVICE + 0x1000, buf, 4, MEM_READ,
	    CACHE_INSTRUCTION | NO_EXCEPTIONS), MEMORY_ACCESS_FAILED);

	/*  But other reads have no side effects:  */
	memset(buf, 0x55, sizeof(buf));
	cpu->memory_rw(cpu, cpu->mem, DEVICE, buf, 4, MEM_READ,
	    CACHE_DATA | NO_EXCEPTIONS);
	CHECK_EQ(memory_readmax64(cpu, buf, 4), 0x55555555);

	/*  The instruction after a load which faults (6.7.3 and 6.8.2):  */
	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		device_code[0] = IMM(0x05, RD, RA, 0);
		device_code[1] = t[i].iword;
		set_registers(SUPER, 0);
		cpu->pc = DEVICE;
		cpu->delay_slot = NOT_DELAYED;
		cpu->cd.m88k.dmt[0] = DMT_VALID | ((uint32_t) RD << 7);
		m88k_exception(cpu, M88K_EXCEPTION_DATA_ACCESS, 0);
		CHECK_EQ(cr[M88K_CR_SXIP], t[i].reads_rd ?
		    DEVICE : (DEVICE + 4) | V);
	}

	/*  A branch at SNIP, whose delay slot is at SFIP, with the E bit: it is
	    the one which causes the exception.  */
	device_code[0] = 0xc4000010;				/*  br.n  */
	rte_e(SUPER, DEVICE | V, (DEVICE + 4) | V | E);
	check_e(SUPER, DEVICE + 4, (DEVICE + 0x40) | V, (DEVICE + 0x44) | V, 0);

	/*  After a branch without a delay slot, the E bit is ignored:  */
	device_code[0] = 0xc0000010;				/*  br  */
	rte_e(SUPER, DEVICE | V, (DEVICE + 4) | V | E);
	CHECK_EQ((uint32_t) cpu->pc, DEVICE + 0x40);
}


int main(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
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
	m = emul_add_machine(emul_new(NULL), NULL);

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}
	m->cpu_name = strdup("88100");

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	for (i = 0; i < 512; i++)
		put(VBR + 8 * i, BR_SELF);
	put(RTE_CODE, RTE);

	test_psr();
	test_vbr();
	test_xcr_r0();
	test_shadow_registers();
	test_control_registers();
	test_delay_slots(CODE + 0x100);
	test_delay_slots(CODE + 0xffc);
	for (i = 0; i < N_TESTS; i++)
		test_all(&tests[i]);
	test_all(NULL);
	test_memory_access();
	test_data_access_sxip();
	test_instruction_access();
	test_frozen_trap();
	test_trap_vector_0();
	test_e_bits(CODE + 0x100);
	test_e_bits(CODE + 0xffc);
	test_e_bit_idle(CODE + 0x100);
	test_branch_to_next(CODE + 0x100);
	test_branch_to_next(CODE + 0xff8);
	test_branch_to_next(CODE + 0xffc);
	test_invalid_sfip(CODE + 0x100);
	test_invalid_sfip(CODE + 0xffc);
	test_jsr_r1();
	test_device_code();

	return unit_result();
}
