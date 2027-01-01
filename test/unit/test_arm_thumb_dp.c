/*
 *  Unit test of the Thumb data processing instructions, in
 *  arm_cpu_interpret_thumb_SLOW() (src/cpus/cpu_arm.c): the result, and the N,
 *  Z, C and V flags. (ARM DDI 0100I, A7.1.)
 *
 *  The expected results are computed in the most literal way: with 64-bit
 *  integers for the carry and the overflow, and one bit at a time for shifts.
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

#define	CODE		0x20002		/*  not word-aligned  */

#define	N_ELEM(x)	(sizeof(x) / sizeof((x)[0]))

/*  The registers in the instructions. The lowest bits of Rd8 (bits 8..10) are
    part of something else in most of them.  */
#define	RD		5
#define	RM		1		/*  bits 3..5  */
#define	RN		2		/*  bits 6..8  */

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;

static const uint32_t values[] = { 0, 1, 2, 7, 31, 32, 33, 0x7f, 0x80, 0xff,
    0x100, 0x7ffffffe, 0x7fffffff, 0x80000000, 0x80000001, 0xffffff01,
    0xfffffffe, 0xffffffff, 0x12345678, 0x89abcdef };

struct result {
	uint32_t	value;
	int		n, z, c, v;
};


static void put(uint32_t addr, uint32_t x)
{
	unsigned char buf[2] = { x & 0xff, x >> 8 };

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 2, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  N and Z depend on the result, in all instructions:  */
static struct result nz(uint32_t x, int c, int v)
{
	struct result r = { x, x >> 31, x == 0, c, v };

	return r;
}


static struct result add(uint32_t a, uint32_t b)
{
	int64_t s = (int64_t) (int32_t) a + (int32_t) b;

	return nz(a + b, ((uint64_t) a + b) >> 32,
	    s < -0x80000000LL || s > 0x7fffffffLL);
}


/*  (The carry flag is NOT borrow.)  */
static struct result sub(uint32_t a, uint32_t b)
{
	int64_t s = (int64_t) (int32_t) a - (int32_t) b;

	return nz(a - b, a >= b, s < -0x80000000LL || s > 0x7fffffffLL);
}


/*  With a carry in: a + b + c, and a - b - NOT c.  */
static struct result adc(uint32_t a, uint32_t b, int c)
{
	int64_t s = (int64_t) (int32_t) a + (int32_t) b + c;

	return nz(a + b + c, ((uint64_t) a + b + c) >> 32,
	    s < -0x80000000LL || s > 0x7fffffffLL);
}


static struct result sbc(uint32_t a, uint32_t b, int c)
{
	int64_t s = (int64_t) (int32_t) a - (int32_t) b - !c;

	return nz(a - b - !c, a >= (uint64_t) b + !c,
	    s < -0x80000000LL || s > 0x7fffffffLL);
}


enum shift { LSL, LSR, ASR, ROR };

/*  Shift x n times by one bit. C is the last bit which was shifted out, and
    doesn't change if there was none.  */
static struct result shift(enum shift type, uint32_t x, int n, int flags)
{
	int c = flags & ARM_F_C;

	while (n-- > 0) {
		uint32_t top = x & 0x80000000, low = x & 1;

		c = type == LSL ? top != 0 : low;
		x = type == LSL ? x << 1 : x >> 1;
		if (type == ASR)
			x |= top;
		if (type == ROR)
			x |= low << 31;
	}
	return nz(x, c, flags & ARM_F_V);
}


/*
 *  Execute an instruction, which writes to register rd (-1 if none), and check
 *  the registers, flags, and pc after it. Returns false if something was wrong.
 */
static bool test_to(const char *name, uint32_t iw, int rd, struct result x,
	uint32_t next_pc)
{
	uint32_t old[N_ARM_REGS], *r = cpu->cd.arm.r;
	uint32_t flags = (x.n ? ARM_F_N : 0) | (x.z ? ARM_F_Z : 0) |
	    (x.c ? ARM_F_C : 0) | (x.v ? ARM_F_V : 0);
	uint32_t old_flags = cpu->cd.arm.flags;
	int i, failed = unit_n_failed;

	put(CODE, iw);
	memcpy(old, r, sizeof(old));
	fatal_error_dropped = false;
	cpu->running = true;
	cpu->cd.arm.cpsr = ARM_FLAG_I | ARM_FLAG_F | ARM_FLAG_T |
	    ARM_MODE_SVC32;
	cpu->pc = CODE | 1;
	cpu->run_instr(cpu);

	CHECK(!fatal_error_dropped);
	CHECK_EQ(cpu->pc, next_pc);
	CHECK_EQ(cpu->cd.arm.cpsr, ARM_FLAG_I | ARM_FLAG_F | ARM_FLAG_T |
	    ARM_MODE_SVC32);
	CHECK_EQ(cpu->cd.arm.flags, flags);
	for (i = 0; i < ARM_PC; i++)
		CHECK_EQ(r[i], i == rd ? x.value : old[i]);

	if (unit_n_failed == failed)
		return true;
	printf("    ^ %s (0x%04x): r%i = 0x%08x, r%i = 0x%08x, r%i = 0x%08x, "
	    "flags 0x%x\n", name, iw, RD, old[RD], RM, old[RM], RN, old[RN],
	    old_flags);
	return false;
}


static bool test(const char *name, uint32_t iw, int rd, struct result x)
{
	return test_to(name, iw, rd, x, (CODE + 2) | 1);
}


/*  Set all registers to something, and the ones which are used to a and b:  */
static void set(int ra, uint32_t a, int rb, uint32_t b, int flags)
{
	int i;

	for (i = 0; i < ARM_PC; i++)
		cpu->cd.arm.r[i] = (i & 1 ? 0x42000000U : 0xc2000000U) + i;
	cpu->cd.arm.r[ra] = a;
	cpu->cd.arm.r[rb] = b;
	cpu->cd.arm.flags = flags;
}


/*  Each of these stops at the first failure of an instruction.  */

static void test_add_sub_3(void)
{
	const uint32_t regs = RM << 3 | RD;
	size_t i, j;
	int f;
	bool ok[4] = { true, true, true, true };

	for (i = 0; i < N_ELEM(values); i++)
		for (f = 0; f < 16; f++) {
			uint32_t a = values[i], b;

			for (j = 0; j < N_ELEM(values); j++) {
				b = values[j];
				set(RM, a, RN, b, f);
				ok[0] = ok[0] && test("adds rd,rn,rm",
				    0x1800 | RN << 6 | regs, RD, add(a, b));
				set(RM, a, RN, b, f);
				ok[1] = ok[1] && test("subs rd,rn,rm",
				    0x1a00 | RN << 6 | regs, RD, sub(a, b));
			}
			for (b = 0; b < 8; b++) {
				set(RM, a, RM, a, f);
				ok[2] = ok[2] && test("adds rd,rn,#imm3",
				    0x1c00 | b << 6 | regs, RD, add(a, b));
				set(RM, a, RM, a, f);
				ok[3] = ok[3] && test("subs rd,rn,#imm3",
				    0x1e00 | b << 6 | regs, RD, sub(a, b));
			}
		}
}


static void test_imm8(void)
{
	size_t i;
	uint32_t b;
	int f;
	bool ok[4] = { true, true, true, true };

	for (i = 0; i < N_ELEM(values); i++)
		for (f = 0; f < 16; f++)
			for (b = 0; b < 256; b++) {
				uint32_t a = values[i], iw = RD << 8 | b;

				set(RD, a, RD, a, f);
				ok[0] = ok[0] && test("movs rd,#imm8",
				    0x2000 | iw, RD, nz(b, f & ARM_F_C,
				    f & ARM_F_V));
				set(RD, a, RD, a, f);
				ok[1] = ok[1] && test("cmp rn,#imm8",
				    0x2800 | iw, -1, sub(a, b));
				set(RD, a, RD, a, f);
				ok[2] = ok[2] && test("adds rd,#imm8",
				    0x3000 | iw, RD, add(a, b));
				set(RD, a, RD, a, f);
				ok[3] = ok[3] && test("subs rd,#imm8",
				    0x3800 | iw, RD, sub(a, b));
			}
}


/*  Those with two registers, the first of which is also the destination:  */
static void test_registers(void)
{
	static const struct {
		const char	*name;
		int		op;
	} t[] = {
		{ "ands", 0 }, { "eors", 1 }, { "adcs", 5 }, { "sbcs", 6 },
		{ "tst", 8 }, { "negs", 9 }, { "cmp", 10 }, { "cmn", 11 },
		{ "orrs", 12 }, { "muls", 13 }, { "bics", 14 }, { "mvns", 15 }
	};
	size_t i, j, k;
	int f, same;

	for (k = 0; k < N_ELEM(t); k++) {
		bool ok = true;

		for (i = 0; ok && i < N_ELEM(values); i++)
			for (j = 0; ok && j < N_ELEM(values); j++)
				for (f = 0; ok && f < 32; f++) {
					uint32_t a = values[i], b = values[j];
					int c = f & ARM_F_C, v = f & ARM_F_V;
					int rm = RM, rd = RD;
					struct result x;

					/*  The same register twice? (muls is
					    UNPREDICTABLE then.)  */
					same = f >= 16;
					if (same && (i != j || t[k].op == 13))
						continue;
					if (same)
						rm = RD;

					switch (t[k].op) {
					case 0:	x = nz(a & b, c, v);
						break;
					case 1:	x = nz(a ^ b, c, v);
						break;
					case 5:	x = adc(a, b, c != 0);
						break;
					case 6:	x = sbc(a, b, c != 0);
						break;
					case 8:	x = nz(a & b, c, v);
						rd = -1;
						break;
					case 9:	x = sub(0, b);
						break;
					case 10:x = sub(a, b);
						rd = -1;
						break;
					case 11:x = add(a, b);
						rd = -1;
						break;
					case 12:x = nz(a | b, c, v);
						break;
					case 14:x = nz(a & ~b, c, v);
						break;
					case 15:x = nz(~b, c, v);
						break;
					default:x = nz((uint64_t) a * b, c, v);
					}
					set(RD, a, rm, b, f & 15);
					ok = test(t[k].name, 0x4000 |
					    t[k].op << 6 | rm << 3 | RD, rd, x);
				}
	}
}


/*  Shifts by an amount in a register, of which only the low 8 bits are used:  */
static void test_shift_register(void)
{
	static const struct {
		const char	*name;
		int		op;
		enum shift	type;
	} t[] = {
		{ "lsls rd,rs", 2, LSL }, { "lsrs rd,rs", 3, LSR },
		{ "asrs rd,rs", 4, ASR }, { "rors rd,rs", 7, ROR }
	};
	size_t i, k;
	int n, f;

	for (k = 0; k < N_ELEM(t); k++) {
		bool ok = true;

		for (i = 0; ok && i < N_ELEM(values); i++)
			for (n = 0; ok && n < 0x120; n++)
				for (f = 0; ok && f < 16; f++) {
					set(RD, values[i], RM, n, f);
					ok = test(t[k].name, 0x4000 |
					    t[k].op << 6 | RM << 3 | RD, RD,
					    shift(t[k].type, values[i],
					    n & 0xff, f));
				}
	}
}


/*
 *  add and cmp of any registers, of which at least one must be a high one. Only
 *  cmp changes the flags. pc is read as the address + 4 (A2.4.3); when add writes
 *  to it, execution continues there, always in Thumb state (A7.1.6). For cmp, the
 *  first register can't be pc (A7.1.23).
 */
static void test_high_registers(void)
{
	size_t i, j;
	int f, rd, rm;
	bool ok[2] = { true, true };

	for (rd = 0; rd < 16; rd++)
	    for (rm = rd < 8 ? 8 : 0; rm < 16; rm++)
		for (i = 0; i < N_ELEM(values); i++)
		    for (j = 0; j < N_ELEM(values); j++) {
			uint32_t a = rd == ARM_PC ? CODE + 4 : values[i];
			uint32_t b = rm == ARM_PC ? CODE + 4 : values[j];
			uint32_t iw = (rd & 8) << 4 | rm << 3 | (rd & 7);
			struct result r;

			if (rd == rm)
				a = b;
			f = (i + j) & 15;
			r.value = a + b;
			r.n = f & ARM_F_N;
			r.z = f & ARM_F_Z;
			r.c = f & ARM_F_C;
			r.v = f & ARM_F_V;
			/*  (r[ARM_PC] isn't the program counter.)  */
			set(rd, rd == ARM_PC ? 0x42 : a, rm,
			    rm == ARM_PC ? 0x42 : b, f);
			ok[0] = ok[0] && test_to("add rd,rm", 0x4400 | iw, rd,
			    r, rd == ARM_PC ? (a + b) | 1 : (CODE + 2) | 1);
			if (rd == ARM_PC)
				continue;
			set(rd, a, rm, rm == ARM_PC ? 0x42 : b, f);
			ok[1] = ok[1] && test("cmp rn,rm", 0x4500 | iw, -1,
			    sub(a, b));
		    }
}


/*  Shifts by a constant. lsr and asr by 32 are encoded as 0.  */
static void test_shift_constant(void)
{
	static const struct {
		const char	*name;
		int		op;
		enum shift	type;
	} t[] = {
		{ "lsls rd,rm,#imm5", 0, LSL }, { "lsrs rd,rm,#imm5", 1, LSR },
		{ "asrs rd,rm,#imm5", 2, ASR }
	};
	size_t i, k;
	int n, f;

	for (k = 0; k < N_ELEM(t); k++) {
		bool ok = true;

		for (i = 0; ok && i < N_ELEM(values); i++)
			for (n = 0; ok && n < 32; n++)
				for (f = 0; ok && f < 16; f++) {
					int m = n == 0 && t[k].type != LSL ?
					    32 : n;

					set(RM, values[i], RM, values[i], f);
					ok = test(t[k].name, t[k].op << 11 |
					    n << 6 | RM << 3 | RD, RD,
					    shift(t[k].type, values[i], m, f));
				}
	}
}


/*
 *  mov between any registers, which doesn't change the flags, and add to and sub
 *  from sp. When pc is written, execution continues there, always in Thumb
 *  state. (A7.1.44)
 */
static void test_mov(void)
{
	size_t i;
	int rd, rm, f;

	for (rd = 0; rd < 16; rd++)
		for (rm = 0; rm <= ARM_PC; rm++) {
			/*  pc is read as the address + 4 (A2.4.3).  */
			uint32_t x = rm == ARM_PC ? CODE + 4 :
			    CODE + 0x1000 + (rm & 1), iw = 0x4600 |
			    (rd & 8) << 4 | rm << 3 | (rd & 7);
			int failed = unit_n_failed;

			f = rm;
			/*  (r[ARM_PC] isn't the program counter.)  */
			set(rm, rm == ARM_PC ? 0x42 : x, 0, rm == 0 ? x : 0, f);
			if (rd != ARM_PC) {
				struct result r = { x, f & ARM_F_N, f & ARM_F_Z,
				    f & ARM_F_C, f & ARM_F_V };

				if (test("mov rd,rm", iw, rd, r))
					continue;
				return;
			}
			put(CODE, iw);
			fatal_error_dropped = false;
			cpu->running = true;
			cpu->cd.arm.cpsr = ARM_FLAG_T | ARM_MODE_SVC32;
			cpu->pc = CODE | 1;
			cpu->run_instr(cpu);
			CHECK(!fatal_error_dropped);
			CHECK_EQ(cpu->pc, x | 1);
			CHECK_EQ(cpu->cd.arm.cpsr, ARM_FLAG_T | ARM_MODE_SVC32);
			CHECK_EQ(cpu->cd.arm.flags, f);
			if (rm != ARM_PC)
				CHECK_EQ(cpu->cd.arm.r[rm], x);
			if (unit_n_failed != failed) {
				printf("    ^ mov pc,r%i\n", rm);
				return;
			}
		}

	for (i = 0; i < N_ELEM(values); i++)
		for (f = 0; f < 256; f++) {
			uint32_t x = values[i];
			struct result r = { f & 0x80 ? x - 4 * (f & 0x7f) :
			    x + 4 * f, f & ARM_F_N, f & ARM_F_Z, f & ARM_F_C,
			    f & ARM_F_V };

			set(ARM_SP, x, ARM_SP, x, f & 15);
			if (!test("add or sub sp,#imm7", 0xb000 | f, ARM_SP, r))
				return;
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

	test_add_sub_3();
	test_imm8();
	test_registers();
	test_high_registers();
	test_shift_register();
	test_shift_constant();
	test_mov();

	return unit_result();
}
