/*
 *  Unit test of exceptions in Thumb state (src/cpus/cpu_arm.c): the return
 *  address, the registers after a memory fault, and the return to Thumb state.
 *  Also branches, and bl and blx, whose two halves can be separated by an
 *  exception.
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
#define	CODE		0x20002		/*  not word-aligned  */
#define	CODE2		0x21002
#define	STACK		0x3c000		/*  of the exception handlers  */
#define	PAGE		0x3e000		/*  the data  */
#define	BAD_DEVICE	0x10000000	/*  physical address  */
#define	BAD_VADDR	0x3d000

#define	DOMAIN		3
#define	MAPPED		0xff2		/*  small page, all access  */
#define	READONLY	0xaa2		/*  small page, user read only  */

#define	B_SELF		0xeafffffe	/*  b .  */
#define	MOVS_PC_LR	0xe1b0f00e	/*  movs pc,lr  */
#define	RETRY		0xe25ef008	/*  subs pc,lr,#8  */
#define	RETRY_PREFETCH	0xe25ef004	/*  subs pc,lr,#4  */

#define	USER_CPSR	(0x20000000 | ARM_FLAG_T | ARM_MODE_USR32)

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

/*  A device whose accesses always fail:  */
DEVICE_ACCESS(bad)
{
	return 0;
}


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


/*  Map a page. The bits are 0 for a page which isn't mapped.  */
static void map(uint32_t vaddr, uint32_t paddr, uint32_t bits)
{
	put(L2TABLE + (vaddr >> 12) * 4, bits ? (paddr & ~0xfff) | bits : 0, 4);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void run(void)
{
	cpu->running = true;
	cpu->run_instr(cpu);
}


/*  Execute one Thumb instruction in user mode:  */
static void run_thumb(uint32_t addr)
{
	cpu->cd.arm.cpsr = USER_CPSR;
	cpu->cd.arm.flags = USER_CPSR >> 28;
	cpu->pc = addr | 1;
	run();
}


static void setup(void)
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
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	for (i = 0; i < 0x20; i += 4)
		put(i, B_SELF, 4);
}


/*  Write the exception handler:  */
static void handler(uint32_t vector, uint32_t iword)
{
	put(vector, iword, 4);
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
}


/*  After an exception in Thumb state:  */
static void check_exception(uint32_t vector, uint32_t mode, uint32_t spsr,
	uint32_t lr)
{
	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, vector);
	CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE), mode);
	CHECK_EQ(spsr, USER_CPSR);
	CHECK_EQ(cpu->cd.arm.r[ARM_LR], lr);
}


/*  Back in Thumb state, before the instruction at addr:  */
static void check_thumb(uint32_t addr)
{
	CHECK(!fatal_error_dropped);
	CHECK_EQ(cpu->pc, addr | 1);
	CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE),
	    ARM_FLAG_T | ARM_MODE_USR32);
}


/*
 *  A load or store of r6, with PAGE + 8 in r4 and sp, and -4 in r5. The page has
 *  other bits the first time, and the instruction is executed again afterwards.
 *
 *  R14_abt is the address of the instruction + 8, as in ARM state (ARM DDI
 *  0100I, A2.6.6), and registers don't change.
 */
static void test_data_abort(const char *name, uint32_t iw, uint32_t bits,
	uint32_t far, uint32_t r6, uint32_t base, uint32_t stored)
{
	uint32_t *r = cpu->cd.arm.r;
	int failed = unit_n_failed;

	setup();
	put(CODE, iw, 2);
	put(PAGE + 4, 0x99aabbcc, 4);
	put(PAGE + 8, 0x11223344, 4);
	put(PAGE + 12, 0x55667788, 4);
	map(PAGE, PAGE, bits);

	cpu->cd.arm.cpsr = USER_CPSR;
	r[4] = r[ARM_SP] = PAGE + 8;
	r[5] = -4;
	r[6] = 0x89abcdef;
	r[7] = 0x42;
	cpu->cd.arm.fsr = cpu->cd.arm.far_reg = 0x42;
	run_thumb(CODE);
	check_exception(0x10, ARM_MODE_ABT32, cpu->cd.arm.spsr_abt, CODE + 8);
	CHECK_EQ(cpu->cd.arm.far_reg, far);
	CHECK_EQ(cpu->cd.arm.fsr, (DOMAIN << 4) |
	    (bits ? FAULT_PERM_P : FAULT_TRANS_P));
	CHECK_EQ(r[4], PAGE + 8);
	CHECK_EQ(cpu->cd.arm.default_r8_r14[ARM_SP - 8], PAGE + 8);
	CHECK_EQ(r[6], 0x89abcdef);
	CHECK_EQ(r[7], 0x42);
	CHECK_EQ(get(far), far == PAGE + 8 ? 0x11223344 : 0x99aabbcc);

	map(PAGE, PAGE, MAPPED);
	handler(0x10, RETRY);
	cpu->pc = 0x10;
	run();
	check_thumb(CODE);
	run();
	check_thumb(CODE + 2);
	CHECK_EQ(r[6], r6);
	/*  base is the final value of the base register:  */
	CHECK_EQ(r[4], iw >> 12 == 0xc ? base : PAGE + 8);
	CHECK_EQ(r[ARM_SP], iw >> 12 == 0xb ? base : PAGE + 8);
	CHECK_EQ(get(far), stored);

	if (unit_n_failed != failed)
		printf("    ^ %s\n", name);
}


static void test_data_aborts(void)
{
	const uint32_t old = 0x11223344, reg = 0x89abcdef, a = PAGE + 8;

	test_data_abort("ldr r6,[r4]", 0x6826, 0, a, old, a, old);
	test_data_abort("ldrb r6,[r4]", 0x7826, 0, a, 0x44, a, old);
	test_data_abort("ldrh r6,[r4]", 0x8826, 0, a, 0x3344, a, old);
	test_data_abort("str r6,[r4]", 0x6026, 0, a, reg, a, reg);
	test_data_abort("strb r6,[r4]", 0x7026, 0, a, reg, a, 0x112233ef);
	test_data_abort("strh r6,[r4]", 0x8026, 0, a, reg, a, 0x1122cdef);
	test_data_abort("str r6,[r4]", 0x6026, READONLY, a, reg, a, reg);
	test_data_abort("ldr r6,[r4,r5]", 0x5966, 0, a - 4, 0x99aabbcc, a,
	    0x99aabbcc);
	test_data_abort("ldrb r6,[r4,r5]", 0x5d66, 0, a - 4, 0xcc, a,
	    0x99aabbcc);
	test_data_abort("ldrh r6,[r4,r5]", 0x5b66, 0, a - 4, 0xbbcc, a,
	    0x99aabbcc);
	test_data_abort("ldrsb r6,[r4,r5]", 0x5766, 0, a - 4, 0xffffffcc, a,
	    0x99aabbcc);
	test_data_abort("ldrsh r6,[r4,r5]", 0x5f66, 0, a - 4, 0xffffbbcc, a,
	    0x99aabbcc);
	test_data_abort("str r6,[r4,r5]", 0x5166, 0, a - 4, reg, a, reg);
	test_data_abort("strb r6,[r4,r5]", 0x5566, 0, a - 4, reg, a,
	    0x99aabbef);
	test_data_abort("strh r6,[r4,r5]", 0x5366, 0, a - 4, reg, a,
	    0x99aacdef);
	test_data_abort("str r6,[r4,r5]", 0x5166, READONLY, a - 4, reg, a,
	    reg);
	test_data_abort("ldmia r4!,{r6}", 0xcc40, 0, a, old, a + 4, old);
	test_data_abort("stmia r4!,{r6}", 0xc440, 0, a, reg, a + 4, reg);
	test_data_abort("stmia r4!,{r6}", 0xc440, READONLY, a, reg, a + 4, reg);
	test_data_abort("ldr r6,[sp]", 0x9e00, 0, a, old, a, old);
	test_data_abort("str r6,[sp]", 0x9600, 0, a, reg, a, reg);
	test_data_abort("pop {r6}", 0xbc40, 0, a, old, a + 4, old);
	test_data_abort("push {r6}", 0xb440, 0, a - 4, reg, a - 4, reg);
}


/*
 *  ldmia and stmia of several registers, where only the second page isn't mapped.
 *  No register changes, not even those from the first page, and the base register
 *  (r0 or r4) is still the old one.
 */
static void test_multiple_abort(uint32_t iw)
{
	uint32_t *r = cpu->cd.arm.r;
	const int rn = (iw >> 8) & 7, load = iw & 0x800;
	int i, failed = unit_n_failed;

	setup();
	put(CODE, iw, 2);		/*  6 registers: r0, r1, r4 to r7  */
	for (i = 0; i < 6; i++)
		put(PAGE - 8 + 4 * i, 0x11111111 * (i + 1), 4);
	map(PAGE, PAGE, 0);
	for (i = 0; i < 8; i++)
		r[i] = 0x42 + i;
	r[rn] = PAGE - 8;
	run_thumb(CODE);
	check_exception(0x10, ARM_MODE_ABT32, cpu->cd.arm.spsr_abt, CODE + 8);
	CHECK_EQ(cpu->cd.arm.far_reg, PAGE);
	for (i = 0; i < 8; i++)
		CHECK_EQ(r[i], i == rn ? PAGE - 8 : 0x42U + i);

	map(PAGE, PAGE, MAPPED);
	handler(0x10, RETRY);
	cpu->pc = 0x10;
	run();
	run();
	check_thumb(CODE + 2);
	for (i = 0; i < 6; i++) {
		int reg = i < 2 ? i : i + 2;
		uint32_t x = load ? 0x11111111U * (i + 1) :
		    reg == rn ? PAGE - 8 : 0x42U + reg;

		CHECK_EQ(get(PAGE - 8 + 4 * i), x);
		if (reg != rn)
			CHECK_EQ(r[reg], x);
		else
			CHECK_EQ(r[reg], load ? x : PAGE + 16);
	}
	CHECK_EQ(r[2], 0x44);
	CHECK_EQ(r[3], 0x45);
	if (unit_n_failed != failed)
		printf("    ^ %s over two pages\n", load ? "ldmia" : "stmia");
}


/*  pop {pc}, which restarts, and returns to where the word points to:  */
static void test_pop_pc(void)
{
	int failed = unit_n_failed;

	setup();
	put(CODE, 0xbd40, 2);			/*  pop {r6,pc}  */
	put(PAGE, 0x1234, 4);
	put(PAGE + 4, CODE2 | 1, 4);
	map(PAGE, PAGE, 0);
	cpu->cd.arm.cpsr = USER_CPSR;
	cpu->cd.arm.r[ARM_SP] = PAGE;
	run_thumb(CODE);
	check_exception(0x10, ARM_MODE_ABT32, cpu->cd.arm.spsr_abt, CODE + 8);

	map(PAGE, PAGE, MAPPED);
	handler(0x10, RETRY);
	cpu->pc = 0x10;
	run();
	check_thumb(CODE);
	run();
	check_thumb(CODE2);
	CHECK_EQ(cpu->cd.arm.r[6], 0x1234);
	CHECK_EQ(cpu->cd.arm.r[ARM_SP], PAGE + 8);
	if (unit_n_failed != failed)
		printf("    ^ pop {r6,pc}\n");
}


/*
 *  A pc-relative load is a data access, too, not an instruction fetch. (It
 *  crosses a page here.)
 */
static void test_pc_relative(void)
{
	const uint32_t code = CODE2 - 0x102;
	int failed = unit_n_failed;

	setup();
	put(code, 0x4e40, 2);			/*  ldr r6,[pc,#256]  */
	put(code + 0x104, 0x11223344, 4);
	map(CODE2, CODE2, 0);
	cpu->cd.arm.r[6] = 0x42;
	run_thumb(code);
	check_exception(0x10, ARM_MODE_ABT32, cpu->cd.arm.spsr_abt, code + 8);
	CHECK_EQ(cpu->cd.arm.far_reg, code + 0x104);
	CHECK_EQ(cpu->cd.arm.r[6], 0x42);

	map(CODE2, CODE2, MAPPED);
	handler(0x10, RETRY);
	cpu->pc = 0x10;
	run();
	run();
	check_thumb(code + 2);
	CHECK_EQ(cpu->cd.arm.r[6], 0x11223344);
	if (unit_n_failed != failed)
		printf("    ^ ldr r6,[pc,#256]\n");
}


/*  R14_abt is the address of the instruction + 4 (ARM DDI 0100I, A2.6.5).  */
static void test_prefetch_abort(void)
{
	int failed = unit_n_failed;

	setup();
	put(CODE2, 0x2601, 2);			/*  mov r6,#1  */
	map(CODE2, CODE2, 0);
	cpu->cd.arm.r[6] = 0x42;
	run_thumb(CODE2);
	check_exception(0xc, ARM_MODE_ABT32, cpu->cd.arm.spsr_abt, CODE2 + 4);
	CHECK_EQ(cpu->cd.arm.r[6], 0x42);

	map(CODE2, CODE2, MAPPED);
	handler(0xc, RETRY_PREFETCH);
	cpu->pc = 0xc;
	run();
	check_thumb(CODE2);
	run();
	check_thumb(CODE2 + 2);
	CHECK_EQ(cpu->cd.arm.r[6], 1);
	if (unit_n_failed != failed)
		printf("    ^ prefetch abort\n");
}


/*
 *  R14_svc is the address of the next instruction (ARM DDI 0100I, A2.6.4), and
 *  R14_irq is that address + 4 (A2.6.8). Handlers often return with ldm.
 */
static void test_swi_irq(void)
{
	int failed = unit_n_failed;

	setup();
	put(CODE, 0xdf00, 2);			/*  swi 0  */
	handler(0x8, MOVS_PC_LR);
	run_thumb(CODE);
	check_exception(0x8, ARM_MODE_SVC32, cpu->cd.arm.spsr_svc, CODE + 2);
	run();
	check_thumb(CODE + 2);

	handler(0x8, 0xe8fd8000);		/*  ldmia sp!,{pc}^  */
	run_thumb(CODE);
	cpu->cd.arm.r[ARM_SP] = STACK;
	put(STACK, cpu->cd.arm.r[ARM_LR], 4);
	run();
	check_thumb(CODE + 2);
	if (unit_n_failed != failed)
		printf("    ^ swi\n");

	failed = unit_n_failed;
	setup();
	put(CODE, 0x2601, 2);			/*  mov r6,#1  */
	cpu->cd.arm.r[6] = 0x42;
	cpu->cd.arm.irq_asserted = 1;
	run_thumb(CODE);
	cpu->cd.arm.irq_asserted = 0;
	check_exception(0x18, ARM_MODE_IRQ32, cpu->cd.arm.spsr_irq, CODE + 4);
	CHECK_EQ(cpu->cd.arm.r[6], 0x42);
	handler(0x18, RETRY_PREFETCH);
	cpu->pc = 0x18;
	run();
	check_thumb(CODE);
	if (unit_n_failed != failed)
		printf("    ^ irq\n");
}


/*
 *  b, and b with all conditions and flags (ARM DDI 0100I, A3.2.1 and A7.1.13).
 *  The code is at a high address, where pc has the top bit set.
 */
static void test_b(void)
{
	static const int32_t offsets[] = { 0, 2, 0x42, 0xfe, -2, -0x42, -0x100,
	    0x7fe, -0x800 };
	const uint32_t code = 0xc0000000 + CODE;
	int cond, f, failed = unit_n_failed;
	size_t i;

	setup();
	put(L1TABLE + 0xc00 * 4, L2TABLE | (DOMAIN << 5) | 0x11, 4);
	for (cond = 0; cond < 0xf; cond++)
	    for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
		for (f = 0; f < 16; f++) {
			bool n = f & ARM_F_N, z = f & ARM_F_Z, c = f & ARM_F_C,
			    v = f & ARM_F_V;
			const bool t[15] = { z, !z, c, !c, n, !n, v, !v,
			    c && !z, !c || z, n == v, n != v, !z && n == v,
			    z || n != v, true };

			if (unit_n_failed != failed)
				return;
			/*  (b without a condition has a longer offset.)  */
			if (cond < 0xe && i >= 7)
				continue;
			put(CODE, cond < 0xe ? 0xd000 | cond << 8 |
			    ((offsets[i] >> 1) & 0xff) : 0xe000 |
			    ((offsets[i] >> 1) & 0x7ff), 2);
			cpu->cd.arm.cpsr = USER_CPSR;
			cpu->cd.arm.flags = f;
			cpu->pc = code | 1;
			run();
			check_thumb(t[cond] ? code + 4 + offsets[i] : code + 2);
			CHECK_EQ(cpu->cd.arm.flags, f);
			if (unit_n_failed != failed)
				printf("    ^ condition %i, offset %i, flags "
				    "0x%x\n", cond, (int) offsets[i], f);
		}
}


/*
 *  bx: the lowest bit of the register selects Thumb or ARM state. pc is read as
 *  the address of the instruction + 4, so bx pc continues in ARM state at the
 *  next word, if it is word-aligned. blx also sets LR, after the register was
 *  read; it can't be used with pc. (ARM DDI 0100I, A7.1.18 and A7.1.19)
 */
static void test_bx(int blx)
{
	uint32_t *r = cpu->cd.arm.r;
	int rm, t;

	for (rm = 0; rm <= ARM_PC; rm++)
		for (t = 0; t < 2; t++) {
			const uint32_t code = CODE + 2;
			uint32_t target = rm == ARM_PC ? code + 4 : CODE2 + 2;
			uint32_t lr;
			int failed = unit_n_failed;

			if (rm == ARM_PC && (t || blx))
				continue;
			setup();
			put(code, 0x4700 | blx << 7 | rm << 3, 2);
			put(target, 0xe3a06001, 4);	/*  mov r6,#1  */
			put(target + 4, B_SELF, 4);
			cpu->cd.arm.cpsr = USER_CPSR;
			r[6] = 0x42;
			r[ARM_PC] = 0x1234;	/*  not the program counter  */
			if (rm != ARM_PC)
				r[rm] = target | t;
			lr = blx ? (code + 2) | 1 : r[ARM_LR];
			run_thumb(code);
			CHECK_EQ(r[ARM_LR], lr);
			if (t)
				check_thumb(target);
			else {
				CHECK(!fatal_error_dropped);
				CHECK_EQ(cpu->pc, target);
				CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T |
				    ARM_FLAG_MODE), ARM_MODE_USR32);
				run();
				CHECK_EQ(r[6], 1);
			}
			if (unit_n_failed != failed)
				printf("    ^ %s r%i to %s state\n",
				    blx ? "blx" : "bx", rm,
				    t ? "Thumb" : "ARM");
		}
}


/*  bl and blx, both halves:  */
static void test_bl(uint32_t addr, int32_t offset, int blx)
{
	uint32_t *r = cpu->cd.arm.r, target = addr + 4 + offset;
	int failed = unit_n_failed;

	/*  A target in ARM state is word-aligned.  */
	if (blx)
		target &= ~3;

	setup();
	put(addr, 0xf000 | ((offset >> 12) & 0x7ff), 2);
	put(addr + 2, (blx ? 0xe800 : 0xf800) | ((offset >> 1) & 0x7ff), 2);
	run_thumb(addr);
	check_thumb(addr + 2);
	CHECK_EQ(r[ARM_LR], addr + 4 + (offset & ~0xfff));
	run();
	CHECK_EQ(r[ARM_LR], (addr + 4) | 1);
	if (blx) {
		CHECK(!fatal_error_dropped);
		CHECK_EQ(cpu->pc, target);
		CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE),
		    ARM_MODE_USR32);
	} else
		check_thumb(target);
	if (unit_n_failed != failed)
		printf("    ^ %s at 0x%x, offset 0x%x\n", blx ? "blx" : "bl",
		    (int) addr, (int) offset);
}


/*
 *  The first half of bl puts a part of the target address into LR, so other code
 *  can run before the second half, if that isn't mapped (ARM DDI 0100I, A7.1.17).
 */
static void test_bl_abort(int blx)
{
	const uint32_t page = 0x21000, addr = page - 2, other = 0x22000;
	uint32_t *r = cpu->cd.arm.r;
	int failed = unit_n_failed;

	setup();
	put(addr, 0xf001, 2);			/*  + 0x1000  */
	put(page, blx ? 0xe802 : 0xf802, 2);	/*  + 4  */
	put(other, 0xf7ff, 2);			/*  - 0x1000  */
	put(other + 2, 0xf800, 2);
	map(page, page, 0);
	run_thumb(addr);
	run();
	check_exception(0xc, ARM_MODE_ABT32, cpu->cd.arm.spsr_abt, page + 4);

	/*  Other code, in the mode of the exception handler:  */
	cpu->cd.arm.cpsr |= ARM_FLAG_T;
	cpu->pc = other | 1;
	run();
	run();
	CHECK_EQ(cpu->pc, (other + 4 - 0x1000) | 1);
	CHECK_EQ(r[ARM_LR], (other + 4) | 1);

	map(page, page, MAPPED);
	handler(0xc, RETRY_PREFETCH);
	cpu->cd.arm.cpsr &= ~ARM_FLAG_T;
	r[ARM_LR] = page + 4;
	cpu->pc = 0xc;
	run();
	check_thumb(page);
	run();
	CHECK_EQ(cpu->pc, blx ? (addr + 4 + 0x1004) & ~3 :
	    (addr + 4 + 0x1004) | 1);
	CHECK_EQ(r[ARM_LR], (page + 2) | 1);
	if (unit_n_failed != failed)
		printf("    ^ %s with an abort between the halves\n",
		    blx ? "blx" : "bl");
}


static void test_branch_and_link(void)
{
	static const int32_t offsets[] = { 0, 4, 0x7fc, 0x800, 0xffc, 0x1000,
	    0x4004, -4, -0x1000, -0x1004, -0x8800 };
	size_t i;

	for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
		test_bl(CODE - 2, offsets[i], 0);
		test_bl(CODE - 2, offsets[i] + 2, 0);
		test_bl(CODE, offsets[i], 0);
		test_bl(CODE, offsets[i] + 2, 0);
		/*  Bit 1 of the offset must be clear for blx. (Usage in A7.1.17:
		    it is that of the address, which isn't encoded.)  */
		test_bl(CODE - 2, offsets[i], 1);
		test_bl(CODE, offsets[i], 1);
	}
	test_bl_abort(0);
	test_bl_abort(1);
}


/*
 *  ARM ldm with pc: in ARMv5, the lowest bit of the address selects Thumb or ARM
 *  state. Before that, the two lowest bits are ignored. (ARM DDI 0100I, A4.1.20;
 *  with bit 1 set, ARM state is UNPREDICTABLE in ARMv5.) One more instruction
 *  is executed there.
 */
static void test_arm_ldm(uint32_t iw, uint32_t id, bool v5)
{
	uint32_t *r = cpu->cd.arm.r, old_id = cpu->cd.arm.cpu_type.cpu_id;
	const int rn = (iw >> 16) & 15;
	int low, i, n = 0;

	for (i = 0; i < 16; i++)
		n += (iw >> i) & 1;

	for (low = 0; low < 4; low++) {
		bool thumb = v5 && low & 1;
		uint32_t target = (CODE2 & ~3) | (thumb ? low & 2 : 0);
		int failed = unit_n_failed;

		setup();
		cpu->cd.arm.cpu_type.cpu_id = id;
		put(CODE2 & ~3, 0xe3a08001, 4);	/*  mov r8,#1  */
		put((CODE2 & ~3) + 4, B_SELF, 4);
		if (thumb)
			put(target, 0x46f8, 2);	/*  mov r8,pc  */
		put(CODE & ~3, iw, 4);
		for (i = 0; i < n; i++)
			put(PAGE + 0x80 - 4 * i, 0, 4);
		/*  ldmia rn!, or ldmdb rn. pc is at the highest address:  */
		put(iw & 0x00800000 ? PAGE + 4 * (n - 1) : PAGE - 4,
		    (CODE2 & ~3) | low, 4);
		cpu->cd.arm.cpsr = USER_CPSR & ~ARM_FLAG_T;
		cpu->cd.arm.flags = USER_CPSR >> 28;
		for (i = 0; i < ARM_PC; i++)
			r[i] = 0x42;
		r[rn] = PAGE;
		/*  The page must be in the translation array for the fast
		    variants:  */
		for (i = 0; i < 2; i++) {
			unsigned char buf[4];
			cpu->memory_rw(cpu, cpu->mem, PAGE - 0x1000 * i, buf,
			    4, MEM_READ, CACHE_DATA);
			CHECK(cpu->cd.arm.host_load[(PAGE >> 12) - i] != NULL);
		}
		cpu->pc = CODE & ~3;
		run();
		if (thumb) {
			CHECK_EQ(cpu->pc, target | 1);
			run();
		}
		CHECK(!fatal_error_dropped);
		CHECK_EQ(cpu->pc, thumb ? (target + 2) | 1 : target + 4);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_T, thumb ? ARM_FLAG_T : 0);
		CHECK_EQ(r[8], thumb ? target + 4 : 1);
		if (unit_n_failed != failed)
			printf("    ^ 0x%08x, ARMv%c, lowest bits %i\n", iw,
			    v5 ? '5' : '4', low);
	}
	cpu->cd.arm.cpu_type.cpu_id = old_id;
}


static void test_arm_ldms(void)
{
	static const uint32_t iw[] = {
		0xe8bd8000,		/*  ldmia sp!,{pc}  */
		0xe8bd8010,		/*  ldmia sp!,{r4,pc}  */
		0xe8bd87f0,		/*  ldmia sp!,{r4-r10,pc}  */
		0x28bd8030,		/*  ldmcsia sp!,{r4,r5,pc}  */
		0xe91ba830,		/*  ldmdb fp,{r4,r5,fp,sp,pc}  */
		0xe91baff0,		/*  ldmdb fp,{r4-sp,pc}  */
		/*  Those without a fast variant:  */
		0xe8bd8002,		/*  ldmia sp!,{r1,pc}  */
		0x28bd800a,		/*  ldmcsia sp!,{r1,r3,pc}  */
		0xe9118006		/*  ldmdb r1,{r1,r2,pc}  */
	};
	size_t i;

	for (i = 0; i < sizeof(iw) / sizeof(iw[0]); i++) {
		test_arm_ldm(iw[i], CPU_ID_SA110, false);
		test_arm_ldm(iw[i], CPU_ID_ARM920T, false);
		test_arm_ldm(iw[i], CPU_ID_80200, true);
	}
}


/*  A failed device access causes no exception, but must not stop or hang the
    emulator either.  */
static void test_bad_device(void)
{
	static const uint16_t iw[] = { 0x6826, 0x6026, 0x9e00, 0x9600, 0xbc40,
	    0xb440 };
	size_t i;

	for (i = 0; i < sizeof(iw) / sizeof(iw[0]); i++) {
		int failed = unit_n_failed;

		setup();
		map(BAD_VADDR, BAD_DEVICE, MAPPED);
		put(CODE, iw[i], 2);
		cpu->cd.arm.cpsr = USER_CPSR;
		cpu->cd.arm.r[4] = cpu->cd.arm.r[ARM_SP] = BAD_VADDR + 8;
		cpu->cd.arm.r[6] = 0x42;
		run_thumb(CODE);
		check_thumb(CODE + 2);
		CHECK_EQ(cpu->cd.arm.r[6], 0x42);
		if (unit_n_failed != failed)
			printf("    ^ bad device, instruction 0x%04x\n", iw[i]);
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
	cpu->cd.arm.cpu_type.cpu_id = CPU_ID_80200;	/*  ARMv5TE  */
	memory_device_register(m->memory, "bad", BAD_DEVICE, 0x1000,
	    dev_bad_access, NULL, DM_DEFAULT, NULL);

	/*  A fatal error stops the CPU then, instead of the program:  */
	emul_executing = true;

	test_data_aborts();
	test_multiple_abort(0xc8f3);	/*  ldmia r0!,{r0,r1,r4-r7}  */
	test_multiple_abort(0xccf3);	/*  ldmia r4!,...  */
	test_multiple_abort(0xc0f3);	/*  stmia r0!,...  */
	test_pop_pc();
	test_pc_relative();
	test_prefetch_abort();
	test_swi_irq();
	test_bad_device();
	test_b();
	test_bx(0);
	test_bx(1);
	test_branch_and_link();
	test_arm_ldms();

	return unit_result();
}
