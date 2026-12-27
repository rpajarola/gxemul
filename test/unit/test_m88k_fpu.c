/*
 *  Unit test of the SFU1 (floating point) precise exceptions of the M88K
 *  (src/cpus/cpu_m88k_instr.c): the exception registers.
 *
 *  The page and section numbers are those of the MC88100 RISC Microprocessor
 *  User's Manual (2nd edition, 1990).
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
#define	FLT		0x04
#define	FADD		0x05
#define	FSUB		0x06
#define	FCMP		0x07
#define	INT		0x09
#define	NINT		0x0a
#define	TRNC		0x0b
#define	FDIV		0x0e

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

#define	S_1_5		{ 0x3fc00000, 0x11111111 }
#define	S_3		{ 0x40400000, 0x22222222 }
#define	D_1_5		{ 0x3ff80000, 0 }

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
	int op = t->op >> 11, i;
	int has_s1 = op != FLT && op != INT && op != NINT && op != TRNC;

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
	    ((has_s1 ? RA : 0) << 16) | t->op | RB);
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
	CHECK_EQ(cr[M88K_CR_SNIP] & ~3, CODE + 4);
	CHECK_EQ(cr[M88K_CR_SFIP] & ~3, CODE + 8);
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
	if (op != FLT && op != INT && op != NINT && op != TRNC) {
		CHECK_EQ(fcr[1], t->operands[0]);
		CHECK_EQ(fcr[2], t->operands[1]);
	}
	if (op != FLT)
		CHECK_EQ(fcr[3], t->operands[2]);
	CHECK_EQ(fcr[4], t->operands[3]);
	CHECK_EQ(fcr[5], t->op | (uint32_t) d);		/*  6.8.1.8  */
}


static void run_test(const struct test *t)
{
	int failed = unit_n_failed;

	run(t, 6, PSR);
	check_exception(PSR);
	check_registers(t, 6, 0);
	check_fp_registers(t, 6, t->cause);

	if (unit_n_failed != failed)
		printf("    ^ %s on the %s\n", t->name, cpu->name);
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

	for (i = 0; i < N(tests_88100); i++)
		run_test(&tests_88100[i]);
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

	return unit_result();
}
