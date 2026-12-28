/*
 *  Copyright (C) 2005-2009  Anders Gavare.  All rights reserved.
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
 *  Included from cpu_ppc.c.
 */


/*
 *  ppc_bat():
 *
 *  BAT translation. Returns -1 if there was no BAT hit, >= 0 for a hit.
 *  (0 for access denied, 1 for read-only, and 2 for read-write access allowed.)
 */
int ppc_bat(struct cpu *cpu, uint64_t vaddr, uint64_t *return_paddr, int flags,
	int user)
{
	int i, istart = 0, iend = 8, pp;

	if (flags & FLAG_INSTR)
		iend = 4;
	else
		istart = 4;

	if (cpu->cd.ppc.bits != 32) {
		debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: ppc_bat() for non-32-bit\n");
	}
	if (cpu->cd.ppc.cpu_type.flags & PPC_601) {
		debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: ppc_bat() for PPC 601\n");
	}

	/*  Scan either the 4 instruction BATs or the 4 data BATs:  */
	for (i=istart; i<iend; i++) {
		int regnr = SPR_IBAT0U + i * 2;
		uint32_t upper = cpu->cd.ppc.spr[regnr];
		uint32_t lower = cpu->cd.ppc.spr[regnr + 1];
		uint32_t phys = lower & BAT_RPN, ebs = upper & BAT_EPI;
		uint32_t mask = ((upper & BAT_BL) << 15) | 0x1ffff;

		/*  Not valid in either supervisor or user mode?  */
		if (user && !(upper & BAT_Vu))
			continue;
		if (!user && !(upper & BAT_Vs))
			continue;

		/*  Virtual address mismatch? Then skip.  */
		if ((vaddr & ~mask) != (ebs & ~mask))
			continue;

		*return_paddr = (vaddr & mask) | (phys & ~mask);

		pp = lower & BAT_PP;
		switch (pp) {
		case BAT_PP_NONE:
			return 0;
		case BAT_PP_RO_S:
		case BAT_PP_RO:
			return (flags & FLAG_WRITEFLAG)? 0 : 1;
		default:/*  BAT_PP_RW:  */
			return 2;
		}
	}

	return -1;
}


/*
 *  get_pte_low():
 *
 *  Scan a PTE group for a cmp (compare) value.
 *
 *  Returns 1 if the value was found, and *lowp is set to the low PTE word.
 *  Returns 0 if no match was found.
 */
static int get_pte_low(struct cpu *cpu, uint64_t pteg_select,
	uint32_t *lowp, uint32_t cmp)
{
	unsigned char *d = memory_paddr_to_hostaddr(cpu->mem, pteg_select, 1);
	int i;

	for (i=0; i<8; i++) {
		uint32_t *ep = (uint32_t *) (d + (i << 3)), upper;
		upper = *ep;
		upper = BE32_TO_HOST(upper);

		/*  Valid PTE, and correct api and vsid?  */
		if (upper == cmp) {
			uint32_t lo = ep[1];
			lo = BE32_TO_HOST(lo);
			*lowp = lo;
			return 1;
		}
	}

	return 0;
}


/*
 *  ppc603_tlb_lookup():
 *
 *  Finds the entry for a virtual address in one of the TLBs of the 603. Returns
 *  the way, or -1. (MPC603e & EC603e RISC Microprocessors User's Manual, 5.4.3.)
 */
static int ppc603_tlb_lookup(struct cpu *cpu, uint32_t vaddr, uint32_t vsid,
	int instr)
{
	int set = (vaddr >> 12) & (PPC603_TLB_SETS - 1), way;

	for (way = 0; way < PPC603_TLB_WAYS; way++) {
		struct ppc603_tlb_entry *e = &cpu->cd.ppc.tlb603[instr][set][way];

		if (e->valid && e->vsid == vsid &&
		    e->vpage == ((vaddr >> 12) & 0xffff)) {
			cpu->cd.ppc.tlb603_lru[instr][set] = !way;
			return way;
		}
	}
	return -1;
}


/*
 *  ppc603_tlb_load():
 *
 *  tlbld and tlbli: Fills a TLB entry from DCMP or ICMP, and RPA. The entry is
 *  selected by the virtual address, and by SRR1[WAY]. (2.3.8, and 5.5.2.1.)
 */
void ppc603_tlb_load(struct cpu *cpu, uint32_t vaddr, int instr)
{
	uint32_t cmp = cpu->cd.ppc.spr[instr? SPR_ICMP : SPR_DCMP];
	int set = (vaddr >> 12) & (PPC603_TLB_SETS - 1);
	int way = cpu->cd.ppc.spr[SPR_SRR1] & PPC_SRR1_TLB_WAY? 1 : 0;
	struct ppc603_tlb_entry *e = &cpu->cd.ppc.tlb603[instr][set][way];

	e->valid = cmp & PTE_VALID? 1 : 0;
	e->vsid = (cmp >> PTE_VSID_SHFT) & 0x00ffffff;
	e->vpage = (vaddr >> 12) & 0xffff;
	e->pte_low = cpu->cd.ppc.spr[SPR_RPA];
	cpu->cd.ppc.tlb603_lru[instr][set] = !way;

	/*  The old entry may be in use for any segment:  */
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*
 *  ppc603_tlb_invalidate():
 *
 *  tlbie invalidates all entries of a set, in both TLBs, whatever their virtual
 *  address is. (5.4.3.2.)
 */
void ppc603_tlb_invalidate(struct cpu *cpu, uint32_t vaddr)
{
	int set = (vaddr >> 12) & (PPC603_TLB_SETS - 1), instr, way, n = 0;

	for (instr = 0; instr <= 1; instr++)
		for (way = 0; way < PPC603_TLB_WAYS; way++) {
			n += cpu->cd.ppc.tlb603[instr][set][way].valid;
			cpu->cd.ppc.tlb603[instr][set][way].valid = 0;
		}
	if (n > 0)
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*
 *  ppc_vtp32():
 *
 *  Virtual to physical address translation (32-bit mode).
 *
 *  Returns 1 if a translation was found, 0 if none was found. However, finding
 *  a translation does not mean that it should be returned; there can be
 *  a permission violation. *resp is set to 0 for no access, 1 for read-only
 *  access, or 2 for read/write access. *isi_cause is set if an instruction may
 *  not be fetched for another reason than the access rights.
 *
 *  603: The entries which the guest has loaded into the TLBs come first. If there
 *  is none, then the page table in memory is searched, which a real 603 leaves to
 *  the exception handler.
 */
static int ppc_vtp32(struct cpu *cpu, uint32_t vaddr, uint64_t *return_paddr,
	int *resp, uint64_t msr, int writeflag, int instr, uint32_t *isi_cause)
{
	int srn = (vaddr >> 28) & 15, api = (vaddr >> 22) & PTE_API;
	int access, key, match, way = -1;
	int is_603 = cpu->cd.ppc.cpu_type.flags & PPC_603;
	uint32_t vsid = cpu->cd.ppc.sr[srn] & 0x00ffffff;
	uint64_t sdr1 = cpu->cd.ppc.spr[SPR_SDR1], htaborg;
	uint32_t hash1, hash2, pteg_select, tmp;
	uint32_t lower_pte = 0, cmp;

	htaborg = sdr1 & 0xffff0000UL;

	/*  Primary hash:  */
	hash1 = (vsid & 0x7ffff) ^ ((vaddr >> 12) & 0xffff);
	tmp = (hash1 >> 10) & (sdr1 & 0x1ff);
	pteg_select = htaborg & 0xfe000000;
	pteg_select |= ((hash1 & 0x3ff) << 6);
	pteg_select |= (htaborg & 0x01ff0000) | (tmp << 16);
	cmp = PTE_VALID | api | (vsid << PTE_VSID_SHFT);
	if (is_603) {
		cpu->cd.ppc.spr[SPR_HASH1] = pteg_select;
		cpu->cd.ppc.spr[instr? SPR_ICMP : SPR_DCMP] = cmp;
	}
	match = get_pte_low(cpu, pteg_select, &lower_pte, cmp);

	/*  Secondary hash:  */
	hash2 = hash1 ^ 0x7ffff;
	tmp = (hash2 >> 10) & (sdr1 & 0x1ff);
	pteg_select = htaborg & 0xfe000000;
	pteg_select |= ((hash2 & 0x3ff) << 6);
	pteg_select |= (htaborg & 0x01ff0000) | (tmp << 16);
	if (is_603)
		cpu->cd.ppc.spr[SPR_HASH2] = pteg_select;
	if (!match) {
		cmp |= PTE_HID;
		match = get_pte_low(cpu, pteg_select, &lower_pte, cmp);
	}

	if (is_603) {
		way = ppc603_tlb_lookup(cpu, vaddr, vsid, instr);
		if (way >= 0) {
			lower_pte = cpu->cd.ppc.tlb603[instr][(vaddr >> 12) &
			    (PPC603_TLB_SETS - 1)][way].pte_low;
			match = 1;
		}
	}

	*resp = 0;

	/*  Instructions can't be fetched from a no-execute or direct-store
	    segment, whether or not there is a page.  */
	if (instr && cpu->cd.ppc.sr[srn] & (SR_NOEXEC | SR_TYPE)) {
		*isi_cause = PPC_SRR1_ISI_NOEXEC;
		return 1;
	}

	if (!match)
		return 0;

	/*  Guarded page?  */
	if (instr && lower_pte & PTE_G) {
		*isi_cause = PPC_SRR1_ISI_NOEXEC;
		return 1;
	}

	access = lower_pte & PTE_PP;
	*return_paddr = (lower_pte & PTE_RPGN) | (vaddr & ~PTE_RPGN);

	key = (cpu->cd.ppc.sr[srn] & SR_PRKEY && msr & PPC_MSR_PR) ||
	    (cpu->cd.ppc.sr[srn] & SR_SUKEY && !(msr & PPC_MSR_PR));

	if (key) {
		switch (access) {
		case 1:
		case 3:	*resp = writeflag? 0 : 1;
			break;
		case 2:	*resp = 2;
			break;
		}
	} else {
		switch (access) {
		case 3:	*resp = writeflag? 0 : 1;
			break;
		default:*resp = 2;
		}
	}

	/*  A store to an unchanged page causes a TLB miss, so that the handler
	    can set the C bit, and the same way is loaded again. (Table 5-9.)
	    Until then, the translation caches must not permit stores.  */
	if (way >= 0 && !(lower_pte & PTE_CHG) && *resp == 2) {
		if (writeflag) {
			cpu->cd.ppc.tlb603_lru[instr][(vaddr >> 12) &
			    (PPC603_TLB_SETS - 1)] = way;
			*resp = 0;
			return 0;
		}
		*resp = 1;
	}

	return 1;
}


/*
 *  ppc_translate_v2p():
 *
 *  Return values:
 *	0  Failure
 *	1  Success, the page is readable only
 *	2  Success, the page is read/write
 */
int ppc_translate_v2p(struct cpu *cpu, uint64_t vaddr,
	uint64_t *return_paddr, int flags)
{
	int instr = flags & FLAG_INSTR? 1 : 0, res = 0, match = 0, user;
	int writeflag = flags & FLAG_WRITEFLAG? 1 : 0;
	uint32_t isi_cause = 0;
	uint64_t msr;

	reg_access_msr(cpu, &msr, 0, 0);
	user = msr & PPC_MSR_PR? 1 : 0;

	if (cpu->cd.ppc.bits == 32)
		vaddr &= 0xffffffff;

	if ((instr && !(msr & PPC_MSR_IR)) || (!instr && !(msr & PPC_MSR_DR))) {
		*return_paddr = vaddr;
		return 2;
	}

	if (cpu->cd.ppc.cpu_type.flags & PPC_601) {
		debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "ppc_translate_v2p(): TODO: 601\n");
	}

	/*  Try the BATs first:  */
	if (cpu->cd.ppc.bits == 32) {
		res = ppc_bat(cpu, vaddr, return_paddr, flags, user);
		if (res > 0)
			return res;
	}

	/*
	 *  Virtual to physical translation. The page table isn't used for an
	 *  address which is in a BAT area, even if that denies the access.
	 *  (PowerPC Programming Environments Manual, 32-bit edition, 7.4.2.)
	 */
	if (cpu->cd.ppc.bits == 32 && res == 0)
		match = 1;
	else if (cpu->cd.ppc.bits == 32) {
		match = ppc_vtp32(cpu, vaddr, return_paddr, &res, msr,
		    writeflag, instr, &isi_cause);
		if (match && res > 0)
			return res;
	} else {
		/*  htaborg = sdr1 & 0xfffffffffffc0000ULL;  */
		debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: ppc 64-bit translation\n");
	}


	/*
	 *  No match? Then cause an exception.
	 *
	 *  PPC603: cause a software TLB reload exception, unless there is a
	 *  translation which doesn't permit the access.
	 *  All others: cause a DSI or ISI.
	 */

	if (flags & FLAG_NOEXCEPTIONS)
		return 0;

			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ memory_ppc: exception! vaddr=0x%" PRIx64" pc=0x%" PRIx64
		    " instr=%i user=%i wf=%i ]", (uint64_t) vaddr,
		    (uint64_t) cpu->pc, instr, user, writeflag);

	if (cpu->cd.ppc.cpu_type.flags & PPC_603 && !match) {
		uint32_t sr = cpu->cd.ppc.sr[(vaddr >> 28) & 15];

		cpu->cd.ppc.spr[instr? SPR_IMISS : SPR_DMISS] = vaddr;

		ppc_exception(cpu, instr? PPC_EXCEPTION_ITLBMISS : (writeflag?
		    PPC_EXCEPTION_DTLBMISS_S : PPC_EXCEPTION_DTLBMISS_L));

		/*
		 *  (MPC603e & EC603e RISC Microprocessors User's Manual, table
		 *  4-4.)  XXX guess: which value of the lowest bit is a store.
		 *  Table 4-4, and the example in 5.5.2.2, say 1; tables 4-16
		 *  and 5-10 say 0.
		 */
		if (sr & (user? SR_PRKEY : SR_SUKEY))
			cpu->cd.ppc.spr[SPR_SRR1] |= PPC_SRR1_TLB_KEY;
		if (instr)
			cpu->cd.ppc.spr[SPR_SRR1] |= PPC_SRR1_TLB_INSTR;
		if (writeflag)
			cpu->cd.ppc.spr[SPR_SRR1] |= PPC_SRR1_TLB_STORE;
		if (cpu->cd.ppc.tlb603_lru[instr? 1 : 0][(vaddr >> 12) &
		    (PPC603_TLB_SETS - 1)])
			cpu->cd.ppc.spr[SPR_SRR1] |= PPC_SRR1_TLB_WAY;
	} else {
		if (!instr) {
			cpu->cd.ppc.spr[SPR_DAR] = vaddr;
			cpu->cd.ppc.spr[SPR_DSISR] = match?
			    DSISR_PROTECT : DSISR_NOTFOUND;
			if (writeflag)
				cpu->cd.ppc.spr[SPR_DSISR] |= DSISR_STORE;
		}
		ppc_exception(cpu, instr?
		    PPC_EXCEPTION_ISI : PPC_EXCEPTION_DSI);

		/*  Exactly one of the cause bits is set. (PowerPC Programming
		    Environments Manual, 32-bit edition, table 6-10.)  */
		if (instr) {
			if (isi_cause == 0)
				isi_cause = match ? PPC_SRR1_ISI_PROTECT :
				    PPC_SRR1_ISI_NOTFOUND;
			cpu->cd.ppc.spr[SPR_SRR1] |= isi_cause;
		}
	}

	return 0;
}


/*
 *  ppc_effective_address():
 *
 *  A 64-bit CPU uses only the low 32 bits in 32-bit mode.
 */
static uint64_t ppc_effective_address(struct cpu *cpu, uint64_t addr)
{
	if (cpu->is_32bit || !(cpu->cd.ppc.msr & PPC_MSR_SF))
		addr &= 0xffffffff;
	return addr;
}


/*
 *  ppc_data_access():
 *
 *  A load or store of len bytes, which may cross a page boundary. (memory_rw
 *  can't do that.) The PC must be that of the instruction.
 *
 *  Returns 1, or 0 if there was an exception. Then nothing has been stored, and
 *  DAR is the first address which can't be accessed.
 */
int ppc_data_access(struct cpu *cpu, uint64_t addr, unsigned char *data,
	size_t len, int writeflag)
{
	size_t first = 0x1000 - (addr & 0xfff);
	uint64_t addr2, paddr;

	addr = ppc_effective_address(cpu, addr);
	if (len <= first)
		return cpu->memory_rw(cpu, cpu->mem, addr, data, len, writeflag,
		    CACHE_DATA) == MEMORY_ACCESS_OK;

	addr2 = ppc_effective_address(cpu, addr + first);
	if (writeflag == MEM_WRITE &&
	    (!cpu->translate_v2p(cpu, addr, &paddr, FLAG_WRITEFLAG) ||
	    !cpu->translate_v2p(cpu, addr2, &paddr, FLAG_WRITEFLAG)))
		return 0;

	return cpu->memory_rw(cpu, cpu->mem, addr, data, first, writeflag,
	    CACHE_DATA) == MEMORY_ACCESS_OK &&
	    cpu->memory_rw(cpu, cpu->mem, addr2, data + first, len - first,
	    writeflag, CACHE_DATA) == MEMORY_ACCESS_OK;
}


/*
 *  ppc_dsi():
 *
 *  Data Storage Interrupt, for a reason which ppc_translate_v2p() doesn't know.
 */
void ppc_dsi(struct cpu *cpu, uint64_t vaddr, uint32_t dsisr)
{
	cpu->cd.ppc.spr[SPR_DAR] = vaddr;
	cpu->cd.ppc.spr[SPR_DSISR] = dsisr;
	ppc_exception(cpu, PPC_EXCEPTION_DSI);
}


/*
 *  ppc_direct_store():
 *
 *  Tells whether a data access would be to a direct-store segment, which is one
 *  whose segment register has T = 1. ("I/O controller interface segment" in the
 *  601 manual.) A BAT has priority, except on the 601, which uses these segments
 *  even if address translation is off. (PowerPC Programming Environments Manual,
 *  32-bit edition, 7.4.2; PowerPC 601 User's Manual, 6.5.2.1 and 6.7.2.)
 */
int ppc_direct_store(struct cpu *cpu, uint64_t vaddr)
{
	uint64_t paddr;

	if (cpu->cd.ppc.bits != 32 || cpu->cd.ppc.cpu_type.flags & PPC_NOFP ||
	    !(cpu->cd.ppc.sr[(vaddr >> 28) & 15] & SR_TYPE))
		return 0;
	if (cpu->cd.ppc.cpu_type.flags & PPC_601)
		return 1;
	return cpu->cd.ppc.msr & PPC_MSR_DR && ppc_bat(cpu, vaddr & 0xffffffff,
	    &paddr, FLAG_NOEXCEPTIONS, cpu->cd.ppc.msr & PPC_MSR_PR) < 0;
}

