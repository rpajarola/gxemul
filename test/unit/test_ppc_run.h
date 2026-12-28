#ifndef	TEST_PPC_RUN_H
#define	TEST_PPC_RUN_H

/*
 *  Helpers for the unit tests which run single PowerPC instructions.
 */

#include "test_ppc.h"

#define	DATA		0x30000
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


static inline void new_cpu(const char *name)
{
	int i;

	if (!ppc_new_cpu(name))
		return;
	put(0xf20, B_SELF);
	for (i = 0x1000; i <= 0x2000; i += 0x100)
		put(i, B_SELF);
	is_601 = strcmp(name, "PPC601") == 0;
	is_603 = strncmp(name, "PPC603", 6) == 0;
	is_405 = strcmp(name, "PPC405GP") == 0;
	is_750 = strcmp(name, "PPC750") == 0;
	gpr = cpu->cd.ppc.gpr;
	spr = cpu->cd.ppc.spr;
	sf = cpu->is_32bit ? 0 : PPC_MSR_SF;
}


static inline uint32_t get(uint64_t addr)
{
	unsigned char buf[4];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*  Runs one instruction. SRR0 etc. are NOT_CHANGED if there is no exception.  */
static inline void run_one(uint32_t iword, uint64_t msr)
{
	put(CODE, iword);
	put(CODE + 4, B_SELF);
	spr[SPR_SRR0] = spr[SPR_SRR1] = NOT_CHANGED;
	run(CODE, msr | sf);
	CHECK(cpu->running);
}


/*  The instruction should be executed, without an exception:  */
static inline void run_ok(const char *name, uint32_t iword, uint64_t msr)
{
	int failed = unit_n_failed;

	run_one(iword, msr);
	CHECK_EQ(cpu->pc, CODE + 4);
	CHECK_EQ(spr[SPR_SRR0], NOT_CHANGED);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


/*  The instruction should cause a Program exception:  */
static inline void run_program(const char *name, uint32_t iword, uint64_t msr,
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


/*  The instruction should cause exception nr. cause is what is in SRR1 besides the
    MSR.  */
static inline void run_exception(const char *name, uint32_t iword, uint64_t msr,
	int nr, uint32_t cause)
{
	int failed = unit_n_failed;

	run_one(iword, msr);
	CHECK_EQ(cpu->pc, (uint32_t) nr * 0x100);
	CHECK_EQ(spr[SPR_SRR0], CODE);
	CHECK_EQ(spr[SPR_SRR1], msr | sf | cause);
	if (unit_n_failed != failed)
		printf("    ^ %s: %s, 0x%08x\n", cpu->name, name, (int) iword);
}


/*
 *  Address translation of 32-bit CPUs. CODE and the exception vectors are always
 *  accessible, in both modes. The areas at VIRT and VIRT2 aren't, other than with
 *  map(). VIRT2 is in the segment after the one of VIRT.
 */
#define	PAGE_TABLE	0x100000	/*  64 KB  */
#define	VSID		0x123
#define	VIRT		0x50000000
#define	VIRT2		0x60000000

#define	PTE_R		0x100
#define	PTE_C		0x80

/*  The address of the PTE of a page:  */
static inline uint32_t pte_addr(uint32_t vaddr)
{
	uint32_t vsid = VSID + 16 * (vaddr >> 28);

	return PAGE_TABLE + (((vsid ^ (vaddr >> 12 & 0xffff)) & 0x3ff) << 6);
}

/*  low is the second word of the PTE, or 0 for no page:  */
static inline void map(uint32_t vaddr, uint32_t low)
{
	uint32_t vsid = VSID + 16 * (vaddr >> 28);

	put(pte_addr(vaddr), low == 0 ? 0 : 0x80000000 | (vsid << 7) |
	    (vaddr >> 22 & 0x3f));
	put(pte_addr(vaddr) + 4, low);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}

static inline void init_translation(void)
{
	int i;

	for (i = 0; i < 0x10000; i += 4)
		put(PAGE_TABLE + i, 0);
	spr[SPR_SDR1] = PAGE_TABLE;
	for (i = 0; i < 16; i++)
		cpu->cd.ppc.sr[i] = VSID + 16 * i;
	spr[SPR_IBAT0U] = spr[SPR_DBAT0U] = 3;	/*  128 KB  */
	spr[SPR_IBAT0L] = spr[SPR_DBAT0L] = 2;
	for (i = 1; i < 4; i++)
		spr[SPR_IBAT0U + 2 * i] = spr[SPR_DBAT0U + 2 * i] = 0;
	spr[SPR_IBAT1U] = CODE | 3;
	spr[SPR_IBAT1L] = CODE | 2;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}

#endif	/*  TEST_PPC_RUN_H  */
