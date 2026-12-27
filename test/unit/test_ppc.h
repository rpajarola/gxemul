#ifndef	TEST_PPC_H
#define	TEST_PPC_H

/*
 *  Helpers for the unit tests which run small programs on emulated PowerPC
 *  CPUs.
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
