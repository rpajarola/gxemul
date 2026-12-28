/*
 *  Unit test of the MIPS count register while the CPU waits for an interrupt
 *  (mips_idle_begin() and mips_idle_end() in src/cpus/cpu_mips_coproc.c):
 *
 *  Where the CPU's speed is known, count follows the host's clock then. Each
 *  step is compared with the time measured around it, so it doesn't matter how
 *  busy the host is.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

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
#define	HANDLER		0xffffffff80000180ULL
#define	HZ		33		/*  counts per us  */
#define	K0		26

/*  More than the instructions of a call of run_instr():  */
#define	SOME		50000

#define	IM7		0x8000		/*  in both status and cause  */

extern struct settings *global_settings;

static struct machine *m;
static struct cpu *cpu;
static uint64_t *cop0;


static int64_t now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (int64_t) tv.tv_sec * 1000000 + tv.tv_usec;
}


static bool new_machine(void)
{
	static char program[] = "test/FileLoader_ELF_MIPS", type[] = "baremips";
	char *files[1] = { program };

	m = emul_add_machine(emul_new(NULL), NULL);
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}
	m->cpu_name = strdup("5Kc");
	m->emulated_hz = HZ * 1000000;

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	cop0 = cpu->cd.mips.coproc[0]->reg;

	store_32bit_word(cpu, CODE, 0x42000020);	/*  wait  */
	store_32bit_word(cpu, CODE + 4, 0x1000fffe);	/*  b .-4  */
	store_32bit_word(cpu, CODE + 8, 0);
	store_32bit_word(cpu, HANDLER, 0x401a4800);	/*  mfc0 k0,count  */
	store_32bit_word(cpu, HANDLER + 4, 0x1000ffff);	/*  b .  */
	store_32bit_word(cpu, HANDLER + 8, 0);

	cpu->running = 1;
	cpu->pc = CODE;
	cop0[COP0_STATUS] = 0;
	cop0[COP0_CAUSE] = 0;
	cop0[COP0_COUNT] = (int32_t) 0x7ffffff0;	/*  soon negative  */
	cpu->run_instr(cpu);
	CHECK(cpu->wants_to_idle);

	return true;
}


/*
 *  Let the CPU be idle for some time, while something else moves count ahead,
 *  as mips_timer_tick() does. Returns how much count, or its value read by
 *  the interrupt handler, has moved.
 */
static uint32_t idle(int us, uint32_t ahead, bool interrupt, int64_t *min,
	int64_t *max)
{
	int64_t t0 = now(), t1, t2;
	uint32_t before;

	cpu->run_instr(cpu);
	t1 = now();
	before = cop0[COP0_COUNT];
	usleep(us);
	cop0[COP0_COUNT] = (int32_t) (before + ahead);
	if (interrupt) {
		cop0[COP0_STATUS] = IM7 | STATUS_IE;
		cop0[COP0_CAUSE] = IM7;
	}
	t2 = now();
	cpu->run_instr(cpu);
	*max = (now() - t0) * HZ + SOME;
	*min = (t2 - t1 - 1) * HZ;
	CHECK_EQ(cop0[COP0_COUNT], (int64_t) (int32_t) cop0[COP0_COUNT]);

	return (uint32_t) (interrupt? cpu->cd.mips.gpr[K0] : cop0[COP0_COUNT])
	    - before;
}


/*  Set compare to 5 ms from now, and the timer to that interval.  */
static void set_compare(void)
{
	uint64_t compare = (int32_t) (cop0[COP0_COUNT] + 5000 * HZ);

	cop0[COP0_COMPARE] = cop0[COP0_COUNT];
	coproc_register_write(cpu, cpu->cd.mips.coproc[0], COP0_COMPARE,
	    &compare, 0, 0);
}


int main(void)
{
	int64_t min, max;
	uint32_t n;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	timer_init();
	cpu_init();
	device_init();
	machine_init();

	if (!new_machine())
		return unit_result();

	/*  Count follows the time:  */
	for (int i = 0; i < 20; i++) {
		n = idle(i * 1000, 0, false, &min, &max);
		CHECK(n >= min);
		CHECK(n <= max);
	}

	/*  The same time isn't added again if count was moved already:  */
	n = idle(20000, 10000 * HZ, false, &min, &max);
	CHECK(n >= min);
	CHECK(n <= max);

	/*  Count doesn't go backwards:  */
	n = idle(1000, 0x40000000, false, &min, &max);
	CHECK(n >= 0x40000000 && n <= 0x40000000 + SOME);

	/*  A long time is a pause of the emulator:  */
	n = idle(1100000, 0, false, &min, &max);
	CHECK(n <= SOME);

	/*  Count stops at compare until the timer interrupt has come, if the
	    guest waits for that, but not if the interrupt is masked:  */
	cop0[COP0_STATUS] = IM7;
	set_compare();
	for (int i = 0; i < 20; i++) {
		idle(2000, 0, false, &min, &max);
		if (i < 2)
			continue;	/*  not there yet  */
		CHECK((uint32_t) (cop0[COP0_COUNT] - cop0[COP0_COMPARE])
		    <= SOME);
	}
	timer_start();
	for (int i = 0; i < 5000 && (int32_t) (cop0[COP0_COUNT] -
	    cop0[COP0_COMPARE]) <= SOME; i++)
		idle(1000, 0, false, &min, &max);
	timer_stop();
	CHECK((int32_t) (cop0[COP0_COUNT] - cop0[COP0_COMPARE]) > SOME);
	cpu->cd.mips.compare_interrupts_pending = 0;
	cop0[COP0_STATUS] = 0;
	set_compare();
	n = idle(20000, 0, false, &min, &max);
	CHECK(n >= min);
	CHECK(n <= max);

	/*  The handler of the interrupt which ends the wait sees the time:  */
	cop0[COP0_COMPARE] = (int32_t) (cop0[COP0_COUNT] + 0x40000000);
	n = idle(20000, 0, true, &min, &max);
	CHECK_EQ(cpu->pc & ~4ULL, (HANDLER + 4) & ~4ULL);
	CHECK(n >= min);
	CHECK(n <= max);

	/*  And then, count counts instructions again:  */
	n = cop0[COP0_COUNT];
	usleep(20000);
	cpu->run_instr(cpu);
	CHECK((uint32_t) cop0[COP0_COUNT] - n <= SOME);

	/*  Without a known speed, count counts instructions only:  */
	m->emulated_hz = 0;
	cop0[COP0_STATUS] = 0;
	cop0[COP0_CAUSE] = 0;
	cpu->pc = CODE;
	cpu->run_instr(cpu);
	CHECK(cpu->wants_to_idle);
	n = idle(20000, 0, false, &min, &max);
	CHECK(n <= SOME);

	return unit_result();
}
