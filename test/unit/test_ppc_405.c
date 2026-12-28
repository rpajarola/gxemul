/*
 *  Unit test of what only the PPC405 has: its TLB, critical interrupts, and debug
 *  events (src/cpus/memory_ppc.c, src/cpus/cpu_ppc.c, src/cpus/cpu_ppc_instr.c).
 *
 *  The sections, tables, and pages which are referred to are those of the PPC405
 *  Core User's Manual.
 */

#include "test_ppc_run.h"

#define	LWZ		((32U << 26) | (RT << 21) | (RA << 16))
#define	STW		((36U << 26) | (RT << 21) | (RA << 16))
#define	BLR		0x4e800020
#define	RFI		0x4c000064
#define	RFCI		0x4c000066
#define	SC		0x44000002
#define	TLBWE(rs, ra, ws) X31(978, rs, ra, ws)
#define	TLBRE(rt, ra, ws) X31(946, rt, ra, ws)

#define	IR		PPC_MSR_IR
#define	DR		PPC_MSR_DR
#define	PR		PPC_MSR_PR
#define	CE		0x00020000
#define	DE		0x00000200

#define	V		0x40
#define	SIZE(n)		((n) << 7)		/*  1 KB * 4^n  */
#define	EX		0x200
#define	WR		0x100
#define	ZONE(n)		((n) << 4)
#define	G		1

#define	MCI		0x80000000U		/*  ESR  */
#define	DST		0x00800000
#define	DIZ		0x00400000

#define	VIRT_PAGE	0x50000000
#define	PAGE_PHYS	0x60000
#define	TARGET_RFCI	0x28000


/*  Runs iword, which should cause the exception at vector:  */
static void fault(const char *name, uint32_t iword, uint64_t msr,
	uint32_t vector, uint32_t srr0, uint32_t dear, uint32_t esr)
{
	int failed = unit_n_failed;

	spr[SPR_ESR] = MCI | 0x0e808000;
	spr[SPR_DEAR] = 0x5555;
	run_one(iword, msr);
	CHECK_EQ(cpu->pc, vector);
	CHECK_EQ(spr[SPR_SRR0], srr0);
	CHECK_EQ(spr[SPR_SRR1], msr);
	CHECK_EQ(cpu->cd.ppc.msr, msr & (CE | PPC_MSR_ME | DE));
	CHECK_EQ(spr[SPR_DEAR], dear);
	CHECK_EQ(spr[SPR_ESR], MCI | esr);
	if (unit_n_failed != failed)
		printf("    ^ %s, msr 0x%x\n", name, (int) msr);
}


/*  tlbwe, tlbre, tlbsx, and tlbia. (7.5, pages 9-183 to 9-189.)  */
static void test_tlb_instructions(void)
{
	int i;

	for (i = 0; i < 64; i++)
		write_tlb_405(i, 0x10000000 + (i << 16) + 0x3f0 + SIZE(0),
		    0x20000000 + (i << 16) + 0x3ff, i);
	for (i = 0; i < 64; i++) {
		spr[SPR_PID] = 0x1234;
		gpr[RA] = i + 0x1000;	/*  The high bits are ignored  */
		run_ok("tlbre, 0", TLBRE(RT, RA, 0), 0);
		CHECK_EQ(gpr[RT], 0x10000000U + (i << 16) + 0x3f0);
		CHECK_EQ(spr[SPR_PID], (uint64_t) i);
		spr[SPR_PID] = 0x1234;
		run_ok("tlbre, 1", TLBRE(RT, RA, 1), 0);
		CHECK_EQ(gpr[RT], 0x20000000U + (i << 16) + 0x3ff);
		CHECK_EQ(spr[SPR_PID], 0x1234);
	}

	/*  Entries 1 and 2 are 4 KB and 256 KB; 2 is for all processes:  */
	write_tlb_405(1, 0x30001000 | SIZE(1) | V, 0, 5);
	write_tlb_405(2, 0x40000000 | SIZE(4) | V, 0, 0);
	for (i = 0; i <= 1; i++) {		/*  Rc  */
		const uint32_t tlbsx = X31(914, RT, RA, RB) | i;

		spr[SPR_XER] = i ? 0x80000000 : 0;
		spr[SPR_PID] = 0x105;		/*  only 8 bits are used  */
		cpu->cd.ppc.cr = 0xd7777777;
		gpr[RA] = 0x30001000;
		gpr[RB] = 0xfff;
		run_ok("tlbsx, found", tlbsx, 0);
		CHECK_EQ(gpr[RT], 1);
		CHECK_EQ(cpu->cd.ppc.cr, i ? 0x37777777 : 0xd7777777);
		gpr[RB] = 0x1000;
		run_ok("tlbsx, not found", tlbsx, 0);
		CHECK_EQ(cpu->cd.ppc.cr, i ? 0x17777777 : 0xd7777777);
		spr[SPR_PID] = 6;
		gpr[RB] = 0;
		run_ok("tlbsx, other PID", tlbsx, 0);
		CHECK_EQ(cpu->cd.ppc.cr, i ? 0x17777777 : 0xd7777777);

		gpr[0] = 0x1234;
		gpr[RB] = 0x4003ffff;
		run_ok("tlbsx, rA = 0", X31(914, RT, 0, RB) | i, 0);
		CHECK_EQ(gpr[RT], 2);
		CHECK_EQ(cpu->cd.ppc.cr, i ? 0x37777777 : 0xd7777777);
	}
	spr[SPR_XER] = 0;

	/*  tlbia clears only V:  */
	run_ok("tlbia", X31(370, 0, 0, 0), 0);
	gpr[RB] = 0x4003ffff;
	run_ok("tlbsx.", X31(914, RT, 0, RB) | 1, 0);
	CHECK_EQ(cpu->cd.ppc.cr >> 28, 0);
	gpr[RA] = 2;
	run_ok("tlbre", TLBRE(RT, RA, 0), 0);
	CHECK_EQ(gpr[RT], 0x40000000 | SIZE(4));
	run_ok("tlbsync", X31(566, 0, 0, 0), 0);
	spr[SPR_PID] = 0;
}


/*  Entry 0 makes everything up to 16 MB accessible, and zone 15 is for that:  */
static void init_tlb(void)
{
	run_ok("tlbia", X31(370, 0, 0, 0), 0);
	write_tlb_405(0, SIZE(7) | V, ZONE(15), 0);
	spr[SPR_ZPR] = 0x55555557;
	spr[SPR_PID] = 1;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*  Each page size, with an access to the first and the last word, and outside of
    the page: (table 7-1)  */
static void test_page_sizes(void)
{
	int n, last;

	init_tlb();
	for (n = 0; n < 8; n++) {
		uint32_t size = 0x400 << (2 * n), offset;
		uint32_t phys = n < 7 ? 0x400000 : 0;
		uint32_t virt = n == 0 ? VIRT_PAGE + 0xc00 : VIRT_PAGE;

		if (n == 0)
			phys += 0x400;
		write_tlb_405(1, virt | SIZE(n) | V, phys | WR, 1);
		for (last = 0; last <= 1; last++) {
			offset = last ? size - 4 : n == 7 ? 0x700000 : 0;
			put(phys + offset, 0x12345678 + n);
			gpr[RA] = virt + offset;
			gpr[RT] = 0;
			run_ok("lwz", LWZ, DR);
			CHECK_EQ(gpr[RT], 0x12345678U + n);
			gpr[RT] = n;
			run_ok("stw", STW, DR);
			CHECK_EQ(get(phys + offset), (uint32_t) n);
		}
		gpr[RA] = virt + size;
		fault("outside", LWZ, DR, 0x1100, CODE, virt + size, 0);
		gpr[RA] = virt - 4;
		fault("outside", STW, DR, 0x1100, CODE, virt - 4, DST);
	}

	/*  An access which crosses from one 1 KB page to another, which is
	    somewhere else, or isn't there:  */
	write_tlb_405(1, VIRT_PAGE | SIZE(0) | V, 0x400000 | WR, 1);
	write_tlb_405(2, (VIRT_PAGE + 0x400) | SIZE(0) | V, 0x410800 | WR, 1);
	put(0x4003fc, 0x01020304);
	put(0x400400, 0x55555555);
	put(0x410800, 0x05060708);
	gpr[RA] = VIRT_PAGE + 0x3fe;
	run_ok("lwz, two pages", LWZ, DR);
	CHECK_EQ(gpr[RT], 0x03040506);
	gpr[RT] = 0xa1a2a3a4;
	run_ok("stw, two pages", STW, DR);
	CHECK_EQ(get(0x4003fc), 0x0102a1a2);
	CHECK_EQ(get(0x410800), 0xa3a40708);
	CHECK_EQ(get(0x400400), 0x55555555);
	write_tlb_405(2, 0, 0, 0);
	fault("stw, two pages", STW, DR, 0x1100, CODE, VIRT_PAGE + 0x400, DST);
	CHECK_EQ(get(0x4003fc), 0x0102a1a2);
}


/*  Access rights: EX, WR, and G in the entry, and the field of the zone in ZPR.
    (5.8, 5.9, 7.7.1, and tables 5-7 and 5-8.)  */
static void test_access_rights(void)
{
	int bits, zone, user, g;

	init_tlb();
	for (bits = 0; bits < 4; bits++)
	    for (zone = 0; zone < 4; zone++)
		for (user = 0; user <= 1; user++)
		    for (g = 0; g <= 1; g++) {
			uint32_t attr = (bits & 1 ? EX : 0) | (bits & 2 ? WR : 0);
			int none = user && zone == 0;
			int all = zone == 3 || (zone == 2 && !user);
			int exec = !g && !none && (all || bits & 1);
			int write = !none && (all || bits & 2);
			uint64_t msr = PPC_MSR_ME | (user ? PR : 0);
			int failed = unit_n_failed;

			write_tlb_405(1, VIRT_PAGE | SIZE(1) | V, PAGE_PHYS |
			    attr | ZONE(3) | g, 1);
			spr[SPR_ZPR] = 0x55555557U ^ ((uint32_t) (1 ^ zone) <<
			    24);
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);

			spr[SPR_LR] = VIRT_PAGE;
			put(PAGE_PHYS, B_SELF);
			if (exec) {
				run_one(BLR, msr | IR);
				CHECK_EQ(cpu->pc, VIRT_PAGE);
			} else
				fault("fetch", BLR, msr | IR, 0x400, VIRT_PAGE,
				    0x5555, none ? DIZ : 0);

			gpr[RA] = VIRT_PAGE;
			gpr[RT] = 0;
			if (none)
				fault("lwz", LWZ, msr | DR, 0x300, CODE,
				    VIRT_PAGE, DIZ);
			else {
				run_ok("lwz", LWZ, msr | DR);
				CHECK_EQ(gpr[RT], B_SELF);
			}
			gpr[RT] = 0x1234;

			/*  After a load, whose translation can be cached:  */
			put(CODE, none ? NOP : LWZ + (1 << 21));
			put(CODE + 4, STW);
			put(CODE + 8, B_SELF);
			run(CODE, msr | DR);
			CHECK_EQ(cpu->pc, write ? CODE + 8 : 0x300);
			CHECK_EQ(get(PAGE_PHYS), write ? 0x1234 : B_SELF);
			if (!write)
				fault("stw", STW, msr | DR, 0x300, CODE,
				    VIRT_PAGE, DST | (none ? DIZ : 0));

			/*  dcbi and dccci are stores:  */
			if (!user && !write) {
				gpr[RB] = 0;
				fault("dcbi", X31(470, 0, RA, RB), DR, 0x300,
				    CODE, VIRT_PAGE, DST);
				fault("dccci", X31(454, 0, RA, RB), DR, 0x300,
				    CODE, VIRT_PAGE, DST);
			}
			if (unit_n_failed != failed)
				printf("    ^ EX %i, WR %i, zone %i, user %i, "
				    "G %i\n", bits & 1, bits >> 1, zone, user,
				    g);
		    }
}


/*  Misses, and instructions which change the translation of an address that has been
    used:  */
static void test_misses(void)
{
	static const uint32_t change[] = {
		MTSPR(SPR_PID, 7), MTSPR(SPR_ZPR, 8), TLBWE(9, 10, 0),
		TLBWE(9, 10, 1), X31(370, 0, 0, 0), TLBRE(9, 11, 0)
	};
	size_t i;

	init_tlb();
	spr[SPR_LR] = VIRT_PAGE;
	fault("fetch", BLR, CE | DE | PPC_MSR_ME | IR | DR | PR, 0x1200,
	    VIRT_PAGE, 0x5555, 0x0e808000);
	gpr[RA] = VIRT_PAGE + 4;
	fault("lwz", LWZ, CE | DE | PPC_MSR_ME | IR | DR | PR, 0x1100, CODE,
	    VIRT_PAGE + 4, 0);
	fault("stw", STW, IR | DR | PPC_MSR_EE, 0x1100, CODE, VIRT_PAGE + 4,
	    DST);

	for (i = 0; i < sizeof(change) / sizeof(change[0]); i++) {
		int failed = unit_n_failed;

		init_tlb();
		write_tlb_405(1, VIRT_PAGE | SIZE(1) | V, PAGE_PHYS | WR |
		    ZONE(3), 1);
		put(PAGE_PHYS, 0x1234);
		put(PAGE_PHYS + 0x1000, 0x5678);
		put(CODE, STW + (3 << 21));		/*  r9  */
		put(CODE + 4, change[i]);
		put(CODE + 8, LWZ);
		put(CODE + 12, STW);
		put(CODE + 16, B_SELF);
		gpr[RA] = VIRT_PAGE;
		gpr[RT] = 0;
		gpr[7] = 2;
		gpr[8] = 0x55555557;
		gpr[9] = i == 3 ? (PAGE_PHYS + 0x1000) | ZONE(3) : 0x77;
		gpr[10] = 1;
		gpr[11] = 0;
		if (i == 1) {
			/*  Zone 3 is all access, and then only WR counts:  */
			write_tlb_405(1, VIRT_PAGE | SIZE(1) | V, PAGE_PHYS |
			    ZONE(3), 1);
			spr[SPR_ZPR] = 0x57555557;
			put(CODE, STW + (3 << 21));
			put(CODE + 4, change[i]);
			put(CODE + 8, LWZ);
		}
		run(CODE, DR);
		CHECK_EQ(get(PAGE_PHYS), i == 3 ? (PAGE_PHYS + 0x1000) |
		    ZONE(3) : 0x77);
		CHECK_EQ(cpu->pc, i == 1 || i == 3 ? 0x300 : 0x1100);
		CHECK_EQ(spr[SPR_SRR0], i == 1 || i == 3 ? CODE + 12 :
		    CODE + 8);
		if (i == 3)
			CHECK_EQ(gpr[RT], 0x5678);
		if (unit_n_failed != failed)
			printf("    ^ change %i\n", (int) i);
	}

	/*  A handler which loads the TLB: the program continues.  */
	init_tlb();
	put(PAGE_PHYS + 0x10, 0x87654321);
	put(0x1100, TLBWE(9, 10, 0));
	put(0x1104, TLBWE(8, 10, 1));
	put(0x1108, RFI);
	gpr[8] = PAGE_PHYS | WR;
	gpr[9] = VIRT_PAGE | SIZE(1) | V;
	gpr[10] = 63;
	gpr[RA] = VIRT_PAGE + 0x10;
	run_one(LWZ, IR | DR | PR);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(gpr[RT], 0x87654321);
	put(0x1100, B_SELF);
	spr[SPR_PID] = 0;
}


static void test_other_instructions(void)
{
	/*  wrtee, with an interrupt which is pending:  */
	gpr[RT] = ~(uint64_t) 0x8000;
	run_ok("wrtee, 0", X31(131, RT, 0, 0), PPC_MSR_EE | PPC_MSR_ME);
	CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME);
	gpr[RT] = 0x8000;
	run_ok("wrtee, 1", X31(131, RT, 0, 0), PPC_MSR_ME);
	CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME | PPC_MSR_EE);
	cpu->cd.ppc.irq_asserted = 1;
	run_one(X31(131, RT, 0, 0), PPC_MSR_ME);
	cpu->cd.ppc.irq_asserted = 0;
	CHECK_EQ(cpu->pc, 0x500);
	CHECK_EQ(spr[SPR_SRR0], CODE + 4);

	/*  rfci: (page 9-150)  */
	put(TARGET_RFCI, B_SELF);
	spr[SPR_SRR2] = TARGET_RFCI;
	spr[SPR_SRR3] = 0x000eda00 | PPC_MSR_ME;
	run_one(RFCI, 0);
	CHECK_EQ(cpu->pc, TARGET_RFCI);
	CHECK_EQ(cpu->cd.ppc.msr, 0x000eda00 | PPC_MSR_ME);
	CHECK_EQ(spr[SPR_SRR0], NOT_CHANGED);

	/*  Cache instructions: there is no cache.  */
	gpr[RA] = DATA;
	gpr[RB] = 4;
	run_ok("dccci", X31(454, 0, RA, RB), 0);
	run_ok("iccci", X31(966, 0, RA, RB), 0);
	run_ok("icread", X31(998, 0, RA, RB), 0);
	run_ok("icbt", X31(262, 0, RA, RB), PR);
	run_ok("dcread", X31(486, RT, RA, RB), 0);
	gpr[RB] = 6;
	run_exception("dcread", X31(486, RT, RA, RB), 0, 6, 0);
	CHECK_EQ(spr[SPR_DEAR], DATA + 6);
}


/*  Runs the program at CODE, with these events enabled in DBCR0. They should cause a
    debug interrupt with this SRR2, and these bits in DBSR; or if dbsr is 0, then the
    program should end at srr2. (8.5.6; tables 5-22, 5-23, and 8-1.)  */
static void debug_event(const char *name, uint32_t dbcr0, uint64_t msr,
	uint32_t srr2, uint32_t dbsr)
{
	int failed = unit_n_failed;

	msr |= CE | PPC_MSR_ME | PPC_MSR_EE | PR;
	spr[SPR_DBCR0] = dbcr0;
	spr[SPR_DBSR] = 0x300;
	spr[SPR_SRR2] = spr[SPR_SRR3] = NOT_CHANGED;
	run(CODE, msr);
	if (dbsr != 0) {
		CHECK_EQ(cpu->pc, 0x2000);
		CHECK_EQ(spr[SPR_SRR2], srr2);
		CHECK_EQ(spr[SPR_SRR3], msr);
		CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME);
		CHECK_EQ(spr[SPR_DBSR], 0x300 | dbsr);
	} else {
		CHECK_EQ(cpu->pc, srr2);
		CHECK_EQ(spr[SPR_SRR2], NOT_CHANGED);
	}
	if (unit_n_failed != failed)
		printf("    ^ %s\n", name);
}


static void test_debug_events(void)
{
	const uint32_t idm = 0x40000000, ic = 0x08000000, bt = 0x04000000;
	const uint32_t ede = 0x02000000, tde = 0x01000000;
	const uint32_t trap = 0x7fe00008;
	int i;

	/*  addi r6,r6,1; bne+ (not taken); bdnz .+8; trap; b .  */
	put(CODE, 0x38c60001);
	put(CODE + 4, 0x40820010);
	put(CODE + 8, 0x42000008);
	put(CODE + 12, trap);
	put(CODE + 16, B_SELF);
	cpu->cd.ppc.cr = 0x20000000;

	spr[SPR_CTR] = 5;
	debug_event("IC", idm | ic, DE, CODE + 4, 0x80000000);
	debug_event("BT", idm | bt, DE, CODE + 8, 0x40000000);
	CHECK_EQ(spr[SPR_CTR], 5);	/*  before the branch  */
	spr[SPR_CTR] = 1;
	debug_event("trap", idm | tde, DE, CODE + 12, 0x10000000);
	CHECK_EQ(cpu->pc, 0x2000);
	spr[SPR_CTR] = 1;
	debug_event("BT and trap", idm | tde | bt, DE, CODE + 12, 0x10000000);

	/*  Not enabled: (without internal debug mode, or MSR[DE])  */
	spr[SPR_CTR] = 5;
	debug_event("no DE", idm | ic | bt | tde, 0, CODE + 16, 0);
	spr[SPR_CTR] = 5;
	debug_event("no IDM", ic | bt | tde, DE, CODE + 16, 0);
	spr[SPR_CTR] = 5;
	debug_event("no events", idm, DE, CODE + 16, 0);
	spr[SPR_CTR] = 1;
	debug_event("trap, no DE", idm | tde, 0, 0x700, 0);
	CHECK_EQ(spr[SPR_SRR0], CODE + 12);

	/*  An exception: SRR2 is its vector, and SRR3 the MSR after it.  */
	spr[SPR_CTR] = 1;
	spr[SPR_DBCR0] = idm | ede;
	run(CODE, DE | CE | PPC_MSR_ME | PR);
	CHECK_EQ(cpu->pc, 0x2000);
	CHECK_EQ(spr[SPR_SRR0], CODE + 12);
	CHECK_EQ(spr[SPR_SRR1], DE | CE | PPC_MSR_ME | PR);
	CHECK_EQ(spr[SPR_SRR2], 0x700);
	CHECK_EQ(spr[SPR_SRR3], DE | CE | PPC_MSR_ME);

	/*  Instruction address compare: exact, and a range which includes the
	    first address, but not the last one. (8.5.12)  */
	for (i = 0; i < 4; i++) {
		static const int regs[] = { SPR_IAC1, SPR_IAC2, SPR_IAC3,
		    SPR_IAC4 };
		static const uint32_t enable[] = { 0x00800000, 0x00400000,
		    0x00080000, 0x00040000 };
		static const uint32_t status[] = { 0x04000000, 0x02000000,
		    0x00080000, 0x00040000 };
		const uint32_t range = i < 2 ? 0x00200000 : 0x00020000;
		const uint32_t excl = range >> 1;
		const uint32_t toggle = i < 2 ? 0x8000 : 0x4000;
		int first = regs[i & 2], second = first + 1;

		spr[SPR_IAC1] = spr[SPR_IAC2] = spr[SPR_IAC3] =
		    spr[SPR_IAC4] = 0;
		spr[regs[i]] = CODE + 8;
		spr[SPR_CTR] = 5;
		gpr[6] = 0;
		debug_event("IAC, exact", idm | enable[i], DE, CODE + 8,
		    status[i]);
		CHECK_EQ(gpr[6], 1);
		CHECK_EQ(spr[SPR_CTR], 5);

		spr[first] = CODE + 4;
		spr[second] = CODE + 8;
		spr[SPR_CTR] = 5;
		debug_event("IAC, range", idm | enable[i] | range, DE, CODE + 4,
		    status[i]);
		debug_event("IAC, exclusive", idm | enable[i] | range | excl,
		    DE, CODE, status[i]);
		spr[first] = CODE;
		debug_event("IAC, exclusive", idm | enable[i] | range | excl,
		    DE, CODE + 8, status[i]);
		debug_event("IAC, toggle", idm | enable[i] | range | excl |
		    toggle, DE, CODE + 8, status[i]);
		CHECK_EQ(spr[SPR_DBCR0], idm | enable[i] | range | toggle);
		spr[first] = CODE + 0x100;
		spr[second] = CODE + 0x200;
		debug_event("IAC, range", idm | enable[i] | range, DE,
		    CODE + 16, 0);
	}

	/*  Events which are turned on by mtmsr, mtspr, and rfci. SRR2 is that of
	    the instruction after the next one, since they aren't traced
	    themselves:  */
	for (i = 0; i < 3; i++) {
		int failed = unit_n_failed;

		spr[SPR_DBCR0] = i == 1 ? 0 : idm | ic;
		spr[SPR_DBSR] = 0;
		gpr[7] = i == 1 ? idm | ic : DE;
		put(CODE, i == 0 ? 0x7ce00124 : i == 1 ? MTSPR(SPR_DBCR0, 7) :
		    RFCI);
		spr[SPR_SRR2] = CODE + 4;
		spr[SPR_SRR3] = DE;
		put(CODE + 4, 0x38c60001);
		put(CODE + 8, NOP);
		put(CODE + 12, B_SELF);
		run(CODE, i == 1 ? DE : 0);
		CHECK_EQ(cpu->pc, 0x2000);
		CHECK_EQ(spr[SPR_SRR2], CODE + 8);
		CHECK_EQ(spr[SPR_DBSR], 0x80000000);
		if (unit_n_failed != failed)
			printf("    ^ turned on, %i\n", i);
	}

	/*  A handler, which counts the instructions:  */
	put(0x2000, 0x39080001);	/*  addi r8,r8,1  */
	put(0x2004, RFCI);
	put(CODE, 0x38c60001);
	put(CODE + 4, 0x38c60001);
	put(CODE + 8, 0x7ce00124);	/*  mtmsr r7, which turns it off  */
	put(CODE + 12, 0x38c60001);
	put(CODE + 16, B_SELF);
	gpr[6] = gpr[7] = gpr[8] = 0;
	spr[SPR_DBCR0] = idm | ic;
	run(CODE, DE);
	for (i = 0; i < 20; i++)
		cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, CODE + 16);
	CHECK_EQ(gpr[6], 3);
	CHECK_EQ(gpr[8], 2);
	put(0x2000, B_SELF);

	/*  Status bits are cleared by writing ones: (5.18 and 8.5.2)  */
	spr[SPR_DBCR0] = 0;
	spr[SPR_DBSR] = 0xc0000300;
	gpr[RT] = 0x80000100;
	run_ok("mtspr DBSR", MTSPR(SPR_DBSR, RT), 0);
	CHECK_EQ(spr[SPR_DBSR], 0x40000200);
	spr[SPR_TSR] = 0xf0000000;
	run_ok("mtspr TSR", MTSPR(SPR_TSR, RT), 0);
	CHECK_EQ(spr[SPR_TSR], 0x70000000);
}


int main(void)
{
	ppc_init();
	new_cpu("PPC405GP");

	test_tlb_instructions();
	test_page_sizes();
	test_access_rights();
	test_misses();
	test_other_instructions();
	test_debug_events();

	return unit_result();
}
