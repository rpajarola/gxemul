/*
 *  Unit test of PowerPC data accesses: Alignment exceptions, accesses which cross
 *  a page, the R and C bits of the page table, changes of the registers which the
 *  address translation uses, and direct-store segments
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
	spr[SPR_DBAT1U] = VIRT | 3;
	spr[SPR_DBAT1L] = 2;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	access_at("lhz, BAT", LHZ, p - 1, DR, 0);
	spr[SPR_DBAT1U] = 0;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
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

		if (is_601)
			continue;	/*  Its BATs are different.  */
		spr[SPR_DBAT1U] = VIRT | 3;
		spr[SPR_DBAT1L] = CODE | wimg | 2;	/*  128 KB  */
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		access_at("dcbz, BAT", DCBZ, VIRT + DATA - CODE, DR, wimg & 0x60 ? dsisr : 0);
		spr[SPR_DBAT1U] = 0;
	}
	access_at("dcbz, real", DCBZ, DATA, 0, 0);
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
		if (is_601)
			test_alignment_601();
		if (cpu->is_32bit && !is_405)
			test_crossing_fault();
		if (cpu->is_32bit)
			test_dcbz();
	}

	return unit_result();
}
