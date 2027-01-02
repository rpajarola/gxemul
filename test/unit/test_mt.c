/*
 *  Unit test for multithreaded SMP execution (src/core/mt.c) and atomic
 *  M88K xmem spinlocks under real host-thread contention.
 *
 *  Runs 4 MC88100 CPUs in parallel across 4 host threads. Every CPU
 *  repeatedly acquires a shared RAM spinlock using xmem, increments a
 *  shared counter, and releases the lock using a regular st r0 store.
 *  With non-atomic xmem, either both CPUs enter the critical section
 *  (losing increments) or a waiting xmem overwrites the unlock store
 *  (deadlocking). With host-atomic xmem, all 4 CPUs finish cleanly with
 *  the exact expected sum.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "mt.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	N_CPUS		4
#define	ITERS_PER_CPU	2000
#define	CODE_BASE	0x20000U
#define	SHARED_BASE	0x40000U	/*  +0: lock, +4: counter, +8: done  */

/*  MC88100 big-endian instruction encoders:  */
#define	OR_U(d,s1,imm)	(0x5c000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((imm)&0xffffU))
#define	OR_I(d,s1,imm)	(0x58000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((imm)&0xffffU))
#define	ADDU_I(d,s1,im)	(0x60000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((im)&0xffffU))
#define	SUBU_I(d,s1,im)	(0x64000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((im)&0xffffU))
#define	LD_W(d,s1,imm)	(0x14000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((imm)&0xffffU))
#define	ST_W(d,s1,imm)	(0x24000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((imm)&0xffffU))
#define	XMEM_W(d,s1,im)	(0x04000000U | ((uint32_t)(d)<<21) | ((s1)<<16) | ((im)&0xffffU))
#define	BCND(m5,s1,d16)	(0xe8000000U | ((uint32_t)(m5)<<21) | ((s1)<<16) | ((d16)&0xffffU))
#define	BR(d26)		(0xc0000000U | ((d26)&0x03ffffffU))

extern struct settings *global_settings;

static void put32(struct cpu *cpu, uint32_t addr, uint32_t val)
{
	unsigned char b[4];
	memory_writemax64(cpu, b, 4, val);
	cpu->memory_rw(cpu, cpu->mem, addr, b, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}

static uint32_t get32(struct cpu *cpu, uint32_t addr)
{
	unsigned char b[4];
	cpu->memory_rw(cpu, cpu->mem, addr, b, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return (uint32_t)memory_readmax64(cpu, b, 4);
}

static void run_spinlock_round(struct machine *m, uint32_t psr)
{
	int i, rounds;

	put32(m->cpus[0], SHARED_BASE + 0, 0);
	put32(m->cpus[0], SHARED_BASE + 4, 0);
	put32(m->cpus[0], SHARED_BASE + 8, 0);

	for (i = 0; i < N_CPUS; i++) {
		struct cpu *c = m->cpus[i];
		c->cd.m88k.cr[M88K_CR_PSR] = psr;
		c->pc = CODE_BASE;
		c->delay_slot = 0;
		c->running = true;
		c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);
		c->invalidate_code_translation(c, 0, INVALIDATE_ALL);
	}

	cpu_run_init(m);

	for (rounds = 0; rounds < 5000; rounds++) {
		machine_run(m);
		if (get32(m->cpus[0], SHARED_BASE + 8) == N_CPUS)
			break;
	}

	cpu_run_deinit(m);

	CHECK_EQ(get32(m->cpus[0], SHARED_BASE + 0), 0);
	CHECK_EQ(get32(m->cpus[0], SHARED_BASE + 8), N_CPUS);
	CHECK_EQ(get32(m->cpus[0], SHARED_BASE + 4), N_CPUS * ITERS_PER_CPU);
}

static void run_spinlock_tests(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	struct emul *emul = emul_new(NULL);
	struct machine *m = emul_add_machine(emul, NULL);

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return;
	}
	m->cpu_name = strdup("88100");
	m->ncpus = N_CPUS;
	m->n_threads = N_CPUS;

	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return;
	}

	/*
	 *  Guest code (at CODE_BASE):
	 *    r2 = SHARED_BASE (0x40000)
	 *    r3 = ITERS_PER_CPU
	 *  loop:
	 *    r4 = 1
	 *    xmem r4, r2, 0        ; acquire spinlock
	 *    bcnd ne0, r4, -2      ; retry if previously held
	 *    ld   r5, r2, 4        ; load shared counter
	 *    addu r5, r5, 1        ; increment
	 *    st   r5, r2, 4        ; store shared counter
	 *    st   r0, r2, 0        ; release lock with plain store!
	 *    subu r3, r3, 1
	 *    bcnd ne0, r3, -8      ; next iteration
	 *  done:
	 *    r4 = 1
	 *    xmem r4, r2, 0
	 *    bcnd ne0, r4, -2
	 *    ld   r5, r2, 8        ; done_count++
	 *    addu r5, r5, 1
	 *    st   r5, r2, 8
	 *    st   r0, r2, 0
	 *  halt:
	 *    br   0
	 */
	{
		uint32_t pc = CODE_BASE;
		struct cpu *c0 = m->cpus[0];
		put32(c0, pc, OR_U(2, 0, SHARED_BASE >> 16)); pc += 4;
		put32(c0, pc, OR_I(3, 0, ITERS_PER_CPU));     pc += 4;
		/*  loop:  */
		put32(c0, pc, OR_I(4, 0, 1));                 pc += 4;
		put32(c0, pc, XMEM_W(4, 2, 0));               pc += 4;
		put32(c0, pc, BCND(0x0d, 4, (uint32_t)-2));   pc += 4;
		put32(c0, pc, LD_W(5, 2, 4));                 pc += 4;
		put32(c0, pc, ADDU_I(5, 5, 1));               pc += 4;
		put32(c0, pc, ST_W(5, 2, 4));                 pc += 4;
		put32(c0, pc, ST_W(0, 2, 0));                 pc += 4;
		put32(c0, pc, SUBU_I(3, 3, 1));               pc += 4;
		put32(c0, pc, BCND(0x0d, 3, (uint32_t)-8));   pc += 4;
		/*  done:  */
		put32(c0, pc, OR_I(4, 0, 1));                 pc += 4;
		put32(c0, pc, XMEM_W(4, 2, 0));               pc += 4;
		put32(c0, pc, BCND(0x0d, 4, (uint32_t)-2));   pc += 4;
		put32(c0, pc, LD_W(5, 2, 8));                 pc += 4;
		put32(c0, pc, ADDU_I(5, 5, 1));               pc += 4;
		put32(c0, pc, ST_W(5, 2, 8));                 pc += 4;
		put32(c0, pc, ST_W(0, 2, 0));                 pc += 4;
		/*  halt:  */
		put32(c0, pc, BR(0));
	}

	/*  Supervisor mode:  */
	run_spinlock_round(m, M88K_PSR_MODE | M88K_PSR_IND);

	/*  User mode (exercises M88K user-mode dyntrans fast-path + MT):  */
	run_spinlock_round(m, M88K_PSR_IND);

	emul_destroy(emul);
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

	run_spinlock_tests();

	return unit_result();
}
