#ifndef	TEST_PPC_H
#define	TEST_PPC_H

/*
 *  Helpers for the unit tests which run small programs on emulated PowerPC
 *  CPUs.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "thirdparty/ppc_spr.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	CODE		0x20000
#define	B_SELF		0x48000000	/*  b .  */
#define	NOP		0x60000000

extern struct settings *global_settings;

static struct emul *emul;
static struct cpu *cpu;


static inline void put(uint64_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*
 *  Sets an instruction BAT and the data BAT with the same number, or the BAT for both
 *  on the 601, for the user and the supervisor. mask is the size of the block, minus
 *  1. pp has the same meaning in both formats, since both keys are set on the 601.
 *  (PowerPC 601 User's Manual, tables 6-7, 6-11, and 6-12.)
 */
static inline void set_bat(int nr, uint32_t virt, uint32_t phys, uint32_t mask,
	int pp)
{
	uint64_t *bat = &cpu->cd.ppc.spr[SPR_IBAT0U + 2 * nr];

	if (strcmp(cpu->name, "PPC601") == 0) {
		bat[0] = virt | 0xc | pp;
		bat[1] = phys | 0x40 | mask >> 17;
	} else {
		bat[0] = bat[8] = virt | mask >> 17 << 2 | 3;
		bat[1] = bat[9] = phys | pp;
	}
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}

static inline void clear_bat(int nr)
{
	uint64_t *bat = &cpu->cd.ppc.spr[SPR_IBAT0U + 2 * nr];

	bat[0] = bat[1] = 0;
	if (strcmp(cpu->name, "PPC601") != 0)
		bat[8] = bat[9] = 0;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  Runs until the program has reached an endless loop.  */
static inline void run(uint64_t pc, uint64_t msr)
{
	/*  Address translation is turned on or off?  */
	if ((cpu->cd.ppc.msr ^ msr) & (PPC_MSR_IR | PPC_MSR_DR))
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	cpu->cd.ppc.msr = msr;

	/*  No unexpected decrementer interrupts:  */
	cpu->cd.ppc.spr[SPR_DEC] = 0x7fffffff;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->running = 1;
	cpu->run_instr(cpu);
}


/*  405: Writes a TLB entry, with the instructions tlbwehi and tlbwelo. (PPC405 Core
    User's Manual, page 9-188.) CODE is overwritten.  */
static inline void write_tlb_405(int nr, uint32_t hi, uint32_t lo, int tid)
{
	uint64_t *gpr = cpu->cd.ppc.gpr, *spr = cpu->cd.ppc.spr;
	uint64_t old4 = gpr[4], old5 = gpr[5], old6 = gpr[6];
	uint64_t old_pid = spr[SPR_PID], old_msr = cpu->cd.ppc.msr;

	gpr[4] = nr;
	gpr[5] = hi;
	gpr[6] = lo;
	spr[SPR_PID] = tid;
	put(CODE, 0x7ca407a4);		/*  tlbwe r5,r4,0  */
	put(CODE + 4, 0x7cc40fa4);	/*  tlbwe r6,r4,1  */
	put(CODE + 8, B_SELF);
	run(CODE, PPC_MSR_ME);
	CHECK_EQ(cpu->pc, CODE + 8);
	gpr[4] = old4;
	gpr[5] = old5;
	gpr[6] = old6;
	spr[SPR_PID] = old_pid;
	cpu->cd.ppc.msr = old_msr;
}


/*  Checks that the disassembly of iword contains text:  */
static inline void test_disassemble(uint32_t iword, const char *text)
{
	unsigned char instr[4];
	char buf[200];
	FILE *f = tmpfile();
	size_t n;
	int old_stdout = dup(1);

	if (f == NULL || old_stdout < 0) {
		CHECK(!"can't redirect stdout");
		return;
	}

	memory_writemax64(cpu, instr, 4, iword);
	fflush(stdout);
	dup2(fileno(f), 1);
	cpu->cpu_family->disassemble_instr(cpu, instr, 0, CODE);
	fflush(stdout);
	dup2(old_stdout, 1);
	close(old_stdout);

	rewind(f);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);

	CHECK(strstr(buf, text) != NULL);
	if (strstr(buf, text) == NULL)
		printf("    ^ \"%s\" isn't in: %s\n", text, buf);
}


static void ppc_init(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
}


/*  Creates a new machine, whose CPU is then used. Returns 0 on failure.  */
static inline int ppc_new_cpu(const char *cpu_name)
{
	/*  The loaded file isn't used, but there must be one.  */
	static char program[] = "0x1000:0:0x1000:test/FileLoader_NonsenseFile";
	static char type[] = "bareppc";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);
	int i;

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return 0;
	}
	m->cpu_name = strdup(cpu_name);
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return 0;
	}
	cpu = m->cpus[0];

	/*  The exception vectors:  */
	for (i = 0x100; i < 0x1000; i += 0x100)
		put(i, B_SELF);

	return 1;
}

#endif	/*  TEST_PPC_H  */
