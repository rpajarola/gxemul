#ifndef	CPU_PPC_H
#define	CPU_PPC_H

/*
 *  Copyright (C) 2005-2021  Anders Gavare.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright  
 *     notice, this list of conditions and the following disclaimer in the 
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE   
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  POWER and PowerPC CPU definitions.
 */

#include "misc.h"


struct cpu_family;

#define	MODE_PPC		0
#define	MODE_POWER		1

/*  PPC CPU types:  */
struct ppc_cpu_type_def { 
	const char	*name;
	int		pvr;
	int		bits;
	int		flags;
	int		icache_shift;
	int		ilinesize;
	int		iway;
	int		dcache_shift;
	int		dlinesize;
	int		dway;
	int		l2cache_shift;
	int		l2linesize;
	int		l2way;
	int		altivec;

	/*  TODO: POWER vs PowerPC?  */
};

/*  Flags:  */
#define	PPC_NOFP		1
#define	PPC_601			2
#define	PPC_603			4
#define	PPC_NO_DEC		8	/*  No DEC (decrementer) SPR  */

/*
 *  TODO: Most of these just bogus
 *
 *  The version (the high half of the PVR) of the 601 is 1, according to 2.3.3.11
 *  in the PowerPC 601 RISC Microprocessor User's Manual.
 *  XXX guess: its revision. The manual doesn't give any.
 */

#define PPC_CPU_TYPE_DEFS	{					\
	{ "PPC405GP",	0x40110000, 32, PPC_NOFP|PPC_NO_DEC,		\
					13,5,2, 13,5,2, 0,5,1, 0 },	\
	{ "PPC601",	0x00010001, 32, PPC_601, 14,5,4, 14,5,4, 0,0,0, 0 },\
	{ "PPC603",	0x00030302, 32, PPC_603, 14,5,4, 14,5,4, 0,0,0, 0 },\
	{ "PPC603e",	0x00060104, 32, PPC_603, 14,5,4, 14,5,4, 0,0,0, 0 },\
	{ "PPC604",	0x00040304, 32, 0, 15,5,4, 15,5,4, 0,0,0, 0 },	\
	{ "PPC620",	0x00140000, 64, 0, 15,5,4, 15,5,4, 0,0,0, 0 },	\
	{ "MPC7400",	0x000c0000, 32, 0, 15,5,2, 15,5,2, 19,5,1, 1 },	\
	{ "PPC750",	0x00084202, 32, 0, 15,5,2, 15,5,2, 20,5,1, 0 },	\
	{ "G4e",	0,          32, 0, 15,5,8, 15,5,8, 18,5,8, 1 },	\
	{ "PPC970",	0x00390000, 64, 0, 16,7,1, 15,7,2, 19,7,1, 1 },	\
	{ NULL,		0,          0,0,0,0,0,0,0,0,0,0,0,0 }		\
	}

#define	PPC_NGPRS		32
#define	PPC_NFPRS		32
#define	PPC_NVRS		32
#define	PPC_N_TGPRS		4

#define	PPC_N_IC_ARGS			3
#define	PPC_INSTR_ALIGNMENT_SHIFT	2
#define	PPC_IC_ENTRIES_SHIFT		10
#define	PPC_IC_ENTRIES_PER_PAGE		(1 << PPC_IC_ENTRIES_SHIFT)
#define	PPC_PC_TO_IC_ENTRY(a)		(((a)>>PPC_INSTR_ALIGNMENT_SHIFT) \
					& (PPC_IC_ENTRIES_PER_PAGE-1))
#define	PPC_ADDR_TO_PAGENR(a)		((a) >> (PPC_IC_ENTRIES_SHIFT \
					+ PPC_INSTR_ALIGNMENT_SHIFT))

#define	PPC_L2N			17
#define	PPC_L3N			18

DYNTRANS_MISC_DECLARATIONS(ppc,PPC,uint64_t)
DYNTRANS_MISC64_DECLARATIONS(ppc,PPC,uint8_t)

#define	PPC_MAX_VPH_TLB_ENTRIES		128

#define	PPC_SLB_ENTRIES		64
#define	PPC_SLB_ESID		0xfffffffff0000000ULL
#define	PPC_SLB_V		0x08000000

/*  The TLBs of the 603, which are loaded by software:  */
#define	PPC603_TLB_SETS		32
#define	PPC603_TLB_WAYS		2

/*  The TLB of the 405, in the format of tlbre and tlbwe:  */
#define	PPC405_TLB_ENTRIES	64

struct ppc405_tlb_entry {
	uint32_t	hi;
	uint32_t	lo;
	uint8_t		tid;
};

#define	PPC405_TLBHI_EPN	0xfffffc00
#define	PPC405_TLBHI_SIZE_SHIFT	7		/*  1 KB, 4 KB, ... 16 MB  */
#define	PPC405_TLBHI_V		0x00000040
#define	PPC405_TLBHI_MASK	0xfffffff0
#define	PPC405_TLBLO_RPN	0xfffffc00
#define	PPC405_TLBLO_EX		0x00000200
#define	PPC405_TLBLO_WR		0x00000100
#define	PPC405_TLBLO_ZSEL_SHIFT	4
#define	PPC405_TLBLO_WIMG	0x0000000f

/*  The page which dyntrans sees instead of 1 KB pages with code, see
    ppc405_translate().  XXX guess: no machine has memory there.  */
#define	PPC405_SMALL_PAGE	0xef5ff000U

struct ppc603_tlb_entry {
	uint32_t	vsid;
	uint32_t	vpage;		/*  Bits 4-19 of the address  */
	uint32_t	pte_low;	/*  Second word of the PTE  */
	int		valid;
};


struct ppc_cpu {
	struct ppc_cpu_type_def cpu_type;

	uint64_t	of_emul_addr;

	int		mode;		/*  MODE_PPC or MODE_POWER  */
	int		bits;		/*  32 or 64  */

	int		irq_asserted;	/*  External Interrupt flag  */
	int		dec_intr_pending;/* Decrementer interrupt pending  */

	/*  For ppc_timers_update():  */
	int64_t		timers_updated;	/*  Host time in microseconds  */
	uint32_t	timers_remainder;/* Millionths of a tick  */
	int64_t		timers_behind;	/*  Ticks still to be counted  */

	int		exception_taken;/*  Set by ppc_exception()  */
	uint64_t	zero;		/*  A zero register  */

	uint32_t	cr;		/*  Condition Register  */
	uint32_t	fpscr;		/*  FP Status and Control Register  */
	uint64_t	gpr[PPC_NGPRS];	/*  General Purpose Registers  */
	uint64_t	fpr[PPC_NFPRS];	/*  Floating-Point Registers  */

	uint64_t	vr_hi[PPC_NVRS];/*  128-bit Vector registers  */
	uint64_t	vr_lo[PPC_NVRS];/*  (Hi and lo 64-bit parts)  */

	uint64_t	msr;		/*  Machine state register  */
	uint64_t	tgpr[PPC_N_TGPRS];/*Temporary gpr 0..3  */

	uint32_t	sr[16];		/*  Segment registers.  */

	/*  64-bit CPUs: the Segment Lookaside Buffer, in the format of slbmte.
	    (Entries 0 to 15 are the segment registers.)  */
	struct {
		uint64_t	esid;
		uint64_t	vsid;
	} slb[PPC_SLB_ENTRIES];

	uint64_t	spr[1024];

	/*  603 only: [0] for data and [1] for instructions; lru is the way which
	    is replaced next.  */
	struct ppc603_tlb_entry	tlb603[2][PPC603_TLB_SETS][PPC603_TLB_WAYS];
	uint8_t		tlb603_lru[2][PPC603_TLB_SETS];

	struct ppc405_tlb_entry	tlb405[PPC405_TLB_ENTRIES];

	/*  W, I, M, and G of the last translated data address, in the same bits
	    as in a page table entry:  */
	uint32_t	wimg;

	uint32_t	dcr[1024];	/*  405: Device Control Registers  */
	uint32_t	pit_reload;	/*  405: Last value written to PIT  */
	uint32_t	timer_tbl;	/*  405: TBL which the timers have seen  */

	uint64_t	ll_addr;	/*  Load-linked / store-conditional  */
	int		ll_bit;

	/*  PReP MPC105 hardware byte-lane swap state (port 0x92 bit 1):  */
	int		bytelane_swap;
	int		bytelane_swap_latch;


	/*
	 *  Instruction translation cache and Virtual->Physical->Host
	 *  address translation:
	 */
	DYNTRANS_ITC(ppc)
	VPH_TLBS(ppc,PPC)
	VPH32(ppc,PPC)
	VPH64(ppc,PPC)
};


/*  Machine status word bits: (according to Book 3)  */
#define	PPC_MSR_SF	(1ULL << 63)	/*  Sixty-Four-Bit Mode  */
/*  bits 62..61 are reserved  */
#define	PPC_MSR_HV	(1ULL << 60)	/*  Hypervisor  */
/*  bits 59..17  are reserved  */
#define	PPC_MSR_VEC	(1 << 25)	/*  Altivec Enable  */
#define	PPC_MSR_POW	(1 << 18)	/*  Power Management Enable  */
#define	PPC_MSR_TGPR	(1 << 17)	/*  Temporary gpr0..3  */
#define	PPC_MSR_ILE	(1 << 16)	/*  Interrupt Little-Endian Mode  */
#define	PPC_MSR_EE	(1 << 15)	/*  External Interrupt Enable  */
#define	PPC_MSR_PR	(1 << 14)	/*  Problem/Privilege State  */
#define	PPC_MSR_FP	(1 << 13)	/*  Floating-Point Available  */
#define	PPC_MSR_ME	(1 << 12)	/*  Machine Check Interrupt Enable  */
#define	PPC_MSR_FE0	(1 << 11)	/*  Floating-Point Exception Mode 0  */
#define	PPC_MSR_SE	(1 << 10)	/*  Single-Step Trace Enable  */
#define	PPC_MSR_BE	(1 << 9)	/*  Branch Trace Enable  */
#define	PPC_MSR_FE1	(1 << 8)	/*  Floating-Point Exception Mode 1  */
#define	PPC_MSR_IP	(1 << 6)	/*  Vector Table at 0xfff00000  */
#define	PPC_MSR_IR	(1 << 5)	/*  Instruction Relocate  */
#define	PPC_MSR_DR	(1 << 4)	/*  Data Relocate  */
#define	PPC_MSR_PMM	(1 << 2)	/*  Performance Monitor Mark  */
#define	PPC_MSR_RI	(1 << 1)	/*  Recoverable Interrupt  */
#define	PPC_MSR_LE	(1)		/*  Little-Endian Mode  */

/*  Bits which are different on the 405:  */
#define	PPC405_MSR_AP	(1 << 25)	/*  Aux. Processor Available  */
#define	PPC405_MSR_APE	(1 << 19)	/*  Aux. Processor Exc. Enable  */
#define	PPC405_MSR_WE	(1 << 18)	/*  Wait State Enable  */
#define	PPC405_MSR_CE	(1 << 17)	/*  Critical Interrupt Enable  */
#define	PPC405_MSR_DWE	(1 << 10)	/*  Debug Wait Enable  */
#define	PPC405_MSR_DE	(1 << 9)	/*  Debug Interrupts Enable  */

/*  Floating-point Status:  */
#define	PPC_FPSCR_FX	(1U << 31)	/*  Exception summary  */
#define	PPC_FPSCR_FEX	(1 << 30)	/*  Enabled Exception summary  */
#define	PPC_FPSCR_VX	(1 << 29)	/*  Invalid Operation summary  */
#define	PPC_FPSCR_OX	(1 << 28)	/*  Overflow  */
#define	PPC_FPSCR_UX	(1 << 27)	/*  Underflow  */
#define	PPC_FPSCR_ZX	(1 << 26)	/*  Zero divide  */
#define	PPC_FPSCR_XX	(1 << 25)	/*  Inexact  */
#define	PPC_FPSCR_VXNAN	(1 << 24)	/*  Invalid op.: signaling NaN  */
#define	PPC_FPSCR_VXISI	(1 << 23)	/*  Invalid op.: inf - inf  */
#define	PPC_FPSCR_VXIDI	(1 << 22)	/*  Invalid op.: inf / inf  */
#define	PPC_FPSCR_VXZDZ	(1 << 21)	/*  Invalid op.: 0 / 0  */
#define	PPC_FPSCR_VXIMZ	(1 << 20)	/*  Invalid op.: inf * 0  */
#define	PPC_FPSCR_VXVC	(1 << 19)	/*  Invalid op.: compare  */
#define	PPC_FPSCR_VXSQRT (1 << 9)	/*  Invalid op.: square root  */
#define	PPC_FPSCR_VXCVI	(1 << 8)	/*  Invalid op.: integer convert  */
#define	PPC_FPSCR_VXALL	0x01f80700	/*  All the invalid op. bits  */
#define	PPC_FPSCR_EXCEPTIONS	0x1ff80700	/*  VXALL, OX, UX, ZX, XX  */
#define	PPC_FPSCR_FR	(1 << 18)	/*  Fraction rounded (up)  */
#define	PPC_FPSCR_FI	(1 << 17)	/*  Fraction inexact  */
#define	PPC_FPSCR_FPRF	0x0001f000	/*  Result flags: class and FPCC  */
#define	PPC_FPSCR_FPCC	0x0000f000
#define	PPC_FPSCR_FPCC_SHIFT	12
#define	PPC_FPSCR_FL	(1 << 15)	/*  Less than  */
#define	PPC_FPSCR_FG	(1 << 14)	/*  Greater than  */
#define	PPC_FPSCR_FE	(1 << 13)	/*  Equal or Zero  */
#define	PPC_FPSCR_FU	(1 << 12)	/*  Unordered or NaN  */
#define	PPC_FPSCR_VE	(1 << 7)	/*  Invalid Operation enable  */
#define	PPC_FPSCR_OE	(1 << 6)	/*  Overflow enable  */
#define	PPC_FPSCR_UE	(1 << 5)	/*  Underflow enable  */
#define	PPC_FPSCR_ZE	(1 << 4)	/*  Zero Divide enable  */
#define	PPC_FPSCR_XE	(1 << 3)	/*  Inexact enable  */
#define	PPC_FPSCR_RN	3		/*  Rounding mode  */

/*  Exceptions:  */
#define	PPC_EXCEPTION_DSI	0x3	/*  Data Storage Interrupt  */
#define	PPC_EXCEPTION_ISI	0x4	/*  Instruction Storage Interrupt  */
#define	PPC_EXCEPTION_EI	0x5	/*  External interrupt  */
#define	PPC_EXCEPTION_ALI	0x6	/*  Alignment  */
#define	PPC_EXCEPTION_PRG	0x7	/*  Program  */
#define	PPC_EXCEPTION_FPU	0x8	/*  Floating-Point unavailable  */
#define	PPC_EXCEPTION_DEC	0x9	/*  Decrementer  */
#define	PPC_EXCEPTION_IO_601	0xa	/*  601: I/O controller interface  */
#define	PPC_EXCEPTION_SC	0xc	/*  Syscall  */
#define	PPC_EXCEPTION_TRACE	0xd	/*  Trace  */
#define	PPC_EXCEPTION_PIT_405	0x10	/*  405: Programmable Interval Timer  */
#define	PPC_EXCEPTION_DTLBMISS_405 0x11	/*  405: Data TLB miss  */
#define	PPC_EXCEPTION_ITLBMISS_405 0x12	/*  405: Instruction TLB miss  */
#define	PPC_EXCEPTION_ITLBMISS	0x10	/*  603: Instruction TLB miss  */
#define	PPC_EXCEPTION_DTLBMISS_L 0x11	/*  603: Data TLB miss, load  */
#define	PPC_EXCEPTION_DTLBMISS_S 0x12	/*  603: Data TLB miss, store  */
#define	PPC_EXCEPTION_TRACE_601	0x20	/*  601: Run mode/trace  */
#define	PPC_EXCEPTION_VEC	0xf20	/*  AltiVec unavailable. (This is the
					    offset of the vector itself.)  */
#define	PPC_EXCEPTION_FIT_405	0x1010	/*  405: Fixed Interval Timer. (Offset)  */

/*  405: Vector offsets of critical interrupts:  */
#define	PPC405_VECTOR_WATCHDOG	0x1020
#define	PPC405_VECTOR_DEBUG	0x2000

/*  SRR1 bits which tell the cause of a Program exception:  */
#define	PPC_SRR1_PRG_FP		(1 << 20)	/*  Enabled FP exception  */
#define	PPC_SRR1_PRG_ILLEGAL	(1 << 19)	/*  Illegal instruction  */
#define	PPC_SRR1_PRG_PRIV	(1 << 18)	/*  Privileged instruction  */
#define	PPC_SRR1_PRG_TRAP	(1 << 17)	/*  Trap instruction  */
#define	PPC_SRR1_PRG_NEXT	(1 << 16)	/*  SRR0 is a later instruction  */

/*  SRR1 bits which tell the cause of an ISI:  */
#define	PPC_SRR1_ISI_NOTFOUND	(1 << 30)	/*  Translation not found  */
#define	PPC_SRR1_ISI_NOEXEC	(1 << 28)	/*  No-execute, or guarded  */
#define	PPC_SRR1_ISI_PROTECT	(1 << 27)	/*  Protection violation  */

/*  SRR1 bits of the TLB misses of the 603:  */
#define	PPC_SRR1_TLB_KEY	(1 << 19)	/*  Key of the segment  */
#define	PPC_SRR1_TLB_INSTR	(1 << 18)	/*  Instruction TLB  */
#define	PPC_SRR1_TLB_WAY	(1 << 17)	/*  Way to replace  */
#define	PPC_SRR1_TLB_STORE	(1 << 16)	/*  Data TLB: a store  */

/*  This bit is set in the numbers of SPRs which only the supervisor can access.
    (It is the highest one of the first half of the field in the instruction.)  */
#define	PPC_SPR_SUPERVISOR	0x10

/*  Kinds of data accesses, which cause Alignment exceptions in different cases:  */
#define	PPC_ACCESS_INT		0	/*  Integer load or store  */
#define	PPC_ACCESS_FP		1	/*  Floating-point load or store  */
#define	PPC_ACCESS_MULTIPLE	2	/*  lmw, stmw  */
#define	PPC_ACCESS_STRING	3	/*  lswi, lswx, stswi, stswx  */
#define	PPC_ACCESS_LSCBX	4
#define	PPC_ACCESS_RESERVE	5	/*  lwarx, stwcx., ldarx, stdcx.  */
#define	PPC_ACCESS_EXTERNAL	6	/*  eciwx, ecowx  */

/*  The BATs of the 601: V and the size are in the lower register, and WIM, the keys,
    and PP in the upper one.  */
#define	BAT601_V		0x00000040
#define	BAT601_BSM		0x0000003f	/*  Block size mask  */
#define	BAT601_Ks		0x00000008	/*  Key: supervisor  */
#define	BAT601_Ku		0x00000004	/*  Key: user  */

/*  The bits of RTCL which the 601 has:  */
#define	PPC601_RTCL_BITS	0x3fffff80

/*  The bits of DEC which the 601 doesn't have:  */
#define	PPC601_NO_DEC_BITS	0x7f

/*  XER bits:  */
#define	PPC_XER_SO	(1UL << 31)	/*  Summary Overflow  */
#define	PPC_XER_OV	(1 << 30)	/*  Overflow  */
#define	PPC_XER_CA	(1 << 29)	/*  Carry  */


/*  cpu_ppc.c:  */
int ppc_run_instr(struct cpu *cpu);
int ppc32_run_instr(struct cpu *cpu);
void ppc_exception(struct cpu *cpu, int exception_nr);
void ppc_update_translation_table(struct cpu *cpu, uint64_t vaddr_page,
	unsigned char *host_page, int writeflag, uint64_t paddr_page);
void ppc32_update_translation_table(struct cpu *cpu, uint64_t vaddr_page,
	unsigned char *host_page, int writeflag, uint64_t paddr_page);
void ppc_invalidate_translation_caches(struct cpu *cpu, uint64_t, int);
void ppc32_invalidate_translation_caches(struct cpu *cpu, uint64_t, int);
void ppc_invalidate_code_translation(struct cpu *cpu, uint64_t, int);
void ppc32_invalidate_code_translation(struct cpu *cpu, uint64_t, int);
void ppc_init_64bit_dummy_tables(struct cpu *cpu);
int ppc_memory_rw(struct cpu *cpu, struct memory *mem, uint64_t vaddr,
	unsigned char *data, size_t len, int writeflag, int cache_flags);
void ppc_request_dec_interrupt(struct cpu *cpu);
bool ppc_timers_update(struct cpu *cpu);
void ppc_cpu_family_init(struct cpu_family *);
void ppc_prep_swap_ram_doublewords(struct cpu *cpu);

/*  memory_ppc.c:  */
void ppc603_tlb_load(struct cpu *cpu, uint32_t vaddr, int instr);
void ppc603_tlb_invalidate(struct cpu *cpu, uint32_t vaddr);
int ppc_translate_v2p(struct cpu *cpu, uint64_t vaddr,
	uint64_t *return_addr, int flags);
int ppc_alignment(struct cpu *cpu, uint64_t addr, int len, int access);
void ppc_alignment_exception(struct cpu *cpu, uint64_t addr);
int ppc_data_access(struct cpu *cpu, uint64_t addr, unsigned char *data,
	size_t len, int writeflag);
int ppc405_tlb_lookup(struct cpu *cpu, uint32_t vaddr);
void ppc_dsi(struct cpu *cpu, uint64_t vaddr, uint32_t dsisr);
int ppc_direct_store(struct cpu *cpu, uint64_t vaddr);

#endif	/*  CPU_PPC_H  */
