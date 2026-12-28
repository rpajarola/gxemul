/*
 *  Unit test of ARM data accesses in both byte orders (src/cpus/cpu_arm*.c).
 *
 *  Words and halfwords are in the byte order of the CPU. Instructions which
 *  access more than one word use increasing addresses for the next words, in
 *  both byte orders (ARM DDI 0100I, A2.7.2 and A2.7.3).
 *
 *  Every instruction is executed twice: the first time, the page isn't in the
 *  translation arrays, so the access is done by memory_rw(). The second time is
 *  a fast one, for the instructions which have a fast variant. Memory is checked
 *  one byte at a time.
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
#define	PAGE		0x3e000		/*  the data  */

#define	B_SELF		0xeafffffe	/*  b .  */

extern struct settings *global_settings;

static struct cpu *cpu;

static const uint32_t w[] = {
	0x89abcdef, 0x12345678, 0xfedcba98, 0x8091a2b3, 0x00ff7f81, 0xc4d5e6f7,
	0x13579bdf, 0xeca86420
};

#define	N_WORDS		((int) (sizeof(w) / sizeof(w[0])))


/*  The value of len bytes at addr, in the byte order of the CPU:  */
static uint32_t get(uint32_t addr, int len)
{
	unsigned char b[4];
	uint32_t x = 0;
	int i;

	cpu->memory_rw(cpu, cpu->mem, addr, b, len, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	for (i = 0; i < len; i++)
		x = (x << 8) | b[cpu->byte_order == EMUL_BIG_ENDIAN ?
		    i : len - 1 - i];
	return x;
}


static void put(uint32_t addr, uint32_t x, int len)
{
	unsigned char b[4];
	int i;

	for (i = 0; i < len; i++)
		b[cpu->byte_order == EMUL_BIG_ENDIAN ? len - 1 - i : i] =
		    x >> (8 * i);
	cpu->memory_rw(cpu, cpu->mem, addr, b, len, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  Fill the data with the words, or with something else:  */
static void fill(int words)
{
	int i;

	for (i = 0; i < N_WORDS; i++)
		put(PAGE + 4 * i, words ? w[i] : 0x42424242, 4);
}


/*  Write a program, and forget all translations of code and addresses:  */
static void program(const uint32_t *iwords, int n)
{
	int i;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	for (i = 0; i < n; i++)
		put(CODE + 4 * i, iwords[i], 4);
	put(CODE + 4 * n, B_SELF, 4);
}


static void run(void)
{
	cpu->pc = CODE;
	cpu->run_instr(cpu);
}


static void failed_in(int failed, const char *name, int pass)
{
	if (unit_n_failed != failed)
		printf("    ^ %s, %s endian, %s\n", name,
		    cpu->byte_order == EMUL_BIG_ENDIAN ? "big" : "little",
		    pass == 0 ? "first time" : "second time");
}


/*  An instruction which loads r6 (and r7) from the address in r4:  */
static void test_load(const char *name, uint32_t iword, uint32_t r6,
	uint32_t r7)
{
	uint32_t *r = cpu->cd.arm.r;
	int pass;

	fill(1);
	program(&iword, 1);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		r[4] = PAGE;
		r[6] = r[7] = 0x42;
		run();
		CHECK_EQ(r[6], r6);
		CHECK_EQ(r[7], r7);
		failed_in(failed, name, pass);
	}
}


/*
 *  An instruction which stores r6 (and r7) at the address in r4, which is the
 *  beginning of the data. Only len bytes should change.
 */
static void test_store(const char *name, uint32_t iword, int len)
{
	uint32_t *r = cpu->cd.arm.r;
	int pass;

	program(&iword, 1);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill(0);
		r[4] = PAGE;
		r[6] = w[0];
		r[7] = w[1];
		run();
		CHECK_EQ(r[6], w[0]);
		CHECK_EQ(r[7], w[1]);
		if (len < 4) {
			CHECK_EQ(get(PAGE, len), w[0] & ((1 << (8 * len)) - 1));
			CHECK_EQ(get(PAGE + len, 1), 0x42);
		} else {
			CHECK_EQ(get(PAGE, 4), w[0]);
			CHECK_EQ(get(PAGE + 4, 4), len == 8 ? w[1] :
			    0x42424242);
		}
		CHECK_EQ(get(PAGE + 8, 4), 0x42424242);
		failed_in(failed, name, pass);
	}
}


static void test_loads_stores(void)
{
	int big = cpu->byte_order == EMUL_BIG_ENDIAN;

	test_load("ldr r6,[r4]", 0xe5946000, w[0], 0x42);
	test_load("ldr r6,[r4],#4", 0xe4946004, w[0], 0x42);
	test_load("ldrb r6,[r4]", 0xe5d46000, big ? 0x89 : 0xef, 0x42);
	test_load("ldrh r6,[r4]", 0xe1d460b0, big ? 0x89ab : 0xcdef, 0x42);
	test_load("ldrsh r6,[r4]", 0xe1d460f0, big ? 0xffff89ab : 0xffffcdef,
	    0x42);
	test_store("str r6,[r4]", 0xe5846000, 4);
	test_store("str r6,[r4],#4", 0xe4846004, 4);
	test_store("strb r6,[r4]", 0xe5c46000, 1);
	test_store("strh r6,[r4]", 0xe1c460b0, 2);

	/*  The first register is always the word at the lower address (ARM DDI
	    0100I, A4.1.26 and A4.1.102):  */
	test_load("ldrd r6,[r4]", 0xe1c460d0, w[0], w[1]);
	test_load("ldrd r6,[r4],#8", 0xe0c460d8, w[0], w[1]);
	test_load("ldrd r6,[r4,#8]", 0xe1c460d8, w[2], w[3]);
	test_store("strd r6,[r4]", 0xe1c460f0, 8);
	test_store("strd r6,[r4],#8", 0xe0c460f8, 8);
}


/*  swp and swpb exchange r6 with memory, here through r7:  */
static void test_swaps(void)
{
	static const uint32_t swp = 0xe1047096;		/*  swp r7,r6,[r4]  */
	static const uint32_t swpb = 0xe1447096;	/*  swpb r7,r6,[r4]  */
	uint32_t *r = cpu->cd.arm.r;
	int pass;

	program(&swp, 1);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill(1);
		r[4] = PAGE;
		r[6] = w[4];
		r[7] = 0x42;
		run();
		CHECK_EQ(r[7], w[0]);
		CHECK_EQ(get(PAGE, 4), w[4]);
		CHECK_EQ(get(PAGE + 4, 4), w[1]);
		failed_in(failed, "swp", pass);
	}

	program(&swpb, 1);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill(1);
		r[4] = PAGE;
		r[6] = w[4];
		r[7] = 0x42;
		run();
		CHECK_EQ(r[7], cpu->byte_order == EMUL_BIG_ENDIAN ?
		    0x89 : 0xef);
		CHECK_EQ(get(PAGE, 1), w[4] & 0xff);
		CHECK_EQ(get(PAGE + 4, 4), w[1]);
		failed_in(failed, "swpb", pass);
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

	for (i = 0; i < 2; i++) {
		cpu->byte_order = orders[i];
		test_loads_stores();
		test_swaps();
	}

	return unit_result();
}
