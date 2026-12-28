/*
 *  Unit test of ARM memory faults (src/cpus/memory_arm.c): a guest which accesses
 *  a page that isn't mapped, or that it may not write to, gets a data abort or a
 *  prefetch abort, and can continue when it has fixed the reason. Guests do that
 *  all the time, so it must not stop the emulator.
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
#define	CODE2		0x21000
#define	PAGE		0x3e000		/*  the data  */
#define	NO_SECTION	0x100000	/*  not in the first level table  */

#define	DOMAIN		3
#define	MAPPED		0xff2		/*  small page, all access  */
#define	READONLY	0xaa2		/*  small page, user read only  */

#define	B_SELF		0xeafffffe	/*  b .  */
#define	RETRY		0xe25ef008	/*  subs pc,lr,#8  */
#define	RETRY_PREFETCH	0xe25ef004	/*  subs pc,lr,#4  */

#define	USER_CPSR	(0x20000000 | ARM_MODE_USR32)

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;


static void put(uint32_t addr, uint32_t word)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, word);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static uint32_t get(uint32_t addr)
{
	unsigned char buf[4];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*  Map a page to itself. The bits are 0 for a page which isn't mapped.  */
static void map(uint32_t page, uint32_t bits)
{
	put(L2TABLE + (page >> 12) * 4, bits ? page | bits : 0);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void run(uint32_t pc)
{
	cpu->pc = pc;
	cpu->running = true;
	cpu->run_instr(cpu);
}


/*  Execute the instruction at pc in user mode:  */
static void run_user(uint32_t pc)
{
	cpu->cd.arm.cpsr = USER_CPSR;
	cpu->cd.arm.flags = USER_CPSR >> 28;
	run(pc);
}


static void setup(void)
{
	int i;

	fatal_error_dropped = false;
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	for (i = 0; i < 4096; i++)
		put(L1TABLE + 4 * i, 0);
	put(L1TABLE, L2TABLE | (DOMAIN << 5) | 0x11);
	for (i = 0; i < 256; i++)
		put(L2TABLE + 4 * i, (i << 12) | MAPPED);

	cpu->cd.arm.ttb = L1TABLE;
	cpu->cd.arm.dacr = 1 << (2 * DOMAIN);
	cpu->cd.arm.control |= ARM_CONTROL_MMU;
	cpu->translate_v2p = arm_translate_v2p_mmu;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	for (i = 0; i < 0x20; i += 4)
		put(i, B_SELF);
	put(CODE + 4, B_SELF);
}


static void check_abort(uint32_t vector, uint32_t lr)
{
	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, vector);
	CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_ABT32);
	CHECK_EQ(cpu->cd.arm.spsr_abt, USER_CPSR);
	CHECK_EQ(cpu->cd.arm.r[ARM_LR], lr);
}


/*
 *  A load or store of r6 (and r7) at the address in r4. It is executed in user
 *  mode while the page is mapped with other bits, and again afterwards.
 *
 *  R14_abt is the address of the instruction + 8, and registers don't change
 *  (ARM DDI 0100I, A2.6.6; for the base register, that is the Base Restored
 *  Abort Model). The status is in table B4-1.
 */
static void test_data_abort(const char *name, uint32_t iword, uint32_t addr,
	uint32_t bits, uint32_t fsr, uint32_t loaded, uint32_t stored)
{
	uint32_t *r = cpu->cd.arm.r;
	int failed = unit_n_failed;

	setup();
	put(CODE, iword);
	put(PAGE, 0x11223344);
	put(PAGE + 4, 0x55667788);
	if (addr == PAGE)
		map(PAGE, bits);

	r[4] = addr;
	r[6] = 0x89abcdef;
	r[7] = 0x42;
	cpu->cd.arm.fsr = cpu->cd.arm.far_reg = 0x42;
	run_user(CODE);
	check_abort(0x10, CODE + 8);
	CHECK_EQ(cpu->cd.arm.far_reg, addr);
	CHECK_EQ(cpu->cd.arm.fsr, fsr);
	CHECK_EQ(r[4], addr);
	CHECK_EQ(r[6], 0x89abcdef);
	CHECK_EQ(r[7], 0x42);
	CHECK_EQ(get(PAGE), 0x11223344);
	CHECK_EQ(get(PAGE + 4), 0x55667788);

	if (addr == PAGE) {
		map(PAGE, MAPPED);
		put(0x10, RETRY);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		run(0x10);
		CHECK(!fatal_error_dropped);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_USR32);
		CHECK_EQ(r[6], loaded);
		CHECK_EQ(get(PAGE), stored);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s, page 0x%x\n", name, (int) addr);
}


static void test_data_aborts(void)
{
	const uint32_t old = 0x11223344, reg = 0x89abcdef;
	const uint32_t trans = (DOMAIN << 4) | FAULT_TRANS_P;
	const uint32_t perm = (DOMAIN << 4) | FAULT_PERM_P;

	test_data_abort("ldr r6,[r4]", 0xe5946000, PAGE, 0, trans, old, old);
	test_data_abort("ldr r6,[r4],#4", 0xe4946004, PAGE, 0, trans, old, old);
	test_data_abort("ldrb r6,[r4]", 0xe5d46000, PAGE, 0, trans, 0x44, old);
	test_data_abort("ldrd r6,[r4]", 0xe1c460d0, PAGE, 0, trans, old, old);
	test_data_abort("ldmia r4!,{r6,r7}", 0xe8b400c0, PAGE, 0, trans, old,
	    old);
	test_data_abort("str r6,[r4]", 0xe5846000, PAGE, 0, trans, reg, reg);
	test_data_abort("stmia r4!,{r6,r7}", 0xe8a400c0, PAGE, 0, trans, reg,
	    reg);
	test_data_abort("swp r6,r6,[r4]", 0xe1046096, PAGE, 0, trans, old, reg);
	test_data_abort("swpb r6,r6,[r4]", 0xe1446096, PAGE, 0, trans, 0x44,
	    0x112233ef);

	test_data_abort("str r6,[r4]", 0xe5846000, PAGE, READONLY, perm, reg,
	    reg);
	/*  The load works, but the store doesn't. The loaded value isn't
	    written to the register then (ARM DDI 0100I, page A4-213).  */
	test_data_abort("swp r6,r6,[r4]", 0xe1046096, PAGE, READONLY, perm,
	    old, reg);
	test_data_abort("swpb r6,r6,[r4]", 0xe1446096, PAGE, READONLY, perm,
	    0x44, 0x112233ef);

	test_data_abort("ldr r6,[r4]", 0xe5946000, NO_SECTION, 0, FAULT_TRANS_S,
	    0, 0);
}


/*  R14_abt is the address of the instruction + 4 (ARM DDI 0100I, A2.6.5).  */
static void test_prefetch_aborts(void)
{
	uint32_t *r = cpu->cd.arm.r;
	int failed = unit_n_failed;

	/*  A branch to a page which isn't mapped:  */
	setup();
	map(CODE2, 0);
	put(CODE, 0xea0003fe);			/*  b CODE2  */
	put(CODE2, 0xe3a06001);			/*  mov r6,#1  */
	put(CODE2 + 4, B_SELF);
	r[6] = 0x42;
	run_user(CODE);
	check_abort(0xc, CODE2 + 4);
	CHECK_EQ(r[6], 0x42);

	map(CODE2, MAPPED);
	put(0xc, RETRY_PREFETCH);
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	run(0xc);
	CHECK(!fatal_error_dropped);
	CHECK_EQ(cpu->pc, CODE2 + 4);
	CHECK_EQ(r[6], 1);
	if (unit_n_failed != failed)
		printf("    ^ branch to an unmapped page\n");

	/*  Code which unmaps its own page, and continues at an instruction
	    there which hasn't been translated yet:  */
	failed = unit_n_failed;
	setup();
	put(CODE2, 0xe5845000);			/*  str r5,[r4]  */
	put(CODE2 + 4, 0xee086f17);		/*  mcr p15,0,r6,c8,c7,0  */
	put(CODE2 + 8, 0xea0001fc);		/*  b CODE2 + 0x800  */
	put(CODE2 + 0x800, 0xe3a06001);		/*  mov r6,#1  */
	r[4] = L2TABLE + (CODE2 >> 12) * 4;
	r[5] = 0;
	r[6] = 0x42;
	run_user(CODE2);
	check_abort(0xc, CODE2 + 0x804);
	CHECK_EQ(r[6], 0x42);
	if (unit_n_failed != failed)
		printf("    ^ code which unmaps its own page\n");
}


/*
 *  In ARMv7, an unaligned word may be on two pages, and either may be missing
 *  (ARM DDI 0406C.d, A3.2.3).
 */
static void test_unaligned(void)
{
	uint32_t id = cpu->cd.arm.cpu_type.cpu_id, *r = cpu->cd.arm.r;
	int i;

	cpu->cd.arm.cpu_type.cpu_id = CPU_ID_CORTEXA5R0;
	for (i = 0; i < 2; i++) {
		uint32_t page = PAGE - i * 0x1000;

		setup();
		put(CODE, 0xe4946004);			/*  ldr r6,[r4],#4  */
		put(PAGE - 4, 0x11223344);
		put(PAGE, 0x55667788);
		map(page, 0);
		r[4] = PAGE - 2;
		r[6] = 0x42;
		run_user(CODE);
		check_abort(0x10, CODE + 8);
		CHECK_EQ(cpu->cd.arm.far_reg, i ? PAGE - 2 : PAGE);
		CHECK_EQ(r[4], PAGE - 2);
		CHECK_EQ(r[6], 0x42);

		map(page, MAPPED);
		put(0x10, RETRY);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		run(0x10);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(r[4], PAGE + 2);
		CHECK_EQ(r[6], 0x77881122);
	}
	cpu->cd.arm.cpu_type.cpu_id = id;
}


/*  A guest can't handle a fault if its handler isn't mapped. That is reported,
    and stops the CPU.  */
static void test_no_handler(void)
{
	setup();
	put(CODE, 0xe5946000);			/*  ldr r6,[r4]  */
	map(PAGE, 0);
	map(0, 0);
	cpu->cd.arm.r[4] = PAGE;
	run_user(CODE);
	CHECK(fatal_error_dropped);
	CHECK(!cpu->running);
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

	test_data_aborts();
	test_prefetch_aborts();
	test_unaligned();
	test_no_handler();

	return unit_result();
}
