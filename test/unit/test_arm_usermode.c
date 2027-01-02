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
 *  Unit test of the permissions of ARM pages after a change of the mode
 *  (src/cpus/cpu_dyntrans.c, cpu_arm*.c): user mode can't use the pages of the
 *  kernel, also not when the kernel has just used them, and the other way around,
 *  the kernel can use its pages after a fault in user mode. (ARM DDI 0100I, B4.3.1,
 *  and A4.1.28 and A4.1.105 for ldrt and strt.)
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

/*  (All virtual addresses are the same as the physical ones.)  */
#define	L1TABLE		0x10000
#define	L2TABLE		0x14000
#define	CODE		0x20000		/*  for both modes  */
#define	STUB		0x22000		/*  kernel only: the way to user mode  */
#define	DATA		0x24000		/*  for both modes  */
#define	PAGE		0x31000		/*  its permissions are tested  */

#define	DOMAIN		3

/*  Small pages:  */
#define	KERNEL_ONLY	0x552
#define	USER_READS	0xaa2		/*  (the kernel can write)  */
#define	ALL_ACCESS	0xff2
#define	SUBPAGES_02	0x772		/*  1 and 3 are only for the kernel  */

#define	USR		ARM_MODE_USR32
#define	SVC		ARM_MODE_SVC32

#define	B_SELF		0xeafffffe	/*  b .  */
#define	ADD_R6		0xe2866001	/*  add r6,r6,#1  */
#define	LDR_R3_R1	0xe5913000	/*  ldr r3,[r1]  */
#define	STR_R3_R1	0xe5813000	/*  str r3,[r1]  */
#define	LDRT_R3_R1	0xe4b13000	/*  ldrt r3,[r1],#0  */
#define	STRT_R3_R1	0xe4a13000	/*  strt r3,[r1],#0  */
#define	MOVS_PC_LR	0xe1b0f00e	/*  movs pc,lr  */

#define	N_ELEM(x)	(sizeof(x) / sizeof((x)[0]))

typedef void (*instr_f)(struct cpu *, struct arm_instr_call *);

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

void arm_pc_to_pointers(struct cpu *);
void arm_instr_netbsd_memcpy(struct cpu *, struct arm_instr_call *);
void arm_instr_netbsd_cacheclean(struct cpu *, struct arm_instr_call *);
void arm_instr_netbsd_scanc(struct cpu *, struct arm_instr_call *);
void arm_instr_netbsd_copyin(struct cpu *, struct arm_instr_call *);
void arm_instr_netbsd_copyout(struct cpu *, struct arm_instr_call *);
void arm_instr_strlen(struct cpu *, struct arm_instr_call *);

static struct cpu *cpu;


static void put(uint32_t addr, uint32_t x, int len)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, len, x);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, len, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static uint32_t get(uint32_t addr)
{
	unsigned char buf[4];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*  Change a program, which may have been executed already:  */
static void put_code(uint32_t addr, const uint32_t *code, int n)
{
	int i;

	for (i = 0; i < n; i++)
		put(addr + 4 * i, code[i], 4);
	put(addr + 4 * n, B_SELF, 4);
	cpu->invalidate_code_translation(cpu, addr, INVALIDATE_PADDR);
}


/*  (Without invalidating anything.)  */
static void map(uint32_t page, uint32_t bits)
{
	put(L2TABLE + (page >> 12) * 4, bits ? page | bits : 0, 4);
}


/*  Each word is different, and no byte is 0, except in the last word.  */
static uint32_t word(uint32_t addr)
{
	return (addr & 0xfff) == 0xffc ? 0 : 0x01010101 * (1 + (addr & 0x7c));
}


static void fill(uint32_t page)
{
	int i;

	for (i = 0; i < 0x1000; i += 4)
		put(page + i, word(page + i), 4);
}


static void setup(uint32_t bits)
{
	static const uint32_t stub[] = { MOVS_PC_LR };
	int i;

	fatal_error_dropped = false;
	for (i = 0; i < 4096; i++)
		put(L1TABLE + 4 * i, 0, 4);
	put(L1TABLE, L2TABLE | (DOMAIN << 5) | 0x11, 4);
	for (i = 0; i < 256; i++)
		map(i << 12, ALL_ACCESS);
	map(0, KERNEL_ONLY);
	map(STUB, KERNEL_ONLY);
	map(PAGE, bits);

	cpu->cd.arm.ttb = L1TABLE;
	cpu->cd.arm.dacr = 1 << (2 * DOMAIN);
	cpu->cd.arm.control |= ARM_CONTROL_MMU;
	cpu->translate_v2p = arm_translate_v2p_mmu;

	for (i = 0; i < 0x20; i += 4)
		put(i, B_SELF, 4);
	for (i = 0; i < 0x1000; i += 4)
		put(CODE + i, B_SELF, 4);
	fill(DATA);
	fill(PAGE);
	put_code(STUB, stub, 1);

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_PADDR);
	cpu->invalidate_code_translation(cpu, CODE, INVALIDATE_PADDR);
	cpu->invalidate_code_translation(cpu, PAGE, INVALIDATE_PADDR);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	for (i = 0; i < ARM_PC; i++)
		cpu->cd.arm.r[i] = 0;
	cpu->cd.arm.flags = 0;
}


/*  Execute some thousand instructions. They end in an endless loop.  */
static void run(uint32_t pc)
{
	cpu->pc = pc;
	cpu->running = true;
	cpu->run_instr(cpu);
	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
}


static void run_kernel(uint32_t pc)
{
	cpu->cd.arm.cpsr = SVC;
	run(pc);
}


/*  The kernel goes to user mode, as at the end of a system call:  */
static void run_user(uint32_t pc)
{
	memcpy(cpu->cd.arm.default_r8_r14, &cpu->cd.arm.r[8],
	    sizeof(cpu->cd.arm.default_r8_r14));
	cpu->cd.arm.cpsr = SVC;
	cpu->cd.arm.spsr_svc = USR;
	cpu->cd.arm.r[ARM_LR] = pc;
	run(STUB);
}


static void check_ok(uint32_t addr, uint32_t mode)
{
	CHECK_EQ(cpu->pc, addr);
	CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, mode);
}


/*  After a data abort by the instruction at pc, in the given mode:  */
static void check_data_abort(uint32_t pc, uint32_t addr, uint32_t mode)
{
	check_ok(0x10, ARM_MODE_ABT32);
	CHECK_EQ(cpu->cd.arm.spsr_abt & ARM_FLAG_MODE, mode);
	CHECK_EQ(cpu->cd.arm.r[ARM_LR], pc + 8);
	CHECK_EQ(cpu->cd.arm.far_reg, addr);
	CHECK_EQ(cpu->cd.arm.fsr, (DOMAIN << 4) | FAULT_PERM_P);
}


/*  After a prefetch abort in user mode:  */
static void check_prefetch_abort(uint32_t addr)
{
	check_ok(0xc, ARM_MODE_ABT32);
	CHECK_EQ(cpu->cd.arm.spsr_abt & ARM_FLAG_MODE, USR);
	CHECK_EQ(cpu->cd.arm.r[ARM_LR], addr + 4);
}


/*
 *  Loads and stores, also those which are combined. r0 and r1 are addresses:
 */
struct access {
	const char	*name;
	uint32_t	r0, r1;
	uint32_t	far_reg;	/*  the address of the fault  */
	int		n_fault;	/*  the instruction that faults  */
	bool		store;
	instr_f		f;		/*  if they are combined  */
	int		n;
	uint32_t	code[18];
};

#define	A		(PAGE + 0x100)
#define	D		(DATA + 0x100)
#define	STM_IP		0xa8ac000c	/*  stmgeia ip!,{r2,r3}  */

static const struct access accesses[] = {
	{ "ldr", 0, A, A, 0, false, NULL, 1, { LDR_R3_R1 } },
	{ "ldr with writeback", 0, A, A + 4, 0, false, NULL, 1,
	    { 0xe5b13004 } },
	{ "ldrb", 0, A, A, 0, false, NULL, 1, { 0xe5d13000 } },
	{ "ldrh", 0, A, A, 0, false, NULL, 1, { 0xe1d130b0 } },
	{ "ldrsb", 0, A, A, 0, false, NULL, 1, { 0xe1d130d0 } },
	{ "ldrsh", 0, A, A, 0, false, NULL, 1, { 0xe1d130f0 } },
	{ "ldrd", 0, A, A, 0, false, NULL, 1, { 0xe1c140d0 } },
	{ "ldrt", 0, A, A, 0, false, NULL, 1, { LDRT_R3_R1 } },
	{ "ldmia", 0, A, A, 0, false, NULL, 1, { 0xe8910018 } },
	{ "ldmia {r3,r4,ip,lr}", 0, A, A, 0, false, NULL, 1,
	    { 0xe8b15018 } },
	{ "swp", 0, A, A, 0, true, NULL, 1, { 0xe1013094 } },
	{ "swpb", 0, A, A, 0, true, NULL, 1, { 0xe1413094 } },
	{ "str", 0, A, A, 0, true, NULL, 1, { STR_R3_R1 } },
	{ "strb", 0, A, A, 0, true, NULL, 1, { 0xe5c13000 } },
	{ "strh", 0, A, A, 0, true, NULL, 1, { 0xe1c130b0 } },
	{ "strd", 0, A, A, 0, true, NULL, 1, { 0xe1c140f0 } },
	{ "strt", 0, A, A, 0, true, NULL, 1, { STRT_R3_R1 } },
	{ "stmia", 0, A, A, 0, true, NULL, 1, { 0xe8810018 } },
	{ "stmia {r3,r4,ip,lr}", A, 0, A, 0, true, NULL, 1,
	    { 0xe8a05018 } },

	{ "strlen", 0, A, A + 1, 0, false, arm_instr_strlen, 3,
	    { 0xe5f13001, 0xe3530000, 0x1afffffc } },
	{ "cache clean", A, 0x80, A, 0, false, arm_instr_netbsd_cacheclean,
	    4, { 0xe4902020, 0xe2511020, 0x1afffffc, 0xee070f9a } },
	{ "scanc", 0, A, A, 0, false, arm_instr_netbsd_scanc, 3,
	    { 0xe5d13000, 0xe7d23003, 0xe113000c } },
	{ "memset", 0, 0, A, 1, true, NULL, 18,
	    { 0xe2544080, STM_IP, STM_IP, STM_IP, STM_IP, STM_IP, STM_IP,
	    STM_IP, STM_IP, STM_IP, STM_IP, STM_IP, STM_IP, STM_IP, STM_IP,
	    STM_IP, STM_IP, 0xcaffffed } },
	{ "memcpy from the page", D, A, A, 0, false,
	    arm_instr_netbsd_memcpy, 6, { 0xe8b15018, 0xe8a05018, 0xe8b15018,
	    0xe8a05018, 0xe2522020, 0xaafffff9 } },
	{ "memcpy to the page", A, D, A, 1, true,
	    arm_instr_netbsd_memcpy, 6, { 0xe8b15018, 0xe8a05018, 0xe8b15018,
	    0xe8a05018, 0xe2522020, 0xaafffff9 } },
};


static void set_regs(const struct access *a)
{
	int i;

	for (i = 2; i < ARM_PC; i++)
		cpu->cd.arm.r[i] = 0;
	cpu->cd.arm.r[0] = a->r0;
	cpu->cd.arm.r[1] = a->r1;
	if (a->f == arm_instr_netbsd_scanc)
		cpu->cd.arm.r[2] = DATA;
	if (a->f == arm_instr_netbsd_memcpy)
		cpu->cd.arm.r[2] = 0x40;
	if (a->code[1] == STM_IP) {
		cpu->cd.arm.r[4] = 0x100;
		cpu->cd.arm.r[ARM_IP] = A;
	}
}


static void test_access(const struct access *a, uint32_t bits)
{
	const bool ok = bits == USER_READS && !a->store;
	int failed = unit_n_failed, pass;
	uint32_t i;

	setup(bits);
	put_code(CODE, a->code, a->n);

	/*  Each time, the kernel uses the page first. ldrt and strt don't count,
	    so it uses it with ldr and str, too.  */
	for (pass = 0; pass < 3; pass++) {
		put(CODE + 0x800, LDR_R3_R1, 4);
		put(CODE + 0x804, STR_R3_R1, 4);
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE + 0x800);
		check_ok(CODE + 0x808, SVC);
		CHECK_EQ(cpu->cd.arm.r[3], word(A));
		if (a->code[0] != LDRT_R3_R1 && a->code[0] != STRT_R3_R1) {
			set_regs(a);
			run_kernel(CODE);
			check_ok(CODE + 4 * a->n, SVC);
		}
		if (a->f != NULL) {
			cpu->pc = CODE;
			arm_pc_to_pointers(cpu);
			CHECK(cpu->cd.arm.next_ic->f == a->f);
		}
		fill(PAGE);

		set_regs(a);
		cpu->cd.arm.far_reg = cpu->cd.arm.fsr = 0;
		if (ok && a->f == arm_instr_netbsd_cacheclean)
			continue;	/*  (mcr is only for the kernel)  */
		run_user(CODE);
		if (ok)
			check_ok(CODE + 4 * a->n, USR);
		else {
			check_data_abort(CODE + 4 * a->n_fault, a->far_reg,
			    USR);
			if (a->n_fault == 0)
				CHECK_EQ(cpu->cd.arm.r[3], 0);
		}
		for (i = 0; i < 0x1000; i += 4)
			if (get(PAGE + i) != word(PAGE + i)) {
				CHECK_EQ(get(PAGE + i), word(PAGE + i));
				break;
			}
	}
	if (unit_n_failed != failed)
		printf("    ^ %s, %s\n", a->name, bits == USER_READS ?
		    "page which user mode can read" : "page of the kernel");
}


/*
 *  In the kernel, ldrt and strt have the permissions of user mode, also when the
 *  page has just been used with the kernel's.
 */
static void test_ldrt_strt(void)
{
	static const uint32_t ldrt[] = { LDR_R3_R1, STR_R3_R1, 0xe3a03000,
	    LDRT_R3_R1 };
	static const uint32_t strt[] = { LDR_R3_R1, STR_R3_R1, LDRT_R3_R1,
	    0xe3a03000, STRT_R3_R1 };
	static const uint32_t strt_again[] = { LDRT_R3_R1, STR_R3_R1,
	    LDRT_R3_R1, 0xe3a03000, STRT_R3_R1, STR_R3_R1 };
	static const uint32_t copyin[] = { 0xe4b0a004, 0xe4b0b004, 0xe4b06004,
	    0xe4b07004, 0xe4b08004, 0xe4b09004 };
	static const uint32_t copyout[] = { 0xe4a18004, 0xe4a19004, 0xe4a1a004,
	    0xe4a1b004, 0xe4a16004, 0xe4a17004 };
	int failed = unit_n_failed, pass, i;

	setup(KERNEL_ONLY);
	put_code(CODE, ldrt, N_ELEM(ldrt));
	for (pass = 0; pass < 2; pass++) {
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE);
		check_data_abort(CODE + 12, A, SVC);
		CHECK_EQ(cpu->cd.arm.r[3], 0);
	}

	setup(USER_READS);
	put_code(CODE, strt, N_ELEM(strt));
	for (pass = 0; pass < 2; pass++) {
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE);
		check_data_abort(CODE + 16, A, SVC);
		CHECK_EQ(get(A), word(A));
	}

	setup(USER_READS);
	put_code(CODE, strt_again, N_ELEM(strt_again));
	for (pass = 0; pass < 2; pass++) {
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE);
		check_data_abort(CODE + 16, A, SVC);
		CHECK_EQ(get(A), word(A));
	}

	/*  With all access, they work:  */
	setup(ALL_ACCESS);
	put_code(CODE, strt_again, N_ELEM(strt_again));
	cpu->cd.arm.r[1] = A;
	run_kernel(CODE);
	check_ok(CODE + 24, SVC);
	CHECK_EQ(get(A), 0);
	if (unit_n_failed != failed)
		printf("    ^ ldrt and strt\n");

	/*  The combined ones: first in a page where they work. (r8 is stored
	    first, and loaded as the fifth one.)  */
	failed = unit_n_failed;
	setup(USER_READS);
	put_code(CODE, copyin, N_ELEM(copyin));
	put_code(CODE + 0x100, copyout, N_ELEM(copyout));
	put(CODE + 0x200, LDR_R3_R1, 4);
	put(CODE + 0x204, STR_R3_R1, 4);
	for (pass = 0; pass < 2; pass++) {
		cpu->cd.arm.r[0] = D;
		run_kernel(CODE);
		check_ok(CODE + 24, SVC);
		cpu->cd.arm.r[1] = D + 0x100;
		run_kernel(CODE + 0x100);
		check_ok(CODE + 0x118, SVC);
		for (i = 0; i < 0x18; i += 4)
			CHECK_EQ(get(D + 0x100 + i), word(D + (i + 16) % 24));
	}
	cpu->pc = CODE;
	arm_pc_to_pointers(cpu);
	CHECK(cpu->cd.arm.next_ic->f == arm_instr_netbsd_copyin);
	cpu->pc = CODE + 0x100;
	arm_pc_to_pointers(cpu);
	CHECK(cpu->cd.arm.next_ic->f == arm_instr_netbsd_copyout);

	for (pass = 0; pass < 2; pass++) {
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE + 0x200);
		cpu->cd.arm.r[0] = A;
		run_kernel(CODE);
		check_ok(CODE + 24, SVC);
		CHECK_EQ(cpu->cd.arm.r[10], word(A));
		cpu->cd.arm.r[8] = 0;
		run_kernel(CODE + 0x100);
		check_data_abort(CODE + 0x100, A, SVC);
		CHECK_EQ(get(A), word(A));
	}

	map(PAGE, KERNEL_ONLY);
	cpu->invalidate_translation_caches(cpu, PAGE, INVALIDATE_VADDR);
	cpu->cd.arm.r[1] = A;
	run_kernel(CODE + 0x200);
	check_ok(CODE + 0x208, SVC);
	cpu->cd.arm.r[0] = A;
	run_kernel(CODE);
	check_data_abort(CODE, A, SVC);
	if (unit_n_failed != failed)
		printf("    ^ copyin and copyout\n");
}


/*  User mode can't go to code which the kernel has executed:  */
static void test_jumps(void)
{
	static const uint32_t jumps[] = {
		0xe1a0f001,		/*  mov pc,r1  */
		0xe12fff11,		/*  bx r1  */
		0xe592f000,		/*  ldr pc,[r2]  */
		0xe8928000,		/*  ldmia r2,{pc}  */
		0xea000000 | (((PAGE - CODE - 8) >> 2) & 0xffffff),
		0xeb000000 | (((PAGE - CODE - 8) >> 2) & 0xffffff)
	};
	static const uint32_t add[] = { ADD_R6 };
	size_t i;
	int pass;

	for (i = 0; i <= N_ELEM(jumps); i++) {
		/*  The last one runs into the page from the one before:  */
		uint32_t start = i < N_ELEM(jumps) ? CODE : PAGE - 4;
		int failed = unit_n_failed;

		setup(KERNEL_ONLY);
		put_code(PAGE, add, 1);
		if (i < N_ELEM(jumps))
			put_code(start, &jumps[i], 1);
		else {
			put(start, 0xe3a07001, 4);	/*  mov r7,#1  */
			cpu->invalidate_code_translation(cpu, start,
			    INVALIDATE_PADDR);
		}
		put(DATA, PAGE, 4);
		for (pass = 0; pass < 3; pass++) {
			cpu->cd.arm.r[1] = PAGE;
			cpu->cd.arm.r[2] = DATA;
			cpu->cd.arm.r[6] = 0;
			run_kernel(start);
			check_ok(PAGE + 4, SVC);
			CHECK_EQ(cpu->cd.arm.r[6], 1);
			run_user(start);
			check_prefetch_abort(PAGE);
			CHECK_EQ(cpu->cd.arm.r[6], 1);
		}
		if (unit_n_failed != failed)
			printf("    ^ jump %i\n", (int) i);
	}
}


/*
 *  Ways from the kernel to user mode, which stay in the same page. If that is only
 *  for the kernel, then there is a prefetch abort.
 */
static void test_same_page(void)
{
	static const struct {
		const char	*name;
		uint32_t	target;
		uint32_t	offset, code;
	} ways[] = {
		{ "movs pc,lr", 0x800, 0x100, MOVS_PC_LR },
		{ "subs pc,lr,#4", 0x7fc, 0x100, 0xe25ef004 },
		{ "ldmia sp,{pc}^", 0x800, 0x100, 0xe8dd8000 },
		{ "msr cpsr_c,#0x10", 0x104, 0x100, 0xe321f010 },
		{ "msr cpsr_c,r4", 0x104, 0x100, 0xe121f004 },
		/*  Here, the next instruction is in the next page:  */
		{ "msr at the end of the page", 0x1000, 0xffc, 0xe321f010 }
	};
	size_t i;
	int j, pass;

	for (i = 0; i < N_ELEM(ways); i++)
		for (j = 0; j < 2; j++) {
			int failed = unit_n_failed;
			uint32_t target = PAGE + ways[i].target;

			setup(j == 0 ? KERNEL_ONLY : ALL_ACCESS);
			for (pass = 0; pass < 0x1000; pass += 4)
				put(PAGE + pass, B_SELF, 4);
			put(PAGE + 0x1000, ADD_R6, 4);
			put(PAGE + 0x1004, B_SELF, 4);
			if (target < PAGE + 0x1000)
				put(target, ADD_R6, 4);
			put(PAGE + ways[i].offset, ways[i].code, 4);
			cpu->invalidate_code_translation(cpu, PAGE,
			    INVALIDATE_PADDR);
			cpu->invalidate_code_translation(cpu, PAGE + 0x1000,
			    INVALIDATE_PADDR);
			put(DATA, PAGE + 0x800, 4);

			for (pass = 0; pass < 3; pass++) {
				/*  The kernel executes it, too:  */
				cpu->cd.arm.r[6] = 0;
				run_kernel(target);
				check_ok(target + 4, SVC);

				cpu->cd.arm.r[4] = USR;
				cpu->cd.arm.r[ARM_SP] = DATA;
				cpu->cd.arm.r[ARM_LR] = PAGE + 0x800;
				cpu->cd.arm.spsr_svc = USR;
				run_kernel(PAGE + ways[i].offset);
				if (j == 0 && target < PAGE + 0x1000) {
					check_prefetch_abort(target);
					CHECK_EQ(cpu->cd.arm.r[6], 1);
				} else {
					check_ok(target + 4, USR);
					CHECK_EQ(cpu->cd.arm.r[6], 2);
				}
			}
			if (unit_n_failed != failed)
				printf("    ^ %s, %s\n", ways[i].name, j == 0 ?
				    "page of the kernel" : "all access");
		}

	/*  System mode is privileged:  */
	setup(KERNEL_ONLY);
	put(PAGE, 0xe321f01f, 4);		/*  msr cpsr_c,#0x1f  */
	put(PAGE + 4, ADD_R6, 4);
	put(PAGE + 8, LDR_R3_R1, 4);
	put(PAGE + 12, B_SELF, 4);
	cpu->invalidate_code_translation(cpu, PAGE, INVALIDATE_PADDR);
	cpu->cd.arm.r[1] = A;
	run_kernel(PAGE);
	check_ok(PAGE + 12, ARM_MODE_SYS32);
	CHECK_EQ(cpu->cd.arm.r[3], word(A));
}


/*
 *  User mode makes system calls in a loop, and the kernel counts them in its page;
 *  then user mode tries to read the counter.
 */
static void test_system_calls(void)
{
	static const uint32_t user[] = {
		0xef000000,		/*  swi 0  */
		0xe2555001,		/*  subs r5,r5,#1  */
		0x1afffffc,		/*  bne (the swi)  */
		LDR_R3_R1
	};
	static const uint32_t kernel[] = {
		0xe5917000,		/*  ldr r7,[r1]  */
		0xe2877001,		/*  add r7,r7,#1  */
		0xe5817000,		/*  str r7,[r1]  */
		MOVS_PC_LR
	};
	int failed = unit_n_failed;

	setup(KERNEL_ONLY);
	put_code(CODE, user, N_ELEM(user));
	put_code(PAGE, kernel, N_ELEM(kernel));
	put(8, 0xea000000 | ((PAGE - 8 - 8) >> 2), 4);
	put(A, 0, 4);
	cpu->cd.arm.r[1] = A;
	cpu->cd.arm.r[5] = 100;
	run_user(CODE);
	check_data_abort(CODE + 12, A, USR);
	CHECK_EQ(cpu->cd.arm.r[3], 0);
	CHECK_EQ(cpu->cd.arm.r[5], 0);
	CHECK_EQ(get(A), 100);
	if (unit_n_failed != failed)
		printf("    ^ system calls\n");
}


/*
 *  User mode tries to use a page of the kernel again and again. After each fault,
 *  the kernel uses it, and skips the instruction.
 */
static void test_faults(void)
{
	static const uint32_t user[] = {
		LDR_R3_R1,
		STR_R3_R1,
		0xe2555001,		/*  subs r5,r5,#1  */
		0x1afffffb		/*  bne (the ldr)  */
	};
	static const uint32_t kernel[] = {
		0xe5917000,		/*  ldr r7,[r1]  */
		0xe2877001,		/*  add r7,r7,#1  */
		0xe5817000,		/*  str r7,[r1]  */
		0xe25ef004		/*  subs pc,lr,#4  */
	};
	int failed = unit_n_failed;

	setup(KERNEL_ONLY);
	put_code(CODE, user, N_ELEM(user));
	put_code(PAGE, kernel, N_ELEM(kernel));
	put(0x10, 0xea000000 | ((PAGE - 0x10 - 8) >> 2), 4);
	put(A, 0, 4);
	cpu->cd.arm.r[1] = A;
	cpu->cd.arm.r[5] = 50;
	run_user(CODE);
	check_ok(CODE + 16, USR);
	CHECK_EQ(cpu->cd.arm.r[3], 0);
	CHECK_EQ(get(A), 100);
	if (unit_n_failed != failed)
		printf("    ^ faults\n");
}


/*  One mode changes code which the other one has executed:  */
static void test_changed_code(void)
{
	int failed = unit_n_failed, i;

	setup(ALL_ACCESS);
	put(CODE, STR_R3_R1, 4);
	put(PAGE + 4, B_SELF, 4);
	cpu->invalidate_code_translation(cpu, PAGE, INVALIDATE_PADDR);
	for (i = 0; i < 12; i++) {
		cpu->cd.arm.r[1] = PAGE;
		cpu->cd.arm.r[3] = 0xe3a06000 + i;	/*  mov r6,#i  */
		if (i & 1)
			run_user(CODE);
		else
			run_kernel(CODE);
		check_ok(CODE + 4, i & 1 ? USR : SVC);
		if (i & 2)
			run_user(PAGE);
		else
			run_kernel(PAGE);
		check_ok(PAGE + 4, i & 2 ? USR : SVC);
		CHECK_EQ(cpu->cd.arm.r[6], i);
	}
	if (unit_n_failed != failed)
		printf("    ^ changed code\n");
}


/*  Changes of the translation table, and domains, are for both modes:  */
static void test_invalidate(void)
{
	int failed = unit_n_failed, i, j;

	for (i = 0; i < 2; i++) {
		setup(ALL_ACCESS);
		put(CODE, LDR_R3_R1, 4);
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE);
		check_ok(CODE + 4, SVC);
		run_user(CODE);
		check_ok(CODE + 4, USR);

		map(PAGE, 0);
		cpu->invalidate_translation_caches(cpu, PAGE, i == 0 ?
		    INVALIDATE_VADDR : INVALIDATE_ALL);
		for (j = 0; j < 2; j++) {
			cpu->cd.arm.fsr = cpu->cd.arm.far_reg = 0;
			cpu->cd.arm.r[1] = A;
			if (j == 0)
				run_kernel(CODE);
			else
				run_user(CODE);
			check_ok(0x10, ARM_MODE_ABT32);
			CHECK_EQ(cpu->cd.arm.far_reg, A);
			CHECK_EQ(cpu->cd.arm.fsr & 0xf, FAULT_TRANS_P);
		}
	}

	/*  A manager of the domain has all access:  */
	setup(KERNEL_ONLY);
	put(CODE, LDR_R3_R1, 4);
	cpu->cd.arm.dacr = 3 << (2 * DOMAIN);
	for (i = 0; i < 3; i++) {
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE);
		check_ok(CODE + 4, SVC);
		cpu->cd.arm.r[3] = 0;
		run_user(CODE);
		if (i < 2) {
			check_ok(CODE + 4, USR);
			CHECK_EQ(cpu->cd.arm.r[3], word(A));
		} else
			check_data_abort(CODE, A, USR);
		if (i == 1) {
			cpu->cd.arm.dacr = 1 << (2 * DOMAIN);
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
		}
	}
	if (unit_n_failed != failed)
		printf("    ^ changed permissions\n");
}


/*  1 KB subpages, with data and code:  */
static void test_subpages(void)
{
	static const uint32_t add[] = { ADD_R6 };
	int failed = unit_n_failed, pass, i;

	setup(SUBPAGES_02);
	put(CODE, LDR_R3_R1, 4);
	for (i = 0; i < 0x1000; i += 0x400)
		put_code(PAGE + i, add, 1);
	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < 4; i++) {
			uint32_t addr = PAGE + 0x400 * i;

			cpu->cd.arm.r[1] = addr;
			cpu->cd.arm.r[6] = 0;
			run_kernel(CODE);
			check_ok(CODE + 4, SVC);
			run_kernel(addr);
			check_ok(addr + 4, SVC);
			run_user(CODE);
			if (i & 1)
				check_data_abort(CODE, addr, USR);
			else
				check_ok(CODE + 4, USR);
			run_user(addr);
			if (i & 1)
				check_prefetch_abort(addr);
			else
				check_ok(addr + 4, USR);
			CHECK_EQ(cpu->cd.arm.r[6], i & 1 ? 1 : 2);
		}
	if (unit_n_failed != failed)
		printf("    ^ subpages\n");
}


/*  The kernel returns to Thumb state, where pop uses the stack of the kernel:  */
static void test_thumb(void)
{
	int failed = unit_n_failed, pass;

	setup(KERNEL_ONLY);
	put(CODE, LDR_R3_R1, 4);
	put(CODE + 0x100, 0xbc08, 2);		/*  pop {r3}  */
	put(CODE + 0x102, 0xb408, 2);		/*  push {r3}  */
	for (pass = 0; pass < 4; pass++) {
		cpu->cd.arm.r[1] = A;
		run_kernel(CODE);
		check_ok(CODE + 4, SVC);

		cpu->cd.arm.r[3] = 0;
		cpu->cd.arm.default_r8_r14[ARM_SP - 8] = A;
		cpu->cd.arm.spsr_svc = USR | ARM_FLAG_T;
		cpu->cd.arm.r[ARM_LR] = CODE + 0x100 + (pass & 1) * 2;
		cpu->cd.arm.far_reg = 0;
		run_kernel(STUB);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_T, ARM_FLAG_T);
		cpu->run_instr(cpu);
		check_ok(0x10, ARM_MODE_ABT32);
		CHECK_EQ(cpu->cd.arm.far_reg, A - (pass & 1) * 4);
		CHECK_EQ(cpu->cd.arm.r[3], 0);
		CHECK_EQ(get(A - 4), word(A - 4));
	}
	if (unit_n_failed != failed)
		printf("    ^ Thumb\n");
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	char *files[1] = { prog };
	struct emul *emul;
	struct machine *m;
	size_t i;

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

	for (i = 0; i < N_ELEM(accesses); i++) {
		test_access(&accesses[i], KERNEL_ONLY);
		test_access(&accesses[i], USER_READS);
	}
	test_ldrt_strt();
	test_jumps();
	test_same_page();
	test_system_calls();
	test_faults();
	test_changed_code();
	test_invalidate();
	test_subpages();
	test_thumb();

	return unit_result();
}
