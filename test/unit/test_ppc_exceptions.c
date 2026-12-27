/*
 *  Unit test of the PowerPC Program exception (src/cpus/cpu_ppc_instr.c), caused
 *  by tw, twi, and illegal instructions, and of the instructions which aren't
 *  illegal but aren't implemented either.
 *
 *  Small programs are run on emulated CPUs. Each program, and each exception
 *  vector, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 *
 *  The sections are those of The Programming Environments Manual, 32-bit edition
 *  (MPCFPE32B/AD, 1/97) and 64-bit edition (IBM, version 3.0, 2005).
 */

#include <stdio.h>
#include <string.h>

#include "test_ppc.h"

#define	RA		4
#define	RB		5

#define	SRR1_ILLEGAL	0x00080000	/*  bit 12, or 44 of a 64-bit CPU  */
#define	SRR1_TRAP	0x00020000	/*  bit 14, or 46  */

#define	RFI		0x4c000064

/*  The condition bits of the TO field:  */
#define	LT		16
#define	GT		8
#define	EQ		4
#define	LTU		2
#define	GTU		1


/*
 *  Runs iword, at addr. If cause is non-zero, then it should cause a Program
 *  exception, whose handler can skip the instruction. Otherwise, the next
 *  instruction should be executed.
 */
static void test_one(const char *name, uint32_t iword, uint64_t addr,
	uint64_t msr, uint32_t cause)
{
	uint64_t *spr = cpu->cd.ppc.spr;
	int failed = unit_n_failed;

	put(addr, iword);
	put(addr + 4, B_SELF);
	put(0x700, B_SELF);
	spr[SPR_SRR0] = spr[SPR_SRR1] = 0x5555;
	run(addr, msr);

	CHECK(cpu->running);
	if (cause != 0) {
		/*  6.4.7 (32-bit), 6.4.9 (64-bit):  */
		CHECK_EQ(cpu->pc, 0x700);
		CHECK_EQ(spr[SPR_SRR0], addr);
		CHECK_EQ(spr[SPR_SRR1], msr | cause);
		CHECK_EQ(cpu->cd.ppc.msr & (PPC_MSR_EE | PPC_MSR_PR |
		    PPC_MSR_RI), 0);

		/*  Return to the next instruction:  */
		put(0x700, RFI);
		spr[SPR_SRR0] += 4;
		run(0x700, cpu->cd.ppc.msr);
		CHECK_EQ(cpu->pc, addr + 4);
		CHECK_EQ(cpu->cd.ppc.msr & 0xffff, msr & 0xffff);
	} else {
		CHECK_EQ(cpu->pc, addr + 4);
		CHECK_EQ(spr[SPR_SRR0], 0x5555);
		CHECK_EQ(spr[SPR_SRR1], 0x5555);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x at 0x%x, msr 0x%" PRIx64 "\n",
		    cpu->name, name, (int) iword, (int) addr, msr);
}


static void test_places(const char *name, uint32_t iword, uint32_t cause)
{
	uint64_t sf = cpu->is_32bit ? 0 : PPC_MSR_SF;

	test_one(name, iword, CODE, 0, cause);
	test_one(name, iword, CODE, sf | PPC_MSR_EE | PPC_MSR_PR | PPC_MSR_FP |
	    PPC_MSR_ME | PPC_MSR_RI, cause);

	/*  The last instruction on a page:  */
	test_one(name, iword, CODE + 0xffc, sf | PPC_MSR_ME, cause);
}


static void test_trap_word(int32_t a, int32_t b)
{
	int to, holds = 0, failed = unit_n_failed;

	if (a < b)
		holds |= LT;
	if (a > b)
		holds |= GT;
	if (a == b)
		holds |= EQ;
	if ((uint32_t) a < (uint32_t) b)
		holds |= LTU;
	if ((uint32_t) a > (uint32_t) b)
		holds |= GTU;

	for (to = 0; to < 32; to++) {
		uint32_t cause = to & holds ? SRR1_TRAP : 0;

		/*  The high half of a 64-bit register is ignored:  */
		cpu->cd.ppc.gpr[RA] = (uint32_t) a | (uint64_t) to << 58;
		cpu->cd.ppc.gpr[RB] = (uint32_t) b | (uint64_t) to << 33;

		test_places("tw", (31U << 26) | (to << 21) | (RA << 16) |
		    (RB << 11) | (4 << 1), cause);
		if (b == (int16_t) b)
			test_places("twi", (3U << 26) | (to << 21) |
			    (RA << 16) | (b & 0xffff), cause);

		if (unit_n_failed != failed) {
			printf("    ^ 0x%x, 0x%x\n", (int) a, (int) b);
			return;
		}
	}
}


/*
 *  An instruction which the CPU has, but not the emulator: the emulation stops
 *  there, with a message, and the guest doesn't get an exception.
 */
static void test_unimplemented(const char *name, uint32_t iword)
{
	int failed = unit_n_failed;

	put(CODE, iword);
	put(CODE + 4, B_SELF);
	run(CODE, PPC_MSR_FP);
	CHECK_EQ(cpu->running, 0);
	CHECK_EQ(cpu->pc, CODE);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


static void test_cpu(const char *cpu_name)
{
	int is_601 = strcmp(cpu_name, "PPC601") == 0;
	int is_405 = strcmp(cpu_name, "PPC405GP") == 0;

	if (!ppc_new_cpu(cpu_name))
		return;

	/*  "trap", used by debuggers for breakpoints:  */
	test_places("trap", 0x7fe00008, SRR1_TRAP);

	test_trap_word(5, 5);
	test_trap_word(5, 7);
	test_trap_word(7, 5);
	test_trap_word(-1, 5);
	test_trap_word(5, -1);
	test_trap_word(-1, -1);
	test_trap_word(-2147483647 - 1, 2147483647);

	/*  4.1.3.3 and 4.1.3.4: zero is always illegal, as are these primary
	    and extended opcodes:  */
	test_places("zero", 0, SRR1_ILLEGAL);
	test_places("reserved", 0x00001234, SRR1_ILLEGAL);
	test_places("opcode 1", 1U << 26, SRR1_ILLEGAL);
	test_places("opcode 5", 5U << 26, SRR1_ILLEGAL);
	test_places("opcode 56", 56U << 26, SRR1_ILLEGAL);
	test_places("opcode 19/2", (19U << 26) | (2 << 1), SRR1_ILLEGAL);
	test_places("opcode 31/1", (31U << 26) | (1 << 1), SRR1_ILLEGAL);
	test_places("opcode 59/1", (59U << 26) | (1 << 1), SRR1_ILLEGAL);
	test_places("opcode 63/1", (63U << 26) | (1 << 1) | 1, SRR1_ILLEGAL);

	/*  64-bit instructions are illegal on 32-bit CPUs (32-bit edition,
	    4.1.3.3):  */
	if (cpu->is_32bit) {
		test_places("tdi", 2U << 26, SRR1_ILLEGAL);
		test_places("rldicl", 30U << 26, SRR1_ILLEGAL);
		test_places("extsw", 0x7c0007b4, SRR1_ILLEGAL);
		test_places("mulld", 0x7c0001d2, SRR1_ILLEGAL);
		test_places("fcfid", 0xfc00069c, SRR1_ILLEGAL);
		test_places("ld", 58U << 26, SRR1_ILLEGAL);
		test_places("lwa", (58U << 26) | 2, SRR1_ILLEGAL);
		test_places("std", 62U << 26, SRR1_ILLEGAL);
	} else {
		test_unimplemented("tdi", 2U << 26);
		test_unimplemented("mulld", 0x7c0001d2);
		test_unimplemented("srad", 0x7c000634);
	}

	/*  These share their primary opcode with ld and std:  */
	test_places("opcode 58/3", (58U << 26) | 3, SRR1_ILLEGAL);
	test_places("opcode 62/2", (62U << 26) | 2, SRR1_ILLEGAL);
	test_places("opcode 62/3", (62U << 26) | 3, SRR1_ILLEGAL);

	if (cpu->cd.ppc.cpu_type.altivec)
		test_unimplemented("vaddubm", 0x10000000);
	else if (!is_405)
		test_places("vaddubm", 0x10000000, SRR1_ILLEGAL);

	/*  POWER instructions, which only the 601 has:  */
	if (is_601)
		test_unimplemented("abs", 0x7c0002d0);
	else
		test_places("abs", 0x7c0002d0, SRR1_ILLEGAL);

	/*  Floating-point instructions which the 601 and 405 don't have:  */
	if (is_601 || is_405) {
		test_places("stfiwx", 0x7c0007ae, SRR1_ILLEGAL);
		test_places("fsel", 0xfc00002e, SRR1_ILLEGAL);
	} else
		test_unimplemented("stfiwx", 0x7c0007ae);

	/*  The highest bit is set, which the disassembler must handle:  */
	if (is_405)
		test_places("fnabs", 0xfc000110, SRR1_ILLEGAL);
	else {
		test_unimplemented("fnabs", 0xfc000110);
		test_unimplemented("lfsu", 0xc4010000);
	}

	if (is_405)
		test_unimplemented("mfdcr", 0x7c000286);
	else
		test_places("mfdcr", 0x7c000286, SRR1_ILLEGAL);

	test_unimplemented("crnand", 0x4c0001c2);
	test_unimplemented("addco", 0x7c000414);
}


int main(void)
{
	ppc_init();

	test_cpu("PPC405GP");
	test_cpu("PPC601");
	test_cpu("PPC750");
	test_cpu("MPC7400");
	test_cpu("PPC970");

	return unit_result();
}
