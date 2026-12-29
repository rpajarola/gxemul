/*
 *  Unit test of the MIPS count and compare registers (mips_count_update() in
 *  src/cpus/cpu_mips_coproc.c):
 *
 *  Where the CPU's speed is known, count follows the host's clock, whether the
 *  CPU is busy or idle, and the timer interrupt comes when count reaches
 *  compare. If the emulator runs late, count catches up afterwards. The clock
 *  is this test's own, so it doesn't matter how busy the host is.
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

#define	WAIT		0xffffffff80020000ULL
#define	SPIN		0xffffffff80020100ULL
#define	RDHWR		0xffffffff80020200ULL
#define	HANDLER		0xffffffff80000180ULL
#define	HZ		33		/*  counts per us  */
#define	T0		8
#define	K0		26
#define	K1		27

/*  More than the instructions of a call of run_instr():  */
#define	SOME		50000

#define	IM7		0x8000		/*  in both status and cause  */

extern struct settings *global_settings;

static struct machine *m;
static struct cpu *cpu;
static uint64_t *cop0;

/*  The host's clock, in us:  */
static int64_t clock_us = 1000000000000000LL;


/*  Used instead of the C library's:  */
int gettimeofday(struct timeval *restrict tv, void *restrict tz)
{
	tv->tv_sec = clock_us / 1000000;
	tv->tv_usec = clock_us % 1000000;
	return 0;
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
	m->cpu_name = strdup("24KEc");
	m->emulated_hz = HZ * 1000000;

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	cop0 = cpu->cd.mips.coproc[0]->reg;

	store_32bit_word(cpu, WAIT, 0x42000020);	/*  wait  */
	store_32bit_word(cpu, WAIT + 4, 0x1000fffe);	/*  b .-4  */
	store_32bit_word(cpu, WAIT + 8, 0);
	store_32bit_word(cpu, SPIN, 0x1000ffff);	/*  b .  */
	store_32bit_word(cpu, SPIN + 4, 0);
	store_32bit_word(cpu, RDHWR, 0x7c08103b);	/*  rdhwr t0,$2  */
	store_32bit_word(cpu, RDHWR + 4, 0x1000ffff);	/*  b .  */
	store_32bit_word(cpu, RDHWR + 8, 0);
	store_32bit_word(cpu, HANDLER, 0x401a4800);	/*  mfc0 k0,count  */
	store_32bit_word(cpu, HANDLER + 4, 0x401b5800);	/*  mfc0 k1,compare  */
	store_32bit_word(cpu, HANDLER + 8, 0x1000ffff);	/*  b .  */
	store_32bit_word(cpu, HANDLER + 12, 0);

	cpu->running = 1;

	return true;
}


/*  Start at pc, with a known count, and without a timer interrupt:  */
static void start(uint64_t pc, uint32_t count)
{
	uint64_t c = (int32_t) count, compare = (int32_t) (count - 1);

	cop0[COP0_STATUS] = 0;
	coproc_register_write(cpu, cpu->cd.mips.coproc[0], COP0_COUNT, &c, 0, 0);
	coproc_register_write(cpu, cpu->cd.mips.coproc[0], COP0_COMPARE,
	    &compare, 0, 0);
	cop0[COP0_CAUSE] = 0;
	cpu->pc = pc;
	cpu->run_instr(cpu);
}

static uint32_t read_count(void)
{
	uint64_t c;

	coproc_register_read(cpu, cpu->cd.mips.coproc[0], COP0_COUNT, &c, 0);
	CHECK_EQ(c, (int64_t) (int32_t) c);
	return c;
}

static void set_compare(uint32_t compare)
{
	uint64_t c = (int32_t) compare;

	coproc_register_write(cpu, cpu->cd.mips.coproc[0], COP0_COMPARE, &c,
	    0, 0);
}

static bool timer_interrupt(void)
{
	return cop0[COP0_CAUSE] & IM7;
}


/*  Count moves with the time, busy or idle:  */
static void test_rate(uint64_t pc)
{
	int64_t t0 = clock_us;

	start(pc, 0x7ffffff0);		/*  soon negative  */
	for (int i = 0; i < 200; i++) {
		clock_us += i * 37 % 1000;
		cpu->run_instr(cpu);
		CHECK_EQ((uint32_t) cop0[COP0_COUNT],
		    (uint32_t) (0x7ffffff0 + (clock_us - t0) * HZ));
	}
	CHECK_EQ(cpu->wants_to_idle, pc == WAIT);

	/*  A long time is a pause of the emulator, and the host's clock may be
	    set back:  */
	uint32_t c = cop0[COP0_COUNT];
	clock_us += 1000001;
	cpu->run_instr(cpu);
	CHECK_EQ((uint32_t) cop0[COP0_COUNT], c);
	clock_us -= 3000000;
	cpu->run_instr(cpu);
	CHECK_EQ((uint32_t) cop0[COP0_COUNT], c);
	clock_us += 10;
	cpu->run_instr(cpu);
	CHECK_EQ((uint32_t) cop0[COP0_COUNT], c + 10 * HZ);
}


/*  The guest reads count often, in a run:  */
static void test_reads(void)
{
	int64_t t0;
	uint32_t c, prev = 1000;
	int same = 0, backwards = 0, wrong = 0;

	start(SPIN, prev);
	t0 = clock_us;
	for (int i = 0; i < 100000; i++) {
		if (i % 10 == 9)
			clock_us ++;
		c = read_count();
		if (c == prev)
			same ++;
		if ((int32_t) (c - prev) < 0)
			backwards ++;
		if (c - 1000 - (clock_us - t0) * HZ > HZ)
			wrong ++;
		prev = c;
	}
	CHECK_EQ(same, 0);
	CHECK_EQ(backwards, 0);
	CHECK_EQ(wrong, 0);

	/*  Even if the clock stands still, count doesn't run away:  */
	for (int i = 0; i < 1000; i++)
		read_count();
	CHECK(read_count() - 1000 - (clock_us - t0) * HZ <= HZ + 1);

	/*  rdhwr reads the same register:  */
	start(RDHWR, 1000);
	clock_us += 50;
	cpu->pc = RDHWR;
	cpu->run_instr(cpu);
	CHECK(cpu->cd.mips.gpr[T0] - (1000 + 50 * HZ) <= 1);
}


/*  The timer interrupt comes when count reaches compare, not before:  */
static void one_interrupt(uint32_t us, bool read)
{
	uint32_t compare = cop0[COP0_COUNT] + us * HZ;
	uint32_t c;

	set_compare(compare);
	CHECK(!timer_interrupt());
	for (uint32_t t = 0; t < us + 100; t += us / 10) {
		c = read? read_count() : (uint32_t) cop0[COP0_COUNT];
		CHECK_EQ(timer_interrupt(), (int32_t) (c - compare) >= 0);
		clock_us += us / 10;
		if (!read)
			cpu->run_instr(cpu);
	}
	CHECK(timer_interrupt());
}

static void test_compare(void)
{
	uint32_t c;

	for (int read = 0; read < 2; read++) {
		start(read? SPIN : WAIT, 0xffff0000);

		/*  Compare is far behind or ahead of count at first, so its
		    distance from the last value says nothing:  */
		set_compare(cop0[COP0_COUNT] + 0x40000000);
		one_interrupt(5000, read);
		set_compare(cop0[COP0_COUNT] - 0x40000000);
		one_interrupt(5000, read);
		one_interrupt(10000, read);
		one_interrupt(200, read);

		/*  Set, and then set back to an earlier time:  */
		set_compare(cop0[COP0_COUNT] + 20000 * HZ);
		one_interrupt(1000, read);
	}

	/*  Only once, until count has gone all the way around:  */
	start(SPIN, 0);
	one_interrupt(1000, false);
	c = cop0[COP0_COUNT];
	set_compare(c);
	for (int i = 0; i < 100; i++) {
		clock_us += 1000;
		cpu->run_instr(cpu);
		CHECK(!timer_interrupt());
	}

	/*  The handler of the interrupt sees the time, and not a count before
	    compare:  */
	for (int busy = 0; busy < 2; busy++) {
		start(busy? SPIN : WAIT, 5000);
		cop0[COP0_STATUS] = IM7 | STATUS_IE;
		set_compare(5000 + 1000 * HZ);
		clock_us += 999;
		cpu->run_instr(cpu);
		CHECK(cpu->pc >= WAIT);
		clock_us += 1;
		cpu->run_instr(cpu);
		CHECK_EQ(cpu->pc & ~4ULL, (HANDLER + 8) & ~4ULL);
		CHECK_EQ(cpu->cd.mips.gpr[K1], 5000 + 1000 * HZ);
		CHECK(cpu->cd.mips.gpr[K0] - cpu->cd.mips.gpr[K1] <= HZ);
	}
}


/*  The CPU is run too late for the timer interrupt. Count is compare then, and
    catches up at twice its speed, so no time is lost:  */
static void test_late(void)
{
	int64_t t0;
	uint32_t c = 1000, next;
	int n = 0;

	start(WAIT, c);
	set_compare(c + 10000 * HZ);
	clock_us += 35000;
	cpu->run_instr(cpu);
	CHECK(timer_interrupt());
	CHECK_EQ((uint32_t) cop0[COP0_COUNT], c + 10000 * HZ);
	CHECK(read_count() - c - 10000 * HZ <= 1);
	set_compare(c + 20000 * HZ);
	clock_us += 4999;
	cpu->run_instr(cpu);
	CHECK(!timer_interrupt());
	clock_us += 1;
	cpu->run_instr(cpu);
	CHECK(timer_interrupt());
	CHECK_EQ((uint32_t) cop0[COP0_COUNT], c + 20000 * HZ);
	clock_us += 30000;	/*  at 70 ms now  */
	cpu->run_instr(cpu);
	CHECK_EQ((uint32_t) cop0[COP0_COUNT], c + 70000 * HZ);

	/*  A guest which sets compare to 4 ms from now in each interrupt, and is
	    run every 700 us only, gets 250 interrupts per second:  */
	start(WAIT, c);
	t0 = clock_us;
	set_compare(c + 4000 * HZ);
	while (clock_us - t0 < 10000000) {
		clock_us += 700;
		cpu->run_instr(cpu);
		if (timer_interrupt()) {
			set_compare(read_count() + 4000 * HZ);
			n ++;
		}
	}
	CHECK(n >= 2499 && n <= 2500);

	/*  If the guest is far behind, then it can't get all interrupts, but
	    count is right:  */
	start(WAIT, c);
	t0 = clock_us;
	next = c + 1000 * HZ;
	set_compare(next);
	for (int i = 0; i < 1000; i++) {
		clock_us += 1700;
		cpu->run_instr(cpu);
		CHECK(timer_interrupt());
		next += 1000 * HZ;
		if ((int32_t) (next - read_count()) <= 0)
			next = read_count() + 1000 * HZ;
		set_compare(next);
	}
	CHECK((clock_us - t0) * HZ - (uint32_t) (read_count() - c) <=
	    103000 * HZ);
}


/*  Without a known speed, count counts instructions:  */
static void test_instructions(void)
{
	uint64_t ninstrs;
	uint32_t c;

	start(SPIN, 1000);
	c = cop0[COP0_COUNT];
	set_compare(c + SOME);
	ninstrs = cpu->ninstrs;
	for (int i = 0; i < 20; i++) {
		clock_us += 1000;
		cpu->run_instr(cpu);
		CHECK_EQ(cop0[COP0_COUNT] - c, cpu->ninstrs - ninstrs);
		CHECK_EQ(timer_interrupt(), cop0[COP0_COUNT] - c >= SOME);
	}
	CHECK(timer_interrupt());

	/*  A read counts too, until the end of the run:  */
	c = cop0[COP0_COUNT];
	CHECK_EQ(read_count(), c + 1);
	CHECK_EQ(read_count(), c + 2);
	ninstrs = cpu->ninstrs;
	cpu->run_instr(cpu);
	CHECK_EQ(cop0[COP0_COUNT] - c, cpu->ninstrs - ninstrs);
}


int main(void)
{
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
	test_rate(WAIT);
	test_rate(SPIN);
	test_reads();
	test_compare();
	test_late();

	m->emulated_hz = 0;
	test_instructions();

	return unit_result();
}
