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

#include "test_ppc.h"

#define	DATA		0x30000
#define	TARGET		0x4000
#define	RT		6
#define	RA		4
#define	RB		5
#define	NOT_CHANGED	0x5555

#define	ILLEGAL		0x00080000	/*  SRR1 of a Program exception  */
#define	PRIVILEGED	0x00040000

#define	X31(xo, rt, ra, rb)	((31U << 26) | ((rt) << 21) | ((ra) << 16) | \
				    ((rb) << 11) | ((xo) << 1))
#define	SPR_FIELD(n)		((((n) & 31) << 16) | (((n) >> 5) << 11))
#define	MFSPR(rt, n)		(X31(339, rt, 0, 0) | SPR_FIELD(n))
#define	MTSPR(n, rs)		(X31(467, rs, 0, 0) | SPR_FIELD(n))
#define	MFTB(rt, n)		(X31(371, rt, 0, 0) | SPR_FIELD(n))

static int is_601, is_603, is_405, is_750;
static uint64_t *gpr, *spr, sf;


static void new_cpu(const char *name)
{
	if (!ppc_new_cpu(name))
		return;
	is_601 = strcmp(name, "PPC601") == 0;
	is_603 = strncmp(name, "PPC603", 6) == 0;
	is_405 = strcmp(name, "PPC405GP") == 0;
	is_750 = strcmp(name, "PPC750") == 0;
	gpr = cpu->cd.ppc.gpr;
	spr = cpu->cd.ppc.spr;
	sf = cpu->is_32bit ? 0 : PPC_MSR_SF;
}


static uint32_t get(uint64_t addr)
{
	unsigned char buf[4];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*  Runs one instruction. SRR0 etc. are NOT_CHANGED if there is no exception.  */
static void run_one(uint32_t iword, uint64_t msr)
{
	put(CODE, iword);
	put(CODE + 4, B_SELF);
	spr[SPR_SRR0] = spr[SPR_SRR1] = NOT_CHANGED;
	run(CODE, msr | sf);
	CHECK(cpu->running);
}


/*  The instruction should be executed, without an exception:  */
static void run_ok(const char *name, uint32_t iword, uint64_t msr)
{
	int failed = unit_n_failed;

	run_one(iword, msr);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(spr[SPR_SRR0], NOT_CHANGED);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


/*  The instruction should cause a Program exception:  */
static void run_program(const char *name, uint32_t iword, uint64_t msr,
	uint32_t cause)
{
	int failed = unit_n_failed;

	run_one(iword, msr);
	CHECK_EQ(cpu->pc, 0x700);
	CHECK_EQ(spr[SPR_SRR0], CODE);
	if (is_405)
		CHECK_EQ(spr[SPR_ESR], cause == ILLEGAL ? 0x08000000 :
		    0x04000000);
	else
		CHECK_EQ(spr[SPR_SRR1], msr | sf | cause);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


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
	}

	return unit_result();
}
