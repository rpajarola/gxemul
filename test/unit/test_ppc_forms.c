/*
 *  Unit test of PowerPC instructions which only some CPUs have, of invalid forms,
 *  and of special-purpose registers (src/cpus/cpu_ppc_instr.c).
 *
 *  Most of the invalid forms, whose result is undefined, are only there to check
 *  that they don't stop the emulator.
 *
 *  Manuals which are referred to: 601 = PowerPC 601 RISC Microprocessor User's
 *  Manual, 750 = MPC750 RISC Microprocessor Family User's Manual, 405 = PPC405
 *  Core User's Manual. Other sections are those of The Programming Environments
 *  Manual, 32-bit edition.
 */

#include "test_ppc_run.h"

#define	TARGET		0x4000


static void test_cntlzw(void)
{
	static const uint32_t values[] = { 0, 1, 0x80000000, 0x00010000 };
	static const int zeroes[] = { 32, 31, 0, 15 };
	int i;

	for (i = 0; i < 4; i++) {
		gpr[RT] = values[i];
		cpu->cd.ppc.cr = 0x77777777;
		spr[SPR_XER] = i & 1 ? 0x80000000 : 0;
		run_ok("cntlzw.", X31(26, RT, RA, 0) | 1, 0);
		CHECK_EQ(gpr[RA], (uint64_t) zeroes[i]);
		CHECK_EQ(cpu->cd.ppc.cr, 0x07777777U | (i & 1) << 28 |
		    (zeroes[i] == 0 ? 0x20000000 : 0x40000000));
	}
	spr[SPR_XER] = 0;
}


/*  Runs a branch, which should go to target if taken:  */
static void branch(const char *name, uint32_t iword, int taken, uint32_t target)
{
	int failed = unit_n_failed;

	spr[SPR_LR] = NOT_CHANGED;
	put(target, B_SELF);
	run_one(iword, 0);
	CHECK_EQ(cpu->pc, taken ? target : CODE + 4);
	CHECK_EQ(spr[SPR_LR], iword & 1 ? CODE + 4 : NOT_CHANGED);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


static void test_branches(void)
{
	int lk, bo;

	for (lk = 0; lk <= 1; lk++) {
		const uint32_t bca = (16U << 26) | 2 | lk;
		const uint32_t bcctr = (19U << 26) | (528 << 1) | lk;

		/*  The condition is CR bit 2, which is 1:  */
		cpu->cd.ppc.cr = 0x20000000;
		branch("bca, always", bca | (20 << 21) | TARGET, 1, TARGET);
		branch("bca, same page", bca | (20 << 21) | 0x20, 1, 0x20);
		branch("bca, true", bca | (12 << 21) | (2 << 16) | TARGET, 1,
		    TARGET);
		branch("bca, false", bca | (4 << 21) | (2 << 16) | TARGET, 0,
		    TARGET);
		spr[SPR_CTR] = 2;
		branch("bdnza", bca | (16 << 21) | TARGET, 1, TARGET);
		CHECK_EQ(spr[SPR_CTR], 1);
		branch("bdnza", bca | (16 << 21) | TARGET, 0, TARGET);
		CHECK_EQ(spr[SPR_CTR], 0);

		/*  bcctr with BO[2] = 0: CTR is decremented. The 405 uses the new
		    value as the address (405, page 9-26), and the 601 the old
		    one (601, page 10-23). The others are a guess.  */
		for (bo = 0; bo < 32; bo++) {
			int cond_ok = bo & 16 || bo & 8;	/*  true  */
			uint32_t addr = TARGET + (is_405 ? 0xfc : 0x100);

			if (bo & 4)
				continue;
			spr[SPR_CTR] = TARGET + 0x100;
			branch("bcctr, decrement", bcctr | (bo << 21) |
			    (2 << 16), cond_ok && !(bo & 2), addr);
			CHECK_EQ(spr[SPR_CTR], TARGET + 0xff);
		}
		spr[SPR_CTR] = 1;
		branch("bcctr, decrement to 0", bcctr | (18 << 21), 1, 0);
		CHECK_EQ(spr[SPR_CTR], 0);
	}
}


/*  Loads and stores with update where rA = 0: r0 isn't used as the base, and isn't
    changed. (601, 3.5.2 and 3.5.3. A guess for the others.)  */
static void test_update_r0(void)
{
	static const struct {
		uint32_t	op;	/*  or the extended opcode  */
		int		size, zero, load, fp, only64;
	} ops[] = {
		{ 35, 1, 1, 1, 0, 0 }, { 39, 1, 1, 0, 0, 0 },	/*  lbzu, stbu  */
		{ 41, 2, 1, 1, 0, 0 }, { 43, 2, 0, 1, 0, 0 },	/*  lhzu, lhau  */
		{ 45, 2, 1, 0, 0, 0 },				/*  sthu  */
		{ 33, 4, 1, 1, 0, 0 }, { 37, 4, 1, 0, 0, 0 },	/*  lwzu, stwu  */
		{ 58, 8, 1, 1, 0, 1 }, { 62, 8, 1, 0, 0, 1 },	/*  ldu, stdu  */
		{ 49, 4, 1, 1, 1, 0 }, { 53, 4, 1, 0, 1, 0 },	/*  lfsu, stfsu  */
		{ 51, 8, 1, 1, 1, 0 }, { 55, 8, 1, 0, 1, 0 },	/*  lfdu, stfdu  */
		{ 119, 1, 1, 1, 0, 0 }, { 247, 1, 1, 0, 0, 0 },	/*  lbzux...  */
		{ 311, 2, 1, 1, 0, 0 }, { 375, 2, 0, 1, 0, 0 },
		{ 439, 2, 1, 0, 0, 0 },
		{ 55 + 1024, 4, 1, 1, 0, 0 }, { 183, 4, 1, 0, 0, 0 },
		{ 53 + 1024, 8, 1, 1, 0, 1 }, { 181, 8, 1, 0, 0, 1 },
		{ 373, 4, 0, 1, 0, 1 },
		{ 567, 4, 1, 1, 1, 0 }, { 695, 4, 1, 0, 1, 0 },
		{ 631, 8, 1, 1, 1, 0 }, { 759, 8, 1, 0, 1, 0 },
	};
	const uint32_t addr = 0x3000;
	const uint64_t pattern = 0xc0a1a2a3a4a5a6a7ULL;
	size_t i;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
		int size = ops[i].size, load = ops[i].load, fp = ops[i].fp;
		int failed = unit_n_failed;
		uint32_t iword;
		uint64_t value = pattern >> (64 - 8 * size), mem;

		if ((ops[i].only64 && cpu->is_32bit) || (fp && is_405))
			continue;
		if (ops[i].op < 64)
			iword = (ops[i].op << 26) | (RT << 21) | addr |
			    ops[i].only64;
		else
			iword = X31(ops[i].op & 1023, RT, 0, RB);

		put(addr, load ? pattern >> 32 : 0);
		put(addr + 4, load ? (uint32_t) pattern : 0);
		gpr[0] = 0x1234;
		gpr[RB] = addr;
		gpr[RT] = load ? 0 : value;
		cpu->cd.ppc.fpr[RT] = load ? 0 : 0xc014345460000000ULL;
		run_ok("rA = 0, update", iword, PPC_MSR_FP);
		CHECK_EQ(gpr[0], 0x1234);
		CHECK_EQ(gpr[RB], addr);

		mem = (uint64_t) get(addr) << 32 | get(addr + 4);
		if (load && fp)
			CHECK_EQ(cpu->cd.ppc.fpr[RT], size == 8 ? pattern :
			    0xc014345460000000ULL);
		else if (load) {
			if (!ops[i].zero && size == 2)
				value = (int64_t) (int16_t) value;
			if (!ops[i].zero && size == 4)
				value = (int64_t) (int32_t) value;
			if (cpu->is_32bit)
				value = (uint32_t) value;
			CHECK_EQ(cpu->is_32bit ? (uint32_t) gpr[RT] : gpr[RT],
			    value);
		} else if (fp)
			CHECK_EQ(mem, size == 8 ? 0xc014345460000000ULL :
			    0xc0a1a2a300000000ULL);
		else
			CHECK_EQ(mem, value << (64 - 8 * size));

		if (unit_n_failed != failed)
			printf("    ^ %s: opcode %i\n", cpu->name,
			    (int) ops[i].op);
	}

	/*  rA = rD: the register is loaded. (Same sections.)  */
	put(DATA + 8, 0x11223344);
	gpr[RT] = DATA;
	run_ok("lwzu r6,8(r6)", (33U << 26) | (RT << 21) | (RT << 16) | 8, 0);
	CHECK_EQ(gpr[RT], 0x11223344);
	gpr[RT] = DATA;
	gpr[RB] = 8;
	run_ok("lwzux r6,r6,r5", X31(55, RT, RT, RB), 0);
	CHECK_EQ(gpr[RT], 0x11223344);
	gpr[RT] = DATA;
	run_ok("stwu r6,8(r6)", (37U << 26) | (RT << 21) | (RT << 16) | 8, 0);
	CHECK_EQ(gpr[RT], DATA + 8);
	CHECK_EQ(get(DATA + 8), DATA);
}


/*  mftb with another register than the time base:  */
static void test_mftb(void)
{
	/*  The 601 has no mftb (601, table 10-6):  */
	if (is_601)
		return;

	gpr[RT] = 0x1234;
	if (is_750) {
		/*  The same as mfspr. (750, 2.3.5.1 and 2.3.2.4.3)  */
		run_ok("mftb, LR", MFTB(RT, 8), 0);
		run_ok("mftb, PVR", MFTB(RT, 287), 0);
		CHECK_EQ(gpr[RT], spr[SPR_PVR]);
		run_program("mftb, PVR", MFTB(RT, 287), PPC_MSR_PR, PRIVILEGED);
	} else if (is_405) {
		/*  An invalid form, which isn't illegal. (405, 9.2)  */
		run_ok("mftb, LR", MFTB(RT, 8), 0);
		CHECK_EQ(gpr[RT], 0x1234);
	} else {
		run_program("mftb, LR", MFTB(RT, 8), 0, ILLEGAL);
		CHECK_EQ(gpr[RT], 0x1234);
	}
}


/*  eciwx and ecowx: there is no device.  */
static void test_external_control(void)
{
	const uint32_t eciwx = X31(310, RT, RA, RB), ecowx = X31(438, RT, RA, RB);
	int store;

	gpr[RA] = DATA;
	gpr[RB] = 8;
	put(DATA + 8, 0x11223344);

	for (store = 0; store <= 1; store++) {
		uint32_t iword = store ? ecowx : eciwx;

		gpr[RT] = 0x1234;
		if (is_405) {
			run_program("eciwx or ecowx", iword, 0, ILLEGAL);
			continue;
		}

		/*  EAR[E] = 0 (table 6-9):  */
		spr[SPR_EAR] = 0x7fffffff;
		run_one(iword, 0);
		CHECK_EQ(cpu->pc, 0x300);
		CHECK_EQ(spr[SPR_SRR0], CODE);
		CHECK_EQ(spr[SPR_DAR], DATA + 8);
		CHECK_EQ(spr[SPR_DSISR], store ? 0x02100000 : 0x00100000);
		CHECK_EQ(gpr[RT], 0x1234);

		spr[SPR_EAR] = 0x80000001;
		run_ok("eciwx or ecowx", iword, 0);
		CHECK_EQ(gpr[RT], store ? 0x1234 : 0);
		CHECK_EQ(get(DATA + 8), 0x11223344);
	}
	spr[SPR_EAR] = 0;
}


/*  Misaligned accesses which cross a page:  */
static void test_page_crossing(void)
{
	static const struct {
		uint32_t	iword;
		int		load, size, offset;
	} ops[] = {
		{ (40U << 26), 1, 2, 1 }, { (44U << 26), 0, 2, 1 },
		{ (32U << 26), 1, 4, 1 }, { (32U << 26), 1, 4, 2 },
		{ (33U << 26), 1, 4, 3 }, { (36U << 26), 0, 4, 1 },
		{ (37U << 26), 0, 4, 2 }, { (36U << 26), 0, 4, 3 },
		{ X31(534, 0, 0, 0), -1, 4, 1 },	/*  lwbrx  */
		{ X31(662, 0, 0, 0), -2, 4, 2 },	/*  stwbrx  */
		{ (50U << 26), 3, 8, 4 }, { (54U << 26), 2, 8, 4 },
		{ (58U << 26), 1, 8, 3 }, { (62U << 26), 0, 8, 7 },
	};
	const uint64_t pattern = 0x4122334455667788ULL;
	size_t i;

	for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
		uint32_t addr = DATA + 0x1000 - ops[i].offset, a;
		int size = ops[i].size, fp = ops[i].load > 1;
		int rev = ops[i].load < 0;
		int load = ops[i].load & 1, j, failed = unit_n_failed;
		uint64_t value = pattern >> (64 - 8 * size), mem = 0, reg;

		if ((fp && is_405) || (ops[i].iword >= 58U << 26 &&
		    cpu->is_32bit))
			continue;

		for (a = DATA + 0xff0; a < DATA + 0x1010; a += 4)
			put(a, 0);
		if (load)
			for (j = 0; j < size; j++) {
				unsigned char b = pattern >> (56 - 8 * j);
				cpu->memory_rw(cpu, cpu->mem, addr + j, &b, 1,
				    MEM_WRITE, CACHE_NONE | NO_EXCEPTIONS |
				    PHYSICAL);
			}
		gpr[RA] = addr;
		gpr[0] = 0;
		gpr[RT] = load ? 0 : value;
		cpu->cd.ppc.fpr[RT] = load ? 0 : value;
		run_ok("page crossing", ops[i].iword | (RT << 21) | (RA << 16),
		    PPC_MSR_FP);
		for (j = 0; j < size; j++) {
			unsigned char b;
			cpu->memory_rw(cpu, cpu->mem, addr + j, &b, 1, MEM_READ,
			    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
			mem = mem << 8 | b;
		}
		reg = fp ? cpu->cd.ppc.fpr[RT] : gpr[RT];
		if (rev)
			value = 0x44332241;
		CHECK_EQ(load ? reg : mem, value);
		CHECK_EQ(get(DATA + 0xff0), 0);
		CHECK_EQ(get(DATA + 0x100c), 0);
		if (unit_n_failed != failed)
			printf("    ^ %s: opcode 0x%x\n", cpu->name,
			    (int) ops[i].iword);
	}

	/*  lmw and stmw of 4 registers, where the second one is on both pages.
	    (Not word-aligned, they cause an exception on most CPUs.)  */
	for (i = 0; i < 4; i++)
		gpr[28 + i] = 0x01020304 * (i + 1);
	gpr[RA] = DATA + 0xff8;
	run_ok("stmw", (47U << 26) | (28 << 21) | (RA << 16), 0);
	for (i = 0; i < 4; i++) {
		CHECK_EQ(get(DATA + 0xff8 + 4 * i), 0x01020304 * (i + 1));
		gpr[28 + i] = 0;
	}
	run_ok("lmw", (46U << 26) | (28 << 21) | (RA << 16), 0);
	for (i = 0; i < 4; i++)
		CHECK_EQ(gpr[28 + i], 0x01020304 * (i + 1));
}


static void test_cache_instructions(void)
{
	/*  dcbi, in supervisor mode:  */
	gpr[RA] = DATA;
	gpr[RB] = 0;
	put(DATA, 0x1234);
	run_ok("dcbi", X31(470, 0, RA, RB), 0);
	CHECK_EQ(get(DATA), 0x1234);

	/*  dcba: 601, table 10-6; 750, 2.3.6; a guess for the others.  */
	if (is_601 || is_603 || is_750 || strcmp(cpu->name, "PPC604") == 0)
		run_program("dcba", X31(758, 0, RA, RB), 0, ILLEGAL);
	else
		run_ok("dcba", X31(758, 0, RA, RB), PPC_MSR_PR);
}


/*  AltiVec instructions which the emulator doesn't have: with MSR[VEC] = 0, there is
    an AltiVec Unavailable exception. (AltiVec Technology Programming Environments
    Manual, 5.4.)  */
static void test_altivec(void)
{
	static const struct {
		const char	*name;
		uint32_t	iword;
	} ops[] = {
		{ "vaddubm", 0x10000000 }, { "vperm", 0x1064292b },
		{ "vand", 0x10000404 },
		{ "lvebx", X31(7, 1, RA, RB) }, { "lvehx", X31(39, 1, RA, RB) },
		{ "lvewx", X31(71, 1, RA, RB) }, { "lvsl", X31(6, 1, RA, RB) },
		{ "lvsr", X31(38, 1, RA, RB) }, { "stvebx", X31(135, 1, RA, RB) },
		{ "stvehx", X31(167, 1, RA, RB) },
		{ "stvewx", X31(199, 1, RA, RB) },
	};
	size_t i;
	int failed = unit_n_failed;

	if (cpu->cd.ppc.cpu_type.altivec) {
		for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
			run_one(ops[i].iword, sf | PPC_MSR_FP);
			CHECK_EQ(cpu->pc, 0xf20);
			CHECK_EQ(spr[SPR_SRR0], CODE);
			CHECK_EQ(spr[SPR_SRR1], sf | PPC_MSR_FP);
			if (unit_n_failed != failed)
				printf("    ^ %s: %s\n", cpu->name, ops[i].name);
			failed = unit_n_failed;
		}
		run_ok("dst", X31(342, 0, RA, RB), 0);
		run_ok("dstst", X31(374, 0, RA, RB), 0);
		run_ok("dss", X31(822, 0, 0, 0), 0);
	} else if (!is_405) {
		run_program("vaddubm", ops[0].iword, 0, ILLEGAL);
		run_program("lvebx", ops[3].iword, 0, ILLEGAL);
		run_program("dst", X31(342, 0, RA, RB), 0, ILLEGAL);
		run_program("dstst", X31(374, 0, RA, RB), 0, ILLEGAL);
	}
}


/*  Device control registers. That they keep their value is a guess.  */
static void test_dcr(void)
{
	static const int numbers[] = { 0, 0x1f, 0x20, 0xc0, 0x3ff };
	size_t i;

	if (!is_405)
		return;
	for (i = 0; i < 5; i++) {
		gpr[RT] = 0x12340000 + i;
		run_ok("mtdcr", X31(451, RT, 0, 0) | SPR_FIELD(numbers[i]), 0);
	}
	for (i = 0; i < 5; i++) {
		run_ok("mfdcr", X31(323, RT, 0, 0) | SPR_FIELD(numbers[i]), 0);
		CHECK_EQ(gpr[RT], 0x12340000 + i);
	}
}


/*
 *  Special-purpose registers which only some CPUs have: 'r' = can be read and
 *  written, 'n' = neither does anything, 'i' = illegal, 'x' = illegal to write, 'o' =
 *  writing does nothing, 't' = as 'r', but it counts. (405, table 2-1 and 9.2; 601, pages 10-125 and 10-136; 750,
 *  tables 2-48 and 2-49, and 2.3.2.4.3.) XXX guess: the others only don't have those
 *  which the 601 has.
 */
static void test_sprs(void)
{
	static const struct {
		int		spr;
		const char	*cpus;	/*  405, 601, 750, others  */
	} sprs[] = {
		{ 0, "nrii" },			/*  MQ  */
		{ 1, "rrrr" }, { 8, "rrrr" }, { 9, "rrrr" },
		{ 18, "nrrr" }, { 19, "nrrr" },	/*  DSISR, DAR  */
		{ 20, "nrii" }, { 21, "ntii" },	/*  RTCU, RTCL  */
		{ 26, "rrrr" }, { 27, "rrrr" },
		{ 25, "nrrr" },			/*  SDR1  */
		{ 48, "nnir" },
		{ 256, "rnir" },		/*  USPRG0, VRSAVE  */
		{ 0x105, "onir" },		/*  SPRG5  */
		{ 0x115, "rnir" }, { 0x116, "rnir" },
		{ 272, "rrrr" }, { 275, "rrrr" },
		{ 280, "nnir" },		/*  ASR  */
		{ 282, "nrrr" },		/*  EAR  */
		{ 287, "oooo" },		/*  PVR  */
		{ 535, "nrrr" }, { 536, "nnrr" }, { 543, "nnrr" },
		{ 544, "nnir" },
		{ 936, "nnxr" }, { 939, "nnxr" },
		{ 952, "rnrr" },		/*  0x3b8, MMCR0  */
		{ 0x3b1, "rnir" },		/*  PID  */
		{ 0x3bb, "rnrr" },
		{ 0x3bf, "nnir" },
		{ 976, "nnir" },		/*  DMISS  */
		{ 0x3d6, "rnir" },		/*  EVPR  */
		{ 1009, "nror" },		/*  HID1  */
		{ 1010, "rrrr" },
		{ 1014, "rnir" },
		{ 1017, "nnrr" },		/*  L2CR  */
		{ 1023, "nrir" },		/*  PIR  */
	};
	const int column = is_405 ? 0 : is_601 ? 1 : is_750 ? 2 : 3;
	size_t i;

	for (i = 0; i < sizeof(sprs) / sizeof(sprs[0]); i++) {
		int n = sprs[i].spr, kind = sprs[i].cpus[column];
		uint64_t old, value = 0x40010204;
		int failed = unit_n_failed;

		/*  Those which change, or whose value has another effect, are only
		    read:  */
		if (n == 26 || n == 27 || n == 1010 || n == SPR_EVPR)
			value = 0;
		old = spr[n];
		if (kind != 'o')
			spr[n] = 0;
		gpr[RT] = value;
		if (kind == 'i' || kind == 'x') {
			run_program("mtspr", MTSPR(n, RT), 0, ILLEGAL);
			CHECK_EQ(spr[n], 0);
		} else
			run_one(MTSPR(n, RT), 0);
		CHECK_EQ(cpu->pc, kind == 'i' || kind == 'x' ? 0x700 : CODE + 4);
		if (kind == 'r' && value != 0)
			CHECK_EQ(spr[n], value);
		if (kind == 't')	/*  RTCL: some bits don't exist  */
			CHECK(spr[n] > 0x10200 && spr[n] < 0x20000);
		if (kind == 'n' && value != 0)
			CHECK_EQ(spr[n], 0);
		if (kind == 'o')
			CHECK_EQ(spr[n], old);

		gpr[RT] = 0x1234;
		if (kind == 'i')
			run_program("mfspr", MFSPR(RT, n), 0, ILLEGAL);
		else
			run_one(MFSPR(RT, n), 0);
		CHECK_EQ(cpu->pc, kind == 'i' ? 0x700 : CODE + 4);
		if (kind == 'n' || kind == 'i')
			CHECK_EQ(gpr[RT], 0x1234);
		if (kind == 'r' && value != 0)
			CHECK_EQ(gpr[RT], value);
		if (kind == 't')
			CHECK(gpr[RT] >= 0x10200 && gpr[RT] < 0x20000);

		/*  In user mode, the number tells which exception it is:  */
		if (n & 0x10) {
			run_program("mfspr", MFSPR(RT, n), PPC_MSR_PR,
			    PRIVILEGED);
			run_program("mtspr", MTSPR(n, RT), PPC_MSR_PR,
			    PRIVILEGED);
		} else if (kind == 'i')
			run_program("mfspr", MFSPR(RT, n), PPC_MSR_PR, ILLEGAL);
		else if (kind == 'n')
			run_ok("mfspr", MFSPR(RT, n), PPC_MSR_PR);
		spr[n] = old;
		if (unit_n_failed != failed)
			printf("    ^ %s: SPR %i, %c\n", cpu->name, n, kind);
	}

	/*  Second numbers for the same registers:  */
	if (is_601) {
		spr[20] = 0x1111;	/*  RTCU, RTCL, DEC  */
		spr[21] = 0x2280;
		run_ok("mfspr RTCU", MFSPR(RT, 4), PPC_MSR_PR);
		CHECK_EQ(gpr[RT], 0x1111);
		run_ok("mfspr RTCL", MFSPR(RT, 5), PPC_MSR_PR);
		CHECK(gpr[RT] >= 0x2280 && gpr[RT] < 0x8000);
		run_ok("mfspr DEC", MFSPR(RT, 6), PPC_MSR_PR);
		CHECK(gpr[RT] > 0x7fff0000 && gpr[RT] <= 0x7fffffff);
	}
	if (is_405) {
		spr[0x115] = 0x3333;	/*  SPRG5  */
		run_ok("mfspr SPRG5", MFSPR(RT, 0x105), PPC_MSR_PR);
		CHECK_EQ(gpr[RT], 0x3333);
		run_ok("mtspr SPRG5", MTSPR(0x105, 0), PPC_MSR_PR);
		CHECK_EQ(spr[0x115], 0x3333);
	}
	if (is_750) {
		spr[952] = 0x4444;	/*  MMCR0  */
		run_ok("mfspr UMMCR0", MFSPR(RT, 936), PPC_MSR_PR);
		CHECK_EQ(gpr[RT], 0x4444);
		spr[952] = 0;
	}

	/*  The time base, which is written with two different numbers on the 750
	    (table 2-48):  */
	if (!is_405 && !is_601) {
		gpr[RT] = 0x1234;
		run_ok("mtspr 269", MTSPR(269, RT), 0);
		gpr[RT] = 0;
		run_ok("mftbu", MFTB(RT, 269), 0);
		CHECK_EQ(gpr[RT], 0x1234);
		gpr[RT] = 0x5678;
		run_ok("mtspr 285", MTSPR(285, RT), 0);
		run_ok("mftbu", MFTB(RT, 269), 0);
		CHECK_EQ(gpr[RT], 0x5678);
	}
}


/*
 *  The real-time clock of the 601 counts seconds and nanoseconds, at the rate of
 *  DEC. (601, 2.2.5.3 and 2.3.3.5.)
 */
static void test_rtc_601(void)
{
	uint64_t start;
	int i, single;

	/*  The bits which don't exist are ignored:  */
	gpr[RT] = 0xffffffff;
	put(CODE, MTSPR(SPR_RTCL_W, RT));
	put(CODE + 4, MFSPR(8, SPR_RTCL_R));
	put(CODE + 8, MFSPR(9, SPR_RTCL_W));
	put(CODE + 12, MTSPR(SPR_RTCL_W, 7));
	put(CODE + 16, MTSPR(SPR_RTCU_W, 7));
	put(CODE + 20, MFSPR(10, SPR_RTCL_R));
	put(CODE + 24, B_SELF);
	gpr[7] = 0;
	run(CODE, 0);
	CHECK_EQ(gpr[8], 0x3fffff80);
	CHECK_EQ(gpr[9], 0x3fffff80);
	CHECK_EQ(gpr[10], 0);
	CHECK_EQ(spr[SPR_RTCU_W], 0);

	/*  It counts like DEC, also while instructions are traced:  */
	for (single = 0; single <= 1; single++) {
		put(CODE, B_SELF);
		put(0x2000, B_SELF);
		start = spr[SPR_RTCL_W];
		run(CODE, single ? PPC_MSR_SE : 0);
		CHECK(spr[SPR_DEC] < 0x7fffffff);
		CHECK_EQ(spr[SPR_RTCL_W] - start, 0x7fffffff - spr[SPR_DEC]);
	}

	/*  Reading it doesn't change it, and the low bits are zero:  */
	spr[SPR_RTCL_W] = 1000000000 - 129;
	run_ok("mfspr RTCL", MFSPR(RT, SPR_RTCL_R), PPC_MSR_PR);
	CHECK_EQ(gpr[RT], 1000000000 - 256);

	/*  The next second, and RTCU also wraps:  */
	for (i = 0; i < 2; i++) {
		put(CODE, B_SELF);
		spr[SPR_RTCU_W] = i ? 0xffffffff : 5;
		spr[SPR_RTCL_W] = 1000000000 - 1;
		run(CODE, 0);
		CHECK_EQ(spr[SPR_RTCL_W], 0x7fffffff - spr[SPR_DEC] - 1);
		run_ok("mfspr RTCU", MFSPR(RT, SPR_RTCU_R), PPC_MSR_PR);
		CHECK_EQ(gpr[RT], i ? 0 : 6);
	}

	/*  A guest which waits for the clock to change:  mfspr r6,5; mfspr r8,5;
	    cmplw r6,r8; beq- .-8; b .  */
	put(CODE, MFSPR(RT, SPR_RTCL_R));
	put(CODE + 4, MFSPR(8, SPR_RTCL_R));
	put(CODE + 8, 0x7c064040);
	put(CODE + 12, 0x4182fff8);
	put(CODE + 16, B_SELF);
	run(CODE, 0);
	for (i = 0; i < 10; i++)
		cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, CODE + 16);
	CHECK(gpr[8] > gpr[RT]);
}


/*  The 601 has the low half of sc in the high half of SRR1, and sets LR if the
    lowest bit is set. (601, 5.4.11 and chapter 10.)  */
static void test_sc(void)
{
	static const uint32_t iwords[] = { 0x44000002, 0x44001232, 0x4400fffd,
	    0x44000003 };
	size_t i;

	for (i = 0; i < sizeof(iwords) / sizeof(iwords[0]); i++) {
		spr[SPR_LR] = NOT_CHANGED;
		run_one(iwords[i], PPC_MSR_ME | PPC_MSR_EE);
		CHECK_EQ(cpu->pc, 0xc00);
		CHECK_EQ(spr[SPR_SRR0], CODE + 4);
		CHECK_EQ(spr[SPR_SRR1], PPC_MSR_ME | PPC_MSR_EE | sf |
		    (is_601 ? (iwords[i] & 0xffff) << 16 : 0));
		CHECK_EQ(spr[SPR_LR], is_601 && iwords[i] & 1 ? CODE + 4 :
		    NOT_CHANGED);
	}
}


/*  The SLB of 64-bit CPUs, which is also the segment registers. (64-bit edition,
    7.4.2.1, 7.6.2, and chapter 8.) XXX guess: mtsrd and mtsrdin.  */
static void test_slb(void)
{
	const uint64_t esid = 0x123456789ULL << 28, v = 0x08000000;
	const uint64_t vsid = 0xfedcba9876543ULL << 12;
	int i;

	if (cpu->is_32bit) {
		static const int xos[] = { 82, 114, 274, 402, 434, 498, 851,
		    915 };
		for (i = 0; i < 8; i++)
			run_program("64-bit", X31(xos[i], RT, 0, RB), 0,
			    ILLEGAL);
		return;
	}

	for (i = 0; i < 64; i++) {		/*  slbmte  */
		gpr[RT] = vsid + ((uint64_t) i << 12) + 0xf80;
		gpr[RB] = esid + ((uint64_t) i << 28) + v + i;
		run_ok("slbmte", X31(402, RT, 0, RB), 0);
	}
	gpr[RB] = esid + (5ULL << 28);
	run_ok("slbie", X31(434, 0, 0, RB), 0);
	for (i = 0; i < 64; i++) {
		gpr[RB] = i;
		run_ok("slbmfev", X31(851, RT, 0, RB), 0);
		if (i != 5)
			CHECK_EQ(gpr[RT], vsid + ((uint64_t) i << 12) + 0xf80);
		run_ok("slbmfee", X31(915, RT, 0, RB), 0);
		if (i != 5)
			CHECK_EQ(gpr[RT], esid + ((uint64_t) i << 28) + v);
		else
			CHECK_EQ(gpr[RT] & v, 0);
	}
	run_ok("slbia", X31(498, 0, 0, 0), 0);
	for (i = 0; i < 64; i++) {
		gpr[RB] = i;
		run_ok("slbmfee", X31(915, RT, 0, RB), 0);
		CHECK_EQ(gpr[RT] & v, i == 0 ? v : 0);
	}

	/*  mtsr r6, mfsr: Ks, Kp, N, L, and 27 bits of the VSID  */
	gpr[RT] = 0xffffffffffffffffULL;
	run_ok("mtsr", X31(210, RT, 7, 0), 0);
	run_ok("mfsr", X31(595, RT, 7, 0), 0);
	CHECK_EQ(gpr[RT], 0x7fffffff);
	gpr[RT] = 0x28765432;
	gpr[RB] = 0xc0000000;
	run_ok("mtsrin", X31(242, RT, 0, RB), 0);
	gpr[RT] = 0;
	run_ok("mfsrin", X31(659, RT, 0, RB), 0);
	CHECK_EQ(gpr[RT], 0x28765432);
	gpr[RB] = 12;
	run_ok("slbmfee", X31(915, RT, 0, RB), 0);
	CHECK_EQ(gpr[RT], 0xc8000000U);
	run_ok("slbmfev", X31(851, RT, 0, RB), 0);
	CHECK_EQ(gpr[RT], 0x765432500ULL);

	/*  mtsrd: the other bits of the VSID are in the high half.  */
	gpr[RT] = 0x0123456740000001ULL;
	run_ok("mtsrd", X31(82, RT, 3, 0), 0);
	gpr[RB] = 3;
	run_ok("slbmfev", X31(851, RT, 0, RB), 0);
	CHECK_EQ(gpr[RT], (0x1234567ULL << 39) | 0x1800);
	run_ok("mfsr", X31(595, RT, 3, 0), 0);
	CHECK_EQ(gpr[RT], 0x0123456740000001ULL);
	gpr[RT] = 0x0000000120000002ULL;
	gpr[RB] = 0x40000000;
	run_ok("mtsrdin", X31(114, RT, 0, RB), 0);
	gpr[RB] = 4;
	run_ok("slbmfev", X31(851, RT, 0, RB), 0);
	CHECK_EQ(gpr[RT], (1ULL << 39) | 0x2400);

	run_ok("tlbiel", X31(274, 0, 0, RB), 0);

	/*  mtmsrd with L = 1 changes only EE and RI:  */
	gpr[RT] = PPC_MSR_EE | PPC_MSR_FP;
	run_ok("mtmsrd, L", X31(178, RT, 1, 0), PPC_MSR_ME | PPC_MSR_RI | sf);
	CHECK_EQ(cpu->cd.ppc.msr, PPC_MSR_ME | PPC_MSR_EE | sf);
}


/*  Fields used in the table below: 6 = first, 4 = second, 5 = third, 7 = fourth  */
#define	OP(hi6, xo, rc)	((uint32_t) (hi6) << 26 | 6 << 21 | 4 << 16 | 5 << 11 | \
			    (xo) << 1 | (rc))
#define	OP4(hi6, xo)	(OP(hi6, xo, 0) | 7 << 6)

static void test_disassembler(void)
{
	static const struct {
		uint32_t	iword;
		const char	*text;
	} table[] = {
		{ OP(2, 0, 0), "tdi\t6,r4,10240" },
		{ OP(3, 0, 0), "twi\t6,r4,10240" },
		{ OP(9, 0, 0), "dozi\tr6,r4,10240" },
		{ OP(22, 0, 1) | 1 << 6 | 30 << 1, "rlmi.\tr4,r6,r5,1,30" },
		{ OP(49, 0, 0), "lfsu\tf6,10240(r4)" },
		{ OP(51, 0, 0), "lfdu\tf6,10240(r4)" },
		{ OP(53, 0, 0), "stfsu\tf6,10240(r4)" },
		{ OP(55, 0, 0), "stfdu\tf6,10240(r4)" },
		{ 0x4c000066, "rfci" },
		{ OP(30, 0, 0) | 2 << 2 | 2 | 7 << 6, "rldic\tr4,r6,37,7" },
		{ OP(30, 0, 1) | 8 << 1 | 0x20, "rldcl.\tr4,r6,r5,32" },
		{ OP(30, 0, 0) | 9 << 1 | 7 << 6, "rldcr\tr4,r6,r5,7" },
		{ OP(31, 6, 0), "lvsl\tv6,r4,r5" },
		{ OP(31, 199, 0), "stvewx\tv6,r4,r5" },
		{ OP(31, 9, 1), "mulhdu.\tr6,r4,r5" },
		{ OP(31, 21, 0), "ldx\tr6,r4,r5" },
		{ OP(31, 29, 0), "maskg\tr4,r6,r5" },
		{ OP(31, 58, 1), "cntlzd.\tr4,r6" },
		{ OP(31, 82, 0), "mtsrd\t4,r6" },
		{ OP(31, 114, 0), "mtsrdin\tr6,r5" },
		{ OP(31, 131, 0), "wrtee\tr6" },
		{ OP(31, 184, 1), "sliq.\tr4,r6,5" },
		{ OP(31, 262, 0), "icbt\tr4,r5" },
		{ OP(31, 274, 0), "tlbiel\tr5" },
		{ OP(31, 277, 1), "lscbx.\tr6,r4,r5" },
		{ OP(31, 310, 0), "eciwx\tr6,r4,r5" },
		{ OP(31, 323, 0), "mfdcr\tr6,dcr164" },
		{ OP(31, 342, 0), "dst\tr4,r5,2" },
		{ OP(31, 360, 0), "abs\tr6,r4" },
		{ OP(31, 402, 0), "slbmte\tr6,r5" },
		{ OP(31, 434, 0), "slbie\tr5" },
		{ OP(31, 438, 0), "ecowx\tr6,r4,r5" },
		{ OP(31, 451, 0), "mtdcr\tdcr164,r6" },
		{ OP(31, 486, 0), "dcread\tr6,r4,r5" },
		{ OP(31, 512, 0), "mcrxr\tcr1" },
		{ OP(31, 531, 0), "clcs\tr6,r4" },
		{ OP(31, 533, 0), "lswx\tr6,r4,r5" },
		{ OP(31, 567, 0), "lfsux\tf6,r4,r5" },
		{ OP(31, 661, 0), "stswx\tr6,r4,r5" },
		{ OP(31, 758, 0), "dcba\tr4,r5" },
		{ OP(31, 759, 0), "stfdux\tf6,r4,r5" },
		{ OP(31, 794, 0), "srad\tr4,r6,r5" },
		{ OP(31, 826, 0), "sradi\tr4,r6,5" },
		{ OP(31, 827, 1), "sradi.\tr4,r6,37" },
		{ OP(31, 851, 0), "slbmfev\tr6,r5" },
		{ OP(31, 914, 1), "tlbsx.\tr6,r4,r5" },
		{ OP(31, 946, 0), "tlbre\tr6,r4,5" },
		{ OP(31, 983, 0), "stfiwx\tf6,r4,r5" },
		{ OP(31, 998, 0), "icread\tr4,r5" },
		{ OP(31, 1001, 1), "divdo.\tr6,r4,r5" },
		{ OP4(59, 22), "fsqrts\tf6,f5" },
		{ OP4(59, 24), "fres\tf6,f5" },
		{ OP4(59, 28), "fmsubs\tf6,f4,f7,f5" },
		{ OP4(59, 30), "fnmsubs\tf6,f4,f7,f5" },
		{ OP4(59, 31), "fnmadds\tf6,f4,f7,f5" },
		{ OP(63, 14, 1), "fctiw.\tf6,f5" },
		{ OP(63, 32, 0), "fcmpo\tcr1,f4,f5" },
		{ OP(63, 38, 0), "mtfsb1\t6" },
		{ OP(63, 64, 0), "mcrfs\tcr1,cr1" },
		{ OP(63, 70, 0), "mtfsb0\t6" },
		{ OP(63, 134, 0), "mtfsfi\tcr1,2" },
		{ OP(63, 814, 0), "fctid\tf6,f5" },
		{ OP(63, 815, 0), "fctidz\tf6,f5" },
		{ OP(63, 846, 0), "fcfid\tf6,f5" },
		{ OP4(63, 22), "fsqrt\tf6,f5" },
		{ OP4(63, 23), "fsel\tf6,f4,f7,f5" },
		{ OP4(63, 26), "frsqrte\tf6,f5" },
		{ OP4(63, 28), "fmsub\tf6,f4,f7,f5" },
		{ OP4(63, 30), "fnmsub\tf6,f4,f7,f5" },
		{ OP4(63, 31) | 1, "fnmadd.\tf6,f4,f7,f5" },
		{ OP(31, 232, 0), "subfme\tr6,r4\n" },

		/*  These worked before:  */
		{ OP(31, 235, 0), "mullw\tr6,r4,r5" },
		{ OP(31, 370, 0), "tlbia" },
		{ OP(63, 40, 0), "fneg\tf6,f5" },
		{ OP4(63, 29), "fmadd\tf6,f4,f7,f5" },
	};
	size_t i;

	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		test_disassemble(table[i].iword, table[i].text);

	/*  One number, two instructions:  */
	test_disassemble(OP(31, 978, 0), is_405 ? "tlbwe\tr6,r4,5" : "tlbld\tr5");
}


int main(void)
{
	static const char *cpus[] = { "PPC405GP", "PPC601", "PPC603", "PPC604",
	    "PPC750", "MPC7400", "G4e", "PPC620", "PPC970" };
	size_t i;

	ppc_init();

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		new_cpu(cpus[i]);
		test_cntlzw();
		test_branches();
		test_update_r0();
		test_mftb();
		test_external_control();
		test_page_crossing();
		test_cache_instructions();
		test_altivec();
		test_dcr();
		test_sprs();
		if (is_601)
			test_rtc_601();
		test_sc();
		test_slb();
		test_disassembler();
	}

	return unit_result();
}
