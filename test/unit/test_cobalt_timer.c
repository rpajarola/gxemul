/*
 *  Unit test of the Cobalt's CPU timer (src/machines/machine_cobalt.c):
 *
 *  A guest which waits for the timer interrupt with the wait instruction, as
 *  NetBSD does when it is idle, gets it, and at the rate which the CPU's speed
 *  gives. (It has come only once the CPU had run enough instructions, but an
 *  idle CPU doesn't run many.)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "console.h"
#include "cop0.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	CODE		0xffffffff80020000ULL

/*  10 ms, for a count register at 125 MHz:  */
#define	COMPARE		1250000
#define	EXPECTED_HZ	100

extern struct settings *global_settings;

static const uint32_t code[] = {
	0x3c040000 | (COMPARE >> 16),		/*  lui a0,hi  */
	0x34840000 | (COMPARE & 0xffff),	/*  ori a0,a0,lo  */
	0x40845800,				/*  mtc0 a0,compare  */
	0x42000020,				/*  1: wait  */
	0x1000fffe,				/*  b 1b  */
	0x00000000				/*  nop  */
};


static double now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec * 0.000001;
}


int main(void)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	char *files[1] = { program };
	struct machine *m;
	struct cpu *cpu;
	double start, t;
	int n;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();

	m = emul_add_machine(emul_new(NULL), NULL);
	m->machine_type = MACHINE_COBALT;

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	for (size_t i = 0; i < sizeof(code) / sizeof(code[0]); i++)
		store_32bit_word(cpu, CODE + i * 4, code[i]);

	cpu->pc = CODE;
	cpu->cd.mips.coproc[0]->reg[COP0_STATUS] = 0;
	cpu->cd.mips.coproc[0]->reg[COP0_COUNT] = 0;
	cpu->cd.mips.coproc[0]->reg[COP0_COMPARE] = 0;
	cpu->running = 1;

	timer_start();
	start = now();
	do {
		cpu->wants_to_idle = 0;
		cpu->run_instr(cpu);
		t = now() - start;
	} while (t < 1.0);
	timer_stop();

	/*  None is acknowledged, so all are still pending:  */
	n = cpu->cd.mips.compare_interrupts_pending;
	if (n < t * EXPECTED_HZ / 2 || n > t * EXPECTED_HZ * 3 / 2) {
		printf("    %i timer interrupts in %.2f s\n", n, t);
		CHECK(!"about 100 timer interrupts per second");
	}
	CHECK((cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] & 0x8000) != 0);

	return unit_result();
}
