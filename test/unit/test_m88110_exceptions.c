/*
 *  Unit test of the exceptions of the MC88110 (src/cpus/cpu_m88k.c), which has the
 *  registers EXIP and ENIP instead of the MC88100's SXIP, SNIP, and SFIP, and of
 *  returning with rte. See also test_m88k_exceptions.c, for the MC88100.
 *
 *  Small programs are run on an emulated CPU. Each program, and each exception
 *  vector, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 *
 *  The sections and pages are those of the MC88110 Second Generation RISC
 *  Microprocessor User's Manual (1991).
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

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000
#define	DATA		0x30000
#define	RTE_CODE	0x40000

/*  Bits 9 to 5 of the PSR are always set (page 2-10).  */
#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND | M88K_PSR_SFD)
#define	USER		(M88K_PSR_IND | M88K_PSR_SFD)
#define	SUPER_INTERRUPT	(M88K_PSR_MODE | M88K_PSR_SFD)
#define	D		1	/*  the delay slot bit of EXIP  */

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
#define	LDCR		0x4000
#define	STCR		0x8000
#define	XCR		0xc000

/*  The registers used by the programs:  */
#define	RD		6	/*  ... and the next one  */
#define	RA		2	/*  an address  */
#define	RMAX		3	/*  the largest signed number  */
#define	RONE		4
#define	RJ		8
#define	RPSR		9

#define	OLD_RD		0x01234567
#define	OLD_CR(cr)	(0x5a5a5a00u + 0x10 * (uint32_t) (cr))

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
	/*  7.5.2.1:  */
	{ "ld",       IMM(0x05, RD, RA, 2), USER,  4 },
	{ "ld.d",     IMM(0x04, RD, RA, 4), SUPER, 4 },
	{ "st",       IMM(0x09, RD, RA, 1), USER,  4 },
	{ "xmem",     REG(RD, RA, 0x0400, RONE), USER, 4 },

	/*  7.5.2.2 and 2.3.2:  */
	{ "(unimplemented)", 0xfc000000, USER, 5 },
	{ "ld.d r7",  IMM(0x04, RD + 1, RA, 0), USER, 5 },
	{ "ldcr cr3", CR(RD, 0, LDCR, 3), SUPER, 5 },
	{ "ldcr cr3 user", CR(RD, 0, LDCR, 3), USER, 6 },

	/*  7.5.2.3:  */
	{ "ld.usr",   REG(RD, RA, 0x1500, 0), USER, 6 },
	{ "ldcr",     CR(RD, 0, LDCR, M88K_CR_EPSR), USER, 6 },
	{ "stcr",     CR(0, RD, STCR, M88K_CR_EXIP), USER, 6 },
	{ "tb0",      TRAP(0, 0, TB0, 127), USER, 6 },
	{ "rte",      RTE, USER, 6 },

	/*  7.5.2.4:  */
	{ "tb0",      TRAP(0, 0, TB0, 128), USER, 128 },
	{ "tb1",      TRAP(0, RONE, TB1, 511), SUPER, 511 },
	{ "tcnd",     TRAP(2, 0, TCND, 128), USER, 128 },
	{ "tb0 vector 1", TRAP(0, 0, TB0, 1), SUPER, 1 },
	{ "tb0 vector 2", TRAP(0, 0, TB0, 2), SUPER, 2 },
	{ "tbnd",     IMM(0x3e, 0, RMAX, 1), USER, 7 },
	{ "tbnd reg", REG(0, RMAX, 0xf800, RONE), USER, 7 },

	/*  Table 7-1 and 7.5.2.5:  */
	{ "div",      IMM(0x1e, RD, RMAX, 0), USER, 8 },
	{ "divu.d",   REG(RD, RA, 0x6900, 0), USER, 8 },
	{ "add",      IMM(0x1c, RD, RMAX, 1), USER, 9 },
	{ "muls",     REG(RD, RMAX, 0x6e00, RMAX), USER, 9 },

	/*  7.5.4.1 and 7.5.4.2:  */
	{ "fadd.sss", 0x84002800 | (RD << 21), USER | M88K_PSR_SFD1, 114 },
	{ "fldcr",    CR(RD, 0, 0x4800, 0), USER, 114 },
	{ "fldcr",    CR(RD, 0, 0x4800, 1), SUPER, 114 },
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
	int i;

	cpu->cd.m88k.r[RA] = DATA;
	cpu->cd.m88k.r[RMAX] = 0x7fffffff;
	cpu->cd.m88k.r[RONE] = 1;
	cpu->cd.m88k.r[RD] = cpu->cd.m88k.r[RD + 1] = OLD_RD;
	cpu->cd.m88k.r[RJ] = target;
	for (i = M88K_CR_EPSR; i <= M88K_CR_SR3; i++)
		cpu->cd.m88k.cr[i] = OLD_CR(i);
	cpu->cd.m88k.cr[M88K_CR_PSR] = psr;
	cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;
}


static void run(uint32_t pc)
{
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
}


/*
 *  Check the state in the exception handler (7.3.2). EXIP is the address of the
 *  instruction. If that is in the delay slot of a branch, then D is set, and ENIP
 *  is the address of the next instruction. Otherwise, ENIP isn't written.
 *
 *  Also, both SFU1 and SFU2 are disabled (page 2-10).
 */
static void check_exception(int vector, uint32_t psr, uint32_t addr,
	int delayed, uint32_t next)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int i;

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * vector);
	CHECK_EQ(cr[M88K_CR_EPSR], psr);
	CHECK_EQ(cr[M88K_CR_PSR], psr | M88K_PSR_MODE | M88K_PSR_SFD1 |
	    M88K_PSR_SFD2 | M88K_PSR_IND | M88K_PSR_SFRZ);
	CHECK_EQ(cr[M88K_CR_EXIP], addr | (delayed ? D : 0));
	CHECK_EQ(cr[M88K_CR_ENIP], delayed ? next : OLD_CR(M88K_CR_ENIP));

	/*  The other registers of the MC88100 are unimplemented, or storage
	    registers (table 2-1):  */
	CHECK_EQ(cr[M88K_CR_SSBR], OLD_CR(M88K_CR_SSBR));
	for (i = M88K_CR_SFIP; i <= M88K_CR_SR3; i++)
		if (i != M88K_CR_VBR)
			CHECK_EQ(cr[i], OLD_CR(i));
}


/*
 *  Run the instruction of a test, at addr, in a program which starts at pc.
 *  next is the address of the instruction that comes after it.
 */
static void run_test(const struct test *t, uint32_t pc, uint32_t addr,
	uint32_t next)
{
	uint32_t *cr = cpu->cd.m88k.cr;
	int delayed = addr != pc, failed = unit_n_failed;

	put(addr, t->iword);
	put(next, BR_SELF);
	set_registers(t->psr, next);
	run(pc);
	check_exception(t->vector, t->psr, addr, delayed, next);
	CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD);
	CHECK_EQ(cpu->cd.m88k.r[RD + 1], OLD_RD);

	/*  A handler which just returns runs the instruction again, which
	    causes the same exception (7.3.4 and 7.5.2.4). It doesn't matter
	    what is in ENIP if D is clear:  */
	run(RTE_CODE);
	check_exception(t->vector, t->psr, addr, delayed, next);

	/*  One which emulates or skips it sets EXIP to the address of the next
	    instruction:  */
	cr[M88K_CR_EXIP] = delayed ? cr[M88K_CR_ENIP] : addr + 4;
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, next);
	CHECK_EQ(cr[M88K_CR_PSR], t->psr);

	if (unit_n_failed != failed)
		printf("    ^ %s (vector %i, pc 0x%x, instruction at 0x%x, "
		    "next 0x%x)\n", t->name, t->vector, (int) pc, (int) addr,
		    (int) next);
}


/*
 *  Interrupts are taken between instructions, and also by tb0 and tb1, which may be
 *  in a delay slot. The instruction at addr (a trap) hasn't been executed then,
 *  and is the one which rte returns to.
 */
static void run_interrupt(uint32_t pc, uint32_t addr, uint32_t next)
{
	int delayed = addr != pc, failed = unit_n_failed;

	/*  Interrupts are enabled by the first instruction:  */
	put(pc - 4, CR(0, RPSR, STCR, M88K_CR_PSR));
	put(addr, TRAP(0, RONE, TB1, 128));
	put(next, BR_SELF);
	set_registers(SUPER, next);
	cpu->cd.m88k.r[RPSR] = SUPER_INTERRUPT;
	cpu->cd.m88k.irq_asserted = true;
	run(pc - 4);
	cpu->cd.m88k.irq_asserted = false;
	check_exception(M88K_EXCEPTION_INTERRUPT, SUPER_INTERRUPT, addr, delayed,
	    next);

	run(RTE_CODE);
	check_exception(128, SUPER_INTERRUPT, addr, delayed, next);

	/*  At the start of a run:  */
	set_registers(SUPER_INTERRUPT, next);
	cpu->cd.m88k.irq_asserted = true;
	run(pc);
	cpu->cd.m88k.irq_asserted = false;
	check_exception(M88K_EXCEPTION_INTERRUPT, SUPER_INTERRUPT, pc, 0, 0);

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


static void test_branches(const struct test *t, uint32_t pc)
{
	/*  Targets on the same page, and on another one:  */
	static const int offsets[] = { 0x20, 0x1800 };
	size_t i, j;

	for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		int imm = offsets[i] / 4;
		const struct {
			uint32_t	branch;
			int		taken;
		} branches[] = {
			/*  br.n, bsr.n, bb0.n, bb1.n:  */
			{ 0xc4000000 | imm, 1 },
			{ 0xcc000000 | imm, 1 },
			{ IMM(0x35, 0, 0, imm), 1 },
			{ IMM(0x35, 0, RONE, imm), 0 },
			{ IMM(0x37, 0, RONE, imm), 1 },
			{ IMM(0x37, 0, 0, imm), 0 },

			/*  bcnd.n eq0, ne0, and with unusual conditions:  */
			{ IMM(0x3b, 2, 0, imm), 1 },
			{ IMM(0x3b, 13, 0, imm), 0 },
			{ IMM(0x3b, 15, 0, imm), 1 },
			{ IMM(0x3b, 9, 0, imm), 0 },

			/*  jmp.n, jsr.n:  */
			{ REG(0, 0, 0xc400, RJ), 1 },
			{ REG(0, 0, 0xcc00, RJ), 1 },
		};

		for (j = 0; j < sizeof(branches) / sizeof(branches[0]); j++) {
			put(pc, branches[j].branch);
			test_one(t, pc, pc + 4, branches[j].taken ?
			    pc + offsets[i] : pc + 8);
		}
	}
}


static void test_all(const struct test *t)
{
	n_failed_before = unit_n_failed;

	/*  Also the last instruction on a page:  */
	test_one(t, CODE + 0x100, CODE + 0x100, CODE + 0x104);
	test_one(t, CODE + 0xffc, CODE + 0xffc, CODE + 0x1000);

	/*  In a delay slot, which may be on the next page:  */
	test_branches(t, CODE + 0x100);
	test_branches(t, CODE + 0xffc);
}


/*
 *  Memory access exceptions. EXIP is the address of the instruction, also if that
 *  couldn't be fetched (7.5.3.1 and 7.5.3.2).
 */
static void test_memory_access(void)
{
	int vector, delayed;

	for (vector = 2; vector <= 3; vector++)
		for (delayed = 0; delayed <= 1; delayed++) {
			uint32_t next = CODE + 0x1800;

			set_registers(USER, 0);
			cpu->pc = CODE + 0x100;
			cpu->cd.m88k.delay_target = next;
			cpu->delay_slot = delayed ? TO_BE_DELAYED : NOT_DELAYED;
			m88k_exception(cpu, vector, 0);
			check_exception(vector, USER, CODE + 0x100, delayed,
			    next);

			/*  Then the instruction is executed, once:  */
			put(CODE + 0x100, IMM(0x18, RD, RD, 1));
			put(CODE + 0x104, BR_SELF);
			put(next, BR_SELF);
			run(RTE_CODE);
			CHECK_EQ((uint32_t) cpu->pc, delayed ? next :
			    CODE + 0x104);
			CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD + 1);
		}
}


/*
 *  While the exception-time registers are frozen, any exception is an error
 *  exception (7.3.2, 7.3.3, and 7.5.6). That includes traps, which are exceptions
 *  like the others (7.1 and 7.3).
 */
static void test_frozen(void)
{
	static const uint32_t iwords[] = {
		IMM(0x1c, RD, RMAX, 1), TRAP(0, 0, TB0, 1), TRAP(0, 0, TB0, 200),
		IMM(0x3e, 0, RMAX, 1), 0xfc000000
	};
	uint32_t *cr = cpu->cd.m88k.cr;
	size_t i;

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++) {
		put(CODE, iwords[i]);
		set_registers(SUPER | M88K_PSR_SFRZ, 0);
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_ERROR);
		CHECK_EQ(cr[M88K_CR_EPSR], OLD_CR(M88K_CR_EPSR));
		CHECK_EQ(cr[M88K_CR_EXIP], OLD_CR(M88K_CR_EXIP));
		CHECK_EQ(cr[M88K_CR_ENIP], OLD_CR(M88K_CR_ENIP));
	}
}


/*
 *  Control registers. The MC88110 has five storage registers, cr16 to cr20 (7.3.3
 *  and table 2-1). The reserved bits of EXIP and ENIP are read as zero (figures 7-5
 *  and 7-6, and 2.2.4.1).
 */
static void test_control_registers(void)
{
	static const struct {
		int		cr;
		uint32_t	mask;
	} regs[] = {
		{ M88K_CR_EXIP, ~2u }, { M88K_CR_ENIP, ~3u },
		{ 16, ~0u }, { 17, ~0u }, { 18, ~0u }, { 19, ~0u }, { 20, ~0u },
	};
	uint32_t *r = cpu->cd.m88k.r;
	uint32_t pid = cpu->cd.m88k.cr[M88K_CR_PID];
	size_t i;

	/*  PID is read-only (page 2-8):  */
	put(CODE, CR(0, RMAX, STCR, M88K_CR_PID));
	put(CODE + 4, CR(RD, RMAX, XCR, M88K_CR_PID));
	put(CODE + 8, CR(RD + 1, 0, LDCR, M88K_CR_PID));
	put(CODE + 12, BR_SELF);
	set_registers(SUPER, 0);
	run(CODE);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
	CHECK_EQ(r[RD], pid);
	CHECK_EQ(r[RD + 1], pid);
	cpu->running = true;

	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		int cr = regs[i].cr;

		put(CODE, CR(0, RMAX, STCR, cr));
		put(CODE + 4, CR(RD, RA, XCR, cr));
		put(CODE + 8, CR(RD + 1, 0, LDCR, cr));
		put(CODE + 12, BR_SELF);
		set_registers(SUPER, 0);
		r[RMAX] = 0xffffffff;
		r[RA] = 0x12345677;
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
		CHECK_EQ(r[RD], regs[i].mask);
		CHECK_EQ(r[RD + 1], 0x12345677 & regs[i].mask);
		cpu->running = true;	/*  (or else the other tests fail, too)  */
	}
}


/*
 *  Accessing an unimplemented register causes an unimplemented opcode exception
 *  (2.2.4.1, table 2-1, and page 10-89). Those which are for "internal use only"
 *  don't.
 */
static void test_unimplemented_registers(void)
{
	static const int funcs[] = { LDCR, STCR, XCR };
	int i, n;

	for (n = 3; n < 64; n++) {
		int unimplemented = n == 3 || n == 6 || (n >= 8 && n <= 13) ||
		    (n >= 21 && n <= 24) || (n >= 37 && n <= 39) || n >= 52;
		int failed = unit_n_failed;

		if (!unimplemented && n != 14 && n != 15)
			continue;

		for (i = 0; i < 3; i++) {
			/*  Exceptions to this, see m88k_cr_exception():  */
			if ((n == 6 && funcs[i] == STCR) ||
			    (n == 10 && funcs[i] == LDCR))
				continue;

			put(CODE, CR(funcs[i] == STCR ? 0 : RD,
			    funcs[i] == LDCR ? 0 : RONE, funcs[i], n));
			put(CODE + 4, BR_SELF);
			set_registers(SUPER, 0);
			run(CODE);
			if (unimplemented) {
				check_exception(5, SUPER, CODE, 0, 0);
				CHECK_EQ(cpu->cd.m88k.r[RD], OLD_RD);
			} else
				CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
			cpu->running = true;
		}

		if (unit_n_failed != failed)
			printf("    ^ cr%i\n", n);
	}
}


/*
 *  Bits 9 to 5 of the PSR are always set (page 2-10), and so are those of the EPSR,
 *  which has exactly the same format (page 7-8). Bits 27 and 24 to 10 are always read as
 *  zero (figure 2-5 and page 2-10).
 */
static void test_psr(void)
{
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;
	int i;

	/*  The CPU has been set up, but nothing has been executed yet:  */
	CHECK_EQ(cr[M88K_CR_PSR], SUPER);

	for (i = M88K_CR_PSR; i <= M88K_CR_EPSR; i++) {
		put(CODE, CR(0, RPSR, STCR, i));
		put(CODE + 4, CR(RD, 0, LDCR, i));
		put(CODE + 8, CR(RD + 1, RPSR, XCR, i));
		put(CODE + 12, BR_SELF);
		set_registers(SUPER, 0);
		r[RPSR] = M88K_PSR_MODE | M88K_PSR_IND;
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
		CHECK_EQ(r[RD], SUPER);
		CHECK_EQ(r[RD + 1], SUPER);
		CHECK_EQ(cr[i], SUPER);

		set_registers(SUPER, 0);
		r[RPSR] = 0xbfffffff;
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
		CHECK_EQ(r[RD], 0xb60003ff);
		CHECK_EQ(r[RD + 1], 0xb60003ff);
	}

	/*  rte:  */
	set_registers(SUPER, 0);
	cr[M88K_CR_EPSR] = M88K_PSR_MODE | M88K_PSR_IND;
	cr[M88K_CR_EXIP] = CODE + 12;
	run(RTE_CODE);
	CHECK_EQ(cr[M88K_CR_PSR], SUPER);

	/*  After a reset, all of MODE, SER, SRM, SFD2, SFD1, MXM, IND, and EFRZ are
	    set (pages 2-9 to 2-11):  */
	m88k_cpu_reset(cpu);
	CHECK_EQ(cr[M88K_CR_PSR], 0xa20003ff);
}


/*
 *  The vectors are on one page, so the lower 12 bits of VBR are always read as zero,
 *  and aren't part of a vector's address (7.2.2 and
 *  page 2-6).
 */
static void test_vbr(void)
{
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;

	put(CODE, CR(0, RMAX, STCR, M88K_CR_VBR));		/*  stcr  */
	put(CODE + 4, CR(RD, 0, LDCR, M88K_CR_VBR));		/*  ldcr  */
	put(CODE + 8, CR(RD + 1, RPSR, XCR, M88K_CR_VBR));	/*  xcr  */
	put(CODE + 12, CR(RJ, 0, LDCR, M88K_CR_VBR));
	put(CODE + 16, BR_SELF);
	set_registers(SUPER, 0);
	r[RMAX] = 0xffffffff;
	r[RPSR] = 0x12345678;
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
	m->cpu_name = strdup("88110");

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
	for (i = 0; i < N_TESTS; i++)
		test_all(&tests[i]);
	test_all(NULL);
	test_memory_access();
	test_frozen();
	test_control_registers();
	test_unimplemented_registers();

	return unit_result();
}
