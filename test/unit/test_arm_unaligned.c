/*
 *  Unit test of ARM loads and stores at addresses which aren't aligned
 *  (arm_unaligned_rw() in src/cpus/memory_arm.c, and those who call it).
 *
 *  Before ARMv6, and with the U bit clear in ARMv6, a loaded word is the aligned
 *  one, rotated right by 8 * the lowest bits of the address, and stores ignore
 *  those bits. With the U bit set, and always in ARMv7, the bytes at the address
 *  are used. The A bit causes alignment faults instead. (ARM DDI 0100I, A2.8 and
 *  table A2-10; ARM DDI 0406C.d, A3.2.1.) Base register write-back always uses
 *  the address as it is.
 *
 *  As in test_arm_endian.c, instructions are executed twice: first by using
 *  memory_rw(), and then with the page in the translation arrays.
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

#define	CODE		0x20000
#define	PAGE		0x3e000		/*  the data  */

#define	B_SELF		0xeafffffe	/*  b .  */

#define	A		CPU_CONTROL_AFLT_ENABLE
#define	U		CPU_CONTROL_UNAL_ENABLE

enum model { ROTATE, UNALIGNED, FAULT };

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;
static const char *cpu_name;


/*  The data is filled with bytes which are all different:  */
static unsigned char fill_byte(uint32_t addr)
{
	return (addr & 0xff) ^ 0xa5;
}


static unsigned char get(uint32_t addr)
{
	unsigned char b;

	cpu->memory_rw(cpu, cpu->mem, addr, &b, 1, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return b;
}


static void put(uint32_t addr, unsigned char b)
{
	cpu->memory_rw(cpu, cpu->mem, addr, &b, 1, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static int big(void)
{
	return cpu->byte_order == EMUL_BIG_ENDIAN;
}


static void fill(void)
{
	uint32_t i;

	for (i = PAGE - 0x40; i < PAGE + 0x200; i++)
		put(i, fill_byte(i));
}


/*  The word or halfword at any address, in the byte order of the CPU:  */
static uint32_t value(uint32_t addr, int len)
{
	uint32_t x = 0;
	int i;

	for (i = 0; i < len; i++)
		x = (x << 8) | fill_byte(addr + (big() ? i : len - 1 - i));
	return x;
}


static uint32_t ror(uint32_t x, int bits)
{
	return bits ? (x >> bits) | (x << (32 - bits)) : x;
}


static void program(const uint32_t *iwords, int n)
{
	int i, j;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	for (i = 0; i <= n; i++)
		for (j = 0; j < 4; j++)
			put(CODE + 4 * i + (big() ? 3 - j : j),
			    (i < n ? iwords[i] : B_SELF) >> (8 * j));
}


static void run(uint32_t pc)
{
	fatal_error_dropped = false;
	cpu->running = true;
	cpu->cd.arm.cpsr = ARM_FLAG_I | ARM_FLAG_F | ARM_MODE_SVC32 |
	    (pc & 1 ? ARM_FLAG_T : 0);
	cpu->cd.arm.far_reg = cpu->cd.arm.fsr = 0x42;
	cpu->pc = pc;
	cpu->run_instr(cpu);
	CHECK(!fatal_error_dropped);
}


/*  Check that there was an alignment fault at pc, or that there was none:  */
static void check_fault_at(uint32_t pc, int fault, uint32_t addr)
{
	if (fault) {
		CHECK_EQ(cpu->pc, 0x10);
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_ABT32);
		CHECK_EQ(cpu->cd.arm.r[ARM_LR], pc + 8);
		CHECK_EQ(cpu->cd.arm.fsr, FAULT_ALIGN_0);
		CHECK_EQ(cpu->cd.arm.far_reg, addr);
	} else {
		CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE, ARM_MODE_SVC32);
		CHECK_EQ(cpu->cd.arm.fsr, 0x42);
	}
}


static void check_fault(int fault, uint32_t addr)
{
	check_fault_at(CODE, fault, addr);
}


/*  Check the data, where len bytes at addr should be the value x:  */
static void check_stored(uint32_t addr, uint64_t x, int len)
{
	uint32_t i;

	for (i = PAGE - 8; i < PAGE + 0x20; i++) {
		int n = i - addr, b = fill_byte(i);

		if (n >= 0 && n < len)
			b = (x >> (8 * (big() ? len - 1 - n : n))) & 0xff;
		CHECK_EQ(get(i), b);
	}
}


static void failed_in(int failed, const char *name, uint32_t addr, int pass)
{
	if (unit_n_failed != failed)
		printf("    ^ %s, address 0x%x, %s, %s endian, %s\n", name,
		    (int) addr, cpu_name, big() ? "big" : "little",
		    pass == 0 ? "first time" : "second time");
}


/*
 *  A load or store of len bytes, of r6, at address r4 + ofs, which writes
 *  r4 + wb to r4.
 */
static void test_rw(const char *name, uint32_t iword, int load, int len,
	int ofs, int wb, enum model model)
{
	uint32_t *r = cpu->cd.arm.r, base, addr;
	int pass;

	program(&iword, 1);
	for (base = PAGE; base < PAGE + 4; base++)
		for (pass = 0; pass < 2; pass++) {
			int failed = unit_n_failed, fault;
			uint32_t x;

			addr = base + ofs;
			fault = (addr & (len - 1)) != 0 && model == FAULT;
			fill();
			r[4] = base;
			r[6] = 0x89abcdef;
			run(CODE);
			check_fault(fault, addr);
			CHECK_EQ(r[4], fault ? base : base + wb);

			if (model != UNALIGNED)
				addr &= ~(len - 1);
			if (load) {
				x = value(addr, len);
				if (len == 4 && model == ROTATE)
					x = ror(x, 8 * ((base + ofs) & 3));
				CHECK_EQ(r[6], fault ? 0x89abcdef : x);
				check_stored(0, 0, 0);
			} else
				check_stored(addr, 0x89abcdef &
				    (len == 2 ? 0xffff : 0xffffffff),
				    fault ? 0 : len);
			failed_in(failed, name, base + ofs, pass);
		}
}


static void test_loads_stores(enum model model)
{
	test_rw("ldr r6,[r4]", 0xe5946000, 1, 4, 0, 0, model);
	test_rw("ldr r6,[r4,#5]", 0xe5946005, 1, 4, 5, 0, model);
	test_rw("ldr r6,[r4,#5]!", 0xe5b46005, 1, 4, 5, 5, model);
	test_rw("ldr r6,[r4],#5", 0xe4946005, 1, 4, 0, 5, model);
	test_rw("ldrt r6,[r4],#5", 0xe4b46005, 1, 4, 0, 5, model);
	test_rw("ldr r6,[r4,#-5]!", 0xe5346005, 1, 4, -5, -5, model);
	test_rw("str r6,[r4]", 0xe5846000, 0, 4, 0, 0, model);
	test_rw("str r6,[r4,#5]!", 0xe5a46005, 0, 4, 5, 5, model);
	test_rw("str r6,[r4],#5", 0xe4846005, 0, 4, 0, 5, model);
	test_rw("strt r6,[r4],#5", 0xe4a46005, 0, 4, 0, 5, model);
	test_rw("ldrh r6,[r4]", 0xe1d460b0, 1, 2, 0, 0, model);
	test_rw("ldrh r6,[r4,#5]!", 0xe1f460b5, 1, 2, 5, 5, model);
	test_rw("strh r6,[r4]", 0xe1c460b0, 0, 2, 0, 0, model);
	test_rw("strh r6,[r4],#5", 0xe0c460b5, 0, 2, 0, 5, model);

	/*  The part before the page is on another page:  */
	test_rw("ldr r6,[r4,#-2]", 0xe5146002, 1, 4, -2, 0, model);
	test_rw("str r6,[r4,#-2]", 0xe5046002, 0, 4, -2, 0, model);
	test_rw("ldrh r6,[r4,#-1]", 0xe15460b1, 1, 2, -1, 0, model);
	test_rw("strh r6,[r4,#-1]", 0xe14460b1, 0, 2, -1, 0, model);
}


/*  A pc-relative load is translated as a constant, if possible:  */
static void test_pc_relative(enum model model)
{
	static const uint32_t code[] = { 0xe59f6009, B_SELF, B_SELF, B_SELF,
	    0x01234567, 0x89abcdef };			/*  ldr r6,[pc,#9]  */
	int pass, failed = unit_n_failed;

	program(code, 6);
	for (pass = 0; pass < 2; pass++) {
		cpu->cd.arm.r[6] = 0x42;
		run(CODE);
		check_fault(model == FAULT, CODE + 17);
		CHECK_EQ(cpu->cd.arm.r[6], model == FAULT ? 0x42 :
		    model == ROTATE ? 0x67012345 :
		    big() ? 0x23456789 : 0xef012345);
		failed_in(failed, "ldr r6,[pc,#9]", CODE + 17, pass);
	}
}


/*
 *  Before ARMv6, only addresses which are a multiple of 8 are allowed, but with
 *  the U bit, any multiple of 4 is.
 */
static void test_doublewords(enum model model, int unaligned_ok)
{
	static const uint32_t ldrd = 0xe0c460d8;	/*  ldrd r6,[r4],#8  */
	static const uint32_t strd = 0xe0c460f8;	/*  strd r6,[r4],#8  */
	uint32_t *r = cpu->cd.arm.r, base;
	int failed;

	for (base = PAGE - 4; base < PAGE + 8; base++) {
		int fault = base & 3 ? model != ROTATE :
		    (base & 4 && !unaligned_ok && model == FAULT);

		/*  UNPREDICTABLE:  */
		if (base & 7 && !unaligned_ok && model == ROTATE)
			continue;

		failed = unit_n_failed;
		fill();
		program(&ldrd, 1);
		r[4] = base;
		r[6] = r[7] = 0x42;
		run(CODE);
		check_fault(fault, base);
		CHECK_EQ(r[4], fault ? base : base + 8);
		CHECK_EQ(r[6], fault ? 0x42 : value(base, 4));
		CHECK_EQ(r[7], fault ? 0x42 : value(base + 4, 4));
		failed_in(failed, "ldrd r6,[r4],#8", base, 0);

		failed = unit_n_failed;
		program(&strd, 1);
		r[4] = base;
		r[6] = r[7] = 0x89898989;
		run(CODE);
		check_fault(fault, base);
		CHECK_EQ(r[4], fault ? base : base + 8);
		check_stored(base, 0x8989898989898989ULL, fault ? 0 : 8);
		failed_in(failed, "strd r6,[r4],#8", base, 0);
	}
}


/*  swp rotates, too, but otherwise it isn't possible without alignment.  */
static void test_swp(enum model model)
{
	static const uint32_t swp = 0xe1047096;		/*  swp r7,r6,[r4]  */
	uint32_t *r = cpu->cd.arm.r, addr;
	int pass;

	program(&swp, 1);
	for (addr = PAGE; addr < PAGE + 4; addr++)
		for (pass = 0; pass < 2; pass++) {
			int failed = unit_n_failed;
			int fault = addr & 3 && model != ROTATE;

			fill();
			r[4] = addr;
			r[6] = 0x89abcdef;
			r[7] = 0x42;
			run(CODE);
			check_fault(fault, addr);
			CHECK_EQ(r[7], fault ? 0x42 :
			    ror(value(PAGE, 4), 8 * (addr & 3)));
			check_stored(PAGE, 0x89abcdef, fault ? 0 : 4);
			failed_in(failed, "swp r7,r6,[r4]", addr, pass);
		}
}


/*  ldrex and strex always need an aligned address (UNPREDICTABLE without the U
    and A bits; ARM DDI 0100I, table A2-10).  */
static void test_exclusive(void)
{
	static const uint32_t iwords[] = { 0xe1946f9f, 0xe1847f96 };
	int i, failed;

	for (i = 0; i < 2; i++) {
		failed = unit_n_failed;
		fill();
		program(&iwords[i], 1);
		cpu->cd.arm.r[4] = PAGE + 2;
		run(CODE);
		check_fault(1, PAGE + 2);
		check_stored(0, 0, 0);
		failed_in(failed, i ? "strex r7,r6,[r4]" : "ldrex r6,[r4]",
		    PAGE + 2, 0);
	}
}


static void test_thumb(enum model model)
{
	static const struct {
		const char	*name;
		int		iw, load, len;
	} t[] = {
		{ "Thumb ldr r6,[r4]", 0x6826, 1, 4 },
		{ "Thumb ldr r6,[sp]", 0x9e00, 1, 4 },
		{ "Thumb str r6,[r4]", 0x6026, 0, 4 },
		{ "Thumb str r6,[sp]", 0x9600, 0, 4 },
		{ "Thumb ldrh r6,[r4]", 0x8826, 1, 2 },
		{ "Thumb strh r6,[r4]", 0x8026, 0, 2 }
	};
	uint32_t *r = cpu->cd.arm.r, base, addr, x;
	size_t i;

	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		program(NULL, 0);
		put(CODE + big(), t[i].iw);
		put(CODE + !big(), t[i].iw >> 8);
		for (base = PAGE; base < PAGE + 4; base++) {
			int failed = unit_n_failed, len = t[i].len;
			int fault = base & (len - 1) && model == FAULT;

			/*  UNPREDICTABLE:  */
			if (base & (len - 1) && model == ROTATE && t[i].load)
				continue;

			fill();
			r[4] = r[ARM_SP] = base;
			r[6] = 0x89abcdef;
			run(CODE | 1);
			check_fault(fault, base);
			addr = model == UNALIGNED ? base : base & ~(len - 1);
			x = value(addr, len);
			if (t[i].load) {
				CHECK_EQ(r[6], fault ? 0x89abcdef : x);
			} else
				check_stored(addr, len == 2 ? 0xcdef :
				    0x89abcdef, fault ? 0 : len);
			failed_in(failed, t[i].name, base, 0);
		}
	}
}


/*  ldm and stm ignore the lowest bits of the address without the U bit (ARM DDI
    0100I, A4.1.20 and A4.1.97), but write them back.  */
static void test_multiple(uint32_t ldm, uint32_t stm, int n)
{
	uint32_t *r = cpu->cd.arm.r, code[2] = { ldm, stm };
	int pass, i;

	program(code, 2);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill();
		r[0] = PAGE + 0x102;
		r[1] = PAGE + 1;
		run(CODE);
		check_fault(0, 0);
		CHECK_EQ(r[0], PAGE + 0x102 + 4u * n);
		CHECK_EQ(r[1], PAGE + 1 + 4u * n);
		for (i = 0; i < 4 * n; i++)
			CHECK_EQ(get(PAGE + 0x100 + i), fill_byte(PAGE + i));
		CHECK_EQ(get(PAGE + 0xff), fill_byte(PAGE + 0xff));
		CHECK_EQ(get(PAGE + 0x100 + i), fill_byte(PAGE + 0x100 + i));
		failed_in(failed, n == 4 ? "ldm and stm of 4 registers" :
		    "ldm and stm of 2 registers", PAGE + 1, pass);
	}
}


/*  A register in SVC mode, which may be saved, or (with user) the one of user
    mode:  */
static uint32_t *svc_reg(int i, int user)
{
	if (i >= 13 && user)
		return &cpu->cd.arm.default_r8_r14[i - 8];
	if (i >= 13 && (cpu->cd.arm.cpsr & ARM_FLAG_MODE) != ARM_MODE_SVC32)
		return &cpu->cd.arm.svc_r13_r14[i - 13];
	return &cpu->cd.arm.r[i];
}


/*
 *  One ldm or stm, or the Thumb instruction which does the same. Unaligned
 *  addresses cause an alignment fault with the A bit, and also with the U bit,
 *  so in ARMv7 always (ARM DDI 0100I, table A2-10; ARM DDI 0406C.d, table A3-1).
 *  No register and no memory changes then.
 */
static void test_multiple_fault(uint32_t iword, int thumb, enum model model)
{
	int p = iword >> 24 & 1, u = iword >> 23 & 1, user = iword >> 22 & 1;
	int w = iword >> 21 & 1, load = iword >> 20 & 1, rn = iword >> 16 & 15;
	uint32_t base, i, k, n = 0, old[15], start, code = iword | 0xe0000000;
	int pass;

	for (i = 0; i < 16; i++)
		n += iword >> i & 1;
	program(&code, 1);
	if (thumb) {
		put(CODE + big(), thumb);
		put(CODE + !big(), thumb >> 8);
	}

	for (base = PAGE + 0x80; base < PAGE + 0x84; base++)
		for (pass = 0; pass < 2; pass++) {
			int failed = unit_n_failed;
			int fault = base & 3 && model != ROTATE;

			/*  The lowest address is always that of the register
			    with the lowest number:  */
			start = u ? base + 4 * p : base - 4 * n + 4 * !p;

			fill();
			cpu->cd.arm.cpsr = ARM_MODE_SVC32;
			for (i = 0; i < 15; i++)
				old[i] = *svc_reg(i, user) = 0x01010101 * i;
			old[rn] = *svc_reg(rn, 0) = base;
			run(CODE | (thumb ? 1 : 0));

			check_fault(fault, start);
			if (!fault && w)
				old[rn] += u ? 4 * n : -4 * n;
			for (i = k = 0; i < 15; i++) {
				if (iword >> i & 1 && load && !fault)
					old[i] = value((start & ~3) + 4 * k, 4);
				if (iword >> i & 1)
					k ++;
				CHECK_EQ(*svc_reg(i, user && i != (uint32_t)
				    rn), old[i]);
			}
			for (i = PAGE; i < PAGE + 0x100; i++) {
				int b = fill_byte(i), j;

				k = (i - (start & ~3)) / 4;
				if (!load && !fault && i >= (start & ~3) &&
				    k < n) {
					for (j = 0; ; j++)
						if (iword >> j & 1 && k-- == 0)
							break;
					b = old[j] >> (8 * (big() ? 3 - (i & 3)
					    : i & 3)) & 0xff;
				}
				CHECK_EQ(get(i), b);
			}
			if (unit_n_failed != failed) {
				printf("    (instruction 0x%x)\n",
				    thumb ? thumb : (int) code);
				failed_in(failed, load ? "ldm" : "stm", base,
				    pass);
				return;
			}
		}
}


static void test_multiple_faults(enum model model)
{
	static const uint32_t iwords[] = {
		/*  These have fast variants, in cpu_arm_multi.txt:  */
		0x099c0180, 0x09315018, 0x091b6830, 0x08b15018, 0x08930003,
		0x08110003, 0x09870018, 0x092d4000, 0x092d41f0, 0x09040003,
		0x08a05018, 0x08ac000c, 0x088d1fff, 0x08040006,
		/*  These don't:  */
		0x08b70222, 0x09970222, 0x08170222, 0x09370222, 0x08a70222,
		0x09870222, 0x08070222, 0x09270222, 0x08900800,
		/*  ldmia r7,{sp,lr}^ and stmia r7,{sp,lr}^:  */
		0x08d76000, 0x08c76000
	};
	size_t i;

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++)
		test_multiple_fault(iwords[i], 0, model);

	/*  push {r1,r6,lr}, push {r3}, pop {r1,r6}, and pop {r3}:  */
	test_multiple_fault(0x092d4042, 0xb542, model);
	test_multiple_fault(0x092d0008, 0xb408, model);
	test_multiple_fault(0x08bd0042, 0xbc42, model);
	test_multiple_fault(0x08bd0008, 0xbc08, model);
}


/*  The loops of NetBSD's memcpy and memset, and the sequences of copyin and
    copyout, which are combined into one:  */
static const uint32_t copy[] = { 0xe8b15018, 0xe8a05018, 0xe8b15018,
    0xe8a05018, 0xe2522020, 0xaafffff9 };

static void program_memset(void)
{
	uint32_t set[18];
	int i;

	set[0] = 0xe2511080;				/*  subs r1,r1,#128  */
	for (i = 1; i <= 16; i++)
		set[i] = 0xa8ac000c;			/*  stmgeia ip!,{r2,r3}  */
	set[17] = 0xcaffffed;				/*  bgt  */
	program(set, 18);
}


static void test_combinations(void)
{
	static const uint32_t in[] = { 0xe4b0a004, 0xe4b0b004, 0xe4b06004,
	    0xe4b07004, 0xe4b08004, 0xe4b09004 };
	static const uint32_t out[] = { 0xe4a18004, 0xe4a19004, 0xe4a1a004,
	    0xe4a1b004, 0xe4a16004, 0xe4a17004 };
	static const int regs[] = { 10, 11, 6, 7, 8, 9 };
	uint32_t *r = cpu->cd.arm.r;
	int pass, i;

	program(copy, 6);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill();
		r[0] = PAGE + 0x102;
		r[1] = PAGE + 1;
		r[2] = 64 - 32;
		run(CODE);
		CHECK_EQ(r[0], PAGE + 0x102 + 64u);
		CHECK_EQ(r[1], PAGE + 1 + 64u);
		for (i = -4; i < 68; i++)
			CHECK_EQ(get(PAGE + 0x100 + i), fill_byte(i < 0 ||
			    i >= 64 ? PAGE + 0x100 + i : PAGE + i));
		failed_in(failed, "memcpy", PAGE + 1, pass);
	}

	program_memset();
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill();
		r[1] = 256;
		r[2] = r[3] = 0;
		r[12] = PAGE + 3;
		run(CODE);
		CHECK_EQ(r[12], PAGE + 3 + 256u);
		for (i = -4; i < 260; i++)
			CHECK_EQ(get(PAGE + i), i < 0 || i >= 256 ?
			    fill_byte(PAGE + i) : 0);
		failed_in(failed, "memset", PAGE + 3, pass);
	}

	program(in, 6);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill();
		r[0] = PAGE + 1;
		run(CODE);
		CHECK_EQ(r[0], PAGE + 25);
		for (i = 0; i < 6; i++)
			CHECK_EQ(r[regs[i]], ror(value(PAGE + 4 * i, 4), 8));
		failed_in(failed, "copyin", PAGE + 1, pass);
	}

	program(out, 6);
	for (pass = 0; pass < 2; pass++) {
		int failed = unit_n_failed;

		fill();
		for (i = 6; i < 12; i++)
			r[i] = 0x42424242;
		r[1] = PAGE + 1;
		run(CODE);
		CHECK_EQ(r[1], PAGE + 25);
		for (i = -4; i < 28; i++)
			CHECK_EQ(get(PAGE + i), i < 0 || i >= 24 ?
			    fill_byte(PAGE + i) : 0x42);
		failed_in(failed, "copyout", PAGE + 1, pass);
	}
}


/*  The loops cause the same faults as the separate instructions:  */
static void test_combination_faults(void)
{
	uint32_t *r = cpu->cd.arm.r;
	int pass, failed;

	program(copy, 6);
	for (pass = 0; pass < 4; pass++) {
		/*  The source or the destination:  */
		int src = pass & 1;

		failed = unit_n_failed;
		fill();
		r[0] = PAGE + 0x100 + 2 * !src;
		r[1] = PAGE + src;
		r[2] = 64 - 32;
		run(CODE);
		check_fault_at(CODE + 4 * !src, 1, src ? r[1] : r[0]);
		CHECK_EQ(r[0], PAGE + 0x100 + 2 * !src);
		CHECK_EQ(r[1], src ? PAGE + 1 : PAGE + 16);
		check_stored(0, 0, 0);
		failed_in(failed, "memcpy", src ? r[1] : r[0], pass > 1);
	}

	program_memset();
	for (pass = 0; pass < 2; pass++) {
		failed = unit_n_failed;
		fill();
		r[1] = 256;
		r[2] = r[3] = 0;
		r[12] = PAGE + 3;
		run(CODE);
		check_fault_at(CODE + 4, 1, PAGE + 3);
		CHECK_EQ(r[1], 128);
		CHECK_EQ(r[12], PAGE + 3);
		check_stored(0, 0, 0);
		failed_in(failed, "memset", PAGE + 3, pass);
	}
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	static const struct {
		const char	*name;
		uint32_t	id, control;
		enum model	model;
		int		unaligned_ok;
	} t[] = {
		{ "SA110", CPU_ID_SA110, 0, ROTATE, 0 },
		/*  (Bit 22 isn't the U bit before ARMv6.)  */
		{ "SA110 with bit 22", CPU_ID_SA110, U, ROTATE, 0 },
		{ "SA110 with A", CPU_ID_SA110, A, FAULT, 0 },
		{ "ARM610", CPU_ID_ARM610, U, ROTATE, 0 },
		{ "ARM7500", CPU_ID_ARM7500, U, ROTATE, 0 },
		{ "XScale", CPU_ID_80321_600, 0, ROTATE, 0 },
		{ "ARM1136", CPU_ID_ARM1136JS, 0, ROTATE, 0 },
		{ "ARM1136 with U", CPU_ID_ARM1136JS, U, UNALIGNED, 1 },
		{ "ARM1136 with A", CPU_ID_ARM1136JS, A, FAULT, 0 },
		{ "ARM1136 with U and A", CPU_ID_ARM1136JS, U | A, FAULT, 1 },
		{ "Snapdragon S2", 0x511f00f2, 0, UNALIGNED, 1 },
		{ "Cortex-A5", CPU_ID_CORTEXA5R0, 0, UNALIGNED, 1 },
		{ "Cortex-A5 with A", CPU_ID_CORTEXA5R0, A, FAULT, 1 }
	};
	static const int orders[] = { EMUL_LITTLE_ENDIAN, EMUL_BIG_ENDIAN };
	char *files[1] = { prog };
	struct emul *emul;
	struct machine *m;
	uint32_t control;
	size_t i;
	int j;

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
	emul_executing = true;

	/*  Alignment checking is off after reset (ARM DDI 0100I, B3.4.1):  */
	control = cpu->cd.arm.control;
	CHECK_EQ(control & A, 0);

	for (j = 0; j < 2; j++) {
		cpu->byte_order = orders[j];
		for (i = 0; i < 4; i++)		/*  the exception handler  */
			put(0x10 + i, B_SELF >> (8 * (big() ? 3 - i : i)));

		for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
			cpu_name = t[i].name;
			cpu->cd.arm.cpu_type.cpu_id = t[i].id;
			cpu->cd.arm.control = (control & ~A) | t[i].control;
			test_loads_stores(t[i].model);
			test_pc_relative(t[i].model);
			test_doublewords(t[i].model, t[i].unaligned_ok);
			test_swp(t[i].model);
			test_exclusive();
			test_thumb(t[i].model);
			if (t[i].model == ROTATE) {
				test_multiple(0xe8b15018, 0xe8a05018, 4);
				test_multiple(0xe8b10030, 0xe8a00030, 2);
				test_combinations();
			} else
				test_combination_faults();
			test_multiple_faults(t[i].model);
		}
	}

	return unit_result();
}
