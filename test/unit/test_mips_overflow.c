/*
 *  Unit test of integer overflow exceptions in the MIPS add, addi, sub, dadd,
 *  daddi, and dsub instructions (src/cpus/cpu_mips_instr.c).
 *
 *  Small programs are run on emulated CPUs. Each program, and the exception
 *  handler, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 */

#include <stdio.h>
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

/*  Instruction encodings:  */
#define	RTYPE(rs,rt,rd,func)	(((rs)<<21) | ((rt)<<16) | ((rd)<<11) | (func))
#define	ITYPE(op,rs,rt,imm)	(((uint32_t)(op)<<26) | ((rs)<<21) |	\
				    ((rt)<<16) | ((imm) & 0xffff))
#define	F_ADD		0x20
#define	F_ADDU		0x21
#define	F_SUB		0x22
#define	F_DADD		0x2c
#define	F_DSUB		0x2e
#define	OP_ADDI		0x08
#define	OP_ADDIU	0x09
#define	OP_DADDI	0x18

/*  The registers used by the programs:  */
#define	RS		4
#define	RT		5
#define	RD		6
#define	RJ		7

#define	OLD_RD		0x0123456789abcdefULL

#define	MAX32		0x7fffffffULL
#define	MIN32		0xffffffff80000000ULL
#define	MAX64		0x7fffffffffffffffULL
#define	MIN64		0x8000000000000000ULL
#define	NEG(x)		((uint64_t)-(int64_t)(x))

extern struct settings *global_settings;

static struct cpu *cpu;

struct test {
	const char	*name;
	int		only64;
	uint32_t	func;		/*  register form, if op is 0  */
	uint32_t	op;		/*  immediate form  */
	uint64_t	a;
	uint64_t	b;		/*  rt, or the immediate  */
	int		overflow;
	uint64_t	result;		/*  if there is no overflow  */
};

static const struct test tests[] = {
	{ "add",   0, F_ADD, 0, 5, 7, 0, 12 },
	{ "add",   0, F_ADD, 0, 5, NEG(10), 0, NEG(5) },
	{ "add",   0, F_ADD, 0, MAX32 - 1, 1, 0, MAX32 },
	{ "add",   0, F_ADD, 0, MAX32, 1, 1, 0 },
	{ "add",   0, F_ADD, 0, 1, MAX32, 1, 0 },
	{ "add",   0, F_ADD, 0, MAX32, MAX32, 1, 0 },
	{ "add",   0, F_ADD, 0, MIN32 + 1, NEG(1), 0, MIN32 },
	{ "add",   0, F_ADD, 0, MIN32, NEG(1), 1, 0 },
	{ "add",   0, F_ADD, 0, MIN32, MIN32, 1, 0 },
	{ "add",   0, F_ADD, 0, MIN32, MAX32, 0, NEG(1) },

	{ "addi",  0, 0, OP_ADDI, 5, 7, 0, 12 },
	{ "addi",  0, 0, OP_ADDI, 5, NEG(10), 0, NEG(5) },
	{ "addi",  0, 0, OP_ADDI, MAX32, 0, 0, MAX32 },
	{ "addi",  0, 0, OP_ADDI, MAX32 - 0x7fff, 0x7fff, 0, MAX32 },
	{ "addi",  0, 0, OP_ADDI, MAX32 - 0x7ffe, 0x7fff, 1, 0 },
	{ "addi",  0, 0, OP_ADDI, MAX32, 1, 1, 0 },
	{ "addi",  0, 0, OP_ADDI, MIN32 + 0x8000, NEG(0x8000), 0, MIN32 },
	{ "addi",  0, 0, OP_ADDI, MIN32 + 0x7fff, NEG(0x8000), 1, 0 },
	{ "addi",  0, 0, OP_ADDI, MIN32, NEG(1), 1, 0 },

	/*  Note: The negative of the most negative number isn't
	    representable, so sub isn't the same as adding -rt.  */
	{ "sub",   0, F_SUB, 0, 12, 7, 0, 5 },
	{ "sub",   0, F_SUB, 0, 5, 10, 0, NEG(5) },
	{ "sub",   0, F_SUB, 0, MAX32 - 1, NEG(1), 0, MAX32 },
	{ "sub",   0, F_SUB, 0, MAX32, NEG(1), 1, 0 },
	{ "sub",   0, F_SUB, 0, MIN32 + 1, 1, 0, MIN32 },
	{ "sub",   0, F_SUB, 0, MIN32, 1, 1, 0 },
	{ "sub",   0, F_SUB, 0, MIN32, MAX32, 1, 0 },
	{ "sub",   0, F_SUB, 0, MIN32, 0, 0, MIN32 },
	{ "sub",   0, F_SUB, 0, 0, MIN32 + 1, 0, MAX32 },
	{ "sub",   0, F_SUB, 0, 0, MIN32, 1, 0 },
	{ "sub",   0, F_SUB, 0, NEG(1), MIN32, 0, MAX32 },
	{ "sub",   0, F_SUB, 0, MIN32, MIN32, 0, 0 },

	{ "dadd",  1, F_DADD, 0, 5, NEG(10), 0, NEG(5) },
	{ "dadd",  1, F_DADD, 0, MAX32, 1, 0, MAX32 + 1 },
	{ "dadd",  1, F_DADD, 0, MAX64 - 1, 1, 0, MAX64 },
	{ "dadd",  1, F_DADD, 0, MAX64, 1, 1, 0 },
	{ "dadd",  1, F_DADD, 0, MIN64 + 1, NEG(1), 0, MIN64 },
	{ "dadd",  1, F_DADD, 0, MIN64, NEG(1), 1, 0 },
	{ "dadd",  1, F_DADD, 0, MIN64, MIN64, 1, 0 },

	{ "daddi", 1, 0, OP_DADDI, 5, NEG(10), 0, NEG(5) },
	{ "daddi", 1, 0, OP_DADDI, MAX32, 1, 0, MAX32 + 1 },
	{ "daddi", 1, 0, OP_DADDI, MAX64 - 0x7fff, 0x7fff, 0, MAX64 },
	{ "daddi", 1, 0, OP_DADDI, MAX64 - 0x7ffe, 0x7fff, 1, 0 },
	{ "daddi", 1, 0, OP_DADDI, MIN64 + 0x8000, NEG(0x8000), 0, MIN64 },
	{ "daddi", 1, 0, OP_DADDI, MIN64 + 0x7fff, NEG(0x8000), 1, 0 },

	{ "dsub",  1, F_DSUB, 0, 5, 10, 0, NEG(5) },
	{ "dsub",  1, F_DSUB, 0, MIN32, 1, 0, MIN32 - 1 },
	{ "dsub",  1, F_DSUB, 0, MAX64 - 1, NEG(1), 0, MAX64 },
	{ "dsub",  1, F_DSUB, 0, MAX64, NEG(1), 1, 0 },
	{ "dsub",  1, F_DSUB, 0, MIN64 + 1, 1, 0, MIN64 },
	{ "dsub",  1, F_DSUB, 0, MIN64, 1, 1, 0 },
	{ "dsub",  1, F_DSUB, 0, 0, MIN64 + 1, 0, MAX64 },
	{ "dsub",  1, F_DSUB, 0, 0, MIN64, 1, 0 },
	{ "dsub",  1, F_DSUB, 0, NEG(1), MIN64, 0, MAX64 },
	{ "dsub",  1, F_DSUB, 0, MIN64, MIN64, 0, 0 },

	/*  These never cause exceptions:  */
	{ "addu",  0, F_ADDU, 0, MAX32, 1, 0, MIN32 },
	{ "addiu", 0, 0, OP_ADDIU, MIN32, NEG(1), 0, MAX32 },
};

#define	N_TESTS		(sizeof(tests) / sizeof(tests[0]))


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


/*  Returns the instruction. dst is its destination register.  */
static uint32_t encode(const struct test *t, int dst)
{
	if (t->op != 0)
		return ITYPE(t->op, RS, dst, (uint32_t) t->b);
	return RTYPE(RS, RT, dst, t->func);
}


static void run(const struct test *t, uint64_t pc)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;

	cpu->cd.mips.gpr[RS] = t->a;
	cpu->cd.mips.gpr[RT] = t->b;
	cpu->cd.mips.gpr[RD] = OLD_RD;
	cop0[COP0_STATUS] = 0;
	cop0[COP0_CAUSE] = 0;
	cop0[COP0_EPC] = 0;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
}


/*
 *  Check the state after an instruction. pc is where the program's loop is,
 *  and epc is the expected EPC (with bd set if it was in a delay slot).
 */
static void check(const struct test *t, int dst, uint64_t pc, uint64_t epc,
	int bd)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t handler = KSEG0 +
	    (cpu->cd.mips.cpu_type.exc_model == EXC3K ? 0x80 : 0x180);
	uint64_t old = dst == RS ? t->a : dst == RT ? t->b :
	    dst == RD ? OLD_RD : 0;
	int failed = unit_n_failed;

	if (t->overflow) {
		CHECK(in_loop(handler));
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_EXCCODE_MASK)
		    >> CAUSE_EXCCODE_SHIFT, EXCEPTION_OV);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_BD) != 0, bd);
		CHECK_EQ(regval(cop0[COP0_EPC]), regval(epc));
		CHECK_EQ(regval(cpu->cd.mips.gpr[dst]), regval(old));
	} else {
		CHECK(in_loop(pc));
		CHECK_EQ(cop0[COP0_CAUSE], 0);
		CHECK_EQ(cop0[COP0_EPC], 0);
		CHECK_EQ(regval(cpu->cd.mips.gpr[dst]),
		    dst == 0 ? 0 : regval(t->result));
	}

	/*  The zero register is always zero:  */
	CHECK_EQ(cpu->cd.mips.gpr[0], 0);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s 0x%" PRIx64 ", 0x%" PRIx64 " (register %i"
		    ", delay slot: %i, epc 0x%" PRIx64 ")\n",
		    cpu->cd.mips.cpu_type.name, t->name, t->a, t->b, dst, bd,
		    epc);
}


/*  An instruction which isn't in a delay slot.  */
static void test_plain(const struct test *t, int dst, uint64_t addr)
{
	put(addr, encode(t, dst));
	put_loop(addr + 8);
	put(addr + 4, NOP);
	run(t, addr);
	check(t, dst, addr + 8, addr, 0);
}


/*  An instruction in the delay slot of a branch to target, if taken.  */
static void test_delayslot(const struct test *t, uint64_t addr,
	uint32_t branch, uint64_t target, int taken)
{
	put(addr, branch);
	put(addr + 4, encode(t, RD));
	put_loop(addr + 8);
	put_loop(target);
	cpu->cd.mips.gpr[RJ] = target;
	run(t, addr);
	check(t, RD, taken ? target : addr + 8, addr, 1);
}


static void test_branches(const struct test *t, uint64_t addr)
{
	/*  Targets on the same page, and on another one:  */
	static const int offsets[] = { 0x20, 0x1800 };
	size_t i;

	for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		int imm = offsets[i] / 4 - 1;
		uint64_t target = addr + offsets[i];

		/*  b, bne (not taken), blez, bgez, bgezal, j, jal, jr, jalr:  */
		test_delayslot(t, addr, ITYPE(4, 0, 0, imm), target, 1);
		test_delayslot(t, addr, ITYPE(5, 0, 0, imm), target, 0);
		test_delayslot(t, addr, ITYPE(5, RJ, 0, imm), target, 1);
		test_delayslot(t, addr, ITYPE(6, 0, 0, imm), target, 1);
		test_delayslot(t, addr, ITYPE(1, 0, 1, imm), target, 1);
		test_delayslot(t, addr, ITYPE(1, 0, 17, imm), target, 1);
		test_delayslot(t, addr, (2 << 26) |
		    ((target >> 2) & 0x3ffffff), target, 1);
		test_delayslot(t, addr, (3 << 26) |
		    ((target >> 2) & 0x3ffffff), target, 1);
		test_delayslot(t, addr, RTYPE(RJ, 0, 0, 8), target, 1);
		test_delayslot(t, addr, RTYPE(RJ, 0, 31, 9), target, 1);

		/*  beql:  */
		if (cpu->cd.mips.cpu_type.isa_level >= 2)
			test_delayslot(t, addr, ITYPE(20, 0, 0, imm),
			    target, 1);
	}
}


static void test_cpu(struct emul *emul, const char *cpu_name)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);
	static char type[] = "baremips";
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
	CHECK_EQ(cpu->is_32bit, cpu->cd.mips.cpu_type.isa_level <= 2 ||
	    cpu->cd.mips.cpu_type.isa_level == 32);

	put_loop(KSEG0 + 0x80);
	put_loop(KSEG0 + 0x180);

	for (i = 0; i < N_TESTS; i++) {
		const struct test *t = &tests[i];

		if (t->only64 && cpu->is_32bit)
			continue;

		test_plain(t, RD, CODE);
		test_plain(t, RS, CODE);
		if (t->op == 0)
			test_plain(t, RT, CODE);

		/*  With the zero register as the destination, there is no
		    result, but still an exception:  */
		test_plain(t, 0, CODE);

		/*  The last instruction on a page:  */
		test_plain(t, RD, CODE + 0xffc);

		/*  In a delay slot, which may be on the next page:  */
		test_branches(t, CODE + 0x100);
		test_branches(t, CODE + 0xffc);
	}
}


int main(void)
{
	struct emul *emul;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);

	test_cpu(emul, "R3000");
	test_cpu(emul, "4Kc");
	test_cpu(emul, "R4400");
	test_cpu(emul, "5KE");

	return unit_result();
}
