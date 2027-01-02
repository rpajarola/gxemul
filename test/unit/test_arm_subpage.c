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
 *  Unit test of code in ARM subpages (src/cpus/memory_arm.c): each 1 KB of a small
 *  page has its own access permissions, which are also checked for instruction
 *  fetches (ARM DDI 0100I, B4.3.1 and B4.7.7).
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
#include "thirdparty/armreg.h"

#include "unit.h"

#define	L1TABLE		0x10000
#define	L2TABLE		0x14000
#define	CODE		0x20000
#define	PAGE		0x21000		/*  virtual address  */
#define	PAGE2		0x23000
#define	PHYS		0x31000
#define	PHYS2		0x33000
#define	DATA		0x3e000

#define	DOMAIN		3
#define	MAPPED		0xff2		/*  small page, all access  */

/*  User mode has access to subpages 0 and 2, or to none except 3:  */
#define	SUBPAGES_02	0x772		/*  (read and write)  */
#define	SUBPAGE_3	0x952		/*  (read only)  */

#define	B_SELF		0xeafffffe	/*  b .  */
#define	ADD_R6		0xe2866001	/*  add r6,r6,#1  */
#define	RETRY_PREFETCH	0xe25ef004	/*  subs pc,lr,#4  */

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;


static void put(uint32_t addr, uint32_t x, int len)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, len, x);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, len, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static void map(uint32_t vaddr, uint32_t paddr, uint32_t bits)
{
	put(L2TABLE + (vaddr >> 12) * 4, paddr | bits, 4);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  Branch from one address to another one, in ARM state:  */
static uint32_t b(uint32_t from, uint32_t to)
{
	return 0xea000000 | (((to - from - 8) >> 2) & 0xffffff);
}


static void setup(uint32_t bits)
{
	int i;

	fatal_error_dropped = false;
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
	map(PAGE, PHYS, bits);
	map(PAGE2, PHYS2, bits);

	for (i = 0; i < 0x20; i += 4)
		put(i, B_SELF, 4);
	for (i = 0; i < 0x1000; i += 4) {
		put(CODE + i, B_SELF, 4);
		put(PHYS + i, B_SELF, 4);
		put(PHYS2 + i, B_SELF, 4);
		put(DATA + i, 0, 4);
	}
	for (i = 0; i < ARM_PC; i++)
		cpu->cd.arm.r[i] = 0;
	cpu->cd.arm.cpsr = ARM_MODE_USR32;
	cpu->cd.arm.flags = 0;
}


/*  Execute at least 120 instructions in ARM state, or one in Thumb state:  */
static void run(uint32_t pc)
{
	cpu->pc = pc;
	cpu->running = true;
	cpu->run_instr(cpu);
}


/*  After a prefetch abort in user mode:  */
static void check_abort(uint32_t addr, uint32_t thumb)
{
	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, 0xc);
	CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE),
	    ARM_MODE_ABT32);
	CHECK_EQ(cpu->cd.arm.spsr_abt, ARM_MODE_USR32 | thumb);
	CHECK_EQ(cpu->cd.arm.r[ARM_LR], addr + 4);
}


/*  In which mode the code ends at addr, without an exception:  */
static void check_ok(uint32_t addr, uint32_t mode)
{
	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, addr);
	CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE), mode);
}


/*
 *  Code in subpage 0 jumps to another subpage, or (with offset 0x400) continues
 *  with the next one. When the handler has fixed the permissions, the instruction
 *  is executed.
 */
static void test_enter(uint32_t offset, bool ok)
{
	const uint32_t last = offset == 0x400 ? 0x3fc : 0x20;
	int failed = unit_n_failed;

	setup(SUBPAGES_02);
	put(PHYS + last, offset == 0x400 ? ADD_R6 : b(last, offset), 4);
	put(PHYS + offset, ADD_R6, 4);
	run(PAGE + last);
	if (ok)
		check_ok(PAGE + offset + 4, ARM_MODE_USR32);
	else {
		check_abort(PAGE + offset, 0);
		CHECK_EQ(cpu->cd.arm.r[6], offset == 0x400);
		put(0xc, RETRY_PREFETCH, 4);
		cpu->invalidate_code_translation(cpu, 0xc, INVALIDATE_PADDR);
		map(PAGE, PHYS, MAPPED);
		run(0xc);
		check_ok(PAGE + offset + 4, ARM_MODE_USR32);
	}
	CHECK_EQ(cpu->cd.arm.r[6], offset == 0x400 ? 2 : 1);
	if (unit_n_failed != failed)
		printf("    ^ from subpage 0 to offset 0x%x\n", (int) offset);

	/*  Privileged code has access to all of them:  */
	failed = unit_n_failed;
	setup(SUBPAGES_02);
	cpu->cd.arm.cpsr = ARM_MODE_SVC32;
	put(PHYS + last, offset == 0x400 ? ADD_R6 : b(last, offset), 4);
	put(PHYS + offset, ADD_R6, 4);
	run(PAGE + last);
	check_ok(PAGE + offset + 4, ARM_MODE_SVC32);
	if (unit_n_failed != failed)
		printf("    ^ from subpage 0 to offset 0x%x, privileged\n",
		    (int) offset);
}


/*  Permissions which are removed while the code is running:  */
static void test_remove(void)
{
	int failed = unit_n_failed;

	setup(MAPPED);
	put(PHYS + 0x404, ADD_R6, 4);
	run(PAGE + 0x404);
	check_ok(PAGE + 0x408, ARM_MODE_USR32);
	map(PAGE, PHYS, SUBPAGES_02);
	run(PAGE + 0x404);
	check_abort(PAGE + 0x404, 0);
	CHECK_EQ(cpu->cd.arm.r[6], 1);
	if (unit_n_failed != failed)
		printf("    ^ permissions removed\n");
}


/*
 *  Running code in a subpage doesn't give access to the data in the others.
 *  (ldr r1,[r4], at the address in r4.)
 */
static void test_data(void)
{
	int failed = unit_n_failed;

	setup(SUBPAGES_02);
	put(PHYS, 0xe5941000, 4);
	put(PHYS + 0x400, 0x11223344, 4);
	cpu->cd.arm.r[4] = PAGE + 0x400;
	run(PAGE);
	CHECK(!fatal_error_dropped);
	CHECK_EQ(cpu->pc, 0x10);
	CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_ABT32);
	CHECK_EQ(cpu->cd.arm.far_reg, PAGE + 0x400);
	CHECK_EQ(cpu->cd.arm.fsr, (DOMAIN << 4) | FAULT_PERM_P);
	CHECK_EQ(cpu->cd.arm.r[1], 0);
	if (unit_n_failed != failed)
		printf("    ^ data in another subpage\n");
}


/*
 *  A program in subpages of two pages: a loop, conditional instructions, loads
 *  relative to pc, a subroutine in the other page, and code which is changed.
 */
static void test_program(void)
{
	static const uint32_t code[] = {
		0xe3a0500a,		/*  mov r5,#10  */
		0xe59f7024,		/*  ldr r7,[pc,#36] (0x30)  */
		0xebfffffe,		/*  bl PAGE2 + 0x800 (see below)  */
		0xe2555001,		/*  subs r5,r5,#1  */
		0x12866064,		/*  addne r6,r6,#100  */
		0x1afffffb,		/*  bne (the bl)  */
		0xe59f2014,		/*  ldr r2,[pc,#20] (0x34)  */
		0xe59f3014,		/*  ldr r3,[pc,#20] (0x38)  */
		0xe5832000,		/*  str r2,[r3]  */
		0xea000003,		/*  b 0x38  */
		B_SELF, B_SELF,
		0x11223344,		/*  0x30  */
		0xe3a09005,		/*  0x34: mov r9,#5  */
		PAGE + 0x3c,		/*  0x38  */
		B_SELF,			/*  0x3c, which is overwritten  */
		B_SELF			/*  0x40  */
	};
	static const uint32_t sub[] = {
		0xe92d4040,		/*  stmdb sp!,{r6,lr}  */
		0xe8bd4040,		/*  ldmia sp!,{r6,lr}  */
		ADD_R6,
		0xe1a0f00e		/*  mov pc,lr  */
	};
	int failed = unit_n_failed, j;
	size_t i;

	setup(SUBPAGES_02);
	for (i = 0; i < sizeof(code) / sizeof(code[0]); i++)
		put(PHYS + 4 * i, code[i], 4);
	put(PHYS + 8, 0x01000000 | b(PAGE + 8, PAGE2 + 0x800), 4);
	put(PHYS + 0x24, b(0x24, 0x3c), 4);
	for (i = 0; i < sizeof(sub) / sizeof(sub[0]); i++)
		put(PHYS2 + 0x800 + 4 * i, sub[i], 4);
	cpu->cd.arm.r[ARM_SP] = DATA + 0x100;
	run(PAGE);
	for (j = 0; j < 3; j++)
		run(cpu->pc);
	check_ok(PAGE + 0x40, ARM_MODE_USR32);
	CHECK_EQ(cpu->cd.arm.r[6], 10 + 9 * 100);
	CHECK_EQ(cpu->cd.arm.r[7], 0x11223344);
	CHECK_EQ(cpu->cd.arm.r[9], 5);
	CHECK_EQ(cpu->cd.arm.r[ARM_SP], DATA + 0x100);
	if (unit_n_failed != failed)
		printf("    ^ program in subpages\n");
}


/*  In Thumb state, with one instruction for each run():  */
static void test_thumb(void)
{
	int failed = unit_n_failed;

	setup(SUBPAGES_02);
	cpu->cd.arm.cpsr |= ARM_FLAG_T;
	put(PHYS + 0x3fc, 0x3601, 2);		/*  add r6,#1  */
	put(PHYS + 0x3fe, 0x3601, 2);
	put(PHYS + 0x400, 0x3601, 2);
	run((PAGE + 0x3fc) | 1);
	run(cpu->pc);
	check_ok((PAGE + 0x400) | 1, ARM_MODE_USR32 | ARM_FLAG_T);
	CHECK_EQ(cpu->cd.arm.r[6], 2);
	run(cpu->pc);
	check_abort(PAGE + 0x400, ARM_FLAG_T);
	CHECK_EQ(cpu->cd.arm.r[6], 2);
	if (unit_n_failed != failed)
		printf("    ^ Thumb\n");
}


/*
 *  Addresses which are only translated, e.g. to show the instruction, are the real
 *  ones, also in subpages.
 */
static void test_translate(void)
{
	uint64_t paddr = 0;

	setup(SUBPAGE_3);
	CHECK(cpu->translate_v2p(cpu, PAGE + 0xc04, &paddr, FLAG_INSTR |
	    FLAG_NOEXCEPTIONS));
	CHECK_EQ(paddr, PHYS + 0xc04);
	CHECK_EQ(cpu->translate_v2p(cpu, PAGE + 0x804, &paddr, FLAG_INSTR |
	    FLAG_NOEXCEPTIONS), 0);

	put(PHYS + 0xc04, ADD_R6, 4);
	run(PAGE + 0xc04);
	check_ok(PAGE + 0xc08, ARM_MODE_USR32);
	CHECK_EQ(cpu->cd.arm.r[6], 1);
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

	test_enter(0x100, true);
	test_enter(0x400, false);
	test_enter(0x404, false);
	test_enter(0x800, true);
	test_enter(0xffc - 4, false);
	test_remove();
	test_data();
	test_program();
	test_thumb();
	test_translate();

	return unit_result();
}
