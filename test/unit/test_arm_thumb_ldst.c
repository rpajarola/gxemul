/*
 *  Unit test of the Thumb loads and stores, in arm_cpu_interpret_thumb_SLOW()
 *  (src/cpus/cpu_arm.c): addresses, sizes, sign extension, the order of the
 *  registers, and unaligned addresses, in both byte orders. (ARM DDI 0100I,
 *  A7.1.) Data aborts because of the MMU are in test_arm_thumb.c.
 *
 *  Each instruction is executed on a copy of the registers and the memory, and
 *  all of both is compared afterwards.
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

/*  One page, with the instruction in the middle, so that all offsets from
    the registers are in the page:  */
#define	PAGE		0x20000
#define	PAGESIZE	0x1000
#define	CODE		0x20802		/*  not word-aligned  */

#define	N_ELEM(x)	(sizeof(x) / sizeof((x)[0]))

#define	FLAGS		(ARM_FLAG_I | ARM_FLAG_F | ARM_FLAG_T | ARM_MODE_SVC32)

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;

/*  What the CPU does with unaligned addresses:  */
static enum { ROTATE, FAULT, UNALIGNED } unaligned;

/*  The expected state:  */
static unsigned char mem[PAGESIZE];
static uint32_t x_regs[N_ARM_REGS];
static bool x_abort;
static uint32_t x_far;


static void page_rw(unsigned char *buf, int writeflag)
{
	cpu->memory_rw(cpu, cpu->mem, PAGE, buf, PAGESIZE, writeflag,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  The address of byte i, counted from the lowest one, of a value:  */
static unsigned char *byte(uint32_t addr, int len, int i)
{
	if (cpu->byte_order == EMUL_BIG_ENDIAN)
		i = len - 1 - i;
	return &mem[(addr + i) % PAGESIZE];
}


/*
 *  The expected result of one access. Without an alignment fault, and if the
 *  CPU can't do unaligned accesses, the lowest bits of the address are ignored,
 *  and a loaded word is rotated right by 8 times those bits, in both byte
 *  orders. (ARM DDI 0100I, A2.8 and A4.1.23.)
 */
static uint32_t access(uint32_t addr, int len, bool load, uint32_t value)
{
	uint32_t low = addr % len, x = 0;
	int i;

	if (low != 0 && unaligned == FAULT) {
		if (!x_abort)
			x_far = addr;
		x_abort = true;
		return 0;
	}
	if (unaligned == ROTATE)
		addr -= low;
	else
		low = 0;

	for (i = 0; i < len; i++)
		if (load)
			x |= (uint32_t) *byte(addr, len, i) << (8 * i);
		else
			*byte(addr, len, i) = value >> (8 * i);

	if (load && len == 4 && low != 0)
		x = x >> (8 * low) | x << (32 - 8 * low);
	return x;
}


/*
 *  Execute iw. The caller has set the registers, x_regs, x_abort and mem.
 *  Returns false if something was wrong.
 */
static bool test(const char *name, uint32_t iw, uint32_t code,
	const uint32_t *regs)
{
	unsigned char now[PAGESIZE];
	uint32_t *r = cpu->cd.arm.r;
	int i, failed = unit_n_failed;

	fatal_error_dropped = false;
	cpu->running = true;
	memcpy(r, regs, N_ARM_REGS * sizeof(uint32_t));
	cpu->cd.arm.cpsr = FLAGS;
	cpu->cd.arm.flags = iw & 15;
	cpu->cd.arm.far_reg = cpu->cd.arm.fsr = 0x42;
	cpu->pc = code | 1;
	cpu->run_instr(cpu);

	CHECK(!fatal_error_dropped);
	CHECK(cpu->running);
	CHECK_EQ(cpu->cd.arm.flags, iw & 15);
	if (x_abort) {
		/*  The registers are those from before the instruction.  */
		CHECK_EQ(cpu->pc, 0x10);
		CHECK_EQ(cpu->cd.arm.cpsr & (ARM_FLAG_T | ARM_FLAG_MODE),
		    ARM_MODE_ABT32);
		CHECK_EQ(cpu->cd.arm.spsr_abt, FLAGS | (iw & 15) << 28);
		CHECK_EQ(r[ARM_LR], code + 8);
		CHECK_EQ(cpu->cd.arm.far_reg, x_far);
		CHECK_EQ(cpu->cd.arm.fsr, FAULT_ALIGN_0);
		CHECK(memcmp(r, regs, ARM_SP * sizeof(uint32_t)) == 0);
		CHECK_EQ(cpu->cd.arm.svc_r13_r14[0], regs[ARM_SP]);
		CHECK_EQ(cpu->cd.arm.svc_r13_r14[1], regs[ARM_LR]);
	} else {
		CHECK_EQ(cpu->pc, (code + 2) | 1);
		CHECK_EQ(cpu->cd.arm.cpsr, FLAGS);
		for (i = 0; i < ARM_PC; i++)
			CHECK_EQ(r[i], x_regs[i]);
	}
	page_rw(now, MEM_READ);
	CHECK(memcmp(now, mem, PAGESIZE) == 0);

	if (unit_n_failed == failed)
		return true;
	printf("    ^ %s (0x%04x), %s-endian, unaligned mode %i\n", name, iw,
	    cpu->byte_order == EMUL_BIG_ENDIAN ? "big" : "little", unaligned);
	page_rw(mem, MEM_WRITE);
	return false;
}


/*
 *  Before each instruction: write it, and set registers, whose values are
 *  different addresses in the page. The sum of any two (a + b) also is, if half
 *  is true.
 */
static void prepare(uint32_t iw, uint32_t code, uint32_t *regs, bool half)
{
	int i;

	for (i = 0; i < 2; i++)
		*byte(code, 2, i) = iw >> (8 * i);
	cpu->memory_rw(cpu, cpu->mem, code, &mem[code % PAGESIZE], 2, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);

	for (i = 0; i < N_ARM_REGS; i++)
		regs[i] = (half ? PAGE / 2 + 0x80 : PAGE + 0x100) + 0x38 * i;
	/*  (Also some large values, which are stored with all their bits.)  */
	for (i = 0; half && i < 8; i += 2)
		regs[i] += 0x80000000;
	memcpy(x_regs, regs, sizeof(x_regs));
	x_abort = false;
}


/*  Load or store register rd, and check the result:  */
static bool one(const char *name, uint32_t iw, uint32_t code, uint32_t *regs,
	uint32_t addr, int rd, int len, bool load, bool sign)
{
	uint32_t x = access(addr, len, load, regs[rd]);

	if (load && !x_abort) {
		if (sign && x >> (8 * len - 1))
			x |= 0xffffffff << (8 * len);
		x_regs[rd] = x;
	}
	return test(name, iw, code, regs);
}


/*
 *  Rn + Rm, with all registers. If rm is the same as rn, or if both have
 *  the same lowest bit, the sum has other lowest bits.
 */
static void test_register_offset(int low)
{
	static const struct {
		const char	*name;
		int		len;
		bool		load, sign;
	} t[8] = {
		{ "str rd,[rn,rm]", 4, false, false },
		{ "strh rd,[rn,rm]", 2, false, false },
		{ "strb rd,[rn,rm]", 1, false, false },
		{ "ldrsb rd,[rn,rm]", 1, true, true },
		{ "ldr rd,[rn,rm]", 4, true, false },
		{ "ldrh rd,[rn,rm]", 2, true, false },
		{ "ldrb rd,[rn,rm]", 1, true, false },
		{ "ldrsh rd,[rn,rm]", 2, true, true }
	};
	uint32_t regs[N_ARM_REGS];
	int op, r;

	for (op = 0; op < 8; op++)
		for (r = 0; r < 512; r++) {
			int rd = r & 7, rn = (r >> 3) & 7, rm = r >> 6;
			uint32_t iw = 0x5000 | op << 9 | r;

			prepare(iw, CODE, regs, true);
			/*  rn and rm are even or odd, and the sum must not
			    have the top bit:  */
			regs[rn] &= 0x7fffffff;
			regs[rm] &= 0x7fffffff;
			if (rm != rn && (r & 1))
				regs[rn] += 0xf0000000,
				regs[rm] += 0x10000000;
			regs[rm] += low;
			memcpy(x_regs, regs, sizeof(regs));
			if (!one(t[op].name, iw, CODE, regs, regs[rn] +
			    regs[rm], rd, t[op].len, t[op].load, t[op].sign))
				break;
		}
}


/*  Rn + a constant, which is multiplied by the size:  */
static void test_immediate_offset(int low)
{
	static const struct {
		const char	*name;
		int		op, len;
		bool		load;
	} t[] = {
		{ "str rd,[rn,#imm5*4]", 12, 4, false },
		{ "ldr rd,[rn,#imm5*4]", 13, 4, true },
		{ "strb rd,[rn,#imm5]", 14, 1, false },
		{ "ldrb rd,[rn,#imm5]", 15, 1, true },
		{ "strh rd,[rn,#imm5*2]", 16, 2, false },
		{ "ldrh rd,[rn,#imm5*2]", 17, 2, true }
	};
	uint32_t regs[N_ARM_REGS];
	size_t i;
	int r;

	for (i = 0; i < N_ELEM(t); i++)
		for (r = 0; r < 2048; r++) {
			int rd = r & 7, rn = (r >> 3) & 7;
			uint32_t iw = t[i].op << 11 | r;

			prepare(iw, CODE, regs, false);
			regs[rn] += low;
			memcpy(x_regs, regs, sizeof(regs));
			if (!one(t[i].name, iw, CODE, regs, regs[rn] +
			    (r >> 6) * t[i].len, rd, t[i].len, t[i].load,
			    false))
				break;
		}
}


/*
 *  sp or pc + a constant. Also add rd,pc,#imm and add rd,sp,#imm, which only
 *  calculate the address. Bit 1 of pc is ignored (A7.1.7 and A7.1.30).
 */
static void test_sp_pc(int low)
{
	uint32_t regs[N_ARM_REGS];
	int r, half;
	bool ok[5] = { true, true, true, true, true };

	for (r = 0; r < 2048; r++)
		for (half = 0; half < 2; half++) {
			uint32_t code = PAGE + 0x400 + 2 * half;
			uint32_t pc = PAGE + 0x404;
			uint32_t ofs = (r & 0xff) * 4, iw;
			int rd = r >> 8;

			iw = 0x4800 | r;
			prepare(iw, code, regs, false);
			ok[0] = ok[0] && one("ldr rd,[pc,#imm]", iw, code,
			    regs, pc + ofs, rd, 4, true, false);

			iw = 0x9000 | r;
			prepare(iw, code, regs, false);
			regs[ARM_SP] += low;
			x_regs[ARM_SP] = regs[ARM_SP];
			ok[1] = ok[1] && one("str rd,[sp,#imm]", iw, code,
			    regs, regs[ARM_SP] + ofs, rd, 4, false, false);

			iw = 0x9800 | r;
			prepare(iw, code, regs, false);
			regs[ARM_SP] += low;
			x_regs[ARM_SP] = regs[ARM_SP];
			ok[2] = ok[2] && one("ldr rd,[sp,#imm]", iw, code,
			    regs, regs[ARM_SP] + ofs, rd, 4, true, false);

			iw = 0xa000 | r;
			prepare(iw, code, regs, false);
			x_regs[rd] = pc + ofs;
			ok[3] = ok[3] && test("add rd,pc,#imm", iw, code,
			    regs);

			iw = 0xa800 | r;
			prepare(iw, code, regs, false);
			regs[ARM_SP] += low;
			x_regs[ARM_SP] = regs[ARM_SP];
			x_regs[rd] = regs[ARM_SP] + ofs;
			ok[4] = ok[4] && test("add rd,sp,#imm", iw, code,
			    regs);
		}
}


/*
 *  All lists of registers, except empty ones (UNPREDICTABLE): the lowest one is
 *  at the lowest address. The lowest bits of the address are ignored, without
 *  any rotation; but not those of the register which is written back. CPUs with
 *  unaligned accesses cause an alignment fault. (A7.1.27, A7.1.50, A7.1.57 and
 *  table A2-10.)
 */
static void multiple(const char *name, uint32_t iw, int rn, int regs_list,
	bool load, bool down, int low)
{
	uint32_t regs[N_ARM_REGS], addr;
	int i, n = 0;

	prepare(iw, CODE, regs, false);
	regs[rn] += low;
	memcpy(x_regs, regs, sizeof(regs));
	for (i = 0; i < 16; i++)
		n += (regs_list >> i) & 1;
	addr = regs[rn] - (down ? 4 * n : 0);
	if (low != 0 && unaligned != ROTATE) {
		x_abort = true;
		x_far = addr;
	} else {
		x_regs[rn] += down ? -4 * n : 4 * n;
		addr &= ~3;
		for (i = 0; i < 16; i++)
			if (regs_list & (1 << i)) {
				uint32_t x = access(addr, 4, load, regs[i]);
				if (load)
					x_regs[i] = x;
				addr += 4;
			}
	}
	test(name, iw, CODE, regs);
}


static void test_multiple(int low)
{
	int failed = unit_n_failed, rn, list;

	for (list = 1; list < 512; list++) {
		int lr = list & 0x100 ? 1 << ARM_LR : 0;

		if (unit_n_failed != failed)
			return;
		multiple("push", 0xb400 | list, ARM_SP, (list & 0xff) | lr,
		    false, true, low);
		if (lr)
			continue;
		multiple("pop", 0xbc00 | list, ARM_SP, list, true, false, low);
		for (rn = 0; rn < 8; rn++) {
			multiple("ldmia", 0xc800 | rn << 8 | list, rn, list,
			    true, false, low);
			/*  The value of rn is UNPREDICTABLE, if it is stored,
			    but not first.  */
			if (!(list & (1 << rn)) || !(list & ((1 << rn) - 1)))
				multiple("stmia", 0xc000 | rn << 8 | list, rn,
				    list, false, false, low);
		}
	}
}


static void test_all(void)
{
	static const struct {
		uint32_t	id, control;
		int		unaligned;
	} modes[] = {
		{ CPU_ID_80200, 0, ROTATE },
		{ CPU_ID_80200, ARM_CONTROL_ALIGN, FAULT },
		{ CPU_ID_CORTEXA5R0, 0, UNALIGNED }
	};
	uint32_t old_control = cpu->cd.arm.control;
	size_t m;
	int i, big, low;

	for (big = 0; big < 2; big++) {
		cpu->byte_order = big ? EMUL_BIG_ENDIAN : EMUL_LITTLE_ENDIAN;
		for (i = 0; i < PAGESIZE; i++)
			mem[i] = i * 0x4d + (i >> 8) * 0x95 + 0x83;
		page_rw(mem, MEM_WRITE);
		for (m = 0; m < N_ELEM(modes); m++) {
			cpu->cd.arm.cpu_type.cpu_id = modes[m].id;
			cpu->cd.arm.control = old_control | modes[m].control;
			unaligned = modes[m].unaligned;
			for (low = 0; low < 4; low++) {
				test_register_offset(low);
				test_immediate_offset(low);
				test_sp_pc(low);
				test_multiple(low);
			}
		}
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

	test_all();

	return unit_result();
}
