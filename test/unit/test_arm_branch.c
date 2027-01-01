/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  Unit test of ARM instructions which branch to an address in a register or in
 *  memory (src/cpus/cpu_arm_instr.c, cpu_arm_instr_loadstore.c), and may switch
 *  to Thumb state.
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
#include "settings.h"
#include "timer.h"

#include "thirdparty/arm_cputypes.h"

#include "unit.h"

#define	L1TABLE		0x10000
#define	L2TABLE		0x14000
#define	CODE		0x20000
#define	TARGET		0x21000
#define	PAGE		0x3e000		/*  the data  */

#define	DOMAIN		3
#define	MAPPED		0xff2		/*  small page, all access  */

#define	B_SELF		0xeafffffe	/*  b .  */

#define	USER_CPSR	(0x20000000 | ARM_MODE_USR32)

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;

static const struct {
	uint32_t	id;
	int		arch;
} cpus[] = {
	{ CPU_ID_ARM710, 3 },
	{ CPU_ID_SA110, 4 },
	{ CPU_ID_ARM920T, 4 },
	{ CPU_ID_80200, 5 },
	{ CPU_ID_ARM1136JS, 6 }
};
#define	N_CPUS		(sizeof(cpus) / sizeof(cpus[0]))


static void put(uint32_t addr, uint32_t x, int len)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, len, x);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, len, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  Map a page to itself, or unmap it.  */
static void map(uint32_t page, bool mapped)
{
	put(L2TABLE + (page >> 12) * 4, mapped ? page | MAPPED : 0, 4);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void setup(uint32_t id)
{
	int i;

	fatal_error_dropped = false;
	cpu->cd.arm.cpu_type.cpu_id = id;
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	for (i = 0; i < 4096; i++)
		put(L1TABLE + 4 * i, 0, 4);
	put(L1TABLE, L2TABLE | (DOMAIN << 5) | 0x11, 4);
	for (i = 0; i < 256; i++)
		put(L2TABLE + 4 * i, (i << 12) | MAPPED, 4);

	cpu->cd.arm.ttb = L1TABLE;
	cpu->cd.arm.dacr = 1 << (2 * DOMAIN);
	cpu->cd.arm.control |= ARM_CONTROL_MMU;
	cpu->translate_v2p = arm_translate_v2p_mmu;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	for (i = 0; i < 0x20; i += 4)
		put(i, B_SELF, 4);
	for (i = 0; i < 0x200; i += 4)
		put(CODE + i, B_SELF, 4);
	put(TARGET, 0xe3a08001, 4);		/*  mov r8,#1  */
	put(TARGET + 4, B_SELF, 4);

	for (i = 0; i < ARM_PC; i++)
		cpu->cd.arm.r[i] = 0x42;
	cpu->cd.arm.r[ARM_PC] = 0x1234;	/*  not the program counter  */
	cpu->cd.arm.cpsr = USER_CPSR;
	cpu->cd.arm.flags = USER_CPSR >> 28;
}


static void run(uint32_t pc)
{
	cpu->pc = pc;
	cpu->running = true;
	cpu->run_instr(cpu);
}


/*
 *  After a branch to TARGET + low: in Thumb state, nothing was executed there
 *  yet. In ARM state, the two lowest bits are ignored.
 */
static void check_target(int low, bool thumb)
{
	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
	CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE),
	    ARM_MODE_USR32 | (thumb ? ARM_FLAG_T : 0));
	CHECK_EQ(cpu->pc, thumb ? TARGET + low : TARGET + 4);
	CHECK_EQ(cpu->cd.arm.r[8], thumb ? 0x42 : 1);
}


/*
 *  ldr pc: in ARMv5 and later, the lowest bit of the loaded word selects Thumb or
 *  ARM state. Before that, the two lowest bits are ignored. (ARM DDI 0100I,
 *  A4.1.23; with bit 1 set, ARM state is UNPREDICTABLE in ARMv5.)
 */
static void test_ldr(const char *name, uint32_t iw, uint32_t addr)
{
	uint32_t *r = cpu->cd.arm.r;
	unsigned char buf[4];
	size_t i;
	int low, fast;

	for (i = 0; i < N_CPUS; i++)
	    for (low = 0; low < 4; low++)
		for (fast = 0; fast < 2; fast++) {
			int failed = unit_n_failed;

			setup(cpus[i].id);
			put(CODE, iw, 4);
			put(addr, TARGET | low, 4);
			r[1] = 0x20;
			r[4] = r[ARM_SP] = PAGE;
			/*  The page is in the translation array only the second
			    time:  */
			if (fast)
				cpu->memory_rw(cpu, cpu->mem, addr, buf, 4,
				    MEM_READ, CACHE_DATA);
			run(CODE);
			check_target(low, cpus[i].arch >= 5 && low & 1);
			CHECK_EQ(r[ARM_SP], iw == 0xe49df004 ? PAGE + 4 : PAGE);
			if (unit_n_failed != failed)
				printf("    ^ %s, ARMv%i, lowest bits %i%s\n",
				    name, cpus[i].arch, low,
				    fast ? ", fast" : "");
		}
}


/*  A data abort continues in the handler, in ARM state.  */
static void test_ldr_abort(void)
{
	size_t i;

	for (i = 0; i < N_CPUS; i++) {
		setup(cpus[i].id);
		put(CODE, 0xe594f000, 4);	/*  ldr pc,[r4]  */
		put(PAGE, TARGET | 1, 4);
		map(PAGE, false);
		cpu->cd.arm.r[4] = PAGE;
		run(CODE);
		CHECK(!fatal_error_dropped);
		CHECK_EQ(cpu->pc, 0x10);
		CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE),
		    ARM_MODE_ABT32);
		CHECK_EQ(cpu->cd.arm.spsr_abt, USER_CPSR);
		CHECK_EQ(cpu->cd.arm.r[ARM_LR], CODE + 8);
	}
}


static void test_ldrs(void)
{
	test_ldr("ldr pc,[r4]", 0xe594f000, PAGE);
	test_ldr("ldrcs pc,[r4]", 0x2594f000, PAGE);
	test_ldr("ldr pc,[sp],#4", 0xe49df004, PAGE);
	test_ldr("ldr pc,[r4,-r1]", 0xe714f001, PAGE - 0x20);
	test_ldr("ldr pc,[pc,#248]", 0xe59ff0f8, CODE + 0x100);
	test_ldr("ldr pc,[pc,r1,lsl #2]", 0xe79ff101, CODE + 0x88);
	test_ldr_abort();
}


/*
 *  bx and blx: the lowest bit of the register selects Thumb or ARM state, also in
 *  ARMv4T. Without it, bit 1 is ignored, which is UNPREDICTABLE. blx also sets LR,
 *  after the register was read. (ARM DDI 0100I, A4.1.9 and A4.1.10.)
 */
static void test_bx(bool blx, int rm, bool trace)
{
	uint32_t *r = cpu->cd.arm.r;
	size_t i;
	int low;

	for (i = 0; i < N_CPUS; i++)
	    for (low = 0; low < 4; low++) {
		int failed = unit_n_failed;

		if (cpus[i].id != CPU_ID_ARM920T && cpus[i].arch < 5)
			continue;
		if (blx && cpus[i].arch < 5)
			continue;

		setup(cpus[i].id);
		put(CODE, 0xe12fff10 | (blx ? 0x20 : 0) | rm, 4);
		r[rm] = TARGET | low;
		cpu->machine->show_trace_tree = trace;
		run(CODE);
		cpu->machine->show_trace_tree = false;
		check_target(low, low & 1);
		CHECK_EQ(r[ARM_LR], blx ? CODE + 4 : rm == ARM_LR ?
		    (uint32_t) TARGET | low : 0x42);
		if (unit_n_failed != failed)
			printf("    ^ %s r%i, ARMv%i, lowest bits %i%s\n",
			    blx ? "blx" : "bx", rm, cpus[i].arch, low,
			    trace ? ", with trace" : "");
	    }
}


/*  bx pc is a branch to the address of the instruction + 8, in ARM state.  */
static void test_bx_pc(void)
{
	static const uint32_t addr[] = { CODE, TARGET - 8, TARGET - 4 };
	size_t i;

	for (i = 0; i < sizeof(addr) / sizeof(addr[0]); i++) {
		int failed = unit_n_failed;

		setup(CPU_ID_80200);
		put(addr[i], 0xe12fff1f, 4);
		put(addr[i] + 4, B_SELF, 4);
		put(addr[i] + 8, 0xe3a08001, 4);	/*  mov r8,#1  */
		put(addr[i] + 12, B_SELF, 4);
		run(addr[i]);
		CHECK(!fatal_error_dropped);
		CHECK_EQ(cpu->pc, addr[i] + 12);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_T, 0);
		CHECK_EQ(cpu->cd.arm.r[8], 1);
		if (unit_n_failed != failed)
			printf("    ^ bx pc at 0x%x\n", (int) addr[i]);
	}
}


/*
 *  ldm with pc and ^ copies the SPSR to the CPSR, but user and system mode don't have
 *  an SPSR, so it is UNPREDICTABLE there (ARM DDI 0100I, A4.1.22). It must not stop
 *  the emulator, and should not change the mode or the flags.
 */
static void test_ldm_user(void)
{
	static const uint32_t modes[] = { ARM_MODE_USR32, ARM_MODE_SYS32 };
	uint32_t *r = cpu->cd.arm.r;
	size_t i, m;
	int low;

	for (i = 0; i < N_CPUS; i++)
	    for (m = 0; m < 2; m++)
		for (low = 0; low < 4; low++) {
			int failed = unit_n_failed;

			setup(cpus[i].id);
			cpu->cd.arm.cpsr = modes[m];
			cpu->cd.arm.flags = ARM_F_Z | ARM_F_V;
			put(CODE, 0xe8fd8002, 4);  /*  ldmia sp!,{r1,pc}^  */
			put(PAGE, 0x11223344, 4);
			put(PAGE + 4, TARGET | low, 4);
			r[ARM_SP] = PAGE;
			run(CODE);
			CHECK(!fatal_error_dropped);
			CHECK(cpu->running);
			CHECK_EQ(cpu->pc, TARGET + 4);
			CHECK_EQ(cpu->cd.arm.cpsr & 0xff, modes[m]);
			CHECK_EQ(cpu->cd.arm.flags, ARM_F_Z | ARM_F_V);
			CHECK_EQ(r[1], 0x11223344);
			CHECK_EQ(r[8], 1);
			CHECK_EQ(r[ARM_SP], PAGE + 8);
			if (unit_n_failed != failed)
				printf("    ^ ldmia sp!,{r1,pc}^, ARMv%i, mode "
				    "0x%x, lowest bits %i\n", cpus[i].arch,
				    (int) modes[m], low);
		}
}


/*
 *  blx and bkpt are only in ARMv5 and later (ARM DDI 0100I, A4.1.7 to A4.1.9, and
 *  table A3-5). Before that, they are undefined; blx to an immediate address is
 *  UNPREDICTABLE in ARMv4 (A3.2.1).
 */
static void test_armv5(const char *name, uint32_t iw, bool is_bkpt)
{
	uint32_t *r = cpu->cd.arm.r;
	size_t i;

	for (i = 0; i < N_CPUS; i++) {
		int failed = unit_n_failed;

		setup(cpus[i].id);
		put(CODE, iw, 4);
		r[3] = TARGET | 1;
		run(CODE);
		CHECK(!fatal_error_dropped);
		if (cpus[i].arch < 5) {
			CHECK_EQ(cpu->pc, 0x4);
			CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T |
			    ARM_FLAG_MODE), ARM_MODE_UND32);
			CHECK_EQ(cpu->cd.arm.spsr_und, USER_CPSR);
			CHECK_EQ(r[ARM_LR], CODE + 4);
		} else if (is_bkpt) {
			CHECK_EQ(cpu->pc, 0xc);
			CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T |
			    ARM_FLAG_MODE), ARM_MODE_ABT32);
			CHECK_EQ(cpu->cd.arm.spsr_abt, USER_CPSR);
			CHECK_EQ(r[ARM_LR], CODE + 4);
		} else {
			check_target(1, true);
			CHECK_EQ(r[ARM_LR], CODE + 4);
		}
		if (unit_n_failed != failed)
			printf("    ^ %s, ARMv%i\n", name, cpus[i].arch);
	}

	/*  If the condition isn't met, nothing happens:  */
	if (iw >> 28 == 0xe && !is_bkpt) {
		setup(CPU_ID_SA110);
		put(CODE, iw & 0x0fffffff, 4);
		run(CODE);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_USR32);
	}
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	char *files[1] = { prog };
	struct emul *emul;
	struct machine *m;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
	m = emul_add_machine(emul, NULL);

	if (!machine_name_to_type(type, NULL, &m->machine_type,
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
	cpu->byte_order = EMUL_LITTLE_ENDIAN;

	/*  A fatal error stops the CPU then, instead of the program:  */
	emul_executing = true;

	test_ldrs();
	test_bx(false, 3, false);
	test_bx(false, ARM_LR, false);
	test_bx(false, ARM_LR, true);
	test_bx(true, 3, false);
	test_bx(true, ARM_LR, false);
	test_bx_pc();
	test_ldm_user();
	test_armv5("blx r3", 0xe12fff33, false);
	test_armv5("blx TARGET", 0xfa0003fe, false);
	test_armv5("bkpt", 0xe1212374, true);

	return unit_result();
}
