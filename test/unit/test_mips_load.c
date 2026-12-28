/*
 *  Unit test of the MIPS load instructions (src/cpus/cpu_mips_instr_loadstore.c)
 *  with the most significant bit of each byte set and clear, on 32-bit and
 *  64-bit CPUs of both byte orders.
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
#include "opcodes_mips.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	KSEG0		0xffffffff80000000ULL
#define	CODE		(KSEG0 + 0x20000)
#define	DATA		(KSEG0 + 0x30000)

#define	B_SELF		0x1000ffff	/*  b .  */
#define	LOAD(op,rt,imm)	(((uint32_t)(op)<<26) | (RS<<21) | ((rt)<<16) | (imm))

#define	RS		4
#define	RT		5	/*  ... and the next one  */

extern struct settings *global_settings;

static struct cpu *cpu;

static const struct {
	const char	*name;
	int		op;
	int		size;
	int		is_signed;
} loads[] = {
	{ "lb",  HI6_LB,  1, 1 },
	{ "lbu", HI6_LBU, 1, 0 },
	{ "lh",  HI6_LH,  2, 1 },
	{ "lhu", HI6_LHU, 2, 0 },
	{ "lw",  HI6_LW,  4, 1 },
	{ "lwu", HI6_LWU, 4, 0 },
	{ "ld",  HI6_LD,  8, 0 },
};

static const unsigned char data[] = {
	0x89, 0xab, 0xcd, 0xef, 0x01, 0x23, 0x45, 0x67,
	0x7f, 0xff, 0xff, 0x80, 0x80, 0x00, 0x00, 0x7f,
	0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80,
};


static void put(uint64_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr - KSEG0, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static uint64_t expected(int offset, int size, int is_signed)
{
	uint64_t x = 0;

	for (int i = 0; i < size; i++)
		x = (x << 8) | data[offset + (cpu->byte_order ==
		    EMUL_BIG_ENDIAN ? i : size - 1 - i)];
	if (is_signed && (x >> (size * 8 - 1)) != 0 && size < 8)
		x |= ~0ULL << (size * 8);
	return cpu->is_32bit ? (uint32_t) x : x;
}


static void test_loads(void)
{
	for (size_t i = 0; i < sizeof(loads) / sizeof(loads[0]); i++) {
		int op = loads[i].op, size = loads[i].size;

		if (cpu->is_32bit && (op == HI6_LWU || op == HI6_LD))
			continue;

		for (int offset = 0; offset < (int) sizeof(data);
		    offset += size) {
			uint64_t e = expected(offset, size, loads[i].is_signed);
			int failed = unit_n_failed;

			/*  The first load is slow, and makes the page
			    available for the second one.  */
			put(CODE, LOAD(op, RT, offset));
			put(CODE + 4, LOAD(op, RT + 1, offset));
			put(CODE + 8, B_SELF);
			put(CODE + 12, 0);

			cpu->cd.mips.gpr[RS] = DATA;
			cpu->cd.mips.gpr[RT] = cpu->cd.mips.gpr[RT + 1] = 0x42;
			cpu->invalidate_code_translation(cpu, 0,
			    INVALIDATE_ALL);
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
			cpu->pc = CODE;
			cpu->delay_slot = 0;
			cpu->run_instr(cpu);

			for (int j = 0; j < 2; j++) {
				uint64_t x = cpu->cd.mips.gpr[RT + j];
				CHECK_EQ(cpu->is_32bit ? (uint32_t) x : x, e);
			}
			if (unit_n_failed != failed)
				printf("    ^ %s: %s, offset %i, %s endian\n",
				    cpu->cd.mips.cpu_type.name, loads[i].name,
				    offset, cpu->byte_order ==
				    EMUL_BIG_ENDIAN ? "big" : "little");
		}
	}
}


static void test_cpu(struct emul *emul, const char *cpu_name)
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

	for (size_t i = 0; i < sizeof(data); i++) {
		unsigned char byte = data[i];
		cpu->memory_rw(cpu, cpu->mem, DATA - KSEG0 + i, &byte, 1,
		    MEM_WRITE, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	}

	cpu->byte_order = EMUL_BIG_ENDIAN;
	test_loads();
	cpu->byte_order = EMUL_LITTLE_ENDIAN;
	test_loads();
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
	test_cpu(emul, "R4400");

	return unit_result();
}
