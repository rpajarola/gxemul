/*
 *  Unit test of the Malta's CPU timer (src/machines/machine_evbmips.c):
 *
 *  Count runs at half of the CPU's speed. NetBSD relies on that: it gets the
 *  CPU's speed from the YAMON firmware, and sets compare accordingly.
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

/*  10 ms, for a CPU at 33 MHz, as NetBSD computes it:  */
#define	COMPARE		(33000000 / 100 / 2)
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


/*  The host's clock, in us, used instead of the C library's:  */
static int64_t clock_us = 1000000000000000LL;

int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	tv->tv_sec = clock_us / 1000000;
	tv->tv_usec = clock_us % 1000000;
	return 0;
}


int main(void)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	static char type[] = "evbmips", subtype[] = "malta";
	char *files[1] = { program };
	struct machine *m;
	struct cpu *cpu;
	uint64_t compare = COMPARE;
	int n = 0;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();

	m = emul_add_machine(emul_new(NULL), NULL);
	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}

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

	/*  One second, in steps of 1 ms, as when the CPU is idle:  */
	cpu->run_instr(cpu);
	for (int i = 0; i < 1000; i++) {
		clock_us += 1000;
		cpu->run_instr(cpu);
		CHECK(cpu->wants_to_idle);

		if (!(cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] & 0x8000))
			continue;

		n ++;
		compare += COMPARE;
		coproc_register_write(cpu, cpu->cd.mips.coproc[0],
		    COP0_COMPARE, &compare, 0, 0);
		CHECK(!(cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] & 0x8000));
	}
	CHECK_EQ(n, EXPECTED_HZ);

	return unit_result();
}
