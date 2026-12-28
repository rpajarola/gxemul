/*
 *  Unit test of ARM instructions whose emulation shifts a bit into, or past,
 *  the sign bit of an int if it isn't careful (src/cpus/cpu_arm*.c). That is
 *  undefined, which the sanitizer build reports. Most of the results are right
 *  anyway; those of bit fields which are 32 bits wide weren't.
 *
 *  Loads are done with the most significant bit of each byte set and clear,
 *  and user mode loads and stores (T bit) on the last one of 32 pages, whose
 *  bit in is_userpage is the most significant one.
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

#include "unit.h"

#define	CODE		0x20000
#define	PAGE30		0x3e000
#define	PAGE31		0x3f000

#define	B_SELF		0xeafffffe	/*  b .  */

/*  The registers in the instructions below:  */
#define	RN		4	/*  the address  */
#define	RD		5	/*  the result, and the next ones  */
#define	RM		6

extern struct settings *global_settings;

static struct cpu *cpu;

static const uint32_t words[] = {
	0x89abcdef, 0xefcdab89, 0x80000000, 0x00000080, 0x7fffffff, 0xffffff7f,
	0xffffffff, 0x01234567
};

#define	N_WORDS		(sizeof(words) / sizeof(words[0]))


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


/*  Forget all translations of code, and of addresses. The first access to a
    page is a slow one then, and makes it available for fast ones.  */
static void forget(void)
{
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void run(void)
{
	cpu->pc = CODE;
	cpu->run_instr(cpu);
}


/*  Run one instruction.  */
static void run_one(uint32_t iword)
{
	forget();
	put(CODE, iword);
	put(CODE + 4, B_SELF);
	run();
}


static void test_loads(uint32_t w)
{
	uint32_t *r = cpu->cd.arm.r;
	unsigned char ib[4];
	int i, failed = unit_n_failed;

	put(PAGE31, w);
	put(PAGE31 + 4, ~w);
	r[RN] = PAGE31;

	/*  ldr r5,[r4]; ldr r6,[r4]  */
	forget();
	put(CODE, 0xe5945000);
	put(CODE + 4, 0xe5946000);
	put(CODE + 8, B_SELF);
	r[5] = r[6] = 0x42;
	run();
	CHECK_EQ(r[5], w);
	CHECK_EQ(r[6], w);

	/*  ldr r5,[pc]  */
	forget();
	put(CODE, 0xe59f5000);
	put(CODE + 4, B_SELF);
	put(CODE + 8, w);
	r[5] = 0x42;
	run();
	CHECK_EQ(r[5], w);

	/*  ldmia r4,{r5,r6}  */
	r[5] = r[6] = 0x42;
	run_one(0xe8940060);
	CHECK_EQ(r[5], w);
	CHECK_EQ(r[6], ~w);

	/*  ldrex r5,[r4]  */
	r[5] = 0x42;
	run_one(0xe1945f9f);
	CHECK_EQ(r[5], w);

	/*  ldrd r6,[r4]  */
	r[6] = r[7] = 0x42;
	run_one(0xe1c460d0);
	CHECK_EQ(r[6], w);
	CHECK_EQ(r[7], ~w);

	/*  swp r5,r6,[r4]  */
	r[5] = 0x42;
	r[6] = ~w;
	run_one(0xe1045096);
	CHECK_EQ(r[5], w);
	CHECK_EQ(get(PAGE31), ~w);
	put(PAGE31, w);

	/*  The disassembler, also of an instruction which it gets the loaded
	    word for:  */
	memory_writemax64(cpu, ib, 4, 0xe5945000);
	cpu_disassemble_instr(cpu->machine, cpu, ib, 1, CODE);

	/*  THUMB: ldr r5,[pc]; ldr r6,[sp]  */
	for (i = 0; i < 4; i += 2) {
		unsigned char h[2];

		memory_writemax64(cpu, h, 2, i == 0 ? 0x4d00 : 0x9e00);
		cpu->memory_rw(cpu, cpu->mem, CODE + i, h, 2, MEM_WRITE,
		    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	}
	put(CODE + 4, w);
	r[5] = r[6] = 0x42;
	r[ARM_SP] = PAGE31;
	cpu->cd.arm.cpsr |= ARM_FLAG_T;
	cpu->pc = CODE | 1;
	CHECK(arm_cpu_interpret_thumb_SLOW(cpu));
	CHECK(arm_cpu_interpret_thumb_SLOW(cpu));
	cpu->cd.arm.cpsr &= ~ARM_FLAG_T;
	CHECK_EQ(r[5], w);
	CHECK_EQ(r[6], w);

	if (unit_n_failed != failed)
		printf("    ^ loads of 0x%08x, %s endian\n", (int) w,
		    cpu->byte_order == EMUL_BIG_ENDIAN ? "big" : "little");
}


/*
 *  Loads and stores with the T bit look up the page in is_userpage. The first
 *  one sets the bit there.
 */
static void test_user_loadstore(uint32_t page)
{
	uint32_t *r = cpu->cd.arm.r;
	int i, failed = unit_n_failed;

	/*  ldrt r5,[r4],#4; ldrt r6,[r4],#4; strt r5,[r4],#4;
	    strt r6,[r4],#4  */
	for (i = 0; i < 4; i++)
		put(page + 4 * i, words[i]);
	forget();
	put(CODE, 0xe4b45004);
	put(CODE + 4, 0xe4b46004);
	put(CODE + 8, 0xe4a45004);
	put(CODE + 12, 0xe4a46004);
	put(CODE + 16, B_SELF);
	r[RN] = page;
	run();
	CHECK_EQ(r[RN], page + 16);
	for (i = 0; i < 4; i++)
		CHECK_EQ(get(page + 4 * i), words[i & 1]);
	CHECK_EQ(cpu->cd.arm.is_userpage[page >> 17],
	    (uint32_t) 1 << ((page >> 12) & 31));

	if (unit_n_failed != failed)
		printf("    ^ ldrt and strt, page 0x%x\n", (int) page);
}


/*
 *  Sequences of six loads or stores in NetBSD's copyin and copyout. They are
 *  combined into one when the last one is translated, so that is only used the
 *  second time.
 */
static void test_combinations(uint32_t page)
{
	static const uint32_t copyin[] = { 0xe4b0a004, 0xe4b0b004, 0xe4b06004,
	    0xe4b07004, 0xe4b08004, 0xe4b09004, B_SELF };
	static const uint32_t copyout[] = { 0xe4a18004, 0xe4a19004, 0xe4a1a004,
	    0xe4a1b004, 0xe4a16004, 0xe4a17004, B_SELF };
	static const int in_regs[] = { 10, 11, 6, 7, 8, 9 };
	static const int out_regs[] = { 8, 9, 10, 11, 6, 7 };
	uint32_t *r = cpu->cd.arm.r;
	int i, j, failed = unit_n_failed;

	for (i = 0; i < 6; i++)
		put(page + 4 * i, words[i]);
	forget();
	for (i = 0; i < 7; i++)
		put(CODE + 4 * i, copyin[i]);
	for (j = 0; j < 2; j++) {
		for (i = 0; i < 6; i++)
			r[in_regs[i]] = 0x42;
		r[0] = page;
		run();
		CHECK_EQ(r[0], page + 24);
		for (i = 0; i < 6; i++)
			CHECK_EQ(r[in_regs[i]], words[i]);
	}

	forget();
	for (i = 0; i < 7; i++)
		put(CODE + 4 * i, copyout[i]);
	for (j = 0; j < 2; j++) {
		for (i = 0; i < 6; i++) {
			put(page + 4 * i, 0x42);
			r[out_regs[i]] = words[i] + j;
		}
		r[1] = page;
		run();
		CHECK_EQ(r[1], page + 24);
		for (i = 0; i < 6; i++)
			CHECK_EQ(get(page + 4 * i), words[i] + j);
	}

	if (unit_n_failed != failed)
		printf("    ^ copyin and copyout, page 0x%x\n", (int) page);
}


/*  Bit fields of all positions and widths:  */
static void test_bitfields(uint32_t x)
{
	uint32_t *r = cpu->cd.arm.r, old = 0x5a5aa5a5;
	int lsb, width;

	for (lsb = 0; lsb < 32; lsb++)
		for (width = 1; lsb + width <= 32; width++) {
			uint32_t mask = (uint32_t) (((uint64_t) 1 << width) - 1);
			uint32_t field = (x >> lsb) & mask;
			uint32_t regs = (RD << 12) | (lsb << 7) | RM;
			int failed = unit_n_failed;

			r[RM] = x;

			/*  ubfx r5,r6,#lsb,#width  */
			r[RD] = old;
			run_one(0xe7e00050 | ((width - 1) << 16) | regs);
			CHECK_EQ(r[RD], field);

			/*  sbfx r5,r6,#lsb,#width  */
			r[RD] = old;
			run_one(0xe7a00050 | ((width - 1) << 16) | regs);
			CHECK_EQ(r[RD], (field >> (width - 1)) & 1 ?
			    field | ~mask : field);

			/*  bfi r5,r6,#lsb,#width  */
			r[RD] = old;
			run_one(0xe7c00010 | ((lsb + width - 1) << 16) | regs);
			CHECK_EQ(r[RD], (old & ~(mask << lsb)) |
			    ((x & mask) << lsb));

			/*  bfc r5,#lsb,#width  */
			r[RD] = x;
			r[ARM_PC] = 0xffffffff;
			run_one(0xe7c0001f | ((lsb + width - 1) << 16) |
			    (RD << 12) | (lsb << 7));
			CHECK_EQ(r[RD], x & ~(mask << lsb));

			if (unit_n_failed != failed)
				printf("    ^ bit field of 0x%08x, lsb %i, "
				    "width %i\n", (int) x, lsb, width);
		}

	/*  bfi r5,r6 and bfc r5 with msb = 0 and lsb = 31 are unpredictable.  */
	r[RD] = old;
	run_one(0xe7c00010 | (RD << 12) | (31 << 7) | RM);
	CHECK_EQ(r[RD], old);
	run_one(0xe7c0001f | (RD << 12) | (31 << 7));
	CHECK_EQ(r[RD], old);
}


int main(void)
{
	static char program[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	char *files[1] = { program };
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

	cpu->byte_order = EMUL_BIG_ENDIAN;
	for (i = 0; i < N_WORDS; i++)
		test_loads(words[i]);
	test_user_loadstore(PAGE30);
	test_user_loadstore(PAGE31);
	test_combinations(PAGE30);
	test_combinations(PAGE31);

	cpu->byte_order = EMUL_LITTLE_ENDIAN;
	for (i = 0; i < N_WORDS; i++)
		test_loads(words[i]);
	test_user_loadstore(PAGE30);
	test_user_loadstore(PAGE31);
	test_combinations(PAGE30);
	test_combinations(PAGE31);
	test_bitfields(0x89abcdef);
	test_bitfields(0x7edcba98);

	return unit_result();
}
