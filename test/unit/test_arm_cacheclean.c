/*
 *  Unit test of the two loops which NetBSD/arm uses to clean the cache, and which
 *  are combined into one instruction (netbsd_cacheclean and netbsd_cacheclean2 in
 *  src/cpus/cpu_arm_instr.c): registers, flags and memory faults must be the
 *  same as with the separate instructions.
 *
 *  Each loop is executed twice, because it is combined when the instruction
 *  after it (or the last one of it) is translated, which may be too late for the
 *  first time.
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
#define	DATA		0x40000

#define	MAPPED		0xff2		/*  small page, all access  */
#define	B_SELF		0xeafffffe	/*  b .  */

#define	N_ELEM(x)	(sizeof(x) / sizeof((x)[0]))

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

void arm_pc_to_pointers(struct cpu *);
void arm_instr_netbsd_cacheclean(struct cpu *, struct arm_instr_call *);
void arm_instr_netbsd_cacheclean2(struct cpu *, struct arm_instr_call *);

static struct cpu *cpu;

static const uint32_t loop1[] = {
	0xe4902020,		/*  ldr r2,[r0],#32  */
	0xe2511020,		/*  subs r1,r1,#32  */
	0x1afffffc,		/*  bne  */
	0xee070f9a,		/*  mcr 15,0,r0,cr7,cr10,4  */
	B_SELF
};
static const uint32_t loop2[] = {
	0xee070f3a,		/*  mcr 15,0,r0,cr7,cr10,1  */
	0xee070f36,		/*  mcr 15,0,r0,cr7,cr6,1  */
	0xe2800020,		/*  add r0,r0,#32  */
	0xe2511020,		/*  subs r1,r1,#32  */
	0x8afffffa,		/*  bhi  */
	B_SELF
};


static void put(uint32_t addr, uint32_t word)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, word);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  Each word of the data is different:  */
static uint32_t word(uint32_t addr)
{
	return addr * 0x10203 + 0x89000000;
}


/*  Map a page to itself, or not at all:  */
static void map(uint32_t page, uint32_t bits)
{
	put(L2TABLE + (page >> 12) * 4, bits ? page | bits : 0);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void setup(const uint32_t *code, int n)
{
	int i;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	for (i = 0; i < 4096; i++)
		put(L1TABLE + 4 * i, 0);
	put(L1TABLE, L2TABLE | 0x11);
	for (i = 0; i < 256; i++)
		put(L2TABLE + 4 * i, (i << 12) | MAPPED);
	for (i = 0; i < 0x8000; i += 4)
		put(DATA + i, word(DATA + i));
	for (i = 0; i < 0x20; i += 4)
		put(i, B_SELF);
	for (i = 0; i < n; i++)
		put(CODE + 4 * i, code[i]);

	cpu->cd.arm.ttb = L1TABLE;
	cpu->cd.arm.dacr = 1;
	cpu->cd.arm.control |= ARM_CONTROL_MMU;
	cpu->translate_v2p = arm_translate_v2p_mmu;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  Execute some thousand instructions, starting with the loop:  */
static void run(uint32_t r0, uint32_t r1)
{
	int i;

	for (i = 0; i < ARM_PC; i++)
		cpu->cd.arm.r[i] = 0x42000000 + i;
	cpu->cd.arm.r[0] = r0;
	cpu->cd.arm.r[1] = r1;
	cpu->cd.arm.cpsr = ARM_FLAG_I | ARM_FLAG_F | ARM_MODE_SVC32;
	cpu->cd.arm.flags = ARM_F_N | ARM_F_V;
	cpu->pc = CODE;
	cpu->running = true;
	fatal_error_dropped = false;
	cpu->run_instr(cpu);
	CHECK(!fatal_error_dropped);
}


/*  The combination must be there (after the first time), or this file would test
    nothing:  */
static void check_combined(void (*f)(struct cpu *, struct arm_instr_call *))
{
	cpu->pc = CODE;
	arm_pc_to_pointers(cpu);
	CHECK(cpu->cd.arm.next_ic->f == f);
}


static void check_regs(uint32_t r0, uint32_t r1, uint32_t r2, uint32_t flags)
{
	int i;

	CHECK_EQ(cpu->cd.arm.r[0], r0);
	CHECK_EQ(cpu->cd.arm.r[1], r1);
	CHECK_EQ(cpu->cd.arm.r[2], r2);
	for (i = 3; i < ARM_PC; i++)
		CHECK_EQ(cpu->cd.arm.r[i], 0x42000000 + i);
	CHECK_EQ(cpu->cd.arm.flags, flags);
}


static void failed_in(int failed, const char *name, uint32_t r0, uint32_t r1,
	int pass)
{
	if (unit_n_failed != failed)
		printf("    ^ %s, r0 = 0x%x, r1 = 0x%x, %s endian, %s time\n",
		    name, (int) r0, (int) r1, cpu->byte_order ==
		    EMUL_BIG_ENDIAN ? "big" : "little",
		    pass == 0 ? "first" : "second");
}


static void test_loop1(void)
{
	static const uint32_t start[] = { DATA, DATA + 0x20, DATA + 0xff0,
	    DATA + 0xfe2, DATA + 0x7c };
	static const uint32_t len[] = { 0x20, 0x40, 0x1000, 0x1020, 0x4000 };
	/*  r1 never gets 0 with these:  */
	static const uint32_t endless[] = { 0, 0x50, 0x1008 };
	uint32_t *r = cpu->cd.arm.r;
	size_t i, j;
	int pass, failed;

	setup(loop1, N_ELEM(loop1));
	for (i = 0; i < N_ELEM(start); i++) {
		for (j = 0; j < N_ELEM(len); j++)
			for (pass = 0; pass < 2; pass++) {
				uint32_t a = start[i] + len[j] - 32;
				uint32_t x = word(a & ~3);

				/*  An unaligned word is rotated.  */
				if (a & 3)
					x = x >> (8 * (a & 3)) |
					    x << (32 - 8 * (a & 3));
				failed = unit_n_failed;
				run(start[i], len[j]);
				CHECK_EQ(cpu->pc, CODE + 16);
				check_regs(start[i] + len[j], 0, x,
				    ARM_F_Z | ARM_F_C);
				failed_in(failed, "ldr loop", start[i], len[j],
				    pass);
			}

		for (j = 0; j < N_ELEM(endless); j++) {
			uint32_t sum = start[i] + endless[j], diff;

			failed = unit_n_failed;
			run(start[i], endless[j]);
			CHECK(cpu->pc < CODE + 12);
			CHECK(r[0] - start[i] > 0x1100);
			/*  r0 is ahead between the ldr and the subs.  */
			diff = r[0] + r[1] - sum;
			CHECK_EQ(diff, cpu->pc == CODE + 4 ? 32 : 0);
			failed_in(failed, "endless ldr loop", start[i],
			    endless[j], 1);
		}
	}
	check_combined(arm_instr_netbsd_cacheclean);
}


/*  The third page isn't mapped:  */
static void test_loop1_abort(void)
{
	const uint32_t start = DATA + 0x20, bad = DATA + 0x2000;
	int pass;

	setup(loop1, N_ELEM(loop1));
	run(start, 0x20);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		map(bad, 0);
		cpu->cd.arm.far_reg = 0x42;
		run(start, 0x4000);
		CHECK_EQ(cpu->pc, 0x10);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_ABT32);
		CHECK_EQ(cpu->cd.arm.r[ARM_LR], CODE + 8);
		CHECK_EQ(cpu->cd.arm.far_reg, bad);
		CHECK_EQ(cpu->cd.arm.r[0], bad);
		CHECK_EQ(cpu->cd.arm.r[1], start + 0x4000 - bad);
		CHECK_EQ(cpu->cd.arm.r[2], word(bad - 32));
		failed_in(failed, "ldr loop with an abort", start, 0x4000,
		    pass);
	}
}


static void test_loop2(void)
{
	static const uint32_t len[] = { 0, 1, 31, 32, 33, 63, 64, 65, 0xff0,
	    0x1000, 0x3fff, 0x4000, 0x4001 };
	size_t j;
	int pass;

	setup(loop2, N_ELEM(loop2));
	for (j = 0; j < N_ELEM(len); j++)
		for (pass = 0; pass < 2; pass++) {
			int failed = unit_n_failed;
			uint32_t r0 = DATA + 0x10, r1 = len[j], old;

			/*  bhi: while r1 was higher than 32 (unsigned)  */
			do {
				r0 += 32;
				old = r1;
				r1 -= 32;
			} while (old > 32);

			run(DATA + 0x10, len[j]);
			CHECK_EQ(cpu->pc, CODE + 20);
			check_regs(r0, r1, 0x42000002, (r1 >> 31 ? ARM_F_N : 0)
			    | (r1 == 0 ? ARM_F_Z : 0) |
			    (old >= 32 ? ARM_F_C : 0));
			failed_in(failed, "mcr loop", DATA + 0x10, len[j],
			    pass);
		}
	check_combined(arm_instr_netbsd_cacheclean2);
}


/*  The same instructions with other registers:  */
static void test_other_registers(void)
{
	uint32_t code[6];
	int pass, failed;

	memcpy(code, loop1, sizeof(loop1));
	code[0] = 0xe4913004;			/*  ldr r3,[r1],#4  */
	code[1] = 0xe2500020;			/*  subs r0,r0,#32  */
	setup(code, N_ELEM(loop1));
	for (pass = 0; pass < 2; pass++) {
		failed = unit_n_failed;
		run(0x100, DATA);
		CHECK_EQ(cpu->pc, CODE + 16);
		CHECK_EQ(cpu->cd.arm.r[0], 0);
		CHECK_EQ(cpu->cd.arm.r[1], DATA + 0x20);
		CHECK_EQ(cpu->cd.arm.r[2], 0x42000002);
		CHECK_EQ(cpu->cd.arm.r[3], word(DATA + 0x1c));
		failed_in(failed, "ldr r3,[r1],#4", 0x100, DATA, pass);
	}

	memcpy(code, loop2, sizeof(loop2));
	code[2] = 0xe2833020;			/*  add r3,r3,#32  */
	code[3] = 0xe2522020;			/*  subs r2,r2,#32  */
	setup(code, N_ELEM(loop2));
	for (pass = 0; pass < 2; pass++) {
		failed = unit_n_failed;
		/*  r2 is 0x42000002, so this doesn't end soon.  */
		run(DATA, 0x100);
		CHECK_EQ(cpu->cd.arm.r[0], DATA);
		CHECK_EQ(cpu->cd.arm.r[1], 0x100);
		CHECK(cpu->cd.arm.r[2] < 0x42000002 - 0x1000);
		CHECK(cpu->cd.arm.r[3] > 0x42000003 + 0x1000);
		failed_in(failed, "add r3,r3,#32", DATA, 0x100, pass);
	}
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	static const int orders[] = { EMUL_LITTLE_ENDIAN, EMUL_BIG_ENDIAN };
	char *files[1] = { prog };
	struct emul *emul;
	struct machine *m;
	int i;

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
	cpu->cd.arm.cpu_type.cpu_id = CPU_ID_SA110;
	emul_executing = true;

	for (i = 0; i < 2; i++) {
		cpu->byte_order = orders[i];
		test_loop1();
		test_loop1_abort();
		test_loop2();
		test_other_registers();
	}

	return unit_result();
}
