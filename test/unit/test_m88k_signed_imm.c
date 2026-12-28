/*
 *  Unit test of the signed immediate mode of the MC88110 (src/cpus/
 *  cpu_m88k_instr.c): if PSR[SGN] is set, the 16-bit immediate operand of add,
 *  sub, div, and cmp, and the immediate index of ld and st, are sign-extended.
 *  Otherwise, and always for the other instructions, they are zero-extended.
 *
 *  The pages are those of the MC88110 Second Generation RISC Microprocessor
 *  User's Manual (1991): 2-10, 3-23 (SIMM16 and SI16), 10-94, and 10-99.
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
#define	DATA		0x40000

#define	BR_SELF		0xc0000000
#define	BR_N(offset)	(0xc4000000 | ((offset) / 4))
#define	IMM(op,d,s1,imm)	(((uint32_t)(op)<<26) | ((uint32_t)(d)<<21) | \
				    ((s1)<<16) | ((imm) & 0xffff))

#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND)
#define	SGN		M88K_PSR_SGN

#define	OVERFLOW	M88K_EXCEPTION_INTEGER_OVERFLOW
#define	MISALIGNED	M88K_EXCEPTION_MISALIGNED_ACCESS

/*  Registers: the destination (and the next one), and source 1  */
#define	RD		6
#define	RA		2

#define	OLD_RD		0x11223344
#define	OLD_RD1		0x55667788

extern struct settings *global_settings;

static struct cpu *cpu;

/*  With an unsigned and a signed immediate operand:  */
struct result {
	int		vector;		/*  or 0, and then:  */
	uint32_t	rd;
};

struct test {
	const char	*name;
	uint32_t	iword;
	uint32_t	a;		/*  s1  */
	struct result	u, s;
};

static const struct test tests[] = {
	{ "add", IMM(0x1c, RD, RA, -3), 10, { 0, 0x10007 }, { 0, 7 } },
	{ "add 0x7fff", IMM(0x1c, RD, RA, 0x7fff), 10,
	    { 0, 0x8009 }, { 0, 0x8009 } },
	{ "add 0x8000", IMM(0x1c, RD, RA, 0x8000), 0,
	    { 0, 0x8000 }, { 0, 0xffff8000 } },
	{ "add max", IMM(0x1c, RD, RA, -1), 0x7fffffff,
	    { OVERFLOW, 0 }, { 0, 0x7ffffffe } },
	{ "add min", IMM(0x1c, RD, RA, -1), 0x80000000,
	    { 0, 0x8000ffff }, { OVERFLOW, 0 } },
	{ "add r0 min", IMM(0x1c, 0, RA, -1), 0x80000000,
	    { 0, OLD_RD }, { OVERFLOW, 0 } },
	{ "sub", IMM(0x1d, RD, RA, -3), 10, { 0, 0xffff000d }, { 0, 13 } },
	{ "sub max", IMM(0x1d, RD, RA, -1), 0x7fffffff,
	    { 0, 0x7fff0000 }, { OVERFLOW, 0 } },
	{ "sub min", IMM(0x1d, RD, RA, -1), 0x80000000,
	    { OVERFLOW, 0 }, { 0, 0x80000001 } },
	{ "div", IMM(0x1e, RD, RA, -3), 0x100000, { 0, 0x10 },
	    { 0, -0x55555u } },
	{ "div min", IMM(0x1e, RD, RA, -1), 0x80000000,
	    { 0, -0x8000u }, { OVERFLOW, 0 } },
	{ "cmp eq", IMM(0x1f, RD, RA, -3), -3u,
	    { 0, M88K_CMP_NE | M88K_CMP_HS | M88K_CMP_HI | M88K_CMP_LT |
	      M88K_CMP_LE },
	    { 0, M88K_CMP_EQ | M88K_CMP_HS | M88K_CMP_LS | M88K_CMP_GE |
	      M88K_CMP_LE } },
	{ "cmp 0", IMM(0x1f, RD, RA, -3), 0,
	    { 0, M88K_CMP_NE | M88K_CMP_LO | M88K_CMP_LS | M88K_CMP_LT |
	      M88K_CMP_LE },
	    { 0, M88K_CMP_NE | M88K_CMP_LO | M88K_CMP_LS | M88K_CMP_GE |
	      M88K_CMP_GT } },

	/*  These have an unsigned operand (IMM16), always:  */
	{ "addu", IMM(0x18, RD, RA, -3), 10, { 0, 0x10007 }, { 0, 0x10007 } },
	{ "subu", IMM(0x19, RD, RA, -3), 0x10000, { 0, 3 }, { 0, 3 } },
	{ "divu", IMM(0x1a, RD, RA, -3), 0x100000, { 0, 0x10 }, { 0, 0x10 } },
	{ "mulu", IMM(0x1b, RD, RA, -3), 2, { 0, 0x1fffa }, { 0, 0x1fffa } },
	{ "and", IMM(0x10, RD, RA, -3), 0x1000f, { 0, 0x1000d },
	    { 0, 0x1000d } },
	{ "mask", IMM(0x12, RD, RA, -3), 0x1000f, { 0, 0xd }, { 0, 0xd } },
	{ "or", IMM(0x16, RD, RA, -3), 0x10000, { 0, 0x1fffd },
	    { 0, 0x1fffd } },
	{ "xor", IMM(0x14, RD, RA, -3), 0x10000, { 0, 0x1fffd },
	    { 0, 0x1fffd } },
	{ "tbnd", IMM(0x3e, 0, RA, -3), 0xfffe,
	    { M88K_EXCEPTION_BOUNDS_CHECK_VIOLATION, 0 },
	    { M88K_EXCEPTION_BOUNDS_CHECK_VIOLATION, 0 } },

	/*  Memory contains a pattern; see pattern().  */
	{ "ld", IMM(0x05, RD, RA, -4), DATA,
	    { 0, 0xfcfdfeff }, { 0, 0x7c7d7e7f } },
	{ "ld 0x7ffc", IMM(0x05, RD, RA, 0x7ffc), DATA + 0x8000,
	    { 0, 0xfcfdfeff }, { 0, 0xfcfdfeff } },
	{ "ld.b", IMM(0x07, RD, RA, -1), DATA,
	    { 0, 0xffffffff }, { 0, 0x7f } },
	{ "ld.bu", IMM(0x03, RD, RA, -1), DATA, { 0, 0xff }, { 0, 0x7f } },
	{ "ld.h", IMM(0x06, RD, RA, -2), DATA,
	    { 0, 0xfffffeff }, { 0, 0x7e7f } },
	{ "ld.hu", IMM(0x02, RD, RA, -2), DATA, { 0, 0xfeff }, { 0, 0x7e7f } },
	{ "ld.d", IMM(0x04, RD, RA, -8), DATA,
	    { 0, 0xf8f9fafb }, { 0, 0x78797a7b } },
	{ "ld misaligned", IMM(0x05, RD, RA, -3), DATA,
	    { MISALIGNED, 0 }, { MISALIGNED, 0 } },
	{ "ld r0", IMM(0x05, 0, RA, -4), DATA, { 0, OLD_RD }, { 0, OLD_RD } },
	{ "ld.d r0", IMM(0x04, 0, RA, -8), DATA, { 0, OLD_RD }, { 0, OLD_RD } },
	{ "st", IMM(0x09, RD, RA, -4), DATA, { 0, OLD_RD }, { 0, OLD_RD } },
	{ "st.b", IMM(0x0b, RD, RA, -1), DATA, { 0, OLD_RD }, { 0, OLD_RD } },
	{ "st.h", IMM(0x0a, RD, RA, -2), DATA, { 0, OLD_RD }, { 0, OLD_RD } },
	{ "st.d", IMM(0x08, RD, RA, -8), DATA, { 0, OLD_RD }, { 0, OLD_RD } },
	{ "st misaligned", IMM(0x09, RD, RA, -3), DATA,
	    { MISALIGNED, 0 }, { MISALIGNED, 0 } },
};

#define	N_TESTS		(sizeof(tests) / sizeof(tests[0]))


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static uint32_t get(uint32_t addr)
{
	unsigned char buf[4];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*
 *  The word at an offset from DATA. With a negative offset, which is 0x10000
 *  less than the unsigned one, bit 7 of each byte is clear.
 */
static uint32_t pattern(int offset)
{
	uint32_t w = 0x01010101 * (uint32_t) (offset & 0xfc) + 0x00010203;

	return offset < 0 ? w & 0x7f7f7f7f : w | 0x80808080;
}


/*
 *  Runs the instruction, at pc, which may be in a delay slot. The translation
 *  of earlier runs isn't invalidated if 'again' is set: if only the PSR has
 *  changed, it must still be right.
 */
static void run(const struct test *t, uint32_t psr, int delayed, int again)
{
	const struct result *res = psr & SGN && cpu->cd.m88k.cpu_type.type ==
	    88110 ? &t->s : &t->u;
	uint32_t *r = cpu->cd.m88k.r, *cr = cpu->cd.m88k.cr;
	uint32_t next = delayed ? CODE + 0x100 : CODE + 8;
	int op = t->iword >> 26, d = (t->iword >> 21) & 31;
	int offset = res == &t->s ? (int16_t) t->iword : (int) (t->iword & 0xffff);
	int failed = unit_n_failed, i;

	for (i = -0x20; i < 0x20; i += 4) {
		put(DATA + 0x10000 + i, pattern(0x10000 + i));
		put(DATA + i, pattern(i));
	}

	memset(r, 0, N_M88K_REGS * sizeof(r[0]));
	r[RA] = t->a;
	r[RD] = OLD_RD;
	r[RD + 1] = OLD_RD1;
	cr[M88K_CR_PSR] = psr;
	cr[M88K_CR_VBR] = VBR;

	if (!again) {
		put(CODE, delayed ? BR_N(0x100) : IMM(0x16, 0, 0, 0));
		put(CODE + 4, t->iword);
		put(CODE + 8, BR_SELF);
		put(CODE + 0x100, BR_SELF);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	}
	cpu->pc = CODE;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);

	if (res->vector != 0) {
		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * res->vector);
		CHECK_EQ(cr[M88K_CR_EPSR], psr);
		CHECK_EQ(cr[M88K_CR_SXIP] & ~3, CODE + 4);
		/*  (On the MC88110, that is ENIP, which is only written if the
		    instruction is in a delay slot.)  */
		if (delayed || cpu->cd.m88k.cpu_type.type == 88100)
			CHECK_EQ(cr[M88K_CR_SNIP] & ~3, next);
		CHECK_EQ(r[RD], OLD_RD);
	} else {
		CHECK_EQ((uint32_t) cpu->pc, next);
		CHECK_EQ(cr[M88K_CR_PSR], psr);
		CHECK_EQ(r[RD], res->rd);
	}

	/*  ld.d also loads the next register, also with r0:  */
	if (op == 0x04)
		CHECK_EQ(r[d + 1], pattern(offset + 4));
	if (op != 0x04 || d == 0)
		CHECK_EQ(r[RD + 1], OLD_RD1);
	CHECK_EQ(r[0], 0);

	for (i = -0x20; i < 0x20; i += 4) {
		uint32_t low = pattern(i), high = pattern(0x10000 + i);
		uint32_t *p = offset < 0 ? &low : &high;

		if (res->vector == 0) {
			if (op == 0x09 && i == -4)
				*p = OLD_RD;
			if (op == 0x0b && i == -4)
				*p = (*p & ~0xffu) | (OLD_RD & 0xff);
			if (op == 0x0a && i == -4)
				*p = (*p & ~0xffffu) | (OLD_RD & 0xffff);
			if (op == 0x08 && i == -8)
				*p = OLD_RD;
			if (op == 0x08 && i == -4)
				*p = OLD_RD1;
		}
		CHECK_EQ(get(DATA + i), low);
		CHECK_EQ(get(DATA + 0x10000 + i), high);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s on the %s, PSR 0x%08x, delayed %i, again %i\n",
		    t->name, cpu->name, (unsigned) psr, delayed, again);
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

	for (i = 0; i < N_TESTS; i++) {
		int delayed;

		/*  The MC88100 has no signed immediate mode, and divides only
		    positive numbers:  */
		if (cpu->cd.m88k.cpu_type.type == 88100 &&
		    tests[i].iword >> 26 == 0x1e && tests[i].a & 0x80000000)
			continue;

		for (delayed = 0; delayed <= 1; delayed++) {
			run(&tests[i], SUPER, delayed, 0);
			run(&tests[i], SUPER | SGN, delayed, 1);
			run(&tests[i], SUPER, delayed, 1);
			run(&tests[i], M88K_PSR_IND | SGN, delayed, 0);
		}
	}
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

	test_cpu_in_child("88110");
	test_cpu_in_child("88100");

	return unit_result();
}
