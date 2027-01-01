/*
 *  Unit test of what only the PPC405 has: its TLB, critical interrupts, debug
 *  events, and timers (src/cpus/memory_ppc.c, src/cpus/cpu_ppc.c, src/cpus/cpu_ppc_instr.c).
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

#define	ENW		0x80000000U		/*  TSR  */
#define	WIS		0x40000000
#define	PIS		0x08000000
#define	FIS		0x04000000
#define	ALL_TSR		0xffffffff

#define	WIE		0x08000000		/*  TCR  */
#define	PIE		0x04000000
#define	FIE		0x00800000
#define	ARE		0x00400000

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

	/*  Code in a 1 KB page, whose next one isn't there: this is only a fault if
	    the program goes there, and not when the emulator translates instructions
	    in advance. (It does that again after mtmsr, which turns off DR. Before
	    that, it does it for a fixed number of instructions.)  */
	write_tlb_405(1, VIRT_PAGE | SIZE(0) | V, 0x400000 | EX, 1);
	for (n = 0; n <= 1; n++) {
		const uint32_t start = 0x3f0 - 4 * MAX_DYNTRANS_READAHEAD;
		uint32_t a;

		for (a = start; a < 0x3f0; a += 4)
			put(0x400000 + a, NOP);
		put(0x4003f0, 0x7ce00124);		/*  mtmsr r7  */
		put(0x4003f4, 0x39080001);		/*  addi r8,r8,1  */
		put(0x4003f8, 0x39080001);
		put(0x4003fc, n ? 0x39080001 : B_SELF);
		put(0x400400, 0x39080001);
		put(0x400404, B_SELF);
		gpr[7] = IR;
		gpr[8] = 0;
		spr[SPR_SRR0] = 0x5555;
		run(VIRT_PAGE + start, IR | DR);
		CHECK(cpu->running);
		CHECK_EQ(gpr[8], (uint64_t) n + 2);
		CHECK_EQ(cpu->pc, n ? 0x1200 : VIRT_PAGE + 0x3fc);
		CHECK_EQ(spr[SPR_SRR0], n ? VIRT_PAGE + 0x400 : 0x5555);
	}
}


/*
 *  Code in 1 KB pages, which is executed again and again, while what is next to it is
 *  mapped in different ways. (7.2 and 7.3)
 */
#define	ADDI(r, n)	((14U << 26) | ((r) << 21) | ((r) << 16) | (n))
#define	B(from, to)	(0x48000000 | (((to) - (from)) & 0x3fffffc))

/*  Runs the code at pc until it loops at the address which is then returned:  */
static uint32_t run_small(uint32_t pc, uint64_t msr)
{
	gpr[8] = gpr[9] = gpr[10] = 0;
	spr[SPR_SRR0] = 0x5555;
	run(pc, msr);
	CHECK(cpu->running);
	return cpu->pc;
}

static void test_small_code_pages(void)
{
	const uint32_t v = VIRT_PAGE, code = SIZE(0) | V;
	int i;

	init_tlb();

	/*  A (at v) goes on to B (at v + 0x400) and returns from there, or comes
	    there with a branch. The physical pages have other offsets in
	    their 4 KB. C takes the place of B later:  */
	put(0x400bf8, ADDI(8, 1));
	put(0x400bfc, ADDI(8, 1));
	put(0x400800, B(0, 0x3f8));
	put(0x400804, B(0x4, 0x408));
	put(0x410000, ADDI(9, 1));
	put(0x410004, B_SELF);
	put(0x410008, ADDI(10, 1));
	put(0x41000c, B_SELF);
	put(0x420c00, ADDI(9, 5));
	put(0x420c04, B_SELF);
	put(0x420c08, ADDI(10, 5));
	put(0x420c0c, B_SELF);
	/*  What is next to A in physical memory, and shouldn't be executed:  */
	put(0x400c00, B_SELF);
	put(0x400c08, B_SELF);

	for (i = 0; i < 2; i++) {
		write_tlb_405(1, v | code, 0x400800 | EX, 1);

		/*  B isn't there:  */
		write_tlb_405(2, 0, 0, 0);
		CHECK_EQ(run_small(v, IR), 0x1200);
		CHECK_EQ(spr[SPR_SRR0], v + 0x400);
		CHECK_EQ(gpr[8], 2);
		CHECK_EQ(run_small(v + 4, IR), 0x1200);
		CHECK_EQ(spr[SPR_SRR0], v + 0x408);

		/*  B is there:  */
		write_tlb_405(2, (v + 0x400) | code, 0x410000 | EX, 1);
		CHECK_EQ(run_small(v, IR), v + 0x404);
		CHECK_EQ(gpr[8], 2);
		CHECK_EQ(gpr[9], 1);
		CHECK_EQ(run_small(v + 4, IR), v + 0x40c);
		CHECK_EQ(gpr[10], 1);

		/*  C is there instead:  */
		write_tlb_405(2, (v + 0x400) | code, 0x420c00 | EX, 1);
		CHECK_EQ(run_small(v, IR), v + 0x404);
		CHECK_EQ(gpr[9], 5);
		CHECK_EQ(run_small(v + 4, IR), v + 0x40c);
		CHECK_EQ(gpr[10], 5);

		/*  It isn't executable, or guarded:  */
		write_tlb_405(2, (v + 0x400) | code, 0x410000, 1);
		CHECK_EQ(run_small(v, IR), 0x400);
		CHECK_EQ(spr[SPR_SRR0], v + 0x400);
		write_tlb_405(2, (v + 0x400) | code, 0x410000 | EX | G, 1);
		CHECK_EQ(run_small(v + 4, IR), 0x400);
		CHECK_EQ(spr[SPR_SRR0], v + 0x408);

		/*  Instructions in A don't make data elsewhere accessible:  */
		write_tlb_405(2, 0, 0, 0);
		put(0x400900, 0x81440000);		/*  lwz r10,0(r4)  */
		put(0x400904, B_SELF);
		gpr[RA] = v;
		CHECK_EQ(run_small(v + 0x100, IR | DR), v + 0x104);
		CHECK_EQ(gpr[10], B(0, 0x3f8));
		gpr[RA] = v + 0x400;
		CHECK_EQ(run_small(v + 0x100, IR | DR), 0x1100);
		CHECK_EQ(spr[SPR_DEAR], v + 0x400);
	}

	/*  The same code, if a page of 4 KB maps it:  */
	write_tlb_405(1, v | SIZE(1) | V, 0x400000 | EX, 1);
	CHECK_EQ(run_small(v + 0xbf8, IR), v + 0xc00);
	CHECK_EQ(gpr[8], 2);

	/*  From a page to the next one, with other sizes, and back:  */
	put(0x400ff8, 0x429f0005);	/*  bcl 20,31,.+4  */
	put(0x400ffc, ADDI(8, 1));
	put(0x430000, ADDI(9, 1));
	put(0x430004, 0x4e800021);	/*  blrl  */
	put(0x430008, B_SELF);
	for (i = 0; i <= 1; i++) {
		write_tlb_405(1, (v + 0xc00) | SIZE(0) | V, 0x400c00 | EX, 1);
		write_tlb_405(2, (v + 0x1000) | SIZE(i) | V, 0x430000 | EX, 1);
		CHECK_EQ(run_small(v + 0xff8, IR), v + 0x1008);
		CHECK_EQ(gpr[8], 2);
		CHECK_EQ(gpr[9], 2);
		CHECK_EQ(spr[SPR_LR], v + 0x1008);
	}

	/*  Code which changes itself, after it has been executed:  */
	write_tlb_405(1, v | code, 0x400000 | EX | WR, 1);
	put(0x400000, ADDI(9, 1));
	put(0x400004, 0x2c080000);	/*  cmpwi r8,0  */
	put(0x400008, 0x40820010);	/*  bne .+16  */
	put(0x40000c, ADDI(8, 1));
	put(0x400010, 0x90e40000);	/*  stw r7,0(r4)  */
	put(0x400014, B(0x14, 0));
	put(0x400018, B_SELF);
	gpr[RA] = v;
	gpr[7] = ADDI(9, 8);
	CHECK_EQ(run_small(v, IR | DR), v + 0x18);
	CHECK_EQ(gpr[9], 9);

	/*  A loop, for several runs:  */
	put(0x400000, ADDI(8, 1));
	put(0x400004, 0x2c084e20);	/*  cmpwi r8,20000  */
	put(0x400008, 0x4082fff8);	/*  bne .-8  */
	put(0x40000c, B_SELF);
	run_small(v, IR);
	for (i = 0; i < 20 && cpu->pc != v + 0xc; i++)
		cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, v + 0xc);
	CHECK_EQ(gpr[8], 20000);

	/*  Traced: "instruction complete" after one of them  */
	spr[SPR_DBCR0] = 0x48000000;
	CHECK_EQ(run_small(v, IR | DE), 0x2000);
	CHECK_EQ(spr[SPR_SRR2], v + 4);
	CHECK_EQ(gpr[8], 1);
	spr[SPR_DBCR0] = 0;
}


/*  Access rights: EX, WR, and G in the entry, and the field of the zone in ZPR.
    (5.8, 5.9, 7.7.1, and tables 5-7 and 5-8.)  */
static void test_access_rights(void)
{
	int bits, zone, user, g;

	/*  The names of the ESR bits: (figure 5-7)  */
	CHECK_EQ(ESR_DST, DST);
	CHECK_EQ(ESR_DIZ, DIZ);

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
	gpr[RT] = 0;	/*  (so that the watchdog has no event now)  */
	run_ok("mtspr TBL", MTSPR(SPR_TBL, RT), 0);
	gpr[RT] = 0x80000100;
	spr[SPR_TSR] = 0xf0000000;
	run_ok("mtspr TSR", MTSPR(SPR_TSR, RT), 0);
	CHECK_EQ(spr[SPR_TSR] & ~FIS, 0x70000000);
}


/*  The number of ticks since run() was called, once:  */
static uint32_t ticks(void)
{
	return 0x7fffffff - (uint32_t) spr[SPR_DEC];
}


/*  Runs a program which writes to a timer register, and then clears bits in TSR:  */
static void write_timer(int spr_nr, uint32_t value, uint32_t tsr_clear)
{
	put(CODE, MTSPR(spr_nr, 7));
	put(CODE + 4, MTSPR(SPR_TSR, 8));
	put(CODE + 8, B_SELF);
	gpr[7] = value;
	gpr[8] = tsr_clear;
	run(CODE, 0);
	CHECK_EQ(cpu->pc, CODE + 8);
}


/*  The programmable interval timer, which counts down. (5.16 and 6.2)  */
static void test_pit(void)
{
	int i, enable, ee;

	write_timer(SPR_TCR, 0, ALL_TSR);
	write_timer(SPR_PIT, 1000000, ALL_TSR);
	CHECK(ticks() > 0);
	CHECK_EQ(spr[SPR_PIT], 1000000 - ticks());
	CHECK_EQ(spr[SPR_TSR] & PIS, 0);

	/*  It stops at zero, and writing zero is no event:  */
	write_timer(SPR_PIT, 100, ALL_TSR);
	CHECK_EQ(spr[SPR_PIT], 0);
	CHECK_EQ(spr[SPR_TSR] & PIS, PIS);
	write_timer(SPR_PIT, 0, ALL_TSR);
	CHECK_EQ(spr[SPR_PIT], 0);
	CHECK_EQ(spr[SPR_TSR] & PIS, 0);

	/*  An event when it is 1, and not before that. (Without mtspr, so that the
	    whole run counts.)  */
	put(CODE, B_SELF);
	run(CODE, 0);
	for (i = 0; i <= 1; i++) {
		spr[SPR_TSR] = 0;
		spr[SPR_PIT] = ticks() + i;
		run(CODE, 0);
		CHECK_EQ(spr[SPR_PIT], (uint32_t) i);
		CHECK_EQ(spr[SPR_TSR] & PIS, i ? 0 : PIS);
	}

	/*  Auto-reload: the first and later periods.  */
	write_timer(SPR_TCR, ARE, ALL_TSR);
	write_timer(SPR_PIT, 5000, ALL_TSR);
	CHECK_EQ(spr[SPR_PIT], 5000 - (ticks() - 5000));
	CHECK_EQ(spr[SPR_TSR] & PIS, PIS);
	write_timer(SPR_PIT, 7, ALL_TSR);
	CHECK_EQ(spr[SPR_PIT], 7 - ticks() % 7);
	spr[SPR_PIT] = ticks();
	put(CODE, B_SELF);
	run(CODE, 0);
	CHECK_EQ(spr[SPR_PIT], 7);		/*  never zero  */

	/*  The interrupt:  */
	for (enable = 0; enable <= 1; enable++)
		for (ee = 0; ee <= 1; ee++) {
			uint64_t msr = (ee ? PPC_MSR_EE : 0) | CE | DE | PR |
			    PPC_MSR_ME;

			write_timer(SPR_TCR, enable ? PIE : 0, 0);
			write_timer(SPR_PIT, 1, ALL_TSR);
			spr[SPR_SRR0] = 0x5555;
			run_one(NOP, msr);
			CHECK_EQ(cpu->pc, enable && ee ? 0x1000 : CODE + 4);
			if (enable && ee) {
				CHECK_EQ(spr[SPR_SRR0], CODE);
				CHECK_EQ(spr[SPR_SRR1], msr);
				CHECK_EQ(cpu->cd.ppc.msr, CE | DE | PPC_MSR_ME);
			}
			CHECK_EQ(spr[SPR_TSR] & PIS, PIS);
		}

	/*  It is pending until EE is set, by mtmsr and wrteei:  */
	for (i = 0; i <= 1; i++) {
		gpr[7] = PPC_MSR_EE;
		run_one(i ? 0x7c008146 : 0x7ce00124, 0);
		CHECK_EQ(cpu->pc, 0x1000);
		CHECK_EQ(spr[SPR_SRR0], CODE + 4);
		CHECK_EQ(spr[SPR_SRR1], PPC_MSR_EE);
	}

	/*  While each instruction is traced:  */
	write_timer(SPR_TCR, 0, 0);
	write_timer(SPR_PIT, 1000000, ALL_TSR);
	spr[SPR_PIT] = 100;
	spr[SPR_DBCR0] = 0x48000000;		/*  IDM, IC  */
	run_one(NOP, DE);
	CHECK_EQ(spr[SPR_SRR2], CODE + 4);
	CHECK_EQ(spr[SPR_PIT], 100 - ticks());
	spr[SPR_DBCR0] = 0;

	/*  A handler, which counts: addi r9,r9,1; mtspr TSR,r10; rfi  */
	put(0x1000, 0x39290001);
	put(0x1004, MTSPR(SPR_TSR, 10));
	put(0x1008, RFI);
	write_timer(SPR_TCR, PIE | ARE, 0);
	write_timer(SPR_PIT, 100000, ALL_TSR);
	gpr[9] = 0;
	gpr[10] = PIS;
	put(CODE, B_SELF);
	run(CODE, PPC_MSR_EE);
	while (spr[SPR_DEC] > 0x7fffffff - 1050000)
		cpu->run_instr(cpu);
	CHECK_EQ(gpr[9], 10);
	put(0x1000, B_SELF);
	write_timer(SPR_TCR, 0, 0);
	write_timer(SPR_PIT, 0, ALL_TSR);
}


/*  The fixed interval timer, and the watchdog timer: a bit of TBL, which is selected
    by TCR, changes from 0 to 1. (5.17, 5.18, 6.2.1, 6.3, and tables 6-2 and 6-3)  */
static void test_fit_and_watchdog(void)
{
	const uint64_t all_msr = PPC_MSR_EE | CE | DE | PR | PPC_MSR_ME;
	int i;

	for (i = 0; i < 4; i++) {
		uint32_t fit = 1 << (8 + 4 * i), wd = 1 << (16 + 4 * i);
		uint32_t fp = (uint32_t) i << 24, wp = (uint32_t) i << 30;
		int failed = unit_n_failed;

		/*  Just before, and just after the change:  */
		write_timer(SPR_TCR, fp | wp, 0);
		write_timer(SPR_TBL, fit - 1, ALL_TSR);
		CHECK_EQ(spr[SPR_TSR] & FIS, FIS);
		if (i > 1) {	/*  (longer than one run)  */
			write_timer(SPR_TBL, fit, ALL_TSR);
			CHECK_EQ(spr[SPR_TSR] & FIS, 0);
		}

		/*  Figure 6-5: ENW, then WIS, and then a reset. The watchdog is
		    always the only one here whose bit changes:  */
		write_timer(SPR_TBL, wd, ALL_TSR);
		CHECK_EQ(spr[SPR_TSR] & (ENW | WIS), 0);
		write_timer(SPR_TBL, wd - 1, 0);
		CHECK_EQ(spr[SPR_TSR] & (ENW | WIS), ENW);
		write_timer(SPR_TBL, wd - 1, 0);
		CHECK_EQ(spr[SPR_TSR] & (ENW | WIS), ENW | WIS);
		write_timer(SPR_TBL, wd - 1, ENW);
		CHECK_EQ(spr[SPR_TSR] & (ENW | WIS), ENW | WIS);
		write_timer(SPR_TBL, wd - 1, 0);	/*  WRC is 0  */
		CHECK_EQ(spr[SPR_TSR] & 0xf0000000, ENW | WIS);
		CHECK_EQ(cpu->pc, CODE + 8);
		if (unit_n_failed != failed)
			printf("    ^ period %i\n", i);
	}

	/*  Writing to TBL can also change the bit, but not from 1 to 1:  */
	write_timer(SPR_TCR, 0x03000000, 0);
	write_timer(SPR_TBL, 0, ALL_TSR);
	put(CODE + 4, NOP);
	gpr[7] = 0x00100000;
	run(CODE, 0);
	CHECK_EQ(spr[SPR_TSR] & FIS, FIS);
	spr[SPR_TSR] = 0;
	run(CODE, 0);
	CHECK_EQ(spr[SPR_TSR] & FIS, 0);

	/*  TBL wraps:  */
	write_timer(SPR_TCR, 0, 0);
	write_timer(SPR_TBL, 0xffffff00, ALL_TSR);
	CHECK_EQ(spr[SPR_TSR] & FIS, FIS);
	CHECK_EQ(spr[SPR_TSR] & (ENW | WIS), 0);
	CHECK((uint32_t) spr[SPR_TBL] < 0x10000);

	/*  The interrupts, and their priorities: (table 5-1)  */
	put(0x1010, B_SELF);
	put(0x1020, B_SELF);
	write_timer(SPR_TCR, WIE | PIE | FIE, 0);
	for (i = 0; i < 5; i++) {
		static const uint32_t vectors[] = { 0x1020, 0x500, 0x1010,
		    0x1000, CODE + 4 };
		static const uint32_t pending[] = { WIS | FIS | PIS,
		    FIS | PIS, FIS | PIS, PIS, 0 };
		int failed = unit_n_failed;

		spr[SPR_TBL] = 0x100;
		spr[SPR_TSR] = 0;
		put(CODE, B_SELF);
		write_timer(SPR_TBL, 0x100, ALL_TSR);
		spr[SPR_TSR] = pending[i];
		cpu->cd.ppc.irq_asserted = i <= 1;
		spr[SPR_SRR2] = spr[SPR_SRR3] = NOT_CHANGED;
		run_one(NOP, all_msr);
		cpu->cd.ppc.irq_asserted = 0;
		CHECK_EQ(cpu->pc, vectors[i]);
		if (i == 0) {
			CHECK_EQ(spr[SPR_SRR0], NOT_CHANGED);
			CHECK_EQ(spr[SPR_SRR2], CODE);
			CHECK_EQ(spr[SPR_SRR3], all_msr);
			CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME);
		} else if (i < 4) {
			CHECK_EQ(spr[SPR_SRR0], CODE);
			CHECK_EQ(spr[SPR_SRR1], all_msr);
			CHECK_EQ(spr[SPR_SRR2], NOT_CHANGED);
			CHECK_EQ(cpu->cd.ppc.msr, CE | DE | PPC_MSR_ME);
		}
		if (unit_n_failed != failed)
			printf("    ^ interrupt %i\n", i);
	}

	/*  Not enabled in the MSR, or in TCR:  */
	spr[SPR_TSR] = WIS | FIS | PIS;
	run_ok("no EE, CE", NOP, PPC_MSR_ME);
	write_timer(SPR_TCR, 0, 0);
	spr[SPR_TSR] = WIS | FIS | PIS;
	run_ok("not in TCR", NOP, all_msr);

	/*  mtmsr turns on CE:  */
	write_timer(SPR_TCR, WIE, 0);
	spr[SPR_TSR] = WIS;
	gpr[7] = CE;
	run_one(0x7ce00124, 0);
	CHECK_EQ(cpu->pc, 0x1020);
	CHECK_EQ(spr[SPR_SRR2], CODE + 4);
	CHECK_EQ(spr[SPR_SRR3], CE);

	/*  WRC can't be cleared (6.5):  */
	write_timer(SPR_TCR, 0x10000000, 0);
	write_timer(SPR_TCR, ARE, 0);
	CHECK_EQ(spr[SPR_TCR], 0x10000000 | ARE);

	/*  The reset. (Tables 3-1 and 3-2)  */
	for (i = 1; i <= 3; i++) {
		write_timer(SPR_TCR, i << 28 | ARE, 0);
		write_timer(SPR_TBL, 0x10000, ALL_TSR);
		spr[SPR_TSR] = ENW | WIS;
		spr[SPR_DBSR] = 0x300;
		spr[SPR_ESR] = spr[SPR_DCCR] = 0xffffffff;
		put(CODE, MTSPR(SPR_TBL, 7));
		put(CODE + 4, B_SELF);
		gpr[7] = 0xffff;
		run(CODE, PPC_MSR_ME);
		CHECK_EQ(cpu->pc, 0xfffffffc);
		CHECK_EQ(cpu->cd.ppc.msr, 0);
		CHECK_EQ(spr[SPR_TSR] & 0x30000000, (uint32_t) i << 28);
		CHECK_EQ(spr[SPR_TCR], 0);
		CHECK_EQ(spr[SPR_DBSR], (uint32_t) i << 8);
		CHECK_EQ(spr[SPR_ESR], 0);
		CHECK_EQ(spr[SPR_DCCR], 0);
		spr[SPR_TCR] = 0;
	}

	/*  Several periods at once: ENW, WIS, and the reset, with a loop that ends
	    there.  */
	write_timer(SPR_TCR, 0x20000000, 0);
	write_timer(SPR_TBL, 0x10000, ALL_TSR);
	put(CODE, B_SELF);
	run(CODE, 0);
	for (i = 0; i < 1000 && cpu->pc == CODE; i++)
		cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, 0xfffffffc);
	CHECK_EQ(spr[SPR_TSR] & 0x30000000, 0x20000000);
	CHECK(ticks() > 3 * 0x20000 - 0x10000 - 0x4000 &&
	    ticks() < 3 * 0x20000 + 0x4000);
}


/*  A reset by writing to DBCR0[RST]. (3.1, tables 3-1 and 3-2, 8.5.1)  */
static void test_dbcr0_reset(void)
{
	int type, wrc, trace;

	for (type = 0; type <= 3; type++)
	for (wrc = 0; wrc <= 3; wrc++)
	for (trace = 0; trace <= 1; trace++) {
		const uint32_t idm = trace ? 0x40080000 : 0; /*  IDM, IA3  */
		int failed = unit_n_failed;

		spr[SPR_DBCR0] = idm;
		spr[SPR_IAC3] = 0x1234;
		spr[SPR_DBSR] = 0x300 ^ type << 8;
		spr[SPR_DCCR] = 0xffffffff;
		spr[SPR_TCR] = (uint32_t) wrc << 28;
		spr[SPR_TSR] = 0;
		gpr[7] = idm | (uint32_t) type << 28;
		gpr[8] = 1;
		put(CODE, MTSPR(SPR_DBCR0, 7));
		put(CODE + 4, 0x39000002);	/*  li r8,2  */
		put(CODE + 8, B_SELF);
		run(CODE, PPC_MSR_ME | DE);
		if (type == 0) {
			CHECK_EQ(cpu->pc, CODE + 8);
			CHECK_EQ(gpr[8], 2);
			CHECK_EQ(spr[SPR_DCCR], 0xffffffff);
		} else {
			/*  There is no memory at the reset vector, so the
			    next exception is an illegal instruction. (The run
			    ends after the reset if it was traced.)  */
			if (trace) {
				CHECK_EQ(cpu->pc, 0xfffffffc);
				cpu->run_instr(cpu);
			}
			CHECK_EQ(cpu->pc, 0x700);
			CHECK_EQ(spr[SPR_SRR0], 0xfffffffc);
			CHECK_EQ(gpr[8], 1);
			CHECK_EQ(cpu->cd.ppc.msr, 0);
			CHECK_EQ(spr[SPR_DCCR], 0);
			CHECK_EQ(spr[SPR_DBCR0] & 0x30000000, 0);
			CHECK_EQ(spr[SPR_DBSR] & 0x300, (uint32_t) type << 8);
			CHECK_EQ(spr[SPR_TSR] & 0x30000000,
			    (uint32_t) wrc << 28);
			CHECK_EQ(spr[SPR_TCR], 0);
		}
		if (unit_n_failed != failed)
			printf("    ^ DBCR0[RST] = %i, TCR[WRC] = %i, %i\n",
			    type, wrc, trace);
	}
	spr[SPR_DBCR0] = spr[SPR_IAC3] = spr[SPR_TCR] = spr[SPR_DCCR] = 0;
}


/*
 *  The wait state: MSR[WE]. (P. 2-14.) Nothing is executed until there is an interrupt,
 *  whose SRR1 has the address after the instruction that has set WE, or a reset.
 */
#define	WE	0x00040000
#define	MTMSR	0x7ce00124	/*  mtmsr r7  */
#define	EE	PPC_MSR_EE

/*  Runs until the PC isn't pc, and returns the number of instructions:  */
static uint64_t run_from(uint32_t pc, int max)
{
	uint64_t start = cpu->ninstrs;

	while (max-- > 0 && cpu->pc == pc)
		cpu->run_instr(cpu);
	return cpu->ninstrs - start;
}

static void start_waiting(int how, uint32_t msr, uint32_t dbcr0)
{
	static const uint32_t iwords[] = { MTMSR, RFI, RFCI };

	put(CODE, iwords[how]);
	put(CODE + 4, 0x39000002);	/*  li r8,2  */
	put(CODE + 8, B_SELF);
	gpr[7] = spr[SPR_SRR1] = spr[SPR_SRR3] = WE | msr;
	gpr[8] = 1;
	spr[SPR_SRR0] = spr[SPR_SRR2] = CODE + 4;
	spr[SPR_DBCR0] = dbcr0;
	spr[SPR_IAC3] = 0x1234;
	run(CODE, PPC_MSR_ME | (msr & DE));
}

static void test_wait_state(void)
{
	const uint32_t dbcr0s[] = { 0, 0x40080000 };	/*  IDM, IA3  */
	int how, i, trace;

	write_timer(SPR_TCR, 0, 0);
	for (how = 0; how < 3; how++)
	for (trace = 0; trace <= 1; trace++) {
		const uint32_t msr = PPC_MSR_ME | (trace ? DE : 0);
		const uint32_t dbcr0 = dbcr0s[trace];
		int failed = unit_n_failed;
		uint64_t n, tbl;

		/*  Without interrupts, time passes, but nothing else:  */
		cpu->cd.ppc.irq_asserted = 1;
		start_waiting(how, msr, dbcr0);
		tbl = spr[SPR_TBL];
		n = run_from(CODE + 4, 10);
		CHECK_EQ(cpu->pc, CODE + 4);
		CHECK_EQ(cpu->cd.ppc.msr, WE | msr);
		CHECK_EQ(gpr[8], 1);
		CHECK(n >= 10);
		CHECK_EQ((uint32_t) (spr[SPR_TBL] - tbl), n);
		CHECK(cpu->wants_to_idle);
		cpu->cd.ppc.irq_asserted = 0;

		/*  An external interrupt. The handler returns to the same
		    state, or clears WE:  */
		for (i = 0; i <= 1; i++) {
			start_waiting(how, msr | EE, dbcr0);
			run_from(CODE + 4, 10);
			CHECK_EQ(cpu->pc, CODE + 4);
			cpu->cd.ppc.irq_asserted = 1;
			run_from(CODE + 4, 1);
			cpu->cd.ppc.irq_asserted = 0;
			CHECK_EQ(cpu->pc, 0x500);
			CHECK(!cpu->wants_to_idle);
			CHECK_EQ(spr[SPR_SRR0], CODE + 4);
			CHECK_EQ(spr[SPR_SRR1], WE | EE | msr);
			CHECK_EQ(cpu->cd.ppc.msr, msr);
			if (i)
				spr[SPR_SRR1] &= ~(uint64_t) WE;
			put(0x500, RFI);
			cpu->invalidate_code_translation(cpu, 0,
			    INVALIDATE_ALL);
			cpu->run_instr(cpu);
			cpu->run_instr(cpu);
			CHECK_EQ(cpu->pc, i ? CODE + 8 : CODE + 4);
			CHECK_EQ(gpr[8], i ? 2 : 1);
			put(0x500, B_SELF);
		}

		/*  The timers: PIT (it stops), FIT, and the watchdog  */
		write_timer(SPR_TCR, PIE, 0);
		write_timer(SPR_PIT, 1000000, ALL_TSR);
		start_waiting(how, msr | EE, dbcr0);
		n = run_from(CODE + 4, 1000);
		CHECK_EQ(cpu->pc, 0x1000);
		CHECK_EQ(spr[SPR_SRR0], CODE + 4);
		CHECK(n > 1000000 - 30000 && n < 1000000 + 10000);

		write_timer(SPR_TCR, FIE | 0x02000000, 0);
		write_timer(SPR_TBL, 0, ALL_TSR);
		start_waiting(how, msr | EE, dbcr0);
		n = run_from(CODE + 4, 1000);
		CHECK_EQ(cpu->pc, 0x1010);
		CHECK(n > 0x10000 - 30000 && n < 0x10000 + 10000);

		write_timer(SPR_TCR, WIE, 0);
		write_timer(SPR_TBL, 0, ALL_TSR);
		start_waiting(how, msr | CE, dbcr0);
		n = run_from(CODE + 4, 1000);
		CHECK_EQ(cpu->pc, 0x1020);
		CHECK_EQ(spr[SPR_SRR2], CODE + 4);
		CHECK_EQ(spr[SPR_SRR3], WE | CE | msr);
		CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME);
		CHECK(n > 0x30000 - 30000 && n < 0x30000 + 10000);

		/*  ... and its reset:  */
		write_timer(SPR_TCR, 0x20000000, 0);
		write_timer(SPR_TBL, 0, ALL_TSR);
		start_waiting(how, msr, dbcr0);
		n = run_from(CODE + 4, 1000);
		CHECK_EQ(cpu->pc, 0xfffffffc);
		CHECK_EQ(cpu->cd.ppc.msr, 0);
		CHECK_EQ(spr[SPR_TSR] & 0x30000000, 0x20000000);
		CHECK(n > 0x50000 - 30000 && n < 0x50000 + 10000);
		spr[SPR_TCR] = spr[SPR_TSR] = 0;

		if (unit_n_failed != failed)
			printf("    ^ wait state, %i, traced: %i\n", how, trace);
	}

	/*  With an interrupt pending, mtmsr causes it immediately:  */
	cpu->cd.ppc.irq_asserted = 1;
	start_waiting(0, EE, 0);
	cpu->cd.ppc.irq_asserted = 0;
	CHECK_EQ(cpu->pc, 0x500);
	CHECK_EQ(spr[SPR_SRR0], CODE + 4);
	CHECK_EQ(spr[SPR_SRR1], WE | EE);

	/*  "Instruction complete" of the mtmsr also ends it:  */
	start_waiting(0, DE, 0x48000000);
	CHECK_EQ(cpu->pc, 0x2000);
	CHECK_EQ(spr[SPR_SRR2], CODE + 4);
	CHECK_EQ(spr[SPR_SRR3], WE | DE);

	spr[SPR_DBCR0] = spr[SPR_IAC3] = 0;
}


/*  On other CPUs, the bit is POW, and the program continues:  */
static void test_no_wait_state(void)
{
	start_waiting(0, 0, 0);
	CHECK_EQ(cpu->pc, CODE + 8);
	CHECK_EQ(gpr[8], 2);
}


int main(void)
{
	ppc_init();
	new_cpu("PPC405GP");

	test_tlb_instructions();
	test_page_sizes();
	test_small_code_pages();
	test_access_rights();
	test_misses();
	test_other_instructions();
	test_debug_events();
	test_pit();
	test_fit_and_watchdog();
	test_dbcr0_reset();
	test_wait_state();

	new_cpu("PPC604");
	test_no_wait_state();

	return unit_result();
}
