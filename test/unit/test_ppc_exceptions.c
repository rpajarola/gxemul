/*
 *  Unit test of PowerPC exceptions: of the Program exception
 *  (src/cpus/cpu_ppc_instr.c), caused by tw, twi, and illegal instructions, and
 *  of the instructions which aren't illegal but aren't implemented either; and
 *  of what each type of exception does to SRR0, SRR1, and the MSR
 *  (ppc_exception() in src/cpus/cpu_ppc.c).
 *
 *  Small programs are run on emulated CPUs. Each program, and each exception
 *  vector, ends with a branch to itself, so where the CPU is afterwards tells
 *  what happened.
 *
 *  The sections are those of The Programming Environments Manual, 32-bit edition
 *  (MPCFPE32B/AD, 1/97) and 64-bit edition (IBM, version 3.0, 2005).
 *
 *  TODO: MSR[IP] isn't tested, because setting it stops the emulator (see the
 *  "reboot hack" in reg_access_msr()), and neither is MSR[LE], since the byte
 *  order can't be changed.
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
	uint32_t fpscr;

	put(addr, iword);
	put(addr + 4, B_SELF);
	put(0x700, B_SELF);
	spr[SPR_SRR0] = spr[SPR_SRR1] = 0x5555;
	run(addr, msr);
	fpscr = cpu->cd.ppc.fpscr;

	CHECK(cpu->running);
	if (cause != 0) {
		/*  6.4.7 (32-bit), 6.4.9 (64-bit):  */
		CHECK_EQ(cpu->pc, 0x700);
		CHECK_EQ(spr[SPR_SRR0], addr);
		CHECK_EQ(spr[SPR_SRR1], msr | cause);
		CHECK_EQ(cpu->cd.ppc.msr & (PPC_MSR_EE | PPC_MSR_PR |
		    PPC_MSR_RI), 0);

		/*  Return to the next instruction. A handler has to clear
		    FPSCR[FEX], or the rfi would cause an exception.  */
		put(0x700, RFI);
		spr[SPR_SRR0] += 4;
		cpu->cd.ppc.fpscr = 0;
		run(0x700, cpu->cd.ppc.msr);
		cpu->cd.ppc.fpscr = fpscr;
		CHECK_EQ(cpu->pc, addr + 4);
		CHECK_EQ(cpu->cd.ppc.msr, msr);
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


/*  Where exceptions which need address translation are tested. The area isn't
    mapped by the default BATs, nor by the (empty) page tables.  */
#define	UNMAPPED	0x50000000

#define	SC		0x44000002
#define	FADD		0xfc22182a	/*  fadd f1,f2,f3  */
#define	LFS		0xc0240000	/*  lfs f1,0(r4)  */
#define	LFSX		0x7c242c2e	/*  lfsx f1,r4,r5  */
#define	LWZ		0x80c40000	/*  lwz r6,0(r4)  */
#define	STW		0x90c40000	/*  stw r6,0(r4)  */
#define	TRAP		0x7fe00008
#define	BLR		0x4e800020
#define	LWARX		0x7cc42828	/*  lwarx r6,r4,r5  */
#define	STWCX		0x7cc4292d	/*  stwcx. r6,r4,r5  */
#define	LDARX		0x7cc428a8
#define	STDCX		0x7cc429ad

/*  The causes of an ISI, in SRR1 (6.4.4, table 6-10):  */
#define	ISI_NOTFOUND	0x40000000
#define	ISI_NOEXEC	0x10000000
#define	ISI_PROTECT	0x08000000


/*  The bits of the MSR which the CPU has, except for IP and LE:  */
static uint64_t all_msr_bits(void)
{
	uint64_t bits = PPC_MSR_EE | PPC_MSR_PR | PPC_MSR_FP | PPC_MSR_ME |
	    PPC_MSR_FE0 | PPC_MSR_SE | PPC_MSR_FE1 | PPC_MSR_IR | PPC_MSR_DR;

	if (strcmp(cpu->name, "PPC601") == 0)
		return bits;

	bits |= PPC_MSR_BE;	/*  DE on the 405  */

	/*  405 (5.5.1 in its manual): AP, APE, WE, CE  */
	if (strcmp(cpu->name, "PPC405GP") == 0)
		return bits | 0x020e0000;

	bits |= 0x40000 /*  POW  */ | PPC_MSR_ILE | PPC_MSR_RI;
	return cpu->is_32bit ? bits : bits | PPC_MSR_SF;
}


/*
 *  Runs iword at CODE, in state msr, which should cause exception nr. cause are
 *  the bits which it sets in SRR1, and offset is what is added to the address of
 *  the instruction in SRR0.
 *
 *  The MSR (table 6-6 in both editions): ILE and ME aren't changed. On a 64-bit
 *  CPU, SF is set. Everything else is cleared.
 *
 *  SRR1 (6.4.x): bits 1-4 and 10-15 (33-36 and 42-47 of a 64-bit CPU) are the
 *  cause, and the rest is copied from the MSR.
 */
static void test_exception(const char *name, int nr, uint32_t iword,
	uint64_t msr, uint32_t cause, int offset)
{
	const uint64_t cause_bits = 0x783f0000;
	uint64_t srr1 = (msr & ~cause_bits) | cause, srr0 = CODE + offset;
	uint64_t new_msr = msr & (PPC_MSR_ILE | PPC_MSR_ME);
	uint64_t *spr = cpu->cd.ppc.spr;
	uint64_t gpr6 = cpu->cd.ppc.gpr[6];
	int i, failed = unit_n_failed;

	if (!cpu->is_32bit)
		new_msr |= PPC_MSR_SF;

	/*  405 (tables 5-7 to 5-15 in its manual): SRR1 is a copy of the MSR,
	    and CE, ME, and DE aren't changed.  */
	if (strcmp(cpu->name, "PPC405GP") == 0) {
		srr1 = msr | cause;
		new_msr = msr & (0x20000 | PPC_MSR_ME | 0x200);
	}

	/*  603 TLB misses. (Its manual isn't at hand, so this is only what the
	    emulator has always done: CR0 is in SRR1, and TGPR is set.)  */
	if (nr >= 0x10 && nr <= 0x12) {
		srr1 = (msr & 0xffff) | 0xa0000000;
		new_msr |= PPC_MSR_TGPR;
	}

	put(CODE, iword);
	put(CODE + 4, B_SELF);
	put(nr * 0x100, B_SELF);
	cpu->cd.ppc.cr = 0xa5a5a5a5;
	spr[SPR_SRR0] = spr[SPR_SRR1] = 0x5555;
	run(CODE, msr);

	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, nr * 0x100);
	CHECK_EQ(spr[SPR_SRR0], srr0);
	CHECK_EQ(spr[SPR_SRR1], srr1);
	CHECK_EQ(cpu->cd.ppc.msr, new_msr);
	CHECK_EQ(cpu->cd.ppc.gpr[6], gpr6);
	CHECK_EQ(cpu->cd.ppc.cr, 0xa5a5a5a5);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s, msr 0x%" PRIx64 "\n", cpu->name, name,
		    msr);

	/*  Swap back the temporary registers of the 603:  */
	if (nr >= 0x10 && nr <= 0x12)
		for (i = 0; i < 4; i++) {
			uint64_t tmp = cpu->cd.ppc.gpr[i];
			cpu->cd.ppc.gpr[i] = cpu->cd.ppc.tgpr[i];
			cpu->cd.ppc.tgpr[i] = tmp;
		}
}


/*  A load or store with reservation which fails: the register, CR0, and the
    reservation stay as they were.  */
static void test_reserved_access(uint64_t msr)
{
	int is_603 = strncmp(cpu->name, "PPC603", 6) == 0;
	int i, n = cpu->is_32bit ? 1 : 2;

	for (i = 0; i < n; i++) {
		cpu->cd.ppc.ll_bit = 0;
		test_exception("lwarx or ldarx", is_603 ? 0x11 :
		    PPC_EXCEPTION_DSI, i ? LDARX : LWARX, msr, 0, 0);
		CHECK_EQ(cpu->cd.ppc.ll_bit, 0);
		if (!is_603)
			CHECK_EQ(cpu->cd.ppc.spr[SPR_DSISR], 0x40000000);

		cpu->cd.ppc.ll_bit = 1;
		cpu->cd.ppc.ll_addr = UNMAPPED;
		test_exception("stwcx. or stdcx.", is_603 ? 0x12 :
		    PPC_EXCEPTION_DSI, i ? STDCX : STWCX, msr, 0, 0);
		CHECK_EQ(cpu->cd.ppc.ll_bit, 1);
		if (!is_603)
			CHECK_EQ(cpu->cd.ppc.spr[SPR_DSISR], 0x42000000);
	}
}


/*  Each type of exception that the emulator has, each time with one MSR bit
    which is different from the others, and with all of them.  */
static void test_exception_types(void)
{
	const uint64_t all = all_msr_bits();
	const uint64_t ee = PPC_MSR_EE, fp = PPC_MSR_FP;
	const uint64_t ir = PPC_MSR_IR, dr = PPC_MSR_DR;
	uint64_t *spr = cpu->cd.ppc.spr;
	int bit, inv, is_603 = strncmp(cpu->name, "PPC603", 6) == 0;

	/*  Translation is on in user mode too. 64-bit CPUs have no BATs, and the
	    emulator can't translate anything there, so an instruction can only
	    run with IR = 0.  */
	uint64_t runnable = cpu->is_32bit ? all : all & ~ir;

	spr[SPR_IBAT0U] |= 1;
	spr[SPR_DBAT0U] |= 1;

	for (bit = -1; bit < 64; bit++)
	    for (inv = 0; inv <= 1; inv++) {
		uint64_t one = bit < 0 ? 0 : 1ULL << bit;
		uint64_t msr = inv ? all & ~one : all & one;
		uint64_t m = msr & runnable;

		if (bit >= 0 && !(all & one))
			continue;

		cpu->cd.ppc.gpr[4] = UNMAPPED;
		cpu->cd.ppc.gpr[5] = 0;
		cpu->cd.ppc.gpr[6] = 0x1234;

		test_exception("sc", PPC_EXCEPTION_SC, SC, m, 0, 4);
		test_exception("trap", PPC_EXCEPTION_PRG, TRAP, m, SRR1_TRAP,
		    0);
		test_exception("illegal", PPC_EXCEPTION_PRG, 0, m, SRR1_ILLEGAL,
		    0);

		if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP)) {
			test_exception("fadd", PPC_EXCEPTION_FPU, FADD, m & ~fp,
			    0, 0);
			test_exception("lfs", PPC_EXCEPTION_FPU, LFS, m & ~fp,
			    0, 0);
			test_exception("lfsx", PPC_EXCEPTION_FPU, LFSX, m & ~fp,
			    0, 0);
		}

		/*  Interrupts are taken before the first instruction:  */
		cpu->cd.ppc.irq_asserted = 1;
		test_exception("external", PPC_EXCEPTION_EI, NOP, m | ee, 0, 0);
		cpu->cd.ppc.irq_asserted = 0;
		if (!(cpu->cd.ppc.cpu_type.flags & PPC_NO_DEC)) {
			cpu->cd.ppc.dec_intr_pending = 1;
			test_exception("decrementer", PPC_EXCEPTION_DEC, NOP,
			    m | ee, 0, 0);
			CHECK_EQ(cpu->cd.ppc.dec_intr_pending, 0);
		}

		test_exception("load", is_603 ? 0x11 : PPC_EXCEPTION_DSI, LWZ,
		    m | dr, 0, 0);
		if (!is_603) {
			CHECK_EQ(spr[SPR_DAR], UNMAPPED);
			CHECK_EQ(spr[SPR_DSISR], 0x40000000);
		}
		test_exception("store", is_603 ? 0x12 : PPC_EXCEPTION_DSI, STW,
		    m | dr, 0, 0);
		if (!is_603)
			CHECK_EQ(spr[SPR_DSISR], 0x42000000);

		test_reserved_access(m | dr);

		/*  A jump to an unmapped address:  */
		spr[SPR_LR] = UNMAPPED;
		if (cpu->is_32bit)
			test_exception("fetch", is_603 ? 0x10 :
			    PPC_EXCEPTION_ISI, BLR, m | ir, ISI_NOTFOUND,
			    UNMAPPED - CODE);
		else
			test_exception("fetch", PPC_EXCEPTION_ISI, NOP,
			    msr | ir, ISI_NOTFOUND, 0);
	    }
}


/*  wrteei (405) and mtmsr set MSR[EE], and a pending interrupt is then taken
    after the instruction.  */
static void test_enable_interrupts(const char *name, uint32_t enable,
	uint32_t disable)
{
	const uint64_t other = PPC_MSR_ME;
	int i, failed = unit_n_failed;

	/*  In the middle, and at the end of a page:  */
	for (i = 0; i < 2; i++) {
		uint64_t addr = CODE + (i ? 0xffc : 0x100);

		put(addr, enable);
		put(addr + 4, B_SELF);
		put(CODE, B_SELF);
		cpu->cd.ppc.gpr[4] = other | PPC_MSR_EE;
		cpu->cd.ppc.gpr[5] = other;

		/*  Nothing is pending:  */
		run(addr, other);
		CHECK_EQ(cpu->pc, addr + 4);
		CHECK_EQ(cpu->cd.ppc.msr, other | PPC_MSR_EE);

		cpu->cd.ppc.irq_asserted = 1;
		run(addr, other);
		cpu->cd.ppc.irq_asserted = 0;
		CHECK_EQ(cpu->pc, 0x500);
		CHECK_EQ(cpu->cd.ppc.spr[SPR_SRR0], addr + 4);
		CHECK_EQ(cpu->cd.ppc.spr[SPR_SRR1], other | PPC_MSR_EE);
		CHECK_EQ(cpu->cd.ppc.msr & ~PPC_MSR_SF, other);

		put(addr, disable);
		run(addr, other | PPC_MSR_EE);
		CHECK_EQ(cpu->pc, addr + 4);
		CHECK_EQ(cpu->cd.ppc.msr, other);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s\n", cpu->name, name);
}


/*
 *  The handler of an exception runs without address translation, and what it
 *  does must not be confused with the program, which has another page at the same
 *  virtual address as the exception vectors and data.
 */
static void test_relocation(int with_mtmsr)
{
	const uint32_t phys = 0x40000;
	const uint64_t msr = PPC_MSR_IR | PPC_MSR_DR | PPC_MSR_ME;
	uint64_t *spr = cpu->cd.ppc.spr;
	uint64_t old_ibat0l = spr[SPR_IBAT0L], old_dbat0l = spr[SPR_DBAT0L];
	uint32_t pa;
	int failed = unit_n_failed;

	/*  Virtual 0 to 0x1ffff is at phys:  */
	spr[SPR_IBAT0U] = spr[SPR_DBAT0U] = 0x00000003;
	spr[SPR_IBAT0L] = spr[SPR_DBAT0L] = phys | 2;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	put(0, 0x11111111);
	put(phys, 0x22222222);
	put(phys + 0xc00, B_SELF);

	/*  lwz r7,0(r4); sc; lwz r10,0(r4); b .  */
	pa = phys + 0xe00;
	put(pa, 0x80e40000);
	put(pa + 4, SC);
	put(pa + 8, 0x81440000);
	put(pa + 12, B_SELF);

	pa = 0xc00;
	put(pa, 0x81040000);			/*  lwz r8,0(r4)  */
	if (with_mtmsr) {
		/*  Read the data of the program:  */
		put(pa += 4, 0x7d600124);	/*  mtmsr r11  */
		put(pa += 4, 0x81240000);	/*  lwz r9,0(r4)  */
		put(pa += 4, 0x7d800124);	/*  mtmsr r12  */
	}
	put(pa += 4, 0x81a40000);		/*  lwz r13,0(r4)  */
	put(pa + 4, RFI);

	memset(&cpu->cd.ppc.gpr[4], 0, 10 * sizeof(uint64_t));
	cpu->cd.ppc.gpr[11] = PPC_MSR_DR | PPC_MSR_ME;
	cpu->cd.ppc.gpr[12] = PPC_MSR_ME;
	run(0xe00, msr);

	CHECK_EQ(cpu->pc, 0xe0c);
	CHECK_EQ(cpu->cd.ppc.msr, msr);
	CHECK_EQ(cpu->cd.ppc.gpr[7], 0x22222222);
	CHECK_EQ(cpu->cd.ppc.gpr[8], 0x11111111);
	if (with_mtmsr)
		CHECK_EQ(cpu->cd.ppc.gpr[9], 0x22222222);
	CHECK_EQ(cpu->cd.ppc.gpr[13], 0x11111111);
	CHECK_EQ(cpu->cd.ppc.gpr[10], 0x22222222);

	if (unit_n_failed != failed)
		printf("    ^ %s: address translation, %i\n", cpu->name,
		    with_mtmsr);

	spr[SPR_IBAT0U] = spr[SPR_DBAT0U] = 0x00001fff;
	spr[SPR_IBAT0L] = old_ibat0l;
	spr[SPR_DBAT0L] = old_dbat0l;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*
 *  Access rights: the segment register (its Ks and Kp bits select the key for
 *  the supervisor and the user mode) and the PP bits of a page, or a BAT. (7.4.4,
 *  7.5.4, and tables 6-9 and 6-10 in the 32-bit edition.)
 */
#define	PAGE_TABLE	0x100000	/*  64 KB  */
#define	PAGE_PHYS	0x60000
#define	PTE_GUARDED	0x8

#define	SR_KS		0x40000000
#define	SR_KP		0x20000000
#define	SR_N		0x10000000
#define	SR_T		0x80000000

/*  Maps the page at UNMAPPED, or nothing if pp < 0:  */
static void map_page(uint32_t sr, int pp)
{
	const uint32_t vsid = 0x123;
	uint32_t hash = vsid ^ (UNMAPPED >> 12 & 0xffff);
	uint32_t pte = PAGE_TABLE + ((hash & 0x3ff) << 6);

	cpu->cd.ppc.spr[SPR_SDR1] = PAGE_TABLE;
	cpu->cd.ppc.sr[UNMAPPED >> 28] = sr | vsid;
	put(pte, pp < 0 ? 0 : 0x80000000 | (vsid << 7) |
	    (UNMAPPED >> 22 & 0x3f));
	put(pte + 4, PAGE_PHYS | pp);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  Fetches from, loads from, and stores to UNMAPPED. The arguments are the SRR1
    and DSISR bits, or 0 if the access is permitted.  */
static void test_access(const char *name, uint64_t msr, uint32_t fetch,
	uint32_t load, uint32_t store)
{
	int is_603 = strncmp(cpu->name, "PPC603", 6) == 0;
	int i, failed = unit_n_failed;
	uint64_t *spr = cpu->cd.ppc.spr;

	msr |= PPC_MSR_ME;
	put(PAGE_PHYS, B_SELF);
	put(0x300, B_SELF);
	put(0x400, B_SELF);
	spr[SPR_LR] = UNMAPPED;
	cpu->cd.ppc.gpr[4] = UNMAPPED;

	if (fetch != 0) {
		test_exception("fetch", is_603 && fetch == ISI_NOTFOUND ?
		    0x10 : PPC_EXCEPTION_ISI, BLR, msr | PPC_MSR_IR, fetch,
		    UNMAPPED - CODE);
	} else {
		put(CODE, BLR);
		run(CODE, msr | PPC_MSR_IR);
		CHECK_EQ(cpu->pc, UNMAPPED);
	}

	/*  Twice, since the second access can use the translation caches.
	    lwz r6,0(r4); lwz r6,0(r4); b .  */
	for (i = 0; i < 2; i++) {
		uint32_t dsisr = i ? store : load;

		if (dsisr != 0) {
			cpu->cd.ppc.spr[SPR_DSISR] = 0;
			test_exception(i ? "store" : "load",
			    is_603 && dsisr & 0x40000000 ? 0x11 + i :
			    PPC_EXCEPTION_DSI, i ? STW : LWZ, msr |
			    PPC_MSR_DR, 0, 0);
			if (!is_603 || !(dsisr & 0x40000000)) {
				CHECK_EQ(spr[SPR_DSISR], dsisr);
				CHECK_EQ(spr[SPR_DAR], UNMAPPED);
			}
			continue;
		}
		put(PAGE_PHYS, 0x1234567);
		put(CODE, i ? STW : LWZ);
		put(CODE + 4, i ? STW : LWZ);
		put(CODE + 8, B_SELF);
		cpu->cd.ppc.gpr[6] = 0x7654321;
		run(CODE, msr | PPC_MSR_DR);
		CHECK_EQ(cpu->pc, CODE + 8);
		cpu->cd.ppc.gpr[6] = 0;
		put(CODE, LWZ);
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.gpr[4] = PAGE_PHYS;
		run(CODE, PPC_MSR_ME);
		CHECK_EQ(cpu->cd.ppc.gpr[6], i ? 0x7654321 : 0x1234567);
		cpu->cd.ppc.gpr[4] = UNMAPPED;
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s, msr 0x%" PRIx64 "\n", cpu->name, name,
		    msr);
}


static void test_access_rights(void)
{
	const uint32_t miss = 0x40000000, prot = 0x08000000, st = 0x02000000;
	const uint32_t sprot = prot | st;
	uint64_t *spr = cpu->cd.ppc.spr;
	uint64_t old_u = spr[SPR_IBAT0U];
	int user, pp;

	/*  CODE and the exception vectors are always accessible:  */
	spr[SPR_IBAT0U] = 0x00001fff;

	test_access("no page", 0, ISI_NOTFOUND, miss, miss | st);

	for (user = 0; user <= 1; user++) {
		uint64_t msr = user ? PPC_MSR_PR : 0;
		uint32_t key = user ? SR_KP : SR_KS;

		/*  Nothing is there; and other causes for not executing:  */
		map_page(0, -1);
		test_access("no page", msr, ISI_NOTFOUND, miss, miss | st);
		map_page(SR_N, -1);
		test_access("no-execute, no page", msr, ISI_NOEXEC, miss,
		    miss | st);
		map_page(SR_N, 2);
		test_access("no-execute", msr, ISI_NOEXEC, 0, 0);
		map_page(SR_N | key, 0);
		test_access("no-execute, no access", msr, ISI_NOEXEC, prot,
		    sprot);
		map_page(0, 2 | PTE_GUARDED);
		test_access("guarded", msr, ISI_NOEXEC, 0, 0);

		/*  Table 7-13, with the key 0, and 1:  */
		for (pp = 0; pp < 4; pp++) {
			map_page(SR_KS ^ SR_KP ^ key, pp);
			test_access("key 0", msr, 0, 0, pp == 3 ? sprot : 0);
			map_page(key, pp);
			test_access("key 1", msr, pp == 0 ? ISI_PROTECT : 0,
			    pp == 0 ? prot : 0, pp == 2 ? 0 : sprot);
		}

		/*  A BAT has priority over the page table:  */
		map_page(0, 2);
		for (pp = 0; pp < 4; pp++) {
			spr[SPR_IBAT2U] = spr[SPR_DBAT2U] = UNMAPPED | 3;
			spr[SPR_IBAT2L] = spr[SPR_DBAT2L] = pp;
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
			if (pp == 0)
				test_access("BAT, no access", msr, ISI_PROTECT,
				    prot, sprot);
			else if (pp != 2) {
				test_exception("BAT, store", PPC_EXCEPTION_DSI,
				    STW, msr | PPC_MSR_DR, 0, 0);
				CHECK_EQ(spr[SPR_DSISR], sprot);
			}
		}
		spr[SPR_IBAT2U] = spr[SPR_DBAT2U] = 0;
	}

	spr[SPR_IBAT0U] = old_u;
	cpu->cd.ppc.sr[UNMAPPED >> 28] = 0;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  A change of only MSR[PR] with mtmsr changes the access rights:  */
static void test_user_mode(void)
{
	int i;
	uint64_t old_u = cpu->cd.ppc.spr[SPR_IBAT0U];

	cpu->cd.ppc.spr[SPR_IBAT0U] = 0x00001fff;
	for (i = 0; i < 2; i++) {
		/*  Only the supervisor can read, or write, this page:  */
		map_page(SR_KP, i ? 1 : 0);
		put(PAGE_PHYS, 0x1234567);
		put(0x300, B_SELF);

		/*  lwz r7,0(r4); stw r7,0(r4); mtmsr r8; then one which
		    fails  */
		put(CODE, 0x80e40000);
		put(CODE + 4, 0x90e40000);
		put(CODE + 8, 0x7d000124);
		put(CODE + 12, i ? 0x90e40000 : 0x81240000);
		put(CODE + 16, B_SELF);
		cpu->cd.ppc.gpr[4] = UNMAPPED;
		cpu->cd.ppc.gpr[7] = 0;
		cpu->cd.ppc.gpr[8] = PPC_MSR_ME | PPC_MSR_PR | PPC_MSR_IR |
		    PPC_MSR_DR;
		cpu->cd.ppc.gpr[9] = 0;
		run(CODE, PPC_MSR_ME | PPC_MSR_IR | PPC_MSR_DR);
		CHECK_EQ(cpu->cd.ppc.gpr[7], 0x1234567);
		CHECK_EQ(cpu->pc, 0x300);
		CHECK_EQ(cpu->cd.ppc.spr[SPR_SRR0], CODE + 12);
		CHECK_EQ(cpu->cd.ppc.spr[SPR_DSISR], i ? 0x0a000000 :
		    0x08000000);
		CHECK_EQ(cpu->cd.ppc.gpr[9], 0);
	}
	cpu->cd.ppc.spr[SPR_IBAT0U] = old_u;
	cpu->cd.ppc.sr[UNMAPPED >> 28] = 0;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  rfi[d] returns to the mode which the CPU was in, even though the handler of a
    64-bit CPU always runs in 64-bit mode.  */
static void test_return_mode(const char *name, uint32_t iword)
{
	int i, failed = unit_n_failed;

	for (i = 0; i < 2; i++) {
		uint64_t msr = PPC_MSR_ME | (i ? PPC_MSR_SF : 0);

		put(CODE, SC);
		put(CODE + 4, B_SELF);
		put(0xc00, iword);
		run(CODE, msr);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.msr, msr);
	}
	put(0xc00, B_SELF);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s\n", cpu->name, name);
}


/*
 *  Enabled floating-point exceptions: the Program exception is taken if FE0 or
 *  FE1 is set (table 3-11 in the 64-bit edition, and 3.3.6). The result depends
 *  only on the FPSCR.
 */
#define	SRR1_FP		0x00100000	/*  bit 11, or 43  */
#define	SRR1_NEXT	0x00010000	/*  bit 15, or 47  */
static void test_fp_exceptions(void)
{
	const uint64_t one = 0x3ff0000000000000ULL, old = 0x123456789ULL;
	const uint64_t snan = 0x7ff0000000000001ULL;
	const uint64_t inf = 0x7ff0000000000000ULL;
	const struct {
		const char	*name;
		uint32_t	iword;
		uint64_t	b;
		uint32_t	fpscr;
		int		enabled;
		uint64_t	result;
	} ops[] = {
		{ "fdiv by zero",  0xfc811024, 0, 0x10, 1, old },
		{ "fdivs by zero", 0xec811024, 0, 0x10, 1, old },
		{ "fdiv by zero",  0xfc811024, 0, 0xe8, 0, inf },
		{ "fadd, SNaN",	   0xfc81102a, snan, 0x80, 1, old },
		{ "fsubs, SNaN",   0xec811028, snan, 0x78, 0, snan | 1ULL << 51 },
		{ "fadd, inexact", 0xfc81102a, 1, 0x8, 1, one },
		{ "fadd, inexact", 0xfc81102a, 1, 0xf0, 0, one },
		{ "fmul, tiny",	   0xfc8100b2, 1, 0x20, 1,
		    0x5cd0000000000000ULL },
		{ "fmadd, SNaN",   0xfc8110ba, snan, 0x80, 1, old },
		{ "fmsub, SNaN",   0xfc8110b8, snan, 0x80, 1, old },
		{ "frsp, SNaN",	   0xfc801018, snan, 0x80, 1, old },
		{ "fctiwz, inf",   0xfc80101e, inf, 0x80, 1, old },
		{ "fcmpu, SNaN",   0xfc011000, snan, 0x80, 1, old },
		{ "fcmpo, inf",	   0xfc011040, inf, 0x80, 0, old },
		{ "mtfsf",	   0xfdfe158e, 0x01000080, 0, 1, old },
	};
	const uint64_t sf = cpu->is_32bit ? 0 : PPC_MSR_SF;
	uint64_t *spr = cpu->cd.ppc.spr;
	size_t i;
	int failed;

	for (i = 0; i < 4 * sizeof(ops) / sizeof(ops[0]); i++) {
		const int e = i / 4;
		uint64_t msr = sf | PPC_MSR_ME | PPC_MSR_FP |
		    (i & 1 ? PPC_MSR_FE0 : 0) | (i & 2 ? PPC_MSR_FE1 : 0);

		failed = unit_n_failed;
		cpu->cd.ppc.fpr[1] = one;
		cpu->cd.ppc.fpr[2] = ops[e].b;
		cpu->cd.ppc.fpr[4] = old;
		cpu->cd.ppc.fpscr = ops[e].fpscr;
		test_one(ops[e].name, ops[e].iword, CODE, msr,
		    ops[e].enabled && i & 3 ? SRR1_FP : 0);
		CHECK_EQ(cpu->cd.ppc.fpr[4], ops[e].result);
		CHECK_EQ(cpu->cd.ppc.fpscr >> 30 & 1, ops[e].enabled);
		if (unit_n_failed != failed)
			printf("    ^ %s: %s, %i\n", cpu->name, ops[e].name,
			    (int) i & 3);
	}

	/*  If the exception was ignored, then mtmsr or rfi causes it later.
	    SRR0 is the next instruction then (table 6-16).  */
	for (i = 0; i < 2; i++) {
		uint64_t msr = sf | PPC_MSR_ME | PPC_MSR_FP | PPC_MSR_FE1;

		failed = unit_n_failed;
		put(CODE, i ? RFI : 0x7c800124);	/*  mtmsr r4  */
		put(CODE + 4, B_SELF);
		put(0x700, B_SELF);
		cpu->cd.ppc.gpr[4] = msr;
		spr[SPR_SRR0] = CODE + 4;
		spr[SPR_SRR1] = msr;
		cpu->cd.ppc.fpscr = 0;
		run(CODE, sf | PPC_MSR_ME);
		CHECK_EQ(cpu->pc, CODE + 4);

		spr[SPR_SRR0] = CODE + 4;
		spr[SPR_SRR1] = msr;
		cpu->cd.ppc.fpscr = 0xe1000080;
		run(CODE, sf | PPC_MSR_ME);
		CHECK_EQ(cpu->pc, 0x700);
		CHECK_EQ(spr[SPR_SRR0], CODE + 4);
		CHECK_EQ(spr[SPR_SRR1], msr | SRR1_FP | SRR1_NEXT);
		cpu->cd.ppc.fpscr = 0;
		if (unit_n_failed != failed)
			printf("    ^ %s: %s enables FP exceptions\n",
			    cpu->name, i ? "rfi" : "mtmsr");
	}
}


static void test_cpu_exceptions(const char *cpu_name)
{
	if (!ppc_new_cpu(cpu_name))
		return;

	test_exception_types();
	test_enable_interrupts("mtmsr", 0x7c800124, 0x7ca00124);
	if (strcmp(cpu_name, "PPC405GP") == 0)
		test_enable_interrupts("wrteei", 0x7c008146, 0x7c000146);

	if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP))
		test_fp_exceptions();

	if (cpu->is_32bit) {
		test_relocation(0);
		test_relocation(1);
		test_access_rights();
		test_user_mode();
	} else {
		test_return_mode("rfi", RFI);
		test_return_mode("rfid", 0x4c000024);
	}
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
		test_places("sld", 0x7c000036, SRR1_ILLEGAL);
		test_places("sld.", 0x7c000037, SRR1_ILLEGAL);
		test_places("stdx", 0x7c00012a, SRR1_ILLEGAL);
		test_places("stdux", 0x7c04016a, SRR1_ILLEGAL);
		test_places("ldarx", 0x7c0000a8, SRR1_ILLEGAL);
		test_places("stdcx.", 0x7c0001ad, SRR1_ILLEGAL);
		test_places("mtmsrd", 0x7c000164, SRR1_ILLEGAL);
		test_places("rfid", 0x4c000024, SRR1_ILLEGAL);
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

	/*  Only the 405 has these:  */
	if (!is_405) {
		test_places("wrteei 0", 0x7c000146, SRR1_ILLEGAL);
		test_places("wrteei 1", 0x7c008146, SRR1_ILLEGAL);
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

	test_cpu_exceptions("PPC405GP");
	test_cpu_exceptions("PPC601");
	test_cpu_exceptions("PPC603");
	test_cpu_exceptions("PPC750");
	test_cpu_exceptions("MPC7400");
	test_cpu_exceptions("PPC620");
	test_cpu_exceptions("PPC970");

	return unit_result();
}
