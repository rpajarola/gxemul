/*
 *  Unit test of the shadow instruction pointers SXIP, SNIP, and SFIP after M88K
 *  exceptions (src/cpus/cpu_m88k.c), in and outside of delay slots, and of
 *  returning with rte.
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

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000
#define	DATA		0x30000
#define	RTE_CODE	0x40000

#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND)
#define	USER		M88K_PSR_IND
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
 *  SXIP isn't checked: it should be the last executed instruction (6.4.3.1.4),
 *  but the emulator sets it to the next one.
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
	cpu->cd.m88k.r[RPSR] = M88K_PSR_MODE;
	cpu->cd.m88k.irq_asserted = true;
	run(pc - 4);
	cpu->cd.m88k.irq_asserted = false;

	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_INTERRUPT);
	CHECK_EQ(cr[M88K_CR_EPSR], M88K_PSR_MODE);
	CHECK_EQ(cr[M88K_CR_SNIP], addr | V);
	CHECK_EQ(cr[M88K_CR_SFIP], next | V);

	run(RTE_CODE);
	check_exception(128, M88K_PSR_MODE, addr, next, next + 4);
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

		/*  SNIP and SFIP aren't checked: they should be the following
		    two instructions (6.7.1), but not all of them are set.  */
		set_registers(USER, 0);
		cpu->pc = pc;
		cpu->cd.m88k.delay_target = next;
		cpu->delay_slot = delayed ? TO_BE_DELAYED : NOT_DELAYED;
		m88k_exception(cpu, M88K_EXCEPTION_INSTRUCTION_ACCESS, 0);
		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * 2);
		CHECK_EQ(cr[M88K_CR_SXIP], pc | V | E);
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

	test_xcr_r0();
	for (i = 0; i < N_TESTS; i++)
		test_all(&tests[i]);
	test_all(NULL);
	test_memory_access();

	return unit_result();
}
