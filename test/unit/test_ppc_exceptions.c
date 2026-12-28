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


extern bool single_step;

#define	RA		4
#define	RB		5

#define	SRR1_ILLEGAL	0x00080000	/*  bit 12, or 44 of a 64-bit CPU  */
#define	SRR1_PRIV	0x00040000	/*  bit 13, or 45  */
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
	int is_405 = strcmp(cpu->name, "PPC405GP") == 0;
	int failed = unit_n_failed;
	uint32_t fpscr;

	put(addr, iword);
	put(addr + 4, B_SELF);
	put(0x700, B_SELF);
	spr[SPR_SRR0] = spr[SPR_SRR1] = 0x5555;
	if (is_405)
		spr[SPR_ESR] = 0xfe808000;
	run(addr, msr);
	fpscr = cpu->cd.ppc.fpscr;

	CHECK(cpu->running);
	if (cause != 0) {
		/*  6.4.7 (32-bit), 6.4.9 (64-bit):  */
		CHECK_EQ(cpu->pc, 0x700);
		CHECK_EQ(spr[SPR_SRR0], addr);
		if (is_405) {
			/*  The cause is in ESR. The old value of its highest
			    bit is kept. (405 manual, 5.5.5.)  */
			CHECK_EQ(spr[SPR_SRR1], msr);
			CHECK_EQ(spr[SPR_ESR], 0x80000000 |
			    (cause == SRR1_TRAP ? 0x02000000 :
			    cause == SRR1_PRIV ? 0x04000000 : 0x08000000));
		} else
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
static void test_unimplemented(const char *name, uint32_t iword, uint64_t msr)
{
	int failed = unit_n_failed;

	put(CODE, iword);
	put(CODE + 4, B_SELF);
	run(CODE, PPC_MSR_FP | msr);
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


/*  The exception which is caused by an access to an address that isn't mapped: the
    vector of a TLB miss on the 405, and the number otherwise.  */
#define	FETCH	0
#define	LOAD	1
#define	STORE	2
static int miss_nr(int access)
{
	if (strncmp(cpu->name, "PPC603", 6) == 0)
		return 0x10 + access;
	if (strcmp(cpu->name, "PPC405GP") == 0)
		return access == FETCH ? 0x1200 : 0x1100;
	return access == FETCH ? PPC_EXCEPTION_ISI : PPC_EXCEPTION_DSI;
}


/*  What such an exception tells about a data access to UNMAPPED. (405 manual, tables
    5-7 and 5-20; the 603 is tested elsewhere.)  */
static void check_miss(int access)
{
	uint64_t *spr = cpu->cd.ppc.spr;

	if (strncmp(cpu->name, "PPC603", 6) == 0)
		return;
	if (strcmp(cpu->name, "PPC405GP") == 0) {
		CHECK_EQ(spr[SPR_DEAR], UNMAPPED);
		CHECK_EQ(spr[SPR_ESR] & 0x7fffffff, access == STORE ?
		    0x00800000 : 0);
		return;
	}
	CHECK_EQ(spr[SPR_DAR], UNMAPPED);
	CHECK_EQ(spr[SPR_DSISR], access == STORE ? 0x42000000 : 0x40000000);
}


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
	if (cpu->cd.ppc.cpu_type.altivec)
		bits |= PPC_MSR_VEC;
	return cpu->is_32bit ? bits : bits | PPC_MSR_SF;
}


/*
 *  Runs iword at CODE, in state msr, which should cause exception nr (or the one
 *  whose vector is at nr, if that is larger than 0x100). cause are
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
	uint32_t vector = nr < 0x100 ? nr * 0x100 : nr;
	int i, is_miss = nr >= 0x10 && nr <= 0x12;
	int failed = unit_n_failed;

	if (!cpu->is_32bit)
		new_msr |= PPC_MSR_SF;

	/*  405 (tables 5-7 to 5-15 in its manual): SRR1 is a copy of the MSR,
	    and CE, ME, and DE aren't changed.  */
	if (strcmp(cpu->name, "PPC405GP") == 0) {
		srr1 = msr | (nr == PPC_EXCEPTION_PRG ? 0 : cause);
		new_msr = msr & (0x20000 | PPC_MSR_ME | 0x200);
	}

	/*  603 TLB misses (table 4-4 in the 603e manual): CR0, the key, whether
	    it was a fetch, the way, and whether it was a store. gpr 0 to 3 are
	    replaced (table 2-1).  */
	if (is_miss) {
		uint32_t key = msr & PPC_MSR_PR ? 0x20000000 : 0x40000000;

		srr1 = (msr & 0x07c0ffff) | 0xa0000000;
		if (cpu->cd.ppc.sr[UNMAPPED >> 28] & key)
			srr1 |= 0x00080000;
		if (nr == 0x10)
			srr1 |= 0x00040000;
		if (nr == 0x12)
			srr1 |= 0x00010000;
		new_msr |= PPC_MSR_TGPR;
	}
	for (i = 0; i < 4; i++) {
		cpu->cd.ppc.gpr[i] = 0x100 + i;
		cpu->cd.ppc.tgpr[i] = 0x200 + i;
	}

	put(CODE, iword);
	put(CODE + 4, B_SELF);
	put(vector, B_SELF);
	cpu->cd.ppc.cr = 0xa5a5a5a5;
	spr[SPR_SRR0] = spr[SPR_SRR1] = 0x5555;
	run(CODE, msr);

	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, vector);
	CHECK_EQ(spr[SPR_SRR0], srr0);
	CHECK_EQ(spr[SPR_SRR1], srr1);
	CHECK_EQ(cpu->cd.ppc.msr, new_msr);
	CHECK_EQ(cpu->cd.ppc.gpr[6], gpr6);
	CHECK_EQ(cpu->cd.ppc.cr, 0xa5a5a5a5);
	for (i = 0; i < 4; i++)
		CHECK_EQ(cpu->cd.ppc.gpr[i], (is_miss ? 0x200U : 0x100U) + i);

	/*  rfi clears TGPR, whatever is in the same bit of SRR1 (WAY). (The next
	    instruction must not be traced.)  */
	if (is_miss) {
		msr &= ~(uint64_t) (PPC_MSR_SE | PPC_MSR_BE);
		put(vector, RFI);
		spr[SPR_SRR0] = CODE + 4;
		spr[SPR_SRR1] = (spr[SPR_SRR1] & ~(uint64_t) (PPC_MSR_SE |
		    PPC_MSR_BE)) | PPC_MSR_TGPR;
		run(vector, cpu->cd.ppc.msr);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.msr, msr & (0xffff | PPC_MSR_ILE));
		for (i = 0; i < 4; i++) {
			CHECK_EQ(cpu->cd.ppc.gpr[i], 0x100U + i);
			CHECK_EQ(cpu->cd.ppc.tgpr[i], 0x200U + i);
		}
		put(vector, B_SELF);
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s, msr 0x%" PRIx64 "\n", cpu->name, name,
		    msr);
}


/*  A load or store with reservation which fails: the register, CR0, and the
    reservation stay as they were.  */
static void test_reserved_access(uint64_t msr)
{
	int i, n = cpu->is_32bit ? 1 : 2;

	for (i = 0; i < n; i++) {
		cpu->cd.ppc.ll_bit = 0;
		test_exception("lwarx or ldarx", miss_nr(LOAD),
		    i ? LDARX : LWARX, msr, 0, 0);
		CHECK_EQ(cpu->cd.ppc.ll_bit, 0);
		check_miss(LOAD);

		cpu->cd.ppc.ll_bit = 1;
		cpu->cd.ppc.ll_addr = UNMAPPED;
		test_exception("stwcx. or stdcx.", miss_nr(STORE),
		    i ? STDCX : STWCX, msr, 0, 0);
		CHECK_EQ(cpu->cd.ppc.ll_bit, 1);
		check_miss(STORE);
	}
}


/*  Each type of exception that the emulator has, each time with one MSR bit
    which is different from the others, and with all of them.  */
static void test_exception_types(void)
{
	const uint64_t all = all_msr_bits();
	const uint64_t ee = PPC_MSR_EE, fp = PPC_MSR_FP;
	const uint64_t ir = PPC_MSR_IR, dr = PPC_MSR_DR;
	const uint64_t no_trace = ~(ee | PPC_MSR_SE | PPC_MSR_BE);
	uint64_t *spr = cpu->cd.ppc.spr;
	int bit, inv, is_405 = strcmp(cpu->name, "PPC405GP") == 0;

	/*  Translation is on in user mode too. 64-bit CPUs have no BATs, and the
	    emulator can't translate anything there, so an instruction can only
	    run with IR = 0.  */
	uint64_t runnable = cpu->is_32bit ? all : all & ~ir;

	spr[SPR_IBAT0U] |= 1;
	spr[SPR_DBAT0U] |= 1;
	if (is_405) {
		/*  16 MB, V; EX, WR; zone 0 is accessible in user mode:  */
		write_tlb_405(0, 0x000003c0, 0x00000300, 0);
		spr[SPR_ZPR] = 0x40000000;
	}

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

		test_exception("load", miss_nr(LOAD), LWZ, m | dr, 0, 0);
		check_miss(LOAD);
		test_exception("store", miss_nr(STORE), STW, m | dr, 0, 0);
		check_miss(STORE);

		test_reserved_access(m | dr);

		/*  A string of length zero causes no exception (6.4.3), other
		    than a Trace exception, see test_trace():  */
		spr[SPR_XER] = 0;
		test_one("lswx, 0 bytes", 0x7cc42c2a, CODE, (m | dr) & no_trace, 0);
		test_one("stswx, 0 bytes", 0x7cc42d2a, CODE, (m | dr) & no_trace, 0);
		spr[SPR_XER] = 1;
		test_exception("lswx, 1 byte", miss_nr(LOAD), 0x7cc42c2a,
		    m | dr, 0, 0);
		test_exception("stswx, 1 byte", miss_nr(STORE), 0x7cc42d2a,
		    m | dr, 0, 0);

		/*  A jump to an unmapped address:  */
		spr[SPR_LR] = UNMAPPED;
		if (cpu->is_32bit)
			test_exception("fetch", miss_nr(FETCH), BLR, m | ir,
			    is_405 ? 0 : ISI_NOTFOUND, UNMAPPED - CODE);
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
	if (strcmp(cpu->name, "PPC405GP") == 0)		/*  64 KB  */
		write_tlb_405(0, 0x000001c0, phys | 0x300, 0);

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


/*
 *  lswx and stswx of 16 bytes, where only the first 8 are on a page which is
 *  mapped. The instruction can be restarted after the handler has mapped the
 *  other page. (6.1.4; some of the bytes may have been stored already.)
 */
#define	LSWX		0x7cc42c2a	/*  lswx r6,r4,r5  */
#define	STSWX		0x7cc42d2a	/*  stswx r6,r4,r5  */
static void test_string_exception(void)
{
	const uint32_t vsid = 0x123, data = PAGE_PHYS + 0xff8;
	uint32_t pte = PAGE_TABLE + (((vsid ^ (UNMAPPED >> 12 & 0xffff) ^ 1) &
	    0x3ff) << 6);
	int is_603 = strncmp(cpu->name, "PPC603", 6) == 0;
	int store, i, failed = unit_n_failed;
	uint64_t *spr = cpu->cd.ppc.spr;

	for (store = 0; store <= 1; store++) {
		uint32_t vector = !is_603 ? 0x300 : store ? 0x1200 : 0x1100;

		put(pte, 0);
		map_page(0, 2);
		for (i = 0; i < 4; i++) {
			put(data + 4 * i, store ? 0 : 0x10111213 + i);
			cpu->cd.ppc.gpr[6 + i] = 0x20212223 + i;
		}
		put(CODE, store ? STSWX : LSWX);
		put(CODE + 4, B_SELF);
		put(vector, B_SELF);
		cpu->cd.ppc.gpr[4] = UNMAPPED;
		cpu->cd.ppc.gpr[5] = 0xff8;
		spr[SPR_XER] = 16;
		spr[SPR_DSISR] = 0;
		run(CODE, PPC_MSR_ME | PPC_MSR_DR);
		CHECK_EQ(cpu->pc, vector);
		CHECK_EQ(spr[SPR_SRR0], CODE);
		CHECK_EQ(spr[SPR_XER], 16);
		CHECK_EQ(cpu->cd.ppc.gpr[4], UNMAPPED);
		CHECK_EQ(cpu->cd.ppc.gpr[5], 0xff8);
		if (is_603) {
			CHECK_EQ(spr[SPR_DMISS],
			    UNMAPPED + 0x1000);
		} else {
			CHECK_EQ(spr[SPR_DAR], UNMAPPED + 0x1000);
			CHECK_EQ(spr[SPR_DSISR], store ? 0x42000000 :
			    0x40000000);
		}

		put(pte, 0x80000000 | (vsid << 7) | (UNMAPPED >> 22 & 0x3f));
		put(pte + 4, (PAGE_PHYS + 0x1000) | 0x180 | 2);
		put(vector, RFI);
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		run(vector, cpu->cd.ppc.msr);
		CHECK_EQ(cpu->pc, CODE + 4);
		for (i = 0; i < 4; i++) {
			unsigned char buf[4];

			cpu->memory_rw(cpu, cpu->mem, data + 4 * i, buf, 4,
			    MEM_READ, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
			CHECK_EQ(memory_readmax64(cpu, buf, 4),
			    (store ? 0x20212223U : 0x10111213U) + i);
			CHECK_EQ(cpu->cd.ppc.gpr[6 + i],
			    (store ? 0x20212223U : 0x10111213U) + i);
		}
		put(vector, B_SELF);
	}
	put(pte, 0);
	map_page(0, -1);
	cpu->cd.ppc.sr[UNMAPPED >> 28] = 0;

	if (unit_n_failed != failed)
		printf("    ^ %s: lswx or stswx\n", cpu->name);
}


/*
 *  601: lscbx of 16 bytes, where only the first 8 are on a page which is mapped.
 *  If one of these is the byte to be found, then there is no exception. (601
 *  manual, page 10-106.)
 */
static void test_lscbx_exception(void)
{
	const uint32_t data = PAGE_PHYS;
	uint64_t *spr = cpu->cd.ppc.spr;
	int match, i, failed = unit_n_failed;

	map_page(0, 2);
	put(data, 0x10111213);
	put(data + 4, 0x14151617);
	put(CODE, 0x7cc42a2b);		/*  lscbx. r6,r4,r5  */
	put(CODE + 4, B_SELF);
	put(0x300, B_SELF);

	for (match = 0; match <= 1; match++) {
		uint32_t xer = (match ? 0x1700 : 0x1800) | 16;

		for (i = 0; i < 4; i++)
			cpu->cd.ppc.gpr[6 + i] = 0x20212223 + i;
		/*  An access which crosses a page causes an Alignment exception
		    instead; see test_ppc_storage.c.  */
		cpu->cd.ppc.gpr[4] = UNMAPPED + (match ? 0 : 0x1000);
		cpu->cd.ppc.gpr[5] = 0;
		cpu->cd.ppc.cr = 0xa5a5a5a5;
		spr[SPR_XER] = xer;
		spr[SPR_DSISR] = 0;
		run(CODE, PPC_MSR_ME | PPC_MSR_DR);
		if (match) {
			CHECK_EQ(cpu->pc, CODE + 4);
			CHECK_EQ(spr[SPR_XER], 0x1708);
			CHECK_EQ(cpu->cd.ppc.cr, 0x25a5a5a5);
			CHECK_EQ(cpu->cd.ppc.gpr[6], 0x10111213);
			CHECK_EQ(cpu->cd.ppc.gpr[7], 0x14151617);
			continue;
		}
		CHECK_EQ(cpu->pc, 0x300);
		CHECK_EQ(spr[SPR_SRR0], CODE);
		CHECK_EQ(spr[SPR_DAR], UNMAPPED + 0x1000);
		CHECK_EQ(spr[SPR_DSISR], 0x40000000);
		CHECK_EQ(spr[SPR_XER], xer);
		CHECK_EQ(cpu->cd.ppc.cr, 0xa5a5a5a5);
		for (i = 0; i < 4; i++)
			CHECK_EQ(cpu->cd.ppc.gpr[6 + i], 0x20212223U + i);
	}
	map_page(0, -1);
	cpu->cd.ppc.sr[UNMAPPED >> 28] = 0;

	if (unit_n_failed != failed)
		printf("    ^ %s: lscbx\n", cpu->name);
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


/*  All floating-point instructions with primary opcodes 59 and 63, with Rc = 0
    and then 1 (if they have it). If MSR[FP] is 0, they do nothing but cause the
    exception. The 405 doesn't have any of them.  */
static void test_fp_unavailable(void)
{
	static const uint32_t ops[] = {
		0xfc81102a, 0xfc811028, 0xfc8100f2, 0xfc811024,	/*  fadd...  */
		0xec81102a, 0xec811028, 0xec8100f2, 0xec811024,
		0xfc8110f8, 0xfc8110fa, 0xfc8110fc, 0xfc8110fe,	/*  fmsub...  */
		0xec8110f8, 0xec8110fa, 0xec8110fc, 0xec8110fe,
		0xfc801018, 0xfc80101c, 0xfc80101e,	/*  frsp, fctiw[z]  */
		0xfc801090, 0xfc801050, 0xfc801210, 0xfc801110,	/*  fmr...  */
		0xfc80048e, 0xfdfe158e,			/*  mffs, mtfsf  */
		0xfce0004c, 0xfce0008c, 0xfc80110c,	/*  mtfsb1/0, mtfsfi  */
		0xfc80165c, 0xfc80165e, 0xfc80169c,	/*  fctid[z], fcfid  */
		0xfc80102c, 0xec80102c,			/*  fsqrt[s]  */
		0xfc840080, 0xfc011000, 0xfc011040	/*  mcrfs, fcmpu/o  */
	};
	/*  The first half are loads, and the second stores:  */
	static const uint32_t loadstore[] = {
		0xc0440000, 0xc4440000, 0x7c442c2e, 0x7c442c6e,	/*  lfs...  */
		0xc8440000, 0xcc440000, 0x7c442cae, 0x7c442cee,	/*  lfd...  */
		0xd0440000, 0xd4440000, 0x7c442d2e, 0x7c442d6e,	/*  stfs...  */
		0xd8440000, 0xdc440000, 0x7c442dae, 0x7c442dee,	/*  stfd...  */
	};
	const uint64_t sf = cpu->is_32bit ? 0 : PPC_MSR_SF;
	const int is_405 = cpu->cd.ppc.cpu_type.flags & PPC_NOFP;
	const int is_603 = strncmp(cpu->name, "PPC603", 6) == 0;
	size_t i, n = sizeof(ops) / sizeof(ops[0]);
	int j;

	/*  Loads and stores change neither the register nor rA if there is an
	    exception, which can also be a DSI:  */
	n = sizeof(loadstore) / sizeof(loadstore[0]);
	for (i = 0; i < n; i++) {
		uint64_t msr = sf | PPC_MSR_ME | PPC_MSR_DR;

		cpu->cd.ppc.gpr[4] = UNMAPPED;
		cpu->cd.ppc.gpr[5] = 0x10;
		cpu->cd.ppc.fpr[2] = 0x3ff0000000000002ULL;
		test_exception("fp load/store", is_405 ? PPC_EXCEPTION_PRG :
		    PPC_EXCEPTION_FPU, loadstore[i], msr,
		    is_405 ? SRR1_ILLEGAL : 0, 0);
		test_exception("fp load/store", is_405 ? PPC_EXCEPTION_PRG :
		    !is_603 ? PPC_EXCEPTION_DSI : i < n / 2 ? 0x11 : 0x12,
		    loadstore[i], msr | PPC_MSR_FP, is_405 ? SRR1_ILLEGAL : 0,
		    0);
		CHECK_EQ(cpu->cd.ppc.gpr[4], UNMAPPED);
		CHECK_EQ(cpu->cd.ppc.fpr[2], 0x3ff0000000000002ULL);
	}
	n = sizeof(ops) / sizeof(ops[0]);

	for (i = 0; i < 2 * n; i++) {
		uint32_t iword = ops[i / 2] | (i & 1);
		uint64_t msr = sf | PPC_MSR_ME;

		/*  The last three have no Rc, and only 64-bit CPUs have the five
		    before them:  */
		int illegal = is_405 || (i & 1 && i / 2 >= n - 3) ||
		    (cpu->is_32bit && i / 2 >= n - 8 && i / 2 < n - 3);

		cpu->cd.ppc.fpscr = 0x81000001;
		for (j = 0; j < 5; j++)
			cpu->cd.ppc.fpr[j] = 0x3ff0000000000001ULL + j;

		if (illegal) {
			test_exception("fp, illegal", PPC_EXCEPTION_PRG, iword,
			    msr, SRR1_ILLEGAL, 0);
			test_exception("fp, illegal", PPC_EXCEPTION_PRG, iword,
			    msr | PPC_MSR_FP, SRR1_ILLEGAL, 0);
		} else
			test_exception("fp unavailable", PPC_EXCEPTION_FPU,
			    iword, msr, 0, 0);

		CHECK_EQ(cpu->cd.ppc.fpscr, 0x81000001);
		for (j = 0; j < 5; j++)
			CHECK_EQ(cpu->cd.ppc.fpr[j], 0x3ff0000000000001ULL + j);
	}
	cpu->cd.ppc.fpscr = 0;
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

		/*  With Rc = 1, CR1 is changed even if there is an exception:  */
		{ "fdiv. by zero", 0xfc811025, 0, 0x10, 1, old },
		{ "fadds., SNaN",  0xec81102b, snan, 0x80, 1, old },
		{ "fadd., inexact", 0xfc81102b, 1, 0x8, 1, one },
		{ "fadd., inexact", 0xfc81102b, 1, 0xf0, 0, one },
		{ "fnmadds, SNaN", 0xec8110be, snan, 0x80, 1, old },
		{ "fnmadds., SNaN", 0xec8110bf, snan, 0x80, 1, old },
		{ "fnmsub., SNaN", 0xfc8110bd, snan, 0x80, 1, old },
		{ "fctiw, inf",	   0xfc80101c, inf, 0x80, 1, old },
		{ "fctiw., inf",   0xfc80101d, inf, 0x80, 1, old },
		{ "mtfsf.",	   0xfdfe158f, 0x01000080, 0, 1, old },

		/*  "Move to FPSCR" which sets FEX (3.3.6, 6.4.9):  */
		{ "mtfsb1 7",	   0xfce0004c, 0, 0x80, 1, old },
		{ "mtfsb1. 7",	   0xfce0004d, 0, 0x80, 1, old },
		{ "mtfsb1 24",	   0xff00004c, 0, 0xa1000000, 1, old },
		{ "mtfsb1 7",	   0xfce0004c, 0, 0x78, 0, old },
		{ "mtfsb1 1",	   0xfc20004c, 0, 0xf8, 0, old },
		{ "mtfsfi 1,1",	   0xfc80110c, 0, 0x80, 1, old },
		{ "mtfsfi. 1,1",   0xfc80110d, 0, 0x80, 1, old },
		{ "mtfsfi 1,1",	   0xfc80110c, 0, 0x70, 0, old },
		{ "mtfsfi 0,6",	   0xfc00610c, 0, 0xf8, 0, old },

		/*  mtfsb0 and mcrfs, which clear it:  */
		{ "mtfsb0 7",	   0xfce0008c, 0, 0xe1000080, 0, old },
		{ "mtfsb0 24",	   0xff00008c, 0, 0xe1000080, 0, old },
		{ "mcrfs 1,1",	   0xfc840080, 0, 0xe1000080, 0, old },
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
		cpu->cd.ppc.cr = 0xa5a5a5a5;
		test_one(ops[e].name, ops[e].iword, CODE, msr,
		    ops[e].enabled && i & 3 ? SRR1_FP : 0);
		if (ops[e].iword & 1)
			CHECK_EQ(cpu->cd.ppc.cr, 0xa0a5a5a5 |
			    (cpu->cd.ppc.fpscr >> 28) << 24);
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


static uint32_t mfspr(int rt, int spr)
{
	return 0x7c0002a6 | (rt << 21) | ((spr & 31) << 16) |
	    ((spr >> 5) << 11);
}


static uint32_t mtspr(int spr, int rs)
{
	return mfspr(rs, spr) | 0x100;
}


/*  Loads (or stores, or fetches) at addr on the 603, whose handlers load the TLB
    with pte. n is the number of TLB misses which are expected.  */
static void test_603_access(const char *name, uint32_t iword, uint32_t addr,
	uint32_t pte, int n)
{
	const uint64_t msr = PPC_MSR_ME | PPC_MSR_DR | PPC_MSR_IR;
	static int was_fetch;
	int i, failed = unit_n_failed;

	/*  The translation caches of the emulator don't tell data from
	    instructions, so they would hide a TLB miss:  */
	if (was_fetch != (iword == BLR))
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	was_fetch = iword == BLR;

	for (i = 0; i < 4; i++)
		cpu->cd.ppc.gpr[i] = 0x100 + i;
	cpu->cd.ppc.tgpr[1] = pte;
	cpu->cd.ppc.tgpr[2] = 0;
	cpu->cd.ppc.tgpr[3] = 0;

	put(CODE, iword);
	put(CODE + 4, B_SELF);
	cpu->cd.ppc.gpr[4] = addr;
	cpu->cd.ppc.gpr[6] = 0x1111;
	cpu->cd.ppc.spr[SPR_LR] = addr;
	run(CODE, msr);

	CHECK_EQ(cpu->pc, iword == BLR ? addr : CODE + 4);
	CHECK_EQ(cpu->cd.ppc.msr, msr);
	for (i = 0; i < 4; i++)
		CHECK_EQ(cpu->cd.ppc.gpr[i], 0x100U + i);
	CHECK_EQ(cpu->cd.ppc.tgpr[2], (uint64_t) n);
	if (iword == LWZ)
		CHECK_EQ(cpu->cd.ppc.gpr[6], pte == 0 ? 0x1111 : B_SELF);

	if (unit_n_failed != failed)
		printf("    ^ %s: %s\n", cpu->name, name);
}


/*
 *  The software TLB of the 603 (5.4.3 and 5.5.2 in the 603e manual): 2 * 32 sets
 *  of two entries. The page table is empty, so everything has to be loaded by the
 *  handlers.
 */
static void test_603_tlb(void)
{
	const uint32_t page = PAGE_PHYS | 0x100, changed = 0x80;
	const uint32_t same_set = UNMAPPED + 0x20000, third = UNMAPPED + 0x40000;
	uint64_t *spr = cpu->cd.ppc.spr;
	int i;

	map_page(0, -1);
	put(PAGE_PHYS, B_SELF);

	/*  The handlers: mfspr r0,DMISS (or IMISS); mtspr RPA,r1; tlbld (or
	    tlbli) r0; addi r2,r2,1; mfspr r3,SRR1; rfi  */
	for (i = 0; i <= 2; i++) {
		uint32_t vector = 0x1000 + i * 0x100;

		put(vector, mfspr(0, i == 0 ? SPR_IMISS : SPR_DMISS));
		put(vector + 4, mtspr(SPR_RPA, 1));
		put(vector + 8, i == 0 ? 0x7c0007e4 : 0x7c0007a4);
		put(vector + 12, 0x38420001);
		put(vector + 16, mfspr(3, SPR_SRR1));
		put(vector + 20, RFI);
	}

	test_603_access("load", LWZ, UNMAPPED, page | 2, 1);
	CHECK_EQ(spr[SPR_DMISS], UNMAPPED);
	CHECK_EQ(spr[SPR_DCMP], 0x80000000 | (0x123 << 7) |
	    (UNMAPPED >> 22 & 0x3f));
	CHECK_EQ(cpu->cd.ppc.tgpr[3] & 0x000f0000, 0);
	test_603_access("load again", LWZ, UNMAPPED, page | 2, 0);
	CHECK_EQ(cpu->cd.ppc.gpr[6], B_SELF);

	/*  The first store must set the C bit, in the same way:  */
	test_603_access("first store", STW, UNMAPPED, page | changed | 2, 1);
	CHECK_EQ(cpu->cd.ppc.tgpr[3] & 0x000f0000, 0x00010000);
	test_603_access("store again", STW, UNMAPPED, 0, 0);
	put(PAGE_PHYS, B_SELF);

	/*  Another page in the same set. After that, the first one is the least
	    recently used one.  */
	test_603_access("same set", LWZ, same_set, page | changed | 2, 1);
	CHECK_EQ(cpu->cd.ppc.tgpr[3] & 0x000f0000, 0x00020000);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	test_603_access("both", STW, UNMAPPED, 0, 0);
	test_603_access("both", STW, same_set, 0, 0);
	put(PAGE_PHYS, B_SELF);
	test_603_access("third", LWZ, third, page | changed | 2, 1);
	CHECK_EQ(cpu->cd.ppc.tgpr[3] & 0x000f0000, 0);
	test_603_access("second", LWZ, same_set, page | 2, 0);
	test_603_access("first", LWZ, UNMAPPED, page | 2, 1);

	/*  Instructions have their own TLB:  */
	test_603_access("fetch", BLR, UNMAPPED, page | 2, 1);
	CHECK_EQ(cpu->cd.ppc.tgpr[3] & 0x000f0000, 0x00040000);
	CHECK_EQ(spr[SPR_IMISS], UNMAPPED);
	test_603_access("fetch again", BLR, UNMAPPED, 0, 0);

	/*  tlbie of another set, and then of an address in this set:  */
	for (i = 0; i <= 1; i++) {
		put(CODE, 0x7c002264);		/*  tlbie r4  */
		put(CODE + 4, B_SELF);
		cpu->cd.ppc.gpr[4] = i ? 0x100000 : 0x1000;
		run(CODE, PPC_MSR_ME);
		CHECK_EQ(cpu->pc, CODE + 4);
		test_603_access("tlbie, fetch", BLR, UNMAPPED, page | 2, i);
		test_603_access("tlbie, load", LWZ, UNMAPPED, page | 2, i);
		test_603_access("tlbie, load 2", LWZ, same_set, page | 2, i);
	}

	/*  An entry which doesn't permit the access causes a DSI:  */
	test_603_access("read-only", LWZ, third, page | changed | 3, 1);
	cpu->cd.ppc.gpr[4] = third;
	test_exception("read-only", PPC_EXCEPTION_DSI, STW, PPC_MSR_ME |
	    PPC_MSR_DR, 0, 0);
	CHECK_EQ(spr[SPR_DSISR], 0x0a000000);

	/*  Another exception in a handler gets the normal registers:  */
	for (i = 0; i < 4; i++) {
		cpu->cd.ppc.gpr[i] = 0x200 + i;
		cpu->cd.ppc.tgpr[i] = 0x100 + i;
	}
	put(CODE, SC);
	put(0xc00, B_SELF);
	run(CODE, PPC_MSR_ME | PPC_MSR_TGPR);
	CHECK_EQ(cpu->pc, 0xc00);
	CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME);
	CHECK_EQ(spr[SPR_SRR1], PPC_MSR_ME);
	for (i = 0; i < 4; i++)
		CHECK_EQ(cpu->cd.ppc.gpr[i], 0x100U + i);

	/*  Leave everything as it was:  */
	memset(cpu->cd.ppc.tlb603, 0, sizeof(cpu->cd.ppc.tlb603));
	memset(cpu->cd.ppc.tlb603_lru, 0, sizeof(cpu->cd.ppc.tlb603_lru));
	cpu->cd.ppc.sr[UNMAPPED >> 28] = 0;
	for (i = 0x1000; i < 0x1300; i += 4)
		put(i, B_SELF);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  The 405: MSR[CE] doesn't replace r0 to r3, rfi restores the whole MSR, and the
    vectors are at EVPR (5.5.1 and 5.5.4 in its manual).  */
static void test_405(void)
{
	const uint64_t all = all_msr_bits() & ~(uint64_t)(PPC_MSR_IR |
	    PPC_MSR_DR);
	uint64_t *spr = cpu->cd.ppc.spr;
	int i;

	for (i = 0; i < 4; i++) {
		cpu->cd.ppc.gpr[i] = 0x100 + i;
		cpu->cd.ppc.tgpr[i] = 0x200 + i;
	}
	put(CODE, 0x7c800124);				/*  mtmsr r4  */
	put(CODE + 4, 0x7ca00124);			/*  mtmsr r5  */
	put(CODE + 8, B_SELF);
	cpu->cd.ppc.gpr[4] = 0x20000 | PPC_MSR_ME;
	cpu->cd.ppc.gpr[5] = PPC_MSR_ME;
	run(CODE, PPC_MSR_ME);
	CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME);
	run(CODE + 4, cpu->cd.ppc.gpr[4]);
	for (i = 0; i < 4; i++)
		CHECK_EQ(cpu->cd.ppc.gpr[i], 0x100U + i);
	put(CODE + 4, B_SELF);
	run(CODE, PPC_MSR_ME);
	CHECK_EQ(cpu->cd.ppc.msr, 0x20000 | PPC_MSR_ME);
	for (i = 0; i < 4; i++)
		CHECK_EQ(cpu->cd.ppc.gpr[i], 0x100U + i);

	/*  The low half of EVPR is reserved:  */
	spr[SPR_EVPR] = 0x00051234;
	put(CODE, SC);
	put(CODE + 4, B_SELF);
	put(0x50c00, RFI);
	put(0x50700, B_SELF);
	run(CODE, all);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(cpu->cd.ppc.msr, all);
	put(CODE, TRAP);
	run(CODE, all);
	CHECK_EQ(cpu->pc, 0x50700);
	spr[SPR_EVPR] = 0;
}


/*  AltiVec instructions, with MSR[VEC] = 0 and 1. (AltiVec manual, 5.4. lvx and
    stvx ignore the low bits of the address, chapter 6.)  */
#define	LVX		0x7c2428ce	/*  lvx v1,r4,r5  */
#define	STVX		0x7c2431ce	/*  stvx v1,r4,r6  */
#define	VXOR		0x12739cc4	/*  vxor v19,v19,v19  */
static void test_altivec(void)
{
	const uint64_t msr = PPC_MSR_ME | (cpu->is_32bit ? 0 : PPC_MSR_SF);
	const uint32_t data = 0x30000;
	int i;

	put(0xf00, RFI);	/*  must not be used  */
	cpu->cd.ppc.gpr[4] = data;
	cpu->cd.ppc.gpr[5] = 0;
	cpu->cd.ppc.gpr[6] = 0x20;
	cpu->cd.ppc.vr_hi[1] = cpu->cd.ppc.vr_hi[19] = 0x1234;
	test_exception("lvx", PPC_EXCEPTION_VEC, LVX, msr, 0, 0);
	test_exception("stvx", PPC_EXCEPTION_VEC, STVX, msr | PPC_MSR_EE, 0, 0);
	test_exception("vxor", PPC_EXCEPTION_VEC, VXOR, msr | PPC_MSR_FP, 0, 0);
	CHECK_EQ(cpu->cd.ppc.vr_hi[1], 0x1234);
	CHECK_EQ(cpu->cd.ppc.vr_hi[19], 0x1234);

	/*  The handler turns it on by changing SRR1:  */
	for (i = 0; i < 16; i += 4) {
		put(data + i, 0x01020304 * (i + 1));
		put(data + 0x20 + i, 0);
	}
	put(0xf20, mfspr(7, SPR_SRR1));
	put(0xf24, 0x64e70200);		/*  oris r7,r7,0x200  */
	put(0xf28, mtspr(SPR_SRR1, 7));
	put(0xf2c, RFI);
	put(CODE, LVX);
	put(CODE + 4, STVX);
	put(CODE + 8, VXOR);
	put(CODE + 12, B_SELF);
	cpu->cd.ppc.gpr[5] = 0xf;
	cpu->cd.ppc.gpr[6] = 0x27;
	run(CODE, msr);
	CHECK_EQ(cpu->pc, CODE + 12);
	CHECK_EQ(cpu->cd.ppc.msr, msr | PPC_MSR_VEC);
	CHECK_EQ(cpu->cd.ppc.vr_hi[1], (uint64_t) 0x01020304 << 32 |
	    0x01020304 * 5);
	CHECK_EQ(cpu->cd.ppc.vr_lo[1], (uint64_t) (0x01020304 * 9) << 32 |
	    0x01020304 * 13);
	CHECK_EQ(cpu->cd.ppc.vr_hi[19], 0);
	for (i = 0; i < 16; i += 4) {
		unsigned char buf[4];

		cpu->memory_rw(cpu, cpu->mem, data + 0x20 + i, buf, 4, MEM_READ,
		    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
		CHECK_EQ(memory_readmax64(cpu, buf, 4), 0x01020304U * (i + 1));
	}

	/*  A page fault:  */
	cpu->cd.ppc.gpr[4] = UNMAPPED;
	test_exception("lvx, no page", PPC_EXCEPTION_DSI, LVX,
	    msr | PPC_MSR_VEC | PPC_MSR_DR, 0, 0);
	CHECK_EQ(cpu->cd.ppc.spr[SPR_DAR], UNMAPPED);
	test_exception("stvx, no page", PPC_EXCEPTION_DSI, STVX,
	    msr | PPC_MSR_VEC | PPC_MSR_DR, 0, 0);
	CHECK_EQ(cpu->cd.ppc.spr[SPR_DAR], UNMAPPED + 0x20);
}


/*
 *  Supervisor instructions in user mode: a Program exception, whose cause is in
 *  SRR1[13] (or ESR[PPR] on the 405), and nothing else happens. (6.4.7 and 8.2 in
 *  the 32-bit edition, 6.4.9 in the 64-bit one; 601 manual, 3.2 and tables 3-40
 *  and 3-41; 405 manual, tables 2-9 and 5-16.)
 *
 *  Those which only other CPUs have are illegal, in user mode too.
 */
#define	MFSPR(rt, n)	(0x7c0002a6 | ((rt) << 21) | (((n) & 31) << 16) | \
			    (((n) >> 5) << 11))
#define	MTSPR(n, rs)	(MFSPR(rs, n) | 0x100)
static void test_privileged(void)
{
	enum { ALL, BITS32, BITS64, ONLY_603, ONLY_405, NOT_405, NOT_601,
	    BITS64_AND_405, ONLY_405_AND_603 };
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		cpus;
	} ops[] = {
		{ "mfmsr",	0x7cc000a6, ALL },
		{ "mtmsr",	0x7cc00124, ALL },
		{ "rfi",	0x4c000064, ALL },
		{ "tlbie",	0x7c003264, NOT_405 },
		{ "tlbsync",	0x7c00046c, NOT_601 },
		{ "tlbia",	0x7c0002e4, BITS64_AND_405 },
		{ "dcbi",	0x7c0033ac, ALL },
		{ "mfsr",	0x7cc504a6, BITS32 },
		{ "mfsrin",	0x7cc03526, BITS32 },
		{ "mtsr",	0x7cc501a4, BITS32 },
		{ "mtsrin",	0x7cc031e4, BITS32 },
		{ "tlbld or tlbwe", 0x7c0037a4, ONLY_405_AND_603 },
		{ "tlbsx",	0x7cc03724, ONLY_405 },
		{ "tlbli",	0x7c0037e4, ONLY_603 },
		{ "mtmsrd",	0x7cc00164, BITS64 },
		{ "mtmsrd, L",	0x7cc10164, BITS64 },
		{ "rfid",	0x4c000024, BITS64 },
		{ "slbia",	0x7c0003e4, BITS64 },
		{ "slbie",	0x7c003364, BITS64 },
		{ "slbmte",	0x7cc03324, BITS64 },
		{ "slbmfev",	0x7cc036a6, BITS64 },
		{ "slbmfee",	0x7cc03726, BITS64 },
		{ "wrteei",	0x7c008146, ONLY_405 },
		{ "wrtee",	0x7cc00106, ONLY_405 },
		{ "rfci",	0x4c000066, ONLY_405 },
		{ "mfdcr",	0x7cc00286, ONLY_405 },
		{ "mtdcr",	0x7cc00386, ONLY_405 },
		{ "dccci",	0x7c00338c, ONLY_405 },
		{ "dcread",	0x7cc033cc, ONLY_405 },
		{ "iccci",	0x7c00378c, ONLY_405 },
		{ "icread",	0x7c0037cc, ONLY_405 },
		{ "tlbre",	0x7cc03764, ONLY_405 },
	};
	/*  XER, LR, CTR, then the 405's USPRG0 (also VRSAVE elsewhere):  */
	static const int user_sprs[] = { 1, 8, 9, 256 };
	const uint64_t sf = cpu->is_32bit ? 0 : PPC_MSR_SF;
	const uint64_t user = sf | PPC_MSR_ME | PPC_MSR_PR;
	const int is_405 = strcmp(cpu->name, "PPC405GP") == 0;
	const int is_601 = strcmp(cpu->name, "PPC601") == 0;
	const int is_603 = strncmp(cpu->name, "PPC603", 6) == 0;
	uint64_t *spr = cpu->cd.ppc.spr;
	size_t i;
	int n, changes, failed;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
		int c = ops[i].cpus;
		int has = c == ALL || (c == BITS32 && cpu->is_32bit &&
		    !is_405) || (c == NOT_601 && !is_601) ||
		    (c == BITS64_AND_405 && (is_405 || !cpu->is_32bit)) ||
		    (c == BITS64 && !cpu->is_32bit) || (c == ONLY_603 && is_603)
		    || (c == ONLY_405_AND_603 && (is_405 || is_603))
		    || (c == ONLY_405 && is_405) || (c == NOT_405 && !is_405);
		uint32_t cr = cpu->cd.ppc.cr;

		/*  The emulator can't execute mfsr etc. on 64-bit CPUs:  */
		if (c == BITS32 && !cpu->is_32bit)
			continue;

		failed = unit_n_failed;
		cpu->cd.ppc.gpr[6] = 0x12345678;
		cpu->cd.ppc.sr[5] = 0x55;
		cpu->cd.ppc.sr[1] = 0x11;
		test_one(ops[i].name, ops[i].iword, CODE, user,
		    has ? SRR1_PRIV : SRR1_ILLEGAL);
		test_one(ops[i].name, ops[i].iword, CODE + 0xffc,
		    user | PPC_MSR_EE | PPC_MSR_FP | PPC_MSR_RI,
		    has ? SRR1_PRIV : SRR1_ILLEGAL);
		CHECK_EQ(cpu->cd.ppc.gpr[6], 0x12345678);
		CHECK_EQ(cpu->cd.ppc.sr[5], 0x55);
		CHECK_EQ(cpu->cd.ppc.sr[1], 0x11);
		CHECK_EQ(cpu->cd.ppc.cr, cr);
		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->name, ops[i].name);
	}
	cpu->cd.ppc.sr[5] = cpu->cd.ppc.sr[1] = 0;

	/*  mfspr and mtspr: the highest bit of the first half of the field, as it
	    is in the instruction, tells which registers are supervisor ones, even
	    if they don't exist.  */
	failed = unit_n_failed;
	for (n = 0; n < 1024 && unit_n_failed == failed; n++) {
		uint64_t old = spr[n];

		if (!(n & 16))
			continue;
		cpu->cd.ppc.gpr[6] = 0x12345678;
		test_one("mfspr", MFSPR(6, n), CODE, user, SRR1_PRIV);
		CHECK_EQ(cpu->cd.ppc.gpr[6], 0x12345678);

		/*  These are changed by the exception, or by the time:  */
		changes = n == SPR_SRR0 || n == SPR_SRR1 || n == SPR_ESR ||
		    n == SPR_DEC || n == SPR_TBL;
		if (!changes && n != SPR_EVPR)
			spr[n] = 0x5678;
		cpu->cd.ppc.gpr[6] = ~spr[n];
		test_one("mtspr", MTSPR(n, 6), CODE, user, SRR1_PRIV);
		if (!changes)
			CHECK_EQ(spr[n], n == SPR_EVPR ? old : 0x5678);
		spr[n] = old;
		if (unit_n_failed != failed)
			printf("    ^ %s: SPR %i\n", cpu->name, n);
	}
	if (is_405)
		return;

	/*  The time base is written with other numbers than those for mftb, except
	    on the 750, which also has these (MPC750 manual, table 2-48):  */
	test_one("mtspr 268", MTSPR(268, 6), CODE, user, SRR1_PRIV);
	test_one("mtspr 269", MTSPR(269, 6), CODE, user, SRR1_PRIV);
	if (!is_601) {
		test_one("mftb", 0x7ccc42e6, CODE, user, 0);
		test_one("mftbu", 0x7ccd42e6, CODE, user, 0);
	}

	for (i = 0; i < sizeof(user_sprs) / sizeof(user_sprs[0]); i++) {
		cpu->cd.ppc.gpr[6] = 0x12340 + 4 * i;
		test_one("mtspr", MTSPR(user_sprs[i], 6), CODE, user, 0);
		test_one("mfspr", MFSPR(7, user_sprs[i]), CODE, user, 0);
		CHECK_EQ(cpu->cd.ppc.gpr[7], 0x12340 + 4 * i);
	}
	spr[SPR_XER] = 0;

	/*  The same instruction, first in supervisor mode, and then in user mode,
	    without translating it again: mfmsr r6; mtmsr r7; b CODE  */
	put(CODE, 0x7cc000a6);
	put(CODE + 4, 0x7ce00124);
	put(CODE + 8, 0x4bfffff8);
	put(0x700, B_SELF);
	cpu->cd.ppc.gpr[6] = 0;
	cpu->cd.ppc.gpr[7] = PPC_MSR_ME | PPC_MSR_PR;
	run(CODE, sf | PPC_MSR_ME);
	CHECK_EQ(cpu->pc, 0x700);
	CHECK_EQ(spr[SPR_SRR0], CODE);
	CHECK_EQ(spr[SPR_SRR1], user | SRR1_PRIV);
	CHECK_EQ(cpu->cd.ppc.gpr[6], sf | PPC_MSR_ME);
}


/*
 *  The Trace exception: after each instruction if MSR[SE] is set, and after each
 *  branch if MSR[BE] is set (which the 601 doesn't have). It isn't caused by rfi,
 *  nor by instructions which cause another exception. (6.4.11 in the 32-bit
 *  edition, 6.4.13 in the 64-bit one; 601 manual, 5.4.12.2.)
 */
#define	ADDI_R6		0x38c60001	/*  addi r6,r6,1  */
#define	ADDI_R7		0x38e70001	/*  addi r7,r7,1  */
#define	MTMSR_R4	0x7c800124
#define	ISYNC		0x4c00012c
static void test_trace_one(const char *name, uint32_t iword, uint64_t addr,
	uint64_t trace, uint32_t vector, uint64_t srr0)
{
	const uint64_t msr = (cpu->is_32bit ? 0 : PPC_MSR_SF) | PPC_MSR_ME |
	    PPC_MSR_RI | trace;
	uint64_t *spr = cpu->cd.ppc.spr;
	int failed = unit_n_failed;

	put(addr, iword);
	put(addr + 4, ADDI_R6);
	put(addr + 8, B_SELF);
	put(CODE + 0x2000, ADDI_R6);
	put(CODE + 0x2004, B_SELF);
	cpu->cd.ppc.gpr[4] = msr;
	cpu->cd.ppc.gpr[5] = CODE;
	cpu->cd.ppc.gpr[6] = 0;
	spr[SPR_LR] = CODE + 0x2000;
	spr[SPR_SRR0] = spr[SPR_SRR1] = 0x5555;
	run(addr, msr);
	if (vector == 0) {
		CHECK_EQ(cpu->pc, srr0);
		CHECK_EQ(spr[SPR_SRR0], 0x5555);
		CHECK_EQ(cpu->cd.ppc.msr, msr);
	} else {
		CHECK_EQ(cpu->pc, vector);
		CHECK_EQ(spr[SPR_SRR0], srr0);
		CHECK_EQ(spr[SPR_SRR1] & ~0xf0000ULL, msr);
		CHECK_EQ(cpu->cd.ppc.msr, msr & (PPC_MSR_SF | PPC_MSR_ME));
	}

	if (unit_n_failed != failed)
		printf("    ^ %s: %s at 0x%x, msr 0x%" PRIx64 "\n", cpu->name,
		    name, (int) addr, msr);
}


static void test_trace(void)
{
	const int is_601 = cpu->cd.ppc.cpu_type.flags & PPC_601;
	const int no_isync = strcmp(cpu->name, "PPC750") == 0 ||
	    strncmp(cpu->name, "PPC603", 6) == 0;
	const uint32_t vector = is_601 ? 0x2000 : 0xd00;
	const uint64_t sf = cpu->is_32bit ? 0 : PPC_MSR_SF;
	const uint64_t se = PPC_MSR_SE, be = PPC_MSR_BE;
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		branch;		/*  1 or 2: taken  */
	} ops[] = {
		{ "nop",	NOP, 0 },
		{ "addi",	ADDI_R6, 0 },
		{ "lwz",	0x80e50000, 0 },
		{ "stw",	0x90e50100, 0 },
		{ "mfmsr",	0x7ce000a6, 0 },
		{ "mtmsr",	MTMSR_R4, 0 },
		{ "sync",	0x7c0004ac, 0 },
		{ "tw, no trap", 0x7c000008, 0 },
		{ "blr",	BLR, 2 },
		{ "blrl",	0x4e800021, 2 },
		{ "bltlr, not taken", 0x4d800020, 1 },
		{ "bc, not taken", 0x41800100, 1 },
		{ "bcl, not taken", 0x41800101, 1 },
	};
	uint64_t *spr = cpu->cd.ppc.spr;
	size_t i;
	int j, n, failed;

	put(vector, B_SELF);
	cpu->cd.ppc.cr = 0;

	for (i = 0; i < 3 * sizeof(ops) / sizeof(ops[0]); i++) {
		int o = i / 3, branch = ops[o].branch;
		uint64_t addr = CODE + (i % 3 == 0 ? 0 : i % 3 == 1 ? 0x100 :
		    0xffc);
		uint64_t next = branch == 2 ? CODE + 0x2000 : addr + 4;

		test_trace_one(ops[o].name, ops[o].iword, addr, se, vector,
		    next);
		if (is_601)
			test_trace_one(ops[o].name, ops[o].iword, addr, be, 0,
			    next + 4);
		else {
			test_trace_one(ops[o].name, ops[o].iword, addr, be,
			    vector, branch ? next : addr + 8);
			test_trace_one(ops[o].name, ops[o].iword, addr, se | be,
			    vector, next);
		}
	}

	/*  Branches forwards on the same page, and to another one:  */
	test_trace_one("b", 0x48000040, CODE, se, vector, CODE + 0x40);
	test_trace_one("bl", 0x48002001, CODE, se, vector, CODE + 0x2000);
	if (!is_601)
		test_trace_one("b", 0x48002000, CODE, be, vector,
		    CODE + 0x2000);

	/*  Other exceptions:  */
	test_trace_one("sc", SC, CODE, se | be, 0xc00, CODE + 4);
	test_trace_one("trap", TRAP, CODE, se | be, 0x700, CODE);
	test_trace_one("illegal", 0, CODE, se | be, 0x700, CODE);
	test_trace_one("fadd", FADD, CODE, se | be, 0x800, CODE);

	/*  isync isn't traced on the 603e and the 750 (4.5.11 in both manuals):  */
	test_trace_one("isync", ISYNC, CODE, se, vector, CODE + (no_isync ? 8 :
	    4));
	CHECK_EQ(cpu->cd.ppc.gpr[6], no_isync);

	/*  In the debugger's single-step mode:  */
	single_step = true;
	test_trace_one("single-step", ADDI_R6, CODE, se, vector, CODE + 4);
	test_trace_one("single-step", BLR, CODE, se, vector, CODE + 0x2000);
	single_step = false;

	/*  mtmsr which sets SE isn't traced, but the next instruction is. If it
	    clears SE, then that ends immediately (601 manual, 5.4.12.1).  */
	failed = unit_n_failed;
	for (i = 0; i < 2; i++) {
		uint64_t addr = CODE + (i ? 0xffc : 0);

		put(addr, MTMSR_R4);
		put(addr + 4, ADDI_R6);
		put(addr + 8, ADDI_R6);
		put(addr + 12, B_SELF);
		cpu->cd.ppc.gpr[4] = PPC_MSR_ME | se;
		cpu->cd.ppc.gpr[6] = 0;
		run(addr, sf | PPC_MSR_ME);
		CHECK_EQ(cpu->pc, vector);
		CHECK_EQ(spr[SPR_SRR0], addr + 8);
		CHECK_EQ(spr[SPR_SRR1], sf | PPC_MSR_ME | se);
		CHECK_EQ(cpu->cd.ppc.gpr[6], 1);

		cpu->cd.ppc.gpr[4] = PPC_MSR_ME;
		cpu->cd.ppc.gpr[6] = 0;
		run(addr, sf | PPC_MSR_ME | se);
		CHECK_EQ(cpu->pc, addr + 4);
		run(cpu->pc, cpu->cd.ppc.msr);
		CHECK_EQ(cpu->pc, addr + 12);
		CHECK_EQ(cpu->cd.ppc.gpr[6], 2);
	}

	/*  mtmsr enables a pending interrupt too: the Trace exception is the
	    first one (table 6-4).  */
	put(CODE, MTMSR_R4);
	cpu->cd.ppc.gpr[4] = PPC_MSR_ME | PPC_MSR_EE | se;
	cpu->cd.ppc.irq_asserted = 1;
	run(CODE, sf | PPC_MSR_ME | se);
	cpu->cd.ppc.irq_asserted = 0;
	CHECK_EQ(cpu->pc, vector);
	CHECK_EQ(spr[SPR_SRR1], sf | PPC_MSR_ME | PPC_MSR_EE | se);
	if (unit_n_failed != failed)
		printf("    ^ %s: trace and mtmsr\n", cpu->name);

	/*  A handler which counts, and returns with rfi. This runs longer than
	    the emulator executes instructions at once. The loop is traced, and
	    li and mtctr before it, but not the mtmsr after it.  */
	for (j = 0; j < (is_601 ? 1 : 2); j++) {
		failed = unit_n_failed;
		put(vector, ADDI_R7);
		put(vector + 4, RFI);
		put(CODE, 0x38605000);			/*  li r3,0x5000  */
		put(CODE + 4, 0x7c6903a6);		/*  mtctr r3  */
		put(CODE + 8, ADDI_R6);
		put(CODE + 12, NOP);
		put(CODE + 16, 0x4200fff8);		/*  bdnz CODE+8  */
		put(CODE + 20, MTMSR_R4);
		put(CODE + 24, B_SELF);
		cpu->cd.ppc.gpr[4] = PPC_MSR_ME;
		cpu->cd.ppc.gpr[6] = cpu->cd.ppc.gpr[7] = 0;
		run(CODE, sf | PPC_MSR_ME | (j ? be : se));
		for (n = 0; n < 200000 && (cpu->pc != CODE + 24 ||
		    cpu->cd.ppc.msr & (se | be)); n++)
			cpu->run_instr(cpu);
		CHECK_EQ(cpu->pc, CODE + 24);
		CHECK_EQ(cpu->cd.ppc.gpr[6], 0x5000);
		CHECK_EQ(cpu->cd.ppc.gpr[7], j ? 0x5000 : 3 * 0x5000 + 2);
		if (unit_n_failed != failed)
			printf("    ^ %s: trace handler, %s\n", cpu->name,
			    j ? "BE" : "SE");
	}
	put(vector, B_SELF);

	/*  The traced instruction can't be fetched:  */
	if (cpu->is_32bit) {
		uint32_t isi = strncmp(cpu->name, "PPC603", 6) == 0 ? 0x1000 :
		    0x400;

		put(CODE, RFI);
		put(isi, B_SELF);
		spr[SPR_SRR0] = UNMAPPED;
		spr[SPR_SRR1] = PPC_MSR_ME | PPC_MSR_IR | se;
		run(CODE, PPC_MSR_ME);
		CHECK_EQ(cpu->pc, isi);
		CHECK_EQ(spr[SPR_SRR0], UNMAPPED);
		CHECK_EQ(spr[SPR_SRR1] & 0xffff, PPC_MSR_ME | PPC_MSR_IR | se);
	}
}


static void test_cpu_exceptions(const char *cpu_name)
{
	if (!ppc_new_cpu(cpu_name))
		return;

	test_exception_types();
	test_enable_interrupts("mtmsr", 0x7c800124, 0x7ca00124);
	if (strcmp(cpu_name, "PPC405GP") == 0) {
		test_enable_interrupts("wrteei", 0x7c008146, 0x7c000146);
		test_405();
	}
	if (strcmp(cpu_name, "PPC603") == 0)
		test_603_tlb();
	if (cpu->cd.ppc.cpu_type.altivec)
		test_altivec();
	test_privileged();

	test_fp_unavailable();
	if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP)) {
		test_fp_exceptions();
		test_trace();
	}

	if (cpu->is_32bit) {
		test_relocation(0);
		test_relocation(1);
		if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
			return;		/*  See test_ppc_405.c.  */
		test_access_rights();
		test_string_exception();
		if (cpu->cd.ppc.cpu_type.flags & PPC_601)
			test_lscbx_exception();
		test_user_mode();
	} else {
		test_return_mode("rfi", RFI);
		test_return_mode("rfid", 0x4c000024);
	}
}


/*  Instructions which only 64-bit CPUs have. The highest bit is set in some of
    them, which the disassembler must handle.  */
static const uint32_t instrs_64bit[] = {
	0x08000000, 0x7c000088,				/*  tdi, td  */
	0x78000008, 0x78000010, 0x78000012,		/*  rldic, rldcl/r  */
	0x7c00002a, 0x7c04006a, 0x7c0002aa, 0x7c0402ea,	/*  ld[u]x, lwa[u]x  */
	0x7c000436, 0x7c000634, 0x7c000674, 0x7c000676,	/*  srd, srad[i]  */
	0x7c000074,					/*  cntlzd  */
	0x7c0001d2, 0x7c0005d2, 0x7c000092, 0x7c000012,	/*  mulld[o], mulhd[u]  */
	0x7c0003d2, 0x7c0007d2, 0x7c000392, 0x7c000792,	/*  divd[o], divdu[o]  */
	0xfc00069c, 0xfc00065c, 0xfc00065e,		/*  fcfid, fctid[z]  */
	0xfc00002c, 0xec00002c				/*  fsqrt[s]  */
};

/*  POWER instructions, which only the 601 has:  */
static const uint32_t instrs_601[] = {
	0x24000000, 0x58000000,				/*  dozi, rlmi  */
	0x7c0002d0, 0x7c0006d0, 0x7c0003d0, 0x7c0007d0,	/*  abs[o], nabs[o]  */
	0x7c000210, 0x7c000610, 0x7c0000d6, 0x7c0004d6,	/*  doz[o], mul[o]  */
	0x7c000296, 0x7c000696, 0x7c0002d6, 0x7c0006d6,	/*  div[o], divs[o]  */
	0x7c000426, 0x7c00022a,				/*  clcs, lscbx  */
	0x7c00003a, 0x7c00043a, 0x7c000432,		/*  maskg, maskir, rrib  */
	0x7c000130, 0x7c000132, 0x7c000170,		/*  slq, sle, sliq  */
	0x7c0001b0, 0x7c0001b2, 0x7c0001f0,		/*  sllq, sleq, slliq  */
	0x7c000530, 0x7c000532, 0x7c000570,		/*  srq, sre, sriq  */
	0x7c0005b0, 0x7c0005b2, 0x7c0005f0,		/*  srlq, sreq, srliq  */
	0x7c000730, 0x7c000732, 0x7c000770		/*  sraq, srea, sraiq  */
};


/*  CPUs which don't have them cause a Program exception. The lowest bit is Rc,
    except in the first few ones.  */
static void test_all_illegal(const char *name, const uint32_t *iwords, size_t n)
{
	size_t i;

	for (i = 0; i < 2 * n; i++)
		test_places(name, iwords[i / 2] | (i & 1), SRR1_ILLEGAL);
}


/*  td and tdi:  */
static void test_trap_doubleword(int64_t a, int64_t b)
{
	int to, holds, failed = unit_n_failed;

	holds = (a < b ? LT : a > b ? GT : EQ) |
	    ((uint64_t) a < (uint64_t) b ? LTU : a != b ? GTU : 0);

	for (to = 0; to < 32; to++) {
		uint32_t cause = to & holds ? SRR1_TRAP : 0;

		cpu->cd.ppc.gpr[RA] = a;
		cpu->cd.ppc.gpr[RB] = b;
		test_places("td", (31U << 26) | (to << 21) | (RA << 16) |
		    (RB << 11) | (68 << 1), cause);
		if (b == (int16_t) b)
			test_places("tdi", (2U << 26) | (to << 21) |
			    (RA << 16) | (b & 0xffff), cause);

		if (unit_n_failed != failed) {
			printf("    ^ 0x%" PRIx64 ", 0x%" PRIx64 "\n",
			    (uint64_t) a, (uint64_t) b);
			return;
		}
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
		test_places("rldicl", 30U << 26, SRR1_ILLEGAL);
		test_places("extsw", 0x7c0007b4, SRR1_ILLEGAL);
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
		test_all_illegal("64-bit instruction", instrs_64bit,
		    sizeof(instrs_64bit) / sizeof(instrs_64bit[0]));
	} else {
		test_trap_doubleword(5, 5);
		test_trap_doubleword(-1, 5);
		test_trap_doubleword(5, -1);
		test_trap_doubleword(0x100000005LL, 6);
		test_trap_doubleword(-0x100000000LL, 0);
		test_trap_doubleword(INT64_MIN, INT64_MAX);
		test_unimplemented("slbia", 0x7c0003e4, 0);
	}

	/*  These share their primary opcode with ld and std:  */
	test_places("opcode 58/3", (58U << 26) | 3, SRR1_ILLEGAL);
	test_places("opcode 62/2", (62U << 26) | 2, SRR1_ILLEGAL);
	test_places("opcode 62/3", (62U << 26) | 3, SRR1_ILLEGAL);

	if (cpu->cd.ppc.cpu_type.altivec)
		test_unimplemented("vaddubm", 0x10000000, PPC_MSR_VEC);
	else if (!is_405)
		test_places("vaddubm", 0x10000000, SRR1_ILLEGAL);

	if (!cpu->cd.ppc.cpu_type.altivec) {
		test_places("lvx", LVX, SRR1_ILLEGAL);
		test_places("stvx", STVX, SRR1_ILLEGAL);
		if (!is_405)
			test_places("vxor", VXOR, SRR1_ILLEGAL);
	}

	/*  Only the 603 loads its TLB with these. (tlbld is tlbwe on the 405.)  */
	if (!is_405)
		test_places("tlbld", 0x7c0007a4, SRR1_ILLEGAL);
	test_places("tlbli", 0x7c0007e4, SRR1_ILLEGAL);

	/*  POWER instructions, which only the 601 has:  */
	if (!is_601)
		test_all_illegal("POWER instruction", instrs_601,
		    sizeof(instrs_601) / sizeof(instrs_601[0]));

	/*  Floating-point instructions which the 601 and 405 don't have:  */
	if (is_601 || is_405) {
		test_places("stfiwx", 0x7c0007ae, SRR1_ILLEGAL);
		test_places("fsel", 0xfc00002e, SRR1_ILLEGAL);
		test_places("fres", 0xec000030, SRR1_ILLEGAL);
		test_places("frsqrte.", 0xfc000035, SRR1_ILLEGAL);
	}

	/*  Only the 405 has these:  */
	if (!is_405) {
		test_places("wrteei 0", 0x7c000146, SRR1_ILLEGAL);
		test_places("wrteei 1", 0x7c008146, SRR1_ILLEGAL);
	}
	if (!is_405) {
		test_places("mfdcr", 0x7c000286, SRR1_ILLEGAL);
		test_places("mtdcr", 0x7c000386, SRR1_ILLEGAL);
		test_places("tlbsx", 0x7c000724, SRR1_ILLEGAL);
		test_places("tlbsx.", 0x7c000725, SRR1_ILLEGAL);
	}
	if (is_405) {
		test_places("tlbie", 0x7c003264, SRR1_ILLEGAL);
		test_places("mfsr", 0x7cc504a6, SRR1_ILLEGAL);
		test_places("mfsrin", 0x7cc03526, SRR1_ILLEGAL);
		test_places("mtsr", 0x7cc501a4, SRR1_ILLEGAL);
		test_places("mtsrin", 0x7cc031e4, SRR1_ILLEGAL);
	}
	if (cpu->is_32bit && !is_405)
		test_places("tlbia", 0x7c0002e4, SRR1_ILLEGAL);
	if (is_601) {
		test_places("tlbsync", 0x7c00046c, SRR1_ILLEGAL);
		test_places("mftb", 0x7ccc42e6, SRR1_ILLEGAL);
		test_places("mftbu", 0x7ccd42e6, SRR1_ILLEGAL);
	}

	/*  mulhw and mulhwu have no OE bit:  */
	test_places("mulhw, OE", 0x7c000496, SRR1_ILLEGAL);
	test_places("mulhwu., OE", 0x7c000417, SRR1_ILLEGAL);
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
