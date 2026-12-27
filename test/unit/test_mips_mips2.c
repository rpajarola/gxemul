/*
 *  Unit test of MIPS II and III instructions, and of reserved ones
 *  (src/cpus/cpu_mips_instr.c and cpu_mips_coproc.c):
 *
 *  o)  tgei, tgeiu, tlti, tltiu, teqi, and tnei.
 *  o)  The reserved SPECIAL function 0x0e.
 *
 *  Small programs are run on emulated CPUs. Each program, and the exception
 *  handler, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 *
 *  References: MIPS IV Instruction Set, rev 3.2 ("ISA"), and MIPS R4000
 *  Microprocessor User's Manual, 2nd ed. ("R4000").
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
#define	B_3		0x10000003	/*  b .+16  */

#define	RS		4

extern struct settings *global_settings;

static struct cpu *cpu;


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
	cpu->run_instr(cpu);
}


/*
 *  Runs an instruction at addr, or in the delay slot of a branch there, and
 *  checks that it causes an exception, or none if exccode is -1.
 */
static void test_exception(const char *name, uint32_t iword, uint64_t addr,
	int bd, uint32_t status, int exccode)
{
	uint64_t *cop0 = cpu->cd.mips.coproc[0]->reg;
	uint64_t handler = KSEG0 +
	    (cpu->cd.mips.cpu_type.exc_model == EXC3K ? 0x80 : 0x180);
	int failed = unit_n_failed;

	put(addr, bd ? B_3 : iword);
	put(addr + 4, bd ? iword : NOP);
	put_loop(addr + 8);
	put_loop(addr + 16);
	run(addr, status);

	if (exccode >= 0) {
		CHECK(in_loop(handler));
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_EXCCODE_MASK)
		    >> CAUSE_EXCCODE_SHIFT, exccode);
		CHECK_EQ((cop0[COP0_CAUSE] & CAUSE_BD) != 0, bd);
		CHECK_EQ(regval(cop0[COP0_EPC]), regval(addr));
	} else {
		CHECK(in_loop(addr + (bd ? 16 : 8)));
		CHECK_EQ(cop0[COP0_CAUSE] & (CAUSE_EXCCODE_MASK | CAUSE_BD), 0);
		CHECK_EQ(cop0[COP0_EPC], 0);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s (0x%08" PRIx32 "), rs = 0x%" PRIx64
		    ", delay slot: %i\n", cpu->cd.mips.cpu_type.name, name,
		    iword, cpu->cd.mips.gpr[RS], bd);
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
 *  SPECIAL function 0x0e is reserved in all of MIPS I to IV (ISA, tables A-37
 *  to A-40), and a Reserved Instruction exception (R4000, p. 139), whatever
 *  the other fields are.
 */
static void test_reserved_special(void)
{
	test_exceptions("special 0x0e", 0x0000000e, EXCEPTION_RI);
	test_exceptions("special 0x0e", 0x03ffffce, EXCEPTION_RI);
}


static void test_cpu(struct emul *emul, const char *cpu_name, int isa_level)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);
	static char type[] = "baremips";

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
	if (isa_level != 0)
		cpu->cd.mips.cpu_type.isa_level = isa_level;

	put_loop(KSEG0 + 0x80);
	put_loop(KSEG0 + 0x180);

	test_immediate_traps();
	test_reserved_special();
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

	test_cpu(emul, "R3000", 0);	/*  MIPS I  */
	test_cpu(emul, "R4400", 0);	/*  MIPS III  */
	test_cpu(emul, "R5000", 0);	/*  MIPS IV  */
	test_cpu(emul, "R10000", 0);
	test_cpu(emul, "4Kc", 0);	/*  MIPS32  */
	test_cpu(emul, "5KE", 0);	/*  MIPS64  */

	/*  The emulator has no machine setup for its MIPS II CPUs, so this
	    is an R3000 with the instructions of MIPS II:  */
	test_cpu(emul, "R3000", 2);

	return unit_result();
}
