/*
 *  Unit test of PowerPC data accesses: Alignment exceptions, accesses which cross
 *  a page, the R and C bits of the page table, changes of the registers which the
 *  address translation uses, direct-store segments, and the BATs of the 601
 *  (src/cpus/memory_ppc.c, src/cpus/cpu_ppc_instr*.c).
 *
 *  Manuals which are referred to: 601 = PowerPC 601 RISC Microprocessor User's
 *  Manual, 750 = MPC750 RISC Microprocessor Family User's Manual, 405 = PPC405
 *  Core User's Manual. Other sections are those of The Programming Environments
 *  Manual, 32-bit edition.
 */

#include "test_ppc_run.h"

#define	LWZ		((32U << 26) | (RT << 21) | (RA << 16))
#define	STW		((36U << 26) | (RT << 21) | (RA << 16))
#define	LHZ		((40U << 26) | (RT << 21) | (RA << 16))
#define	STH		((44U << 26) | (RT << 21) | (RA << 16))
#define	LFS		((48U << 26) | (RT << 21) | (RA << 16))
#define	LFD		((50U << 26) | (RT << 21) | (RA << 16))
#define	STFS		((52U << 26) | (RT << 21) | (RA << 16))
#define	STFD		((54U << 26) | (RT << 21) | (RA << 16))
#define	LMW		((46U << 26) | (28 << 21) | (RA << 16))	/*  r28-r31  */
#define	STMW		((47U << 26) | (28 << 21) | (RA << 16))
#define	LWARX		X31(20, RT, RA, RB)
#define	STWCX		(X31(150, RT, RA, RB) | 1)
#define	LDARX		X31(84, RT, RA, RB)
#define	STDCX		(X31(214, RT, RA, RB) | 1)
#define	LSWI16		X31(597, RT, RA, 16)
#define	STSWI16		X31(725, RT, RA, 16)
#define	LSWX		X31(533, RT, RA, RB)
#define	STSWX		X31(661, RT, RA, RB)
#define	LSCBX		(X31(277, RT, RA, RB) | 1)
#define	DCBZ		X31(1014, 0, RA, RB)
#define	DCBI		X31(470, 0, RA, RB)
#define	ECIWX		X31(310, RT, RA, RB)
#define	ECOWX		X31(438, RT, RA, RB)
#define	STFIWX		X31(983, RT, RA, RB)

#define	DR		PPC_MSR_DR
#define	PROTECT		0x08000000	/*  DSISR  */
#define	NOTFOUND	0x40000000
#define	STORE		0x02000000
#define	DIRECT		0x04000000


/*
 *  Runs an access to addr (with rB = 0). dsisr is that of an Alignment exception,
 *  or 0 if there should be no exception at all.
 */
static void access_at(const char *name, uint32_t iword, uint64_t addr,
	uint64_t msr, uint32_t dsisr)
{
	uint64_t old_rt = 0x12345678, old_28 = gpr[28];
	int failed = unit_n_failed;

	gpr[RA] = addr;
	gpr[RB] = 0;
	gpr[RT] = old_rt;
	spr[SPR_XER] = 16;
	spr[SPR_DAR] = spr[SPR_DSISR] = spr[SPR_DEAR] = NOT_CHANGED;
	msr |= PPC_MSR_FP | PPC_MSR_ME;
	if (dsisr == 0)
		run_ok(name, iword, msr);
	else {
		/*  6.4.6; 405, table 5-11  */
		run_exception(name, iword, msr, 6, 0);
		CHECK_EQ(gpr[RT], old_rt);
		CHECK_EQ(gpr[28], old_28);
		if (is_405)
			CHECK_EQ(spr[SPR_DEAR], addr);
		else {
			CHECK_EQ(spr[SPR_DAR], addr);
			CHECK_EQ(spr[SPR_DSISR], dsisr);
		}
	}
	CHECK_EQ(gpr[RA], addr);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s at 0x%x\n", cpu->name, name, (int) addr);
}


/*  Bits 15-21 of DSISR, as printed in table 6-13, and the registers:  */
#define	DSISR(a, b, c, rt)	(((a) << 15) | ((b) << 14) | ((c) << 10) | \
				    ((rt) << 5) | RA)

static void test_alignment(void)
{
	/*  The CPUs which are like the 750 (4.5.6):  */
	const int like_750 = cpu->is_32bit && !is_601 && !is_405;
	const uint32_t p = DATA + 0x1000;
	static const struct {
		const char	*name;
		uint32_t	iword, dsisr;
	} ops[] = {
		/*  Integers never cause an exception:  */
		{ "lwz", LWZ, 0 }, { "stw", STW, 0 }, { "lhz", LHZ, 0 },
		{ "sth", STH, 0 },

		{ "lfs", LFS, DSISR(0, 0, 8, RT) },
		{ "lfd", LFD, DSISR(0, 0, 9, RT) },
		{ "stfs", STFS, DSISR(0, 0, 10, RT) },
		{ "stfd", STFD, DSISR(0, 0, 11, RT) },
		{ "lfsu", LFS + (1 << 26), DSISR(0, 1, 8, RT) },
		{ "lfsx", X31(535, RT, RA, RB), DSISR(3, 0, 8, RT) },
		{ "lfdx", X31(599, RT, RA, RB), DSISR(3, 0, 9, RT) },
		{ "stfsx", X31(663, RT, RA, RB), DSISR(3, 0, 10, RT) },
		{ "stfdux", X31(759, RT, RA, RB), DSISR(3, 1, 11, RT) },
		{ "stfiwx", STFIWX, DSISR(3, 0, 15, RT) },
		{ "lmw", LMW, DSISR(0, 0, 7, 28) },
		{ "stmw", STMW, DSISR(0, 1, 7, 28) },
	};
	size_t i;
	int offset;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
		for (offset = 0; offset < 8; offset++) {
			int fp = i >= 4 && ops[i].iword != LMW &&
			    ops[i].iword != STMW;

			if ((fp && is_405) || (is_601 && ops[i].iword == STFIWX))
				continue;
			/*  With update, rA would change:  */
			if (!(offset & 3 && like_750) && strchr(ops[i].name, 'u'))
				continue;

			access_at(ops[i].name, ops[i].iword, DATA + 8 + offset,
			    0, offset & 3 && like_750 ? ops[i].dsisr : 0);

			/*  Across a page, without address translation:  */
			access_at(ops[i].name, ops[i].iword, p - 8 + offset,
			    0, offset & 3 && like_750 ? ops[i].dsisr : 0);
		}

	for (offset = 0; offset < 4; offset++) {
		/*  lwarx and stwcx.: not on the 601, unless they cross a page. */
		cpu->cd.ppc.ll_bit = 1;
		cpu->cd.ppc.ll_addr = DATA + offset;
		cpu->cd.ppc.cr = 0;
		access_at("lwarx", LWARX, DATA + offset, 0,
		    offset && !is_601 ? DSISR(0, 0, 0, RT) : 0);
		access_at("stwcx.", STWCX, DATA + offset, 0,
		    offset && !is_601 ? DSISR(2, 0, 2, RT) : 0);

		/*  Strings are only a problem if they cross a page:  */
		access_at("lswi", LSWI16, DATA + offset, 0, 0);
		access_at("stswi", STSWI16, DATA + offset, 0, 0);
		access_at("lswx", LSWX, p - 8 + offset, 0, offset && like_750 ?
		    DSISR(1, 0, 8, RT) : 0);
		access_at("stswi", STSWI16, p - 8 + offset, 0,
		    offset && like_750 ? DSISR(1, 0, 11, RT) : 0);
		if (!is_405) {
			spr[SPR_EAR] = 0x80000000;
			access_at("eciwx", ECIWX, DATA + offset, 0,
			    offset ? DSISR(2, 1, 4, RT) : 0);
			access_at("ecowx", ECOWX, DATA + offset, 0,
			    offset ? DSISR(2, 1, 6, RT) : 0);
		}
	}

	/*  Table 6-13 has another value for ldarx, which is the one of stw. This is
	    what follows from table 6-12.  */
	if (!cpu->is_32bit)
		for (offset = 0; offset < 8; offset++) {
			cpu->cd.ppc.ll_bit = 1;
			cpu->cd.ppc.ll_addr = DATA + offset;
			access_at("ldarx", LDARX, DATA + offset, 0, offset ?
			    DSISR(0, 0, 1, RT) : 0);
			access_at("stdcx.", STDCX, DATA + offset, 0, offset ?
			    DSISR(2, 0, 3, RT) : 0);
		}
}


/*  Multiples and strings always cause an exception in little-endian mode. (4.5.6 in
    the 750 manual, 5.4.6.1 in the 601 manual.) The emulated CPUs can't switch to it
    yet, so this changes the byte order directly.  */
static void test_little_endian(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword, dsisr;
	} ops[] = {
		{ "lmw", LMW, DSISR(0, 0, 7, 28) },
		{ "stmw", STMW, DSISR(0, 1, 7, 28) },
		{ "lswx", LSWX, DSISR(1, 0, 8, RT) },
		{ "lswi", LSWI16, DSISR(1, 0, 9, RT) },
		{ "stswx", STSWX, DSISR(1, 0, 10, RT) },
		{ "stswi", STSWI16, DSISR(1, 0, 11, RT) },
	};
	size_t i;

	if (is_405)
		return;		/*  It has a bit for each page instead.  */

	/*  The code and the instruction words are big-endian here:  */
	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
		int failed = unit_n_failed;

		put(CODE, ops[i].iword);
		gpr[RA] = DATA;
		gpr[RB] = 0;
		spr[SPR_XER] = 16;
		cpu->byte_order = EMUL_LITTLE_ENDIAN;
		run(CODE, 0);
		cpu->byte_order = EMUL_BIG_ENDIAN;
		CHECK_EQ(cpu->pc, 0x600);
		CHECK_EQ(spr[SPR_DAR], DATA);
		CHECK_EQ(spr[SPR_DSISR], ops[i].dsisr);
		if (unit_n_failed != failed)
			printf("    ^ %s: %s\n", cpu->name, ops[i].name);
	}
}


#define	D_FORM(op)	((uint32_t) (op) << 26 | RT << 21 | RA << 16)

/*
 *  Loads and stores in little-endian byte order, which the CPU only has if it was
 *  configured that way. From the program's view, the byte at the lowest address is
 *  the least significant one, and lwbrx etc. are the other way around. (3.1.4)
 */
static void test_little_endian_loadstore(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		len, reversed, fp;
	} ops[] = {
		{ "lbz", D_FORM(34), 1, 0, 0 },
		{ "lhz", D_FORM(40), 2, 0, 0 },
		{ "lwz", D_FORM(32), 4, 0, 0 },
		{ "lwzx", X31(23, RT, RA, RB), 4, 0, 0 },
		{ "lhbrx", X31(790, RT, RA, RB), 2, 1, 0 },
		{ "lwbrx", X31(534, RT, RA, RB), 4, 1, 0 },
		{ "lfd", D_FORM(50), 8, 0, 1 },
		{ "stb", D_FORM(38), 1, 0, 0 },
		{ "sth", D_FORM(44), 2, 0, 0 },
		{ "stw", D_FORM(36), 4, 0, 0 },
		{ "stwx", X31(151, RT, RA, RB), 4, 0, 0 },
		{ "sthbrx", X31(918, RT, RA, RB), 2, 1, 0 },
		{ "stwbrx", X31(662, RT, RA, RB), 4, 1, 0 },
		{ "stfd", D_FORM(54), 8, 0, 1 },
	};
	const uint64_t value = 0x4142434445464748ULL;
	size_t i;
	int pass, j;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
	    /*  The second time, the page is known, and the fast version is used:  */
	    for (pass = 0; pass <= 1; pass++) {
		int load = i < 7, len = ops[i].len, failed = unit_n_failed;
		uint64_t *r = ops[i].fp ? &cpu->cd.ppc.fpr[RT] : &gpr[RT];
		uint64_t mask = len == 8 ? ~(uint64_t) 0 :
		    ((uint64_t) 1 << (8 * len)) - 1;
		unsigned char data[8], expected[8];

		if (ops[i].fp && is_405)
			continue;

		for (j = 0; j < len; j++)
			expected[j] = value >> (8 * (ops[i].reversed ?
			    len - 1 - j : j));
		memset(data, 0, sizeof(data));
		*r = load ? 0 : value;
		if (load)
			cpu->memory_rw(cpu, cpu->mem, DATA, expected, len,
			    MEM_WRITE, PHYSICAL);
		put(CODE, ops[i].iword);
		gpr[RA] = DATA;
		gpr[RB] = 0;
		cpu->byte_order = EMUL_LITTLE_ENDIAN;
		run(CODE, PPC_MSR_FP);
		cpu->byte_order = EMUL_BIG_ENDIAN;
		CHECK_EQ(cpu->pc, CODE + 4);
		if (load)
			CHECK_EQ(*r, value & mask);
		else {
			cpu->memory_rw(cpu, cpu->mem, DATA, data, len,
			    MEM_READ, PHYSICAL);
			CHECK(memcmp(data, expected, len) == 0);
		}
		if (unit_n_failed != failed)
			printf("    ^ %s: %s, little-endian, pass %i\n",
			    cpu->name, ops[i].name, pass);
	    }
}


/*
 *  The 601 handles any alignment, but not if one address translation isn't enough.
 *  (5.4.6.1. The numbers of bytes are 2, 4, 8 and 16.)
 */
static void test_alignment_601(void)
{
	const uint32_t rw = DATA | 2 | PTE_R | PTE_C;
	const uint32_t p = VIRT + 0x1000, s = VIRT2;
	int i;

	init_translation();
	map(VIRT, rw);
	map(VIRT + 0x1000, rw + 0x1000);
	map(VIRT2 - 0x1000, rw + 0x2000);
	map(VIRT2, rw + 0x3000);

	access_at("lhz", LHZ, p - 1, DR, DSISR(0, 0, 4, RT));
	access_at("sth", STH, p - 1, DR, DSISR(0, 0, 6, RT));
	access_at("lwz", LWZ, p - 5, DR, 0);
	access_at("lwz", LWZ, p - 2, DR, DSISR(0, 0, 0, RT));
	access_at("stw", STW, p - 3, DR, DSISR(0, 0, 2, RT));
	access_at("lfd", LFD, p - 9, DR, 0);
	access_at("lfd", LFD, p - 4, DR, DSISR(0, 0, 9, RT));
	access_at("stfs", STFS, p - 1, DR, DSISR(0, 0, 10, RT));

	/*  Word-aligned multiples and strings may cross a page, but not a
	    segment:  */
	access_at("lmw", LMW, p - 8, DR, 0);
	access_at("stmw", STMW, p - 8, DR, 0);
	access_at("lmw", LMW, p - 7, DR, DSISR(0, 0, 7, 28));
	access_at("lmw", LMW, p - 17, DR, 0);
	access_at("lmw", LMW, s - 8, DR, DSISR(0, 0, 7, 28));
	access_at("lswi", LSWI16, p - 8, DR, 0);
	access_at("stswi", STSWI16, p - 6, DR, DSISR(1, 0, 11, RT));
	access_at("lswx", LSWX, s - 4, DR, DSISR(1, 0, 8, RT));

	/*  lscbx: always, even if the byte is found before that.  */
	for (i = 0; i < 4; i++)
		access_at("lscbx", LSCBX, p - 8 + i, DR,
		    DSISR(1, 0, 4, RT));
	access_at("lscbx", LSCBX, p - 16, DR, 0);

	/*  No exception with a BAT, or without address translation:  */
	set_bat(2, VIRT, 0, 0x1ffff, 2);
	access_at("lhz, BAT", LHZ, p - 1, DR, 0);
	clear_bat(2);
	access_at("lhz, real", LHZ, DATA + 0xfff, 0, 0);
	access_at("lhz, real", LHZ, 0x0fffffff, 0, DSISR(0, 0, 4, RT));
	access_at("lmw, real", LMW, 0x0ffffff8, 0, DSISR(0, 0, 7, 28));
}


/*  An access which crosses a page, where one of the pages can't be accessed: DAR is
    in that page. Nothing is stored, and no registers are changed.  */
static void test_crossing_fault(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		store, offset;
	} ops[] = {
		{ "lhz", LHZ, 0, 1 }, { "lwz", LWZ, 0, 2 }, { "sth", STH, 1, 1 },
		{ "stw", STW, 1, 3 }, { "lfd", LFD, 0, 4 },
		{ "stfd", STFD, 1, 4 }, { "lwzu", LWZ + (1 << 26), 0, 1 },
		{ "stwu", STW + (1 << 26), 1, 1 }, { "lmw", LMW, 0, 8 },
	};
	const uint32_t rw = DATA | 2 | PTE_R | PTE_C, p = VIRT + 0x1000;
	size_t i;
	int bad, prot;

	init_translation();
	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
	    for (bad = 0; bad <= 1; bad++)
		for (prot = 0; prot <= 1; prot++) {
			uint32_t addr = p - ops[i].offset;
			uint32_t low = prot ? DATA | 3 | PTE_R : 0;
			int failed = unit_n_failed;

			/*  The 603 has its own exceptions for a missing page:  */
			if ((prot && !ops[i].store) || (is_603 && !prot))
				continue;
			/*  and the 601 causes an Alignment exception:  */
			if (is_601 && ops[i].iword != LMW)
				continue;

			map(VIRT, bad == 0 ? low : rw);
			map(p, bad == 1 ? (low ? low + 0x1000 : 0) : rw + 0x1000);
			put(DATA + 0xff8, 0x11111111);
			put(DATA + 0xffc, 0x11111111);
			put(DATA + 0x1000, 0x11111111);
			gpr[RA] = addr;
			gpr[RT] = gpr[28] = gpr[31] = 0x1234;
			cpu->cd.ppc.fpr[RT] = 0x1234;
			run_exception(ops[i].name, ops[i].iword,
			    PPC_MSR_FP | PPC_MSR_DR, 3, 0);
			CHECK_EQ(spr[SPR_DAR], bad ? p : addr);
			CHECK_EQ(spr[SPR_DSISR], (prot ? PROTECT : NOTFOUND) |
			    (ops[i].store ? STORE : 0));
			CHECK_EQ(gpr[RA], addr);
			CHECK_EQ(gpr[RT], 0x1234);
			CHECK_EQ(gpr[28], 0x1234);
			CHECK_EQ(cpu->cd.ppc.fpr[RT], 0x1234);
			CHECK_EQ(get(DATA + 0xff8), 0x11111111);
			CHECK_EQ(get(DATA + 0xffc), 0x11111111);
			CHECK_EQ(get(DATA + 0x1000), 0x11111111);
			if (unit_n_failed != failed)
				printf("    ^ %s: %s, page %i, prot %i\n",
				    cpu->name, ops[i].name, bad, prot);
		}
}


/*
 *  mtmsr turns on MSR[IR], but its page isn't mapped, so the next instruction can't be
 *  fetched. (An instruction which was translated by the emulator's read-ahead is still
 *  executed, as one which was prefetched may be, without isync. So mtmsr is the last
 *  one of these here.)
 */
static void test_fetch_fault_after_mtmsr(void)
{
	const uint32_t phys = 0x60000;
	const uint32_t next = phys + 4 * MAX_DYNTRANS_READAHEAD + 4;
	uint32_t a;
	int failed = unit_n_failed;

	for (a = phys; a < next - 4; a += 4)
		put(a, NOP);
	put(next - 4, 0x7ce00124);	/*  mtmsr r7  */
	put(next, 0x39080001);		/*  addi r8,r8,1  */
	put(next + 4, B_SELF);
	gpr[7] = PPC_MSR_IR | PPC_MSR_ME;
	gpr[8] = 0;
	spr[SPR_SRR0] = NOT_CHANGED;
	run(phys, PPC_MSR_ME);
	CHECK(cpu->running);
	CHECK_EQ(cpu->pc, is_603 ? 0x1000 : is_405 ? 0x1200 : 0x400);
	CHECK_EQ(spr[SPR_SRR0], next);
	CHECK_EQ(gpr[8], 0);
	if (unit_n_failed != failed)
		printf("    ^ %s\n", cpu->name);
}


/*  dcbz, for pages which are write-through (0x40), caching-inhibited (0x20), or
    neither. (6.4.6; 750, table 2-53; 405, table 5-10.)  */
static void test_dcbz(void)
{
	const uint32_t dsisr = DSISR(2, 1, 15, 0);
	int wimg, i;

	if (is_405) {
		/*  The registers have one bit for each 128 MB:  */
		for (i = 0; i < 4; i++) {
			spr[SPR_DCCR] = i & 1 ? 0x80000000 : 0x7fffffff;
			spr[SPR_DCWR] = i & 2 ? 0x80000000 : 0x7fffffff;
			access_at("dcbz", DCBZ, DATA + 5, 0, i != 1);
		}
		return;
	}

	init_translation();
	for (wimg = 0; wimg < 0x80; wimg += 8) {
		map(VIRT, DATA | 2 | PTE_R | PTE_C | wimg);
		put(DATA, 0x1234);
		access_at("dcbz", DCBZ, VIRT + 5, DR, wimg & 0x60 ? dsisr : 0);
		CHECK_EQ(get(DATA), wimg & 0x60 ? 0x1234 : 0);

		/*  The second time, the page is known already:  */
		put(DATA, 0x1234);
		put(CODE, STW);
		put(CODE + 4, DCBZ);
		put(CODE + 8, B_SELF);
		gpr[RA] = VIRT;
		run(CODE, DR);
		CHECK_EQ(cpu->pc, wimg & 0x60 ? 0x600 : CODE + 8);

		set_bat(2, VIRT, CODE, 0x1ffff, 2);
		spr[is_601 ? SPR_IBAT2U : SPR_DBAT2L] |= wimg;
		access_at("dcbz, BAT", DCBZ, VIRT + DATA - CODE, DR, wimg & 0x60 ? dsisr : 0);
		clear_bat(2);
	}
	access_at("dcbz, real", DCBZ, DATA, 0, 0);
}


/*
 *  The R and C bits (7.5.3): R is set by an access which is permitted, and C by a
 *  store. The word of the PTE is in memory, big-endian.
 */
static void test_rc_bits(void)
{
	const uint32_t low = DATA | 2, pte = pte_addr(VIRT) + 4;
	int i;

	init_translation();

	/*  A load, and then a store, in the same program, so that the store could
	    use the translation of the load:  */
	map(VIRT, low);
	put(DATA + 0x10, 0x12345678);
	put(CODE, LWZ + 0x10);
	put(CODE + 4, B_SELF);
	gpr[RA] = VIRT;
	run(CODE, DR);
	CHECK_EQ(gpr[RT], 0x12345678);
	CHECK_EQ(get(pte), low | PTE_R);

	put(CODE, LWZ + 0x10);
	put(CODE + 4, LWZ + 0x10);
	put(CODE + 8, STW + 0x14);
	put(CODE + 12, B_SELF);
	run(CODE, DR);
	CHECK_EQ(cpu->pc, CODE + 12);
	CHECK_EQ(get(DATA + 0x14), 0x12345678);
	CHECK_EQ(get(pte), low | PTE_R | PTE_C);

	/*  The guest clears C, and invalidates the TLB entry. All segments are
	    affected (page 8-213), so EA[0-3] can be different.  */
	put(pte, low);
	put(CODE, X31(306, 0, 0, RB));		/*  tlbie  */
	put(CODE + 4, STW + 0x18);
	put(CODE + 8, B_SELF);
	gpr[RB] = VIRT & 0x0fffffff;
	run(CODE, DR);
	CHECK_EQ(cpu->pc, CODE + 8);
	CHECK_EQ(get(DATA + 0x18), 0x12345678);
	CHECK_EQ(get(pte), low | PTE_R | PTE_C);

	/*  A store without a load before it, and a store which isn't permitted:  */
	map(VIRT, low);
	run_ok("stw", STW, DR);
	CHECK_EQ(get(pte), low | PTE_R | PTE_C);
	map(VIRT, DATA | 3);
	run_exception("stw", STW, DR, 3, 0);
	CHECK_EQ(get(pte) & PTE_C, 0);

	/*  An instruction fetch:  */
	map(VIRT, low);
	put(DATA, B_SELF);
	run(VIRT, PPC_MSR_IR);
	CHECK_EQ(cpu->pc, VIRT);
	CHECK_EQ(get(pte), low | PTE_R);

	/*  Accesses by the debugger change nothing:  */
	map(VIRT, low);
	for (i = 0; i <= 1; i++) {
		unsigned char buf[4] = { 1, 2, 3, 4 };

		cpu->cd.ppc.msr = DR;
		CHECK(cpu->memory_rw(cpu, cpu->mem, VIRT, buf, 4,
		    i ? MEM_WRITE : MEM_READ, CACHE_DATA | NO_EXCEPTIONS));
		CHECK_EQ(get(pte), low);
	}

	/*  The secondary hash group:  */
	map(VIRT, 0);
	put((pte_addr(VIRT) ^ 0xffc0) + 8, 0x80000040 |
	    ((VSID + 16 * (VIRT >> 28)) << 7));
	put((pte_addr(VIRT) ^ 0xffc0) + 12, low);
	run_ok("stw", STW, DR);
	CHECK_EQ(get((pte_addr(VIRT) ^ 0xffc0) + 12), low | PTE_R | PTE_C);
}


/*  mtspr to a BAT or SDR1 affects accesses to pages which have been used:  */
static void test_translation_registers(void)
{
	/*  lwz r6,0(r4); mtspr SPR,r7; lwz r8,0(r4)  */
	static const struct {
		int		spr;
		uint32_t	value;
	} changes[] = {
		{ SPR_DBAT1L, 0x40002 }, { SPR_DBAT1U, VIRT | 1 | 0x100000 },
		{ SPR_SDR1, PAGE_TABLE + 0x10000 }
	};
	int i;

	put(DATA, 0x11111111);
	put(0x40000 + (DATA - CODE), 0x22222222);

	for (i = 0; i < 3; i++) {
		int failed = unit_n_failed;
		uint32_t ea = VIRT + DATA - CODE;

		/*  The 601 has no DBATs:  */
		if (is_601 && changes[i].spr != SPR_SDR1)
			continue;

		init_translation();
		if (changes[i].spr == SPR_SDR1) {
			/*  The second page table maps the page to 0x50000:  */
			map(ea, DATA | 2 | PTE_R | PTE_C);
			put(pte_addr(ea) + 0x10000, 0x80000000 |
			    ((VSID + 16 * (VIRT >> 28)) << 7));
			put(pte_addr(ea) + 0x10004, 0x50000 | 2 | PTE_R | PTE_C);
			put(0x50000, 0x22222222);
		} else {
			spr[SPR_DBAT1U] = VIRT | 3;
			spr[SPR_DBAT1L] = CODE | 2;
		}
		put(CODE, LWZ);
		put(CODE + 4, MTSPR(changes[i].spr, 7));
		put(CODE + 8, LWZ + (2 << 21));
		put(CODE + 12, B_SELF);
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		gpr[RA] = ea;
		gpr[7] = changes[i].value;
		gpr[8] = 0;
		run(CODE, DR);
		CHECK_EQ(gpr[RT], 0x11111111);
		CHECK_EQ(spr[changes[i].spr], changes[i].value);
		if (changes[i].spr == SPR_DBAT1U) {
			/*  Valid only in user mode now:  */
			CHECK_EQ(cpu->pc, is_603 ? 0x1100 : 0x300);
			CHECK_EQ(spr[SPR_SRR0], CODE + 8);
		} else {
			CHECK_EQ(cpu->pc, CODE + 12);
			CHECK_EQ(gpr[8], 0x22222222);
		}
		if (unit_n_failed != failed)
			printf("    ^ %s: mtspr %i\n", cpu->name,
			    changes[i].spr);
	}
	init_translation();
}


/*
 *  The BATs of the 601: four, for instructions and data, which are used by programs
 *  with mtspr. (601, 6.7, and tables 6-7, 6-8, 6-11, and 6-12.)
 */
static void test_bats_601(void)
{
	static const uint32_t sizes[] = { 0, 1, 3, 7, 0xf, 0x1f, 0x3f };
	const uint32_t ok = 0x20000000;		/*  (not a value of DSISR)  */
	int nr, user, key, pp, i;
	size_t n;

	/*  The registers are zero after a reset:  */
	new_cpu("PPC601");
	for (i = SPR_IBAT0U; i <= SPR_DBAT3L; i++)
		CHECK_EQ(spr[i], 0);

	init_translation();

	/*  Each BAT, written by a program:  */
	put(DATA, 0x12345678);
	for (nr = 2; nr < 4; nr++) {
		put(CODE, MTSPR(SPR_IBAT0U + 2 * nr, 7));
		put(CODE + 4, MTSPR(SPR_IBAT0L + 2 * nr, 8));
		put(CODE + 8, LWZ);
		put(CODE + 12, STW + 4);
		put(CODE + 16, B_SELF);
		gpr[7] = VIRT | 2;
		gpr[8] = CODE | 0x40;
		gpr[RA] = VIRT + DATA - CODE;
		gpr[RT] = 0;
		put(DATA + 4, 0);
		run(CODE, DR);
		CHECK_EQ(cpu->pc, CODE + 16);
		CHECK_EQ(gpr[RT], 0x12345678);
		CHECK_EQ(get(DATA + 4), 0x12345678);

		/*  Not valid:  */
		gpr[8] = CODE;
		run(CODE, DR);
		CHECK_EQ(cpu->pc, 0x300);
		CHECK_EQ(spr[SPR_SRR0], CODE + 8);
		CHECK_EQ(spr[SPR_DSISR], 0x40000000);
		clear_bat(nr);
	}

	/*  mtspr to a DBAT, which the 601 doesn't have, does nothing:  */
	gpr[7] = VIRT | 3;
	run_ok("mtspr DBAT2U", MTSPR(SPR_DBAT2U, 7), 0);
	gpr[7] = CODE | 2;
	run_ok("mtspr DBAT2L", MTSPR(SPR_DBAT2L, 7), 0);
	gpr[RA] = VIRT;
	run_exception("lwz, DBAT", LWZ, DR, 3, 0);

	/*  The block sizes: the last word of the block, and the next one.  */
	for (n = 0; n < sizeof(sizes) / sizeof(sizes[0]); n++) {
		uint32_t mask = sizes[n] << 17 | 0x1ffff;

		set_bat(2, VIRT + mask + 1, 0x800000, mask, 2);
		put(0x800000 + mask - 3, 0x55550000 + n);
		gpr[RA] = VIRT + 2 * mask + 1 - 3;
		run_ok("lwz, last word", LWZ, DR);
		CHECK_EQ(gpr[RT], 0x55550000U + n);
		gpr[RA] = VIRT + 2 * mask + 2;
		run_exception("lwz, after the block", LWZ, DR, 3, 0);
		gpr[RA] = VIRT + mask - 3;
		run_exception("lwz, before the block", LWZ, DR, 3, 0);
	}

	/*  Access rights. The other key has the opposite value:  */
	for (user = 0; user <= 1; user++)
	    for (key = 0; key <= 1; key++)
		for (pp = 0; pp < 4; pp++) {
			uint64_t msr = PPC_MSR_ME | (user ? PPC_MSR_PR : 0);
			uint32_t load = key && pp == 0 ? 0x08000000 : ok;
			uint32_t store = pp == 3 || (key && pp != 2) ?
			    0x0a000000 : ok;
			int failed = unit_n_failed;

			spr[SPR_IBAT2U] = VIRT | (key == user ? 4 : 8) | pp;
			spr[SPR_IBAT2L] = CODE | 0x40;
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
			put(DATA, B_SELF);
			gpr[RA] = VIRT + DATA - CODE;

			for (i = 0; i <= 1; i++) {
				uint32_t dsisr = i ? store : load;

				spr[SPR_DSISR] = ok;
				if (dsisr == ok)
					run_ok("access", i ? STW : LWZ,
					    msr | DR);
				else
					run_exception("access", i ? STW : LWZ,
					    msr | DR, 3, 0);
				CHECK_EQ(spr[SPR_DSISR], dsisr);
			}

			put(DATA, B_SELF);
			run(VIRT + DATA - CODE, msr | PPC_MSR_IR);
			CHECK_EQ(cpu->pc, load == ok ? VIRT + DATA - CODE :
			    0x400);
			if (load != ok)
				CHECK_EQ(spr[SPR_SRR1], msr | PPC_MSR_IR |
				    0x08000000);
			if (unit_n_failed != failed)
				printf("    ^ user %i, key %i, PP %i\n", user,
				    key, pp);
		}

	/*  A segment register with T = 1 has priority: (6.7.2, table 6-10)  */
	set_bat(2, VIRT, CODE, 0x1ffff, 2);
	cpu->cd.ppc.sr[VIRT >> 28] |= 0x80000000;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	put(DATA, B_SELF);
	run(VIRT + DATA - CODE, PPC_MSR_IR);
	CHECK_EQ(cpu->pc, 0x400);
	gpr[RA] = VIRT + DATA - CODE;
	run_one(LWZ, DR);
	CHECK_EQ(cpu->pc, 0xa00);

	init_translation();
}


/*
 *  Direct-store segments: T = 1 in the segment register. The 750 doesn't support
 *  them. (7.7.4, 7.7.5, and table 6-9; 750, 4.5.3 and 5.1.3.) XXX guess: nor do
 *  the others, except for the 601.
 */
static void test_direct_store(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
		int		store;
	} ops[] = {
		{ "lwz", LWZ, 0 }, { "stw", STW, 1 }, { "lfd", LFD, 0 },
		{ "stfd", STFD, 1 }, { "lwarx", LWARX, 0 },
		{ "stwcx.", STWCX, 1 }, { "lmw", LMW, 0 }, { "stmw", STMW, 1 },
		{ "lswi", LSWI16, 0 }, { "eciwx", ECIWX, 0 },
		{ "ecowx", ECOWX, 1 }, { "lscbx", LSCBX, 0 },
	};
	size_t i;

	init_translation();
	spr[SPR_EAR] = 0x80000000;
	map(VIRT, DATA | 2 | PTE_R | PTE_C);
	cpu->cd.ppc.sr[VIRT >> 28] |= 0x80000000;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
		int failed = unit_n_failed;
		int fp = ops[i].iword == LFD || ops[i].iword == STFD;

		if (ops[i].iword == LSCBX && !is_601)
			continue;
		if (is_601 && (ops[i].iword == ECIWX || ops[i].iword == ECOWX))
			continue;
		gpr[RA] = VIRT;
		gpr[RB] = 0;
		gpr[RT] = 0x1234;
		spr[SPR_XER] = 16;
		cpu->cd.ppc.ll_bit = 1;
		cpu->cd.ppc.ll_addr = VIRT;
		run_one(ops[i].iword, DR | PPC_MSR_FP);
		CHECK_EQ(spr[SPR_DAR], VIRT);
		CHECK_EQ(gpr[RT], 0x1234);
		if (is_601 && fp) {
			/*  Table 5-14  */
			CHECK_EQ(cpu->pc, 0x600);
			CHECK_EQ(spr[SPR_SRR0], CODE);
		} else if (is_601 && ops[i].iword != LWARX && ops[i].iword !=
		    STWCX && ops[i].iword != LSCBX) {
			/*  I/O controller interface error: SRR0 is the next
			    instruction. (5.4.10.) XXX guess: no controller
			    answers.  */
			CHECK_EQ(cpu->pc, 0xa00);
			CHECK_EQ(spr[SPR_SRR0], CODE + 4);
		} else {
			CHECK_EQ(cpu->pc, 0x300);
			CHECK_EQ(spr[SPR_SRR0], CODE);
			CHECK_EQ(spr[SPR_DSISR], DIRECT |
			    (ops[i].store ? STORE : 0));
		}
		if (unit_n_failed != failed)
			printf("    ^ %s: %s, T = 1\n", cpu->name, ops[i].name);
	}

	/*  Cache instructions do nothing:  */
	gpr[RA] = VIRT;
	put(DATA, 0x1234);
	run_ok("dcbz, T = 1", DCBZ, DR);
	run_ok("dcbi, T = 1", DCBI, DR);
	CHECK_EQ(get(DATA), 0x1234);

	/*  No instructions can be there:  */
	run(VIRT, PPC_MSR_IR);
	CHECK_EQ(cpu->pc, 0x400);
	CHECK_EQ(spr[SPR_SRR1], PPC_MSR_IR | 0x10000000);

	if (!is_601) {
		/*  A BAT, or no translation, has priority:  */
		run_ok("lwz, real", LWZ, 0);
		set_bat(2, VIRT, CODE, 0x1ffff, 2);
		gpr[RA] = VIRT + DATA - CODE;
		run_ok("lwz, BAT", LWZ, DR);
		CHECK_EQ(gpr[RT], 0x1234);
	} else {
		/*  Even without address translation:  */
		run_one(LWZ, 0);
		CHECK_EQ(cpu->pc, 0xa00);

		/*  BUID = 0x7f: "memory-forced", to the segment in the lowest
		    bits. (6.10.4)  */
		cpu->cd.ppc.sr[VIRT >> 28] = 0x87f00000;
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		access_at("lwz, memory-forced", LWZ, VIRT + DATA, 0, 0);
		CHECK_EQ(gpr[RT], 0x1234);
		access_at("lwz, memory-forced", LWZ, VIRT + DATA, DR, 0);
		CHECK_EQ(gpr[RT], 0x1234);
		access_at("lwz, memory-forced", LWZ, VIRT + 0xffffffe, DR,
		    DSISR(0, 0, 0, RT));
	}
	init_translation();
}


int main(void)
{
	static const char *cpus[] = { "PPC405GP", "PPC601", "PPC603", "PPC604",
	    "PPC750", "MPC7400", "G4e", "PPC620", "PPC970" };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		new_cpu(cpus[i]);
		test_alignment();
		test_little_endian();
		test_little_endian_loadstore();
		if (is_601) {
			test_alignment_601();
			test_bats_601();
		}
		if (cpu->is_32bit && !is_405) {
			test_crossing_fault();
			test_rc_bits();
			test_translation_registers();
			test_direct_store();
		}
		if (cpu->is_32bit)
			test_fetch_fault_after_mtmsr();
		if (cpu->is_32bit)
			test_dcbz();
	}

	return unit_result();
}
