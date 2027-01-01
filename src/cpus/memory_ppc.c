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
 *  ppc601_memory_forced():
 *
 *  601: Tells whether a segment register with T = 1 maps the segment directly to
 *  memory. (PowerPC 601 User's Manual, 6.10.4.)
 */
static int ppc601_memory_forced(uint32_t sr)
{
	return ((sr >> 20) & 0x1ff) == 0x07f;
}


/*
 *  ppc601_bat():
 *
 *  The 601 has only four BATs, for both instructions and data. The size and the
 *  valid bit are in the lower register, and the access rights are those of a page:
 *  a key for the supervisor and one for the user, and PP. (PowerPC 601 RISC
 *  Microprocessor User's Manual, 6.7.3 to 6.7.5, and tables 6-7, 6-11, and 6-12.)
 *
 *  The return value is that of ppc_bat().
 */
static int ppc601_bat(struct cpu *cpu, uint32_t vaddr, uint64_t *return_paddr,
	int flags, int user)
{
	int i;

	for (i = 0; i < 4; i++) {
		uint32_t upper = cpu->cd.ppc.spr[SPR_IBAT0U + i * 2];
		uint32_t lower = cpu->cd.ppc.spr[SPR_IBAT0L + i * 2];
		uint32_t mask = ((lower & BAT601_BSM) << 17) | 0x1ffff;
		int key = upper & (user? BAT601_Ku : BAT601_Ks);

		if (!(lower & BAT601_V) || (vaddr & ~mask) != (upper & BAT_EPI))
			continue;

		*return_paddr = (lower & BAT_RPN) | (vaddr & mask);
		if (!(flags & FLAG_INSTR))
			cpu->cd.ppc.wimg = upper & (PTE_W | PTE_I | PTE_M);

		switch (upper & BAT_PP) {
		case 0:	return key? 0 : 2;
		case 1:	if (!key)
				return 2;
			/*  FALLTHROUGH  */
		case 3:	return flags & FLAG_WRITEFLAG? 0 : 1;
		default:return 2;
		}
	}

	return -1;
}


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
	if (cpu->cd.ppc.cpu_type.flags & PPC_601)
		return ppc601_bat(cpu, vaddr, return_paddr, flags, user);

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
		if (!(flags & FLAG_INSTR))
			cpu->cd.ppc.wimg = lower & PTE_WIMG;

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
 *  If the value was found, then *lowp is set to the low PTE word. Returns a
 *  pointer to that word in the (big-endian) memory, or NULL if there is no match.
 */
static uint32_t *get_pte_low(struct cpu *cpu, uint64_t pteg_select,
	uint32_t *lowp, uint32_t cmp)
{
	unsigned char *d = memory_paddr_to_hostaddr(cpu->mem, pteg_select, 1);
	int swapped = cpu->cd.ppc.bytelane_swap != 0;
	int i;

	if (d == NULL)
		return NULL;

	/*
	 *  Hardware page-table walks are always big-endian on the CPU bus.
	 *  When the PReP MPC105 byte-lane swapper is active (bytelane_swap=1),
	 *  RAM holds each 8-byte doubleword reversed (true little-endian), so
	 *  PTE word 0 (PTEH) lives at bytes 4..7 in LE and word 1 (PTEL) at
	 *  bytes 0..3 in LE.
	 */
	for (i = 0; i < 8; i++) {
		uint32_t *ep = (uint32_t *) (d + (i << 3)), upper;

		if (swapped) {
			upper = LE32_TO_HOST(ep[1]);
			if (upper == cmp) {
				*lowp = LE32_TO_HOST(ep[0]);
				return &ep[0];
			}
		} else {
			upper = BE32_TO_HOST(ep[0]);
			if (upper == cmp) {
				*lowp = BE32_TO_HOST(ep[1]);
				return &ep[1];
			}
		}
	}

	return NULL;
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
 *
 *  An access which is permitted sets the R bit of the page table entry, and a store
 *  sets the C bit. (PowerPC Programming Environments Manual, 32-bit edition,
 *  7.5.3.) Until there has been a store, the page is called read-only here, so that
 *  the first one doesn't use a cached translation.
 */
static int ppc_vtp32(struct cpu *cpu, uint32_t vaddr, uint64_t *return_paddr,
	int *resp, uint64_t msr, int flags, uint32_t *isi_cause)
{
	int srn = (vaddr >> 28) & 15, api = (vaddr >> 22) & PTE_API;
	int writeflag = flags & FLAG_WRITEFLAG, instr = flags & FLAG_INSTR? 1 : 0;
	int access, key, match, way = -1;
	uint32_t *pte;
	int is_603 = cpu->cd.ppc.cpu_type.flags & PPC_603;
	int is_601 = cpu->cd.ppc.cpu_type.flags & PPC_601;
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
	pte = get_pte_low(cpu, pteg_select, &lower_pte, cmp);

	/*  Secondary hash:  */
	hash2 = hash1 ^ 0x7ffff;
	tmp = (hash2 >> 10) & (sdr1 & 0x1ff);
	pteg_select = htaborg & 0xfe000000;
	pteg_select |= ((hash2 & 0x3ff) << 6);
	pteg_select |= (htaborg & 0x01ff0000) | (tmp << 16);
	if (is_603)
		cpu->cd.ppc.spr[SPR_HASH2] = pteg_select;
	if (pte == NULL) {
		cmp |= PTE_HID;
		pte = get_pte_low(cpu, pteg_select, &lower_pte, cmp);
	}
	match = pte != NULL;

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
	    segment, whether or not there is a page. The 601 has no no-execute
	    bit. (PowerPC 601 User's Manual, table 6-14.)  */
	if (instr && cpu->cd.ppc.sr[srn] & (is_601? SR_TYPE :
	    SR_NOEXEC | SR_TYPE)) {
		*isi_cause = PPC_SRR1_ISI_NOEXEC;
		return 1;
	}

	if (!match)
		return 0;

	/*  Guarded page?  The 601 has neither that bit, nor guarded memory.
	    (PowerPC 601 User's Manual, p. 6-1, 6-11, and table 6-16.)  */
	if (is_601)
		lower_pte &= ~PTE_G;
	if (instr && lower_pte & PTE_G) {
		*isi_cause = PPC_SRR1_ISI_NOEXEC;
		return 1;
	}

	access = lower_pte & PTE_PP;
	*return_paddr = (lower_pte & PTE_RPGN) | (vaddr & ~PTE_RPGN);
	if (!instr)
		cpu->cd.ppc.wimg = lower_pte & PTE_WIMG;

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

	if (way < 0 && *resp > 0) {
		if (!(flags & FLAG_NOEXCEPTIONS)) {
			uint32_t old = lower_pte;

			lower_pte |= PTE_REF | (writeflag? PTE_CHG : 0);
			if (lower_pte != old) {
				*pte = cpu->cd.ppc.bytelane_swap ?
				    LE32_TO_HOST(lower_pte) :
				    BE32_TO_HOST(lower_pte);
			}
		}
		if (!writeflag && !(lower_pte & PTE_CHG))
			*resp = 1;
	}

	return 1;
}


/*
 *  ppc405_tlb_lookup():
 *
 *  Returns the number of the valid TLB entry which translates an address for the
 *  current process, or -1. TID = 0 is for all processes. (PPC405 Core User's Manual,
 *  7.3.2.1.)
 */
int ppc405_tlb_lookup(struct cpu *cpu, uint32_t vaddr)
{
	int i;

	for (i = 0; i < PPC405_TLB_ENTRIES; i++) {
		struct ppc405_tlb_entry *e = &cpu->cd.ppc.tlb405[i];
		int size = (e->hi >> PPC405_TLBHI_SIZE_SHIFT) & 7;
		uint32_t offset_mask = (0x400U << (2 * size)) - 1;

		if (e->hi & PPC405_TLBHI_V && !((e->hi ^ vaddr) & ~offset_mask)
		    && (e->tid == 0 ||
		    e->tid == (cpu->cd.ppc.spr[SPR_PID] & 0xff)))
			return i;
	}
	return -1;
}


/*
 *  ppc405_translate():
 *
 *  Address translation on the 405, which has no segments, BATs, or page table: the
 *  exception handlers load the TLB. (PPC405 Core User's Manual, 7.2 to 7.7, 5.8,
 *  5.9, 5.19, and 5.20.)
 *
 *  The return value is that of ppc_translate_v2p().
 *
 *  Instruction fetches from 1 KB pages: dyntrans has only one physical address for each
 *  4 KB, and translated instructions can go from one 1 KB page to another without coming
 *  here. So the low half of *return_paddr, which is what dyntrans uses, is in
 *  PPC405_SMALL_PAGE, where there is no memory, so that it is never added to the
 *  translation caches. There, instr(to_be_translated) doesn't keep what it has
 *  translated. ppc405_memory_rw() reads each instruction from where it really is, which
 *  is the high half. That's slow, but costs nothing where there are no such pages.
 */
static int ppc405_translate(struct cpu *cpu, uint32_t vaddr,
	uint64_t *return_paddr, int flags, int user)
{
	int instr = flags & FLAG_INSTR, writeflag = flags & FLAG_WRITEFLAG;
	int i = ppc405_tlb_lookup(cpu, vaddr), zone, size, ok;
	uint32_t esr = 0, lo, offset_mask;

	if (i < 0) {
		if (flags & FLAG_NOEXCEPTIONS)
			return 0;
		if (!instr) {
			/*  An instruction TLB miss doesn't change ESR.  */
			cpu->cd.ppc.spr[SPR_DEAR] = vaddr;
			cpu->cd.ppc.spr[SPR_ESR] &= ESR_MCI;
			if (writeflag)
				cpu->cd.ppc.spr[SPR_ESR] |= ESR_DST;
		}
		ppc_exception(cpu, instr? PPC_EXCEPTION_ITLBMISS_405 :
		    PPC_EXCEPTION_DTLBMISS_405);
		return 0;
	}

	lo = cpu->cd.ppc.tlb405[i].lo;
	size = (cpu->cd.ppc.tlb405[i].hi >> PPC405_TLBHI_SIZE_SHIFT) & 7;
	offset_mask = (0x400U << (2 * size)) - 1;
	*return_paddr = (lo & PPC405_TLBLO_RPN & ~offset_mask) |
	    (vaddr & offset_mask);

	/*
	 *  The zone field in ZPR: 0 = no access in user mode, 3 = all access, and
	 *  otherwise EX and WR tell. 2 is also all access for the supervisor.
	 *  (7.7.1.4.)
	 */
	zone = (cpu->cd.ppc.spr[SPR_ZPR] >> (30 - 2 * ((lo >>
	    PPC405_TLBLO_ZSEL_SHIFT) & 15))) & 3;
	ok = 2;
	if (user && zone == 0) {
		ok = 0;
		esr = ESR_DIZ;
	} else if (zone != 3 && !(zone == 2 && !user)) {
		if (instr && !(lo & PPC405_TLBLO_EX))
			ok = 0;
		if (!instr && !(lo & PPC405_TLBLO_WR))
			ok = writeflag? 0 : 1;
	}

	/*  WIMG is in the same order as in a PTE:  */
	if (!instr)
		cpu->cd.ppc.wimg = (lo & PPC405_TLBLO_WIMG) * PTE_G;
	else if ((lo & PPC405_TLBLO_WIMG) * PTE_G & PTE_G)
		ok = 0;		/*  Guarded  */

	if (ok > 0 && size == 0) {
		if (instr)
			*return_paddr = *return_paddr << 32 |
			    PPC405_SMALL_PAGE | (vaddr & 0xfff);
		return ok | MEMORY_NOT_FULL_PAGE;
	}
	if (ok > 0)
		return ok;
	if (flags & FLAG_NOEXCEPTIONS)
		return 0;

	if (writeflag)
		esr |= ESR_DST;
	if (!instr)
		cpu->cd.ppc.spr[SPR_DEAR] = vaddr;
	cpu->cd.ppc.spr[SPR_ESR] = (cpu->cd.ppc.spr[SPR_ESR] & ESR_MCI) | esr;
	ppc_exception(cpu, instr? PPC_EXCEPTION_ISI : PPC_EXCEPTION_DSI);
	return 0;
}


/*
 *  ppc_real_mode_wimg():
 *
 *  The storage attributes for data accesses without address translation. On the
 *  405, a register has one bit for each 128 MB. (PPC405 Core User's Manual, 7.8.1.)
 *  G isn't returned.
 */
static uint32_t ppc_real_mode_wimg(struct cpu *cpu, uint32_t addr)
{
	uint32_t bit = 0x80000000U >> (addr >> 27);

	if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP))
		return PTE_M;
	return (cpu->cd.ppc.spr[SPR_DCCR] & bit? 0 : PTE_I) |
	    (cpu->cd.ppc.spr[SPR_DCWR] & bit? PTE_W : 0);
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

	/*
	 *  601: Segments with T = 1 are used even if data address translation is
	 *  off, and have priority over the BATs. (PowerPC 601 User's Manual,
	 *  6.5.2.1, 6.7.2, and 6.10.) An error which the I/O controller reports
	 *  causes an exception after the instruction. (5.4.10.)  XXX guess: there
	 *  is no controller, so all accesses are such errors, and do nothing.
	 */
	if (cpu->cd.ppc.cpu_type.flags & PPC_601 && (!instr || msr & PPC_MSR_IR)
	    && cpu->cd.ppc.sr[(vaddr >> 28) & 15] & SR_TYPE) {
		uint32_t sr = cpu->cd.ppc.sr[(vaddr >> 28) & 15];

		if (ppc601_memory_forced(sr)) {
			*return_paddr = (sr & 0xf) << 28 | (vaddr & 0x0fffffff);
			if (!instr)
				cpu->cd.ppc.wimg = PTE_I | PTE_G;
			return 2;
		}
		if (!instr) {
			if (flags & FLAG_NOEXCEPTIONS)
				return 0;
			cpu->cd.ppc.spr[SPR_DAR] = vaddr;
			cpu->pc += sizeof(uint32_t);
			ppc_exception(cpu, PPC_EXCEPTION_IO_601);
			return 0;
		}
	}

	if ((instr && !(msr & PPC_MSR_IR)) || (!instr && !(msr & PPC_MSR_DR))) {
		*return_paddr = vaddr;
		if (!instr)
			cpu->cd.ppc.wimg = ppc_real_mode_wimg(cpu, vaddr);
		return 2;
	}

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
		return ppc405_translate(cpu, vaddr, return_paddr, flags, user);

	/*  Try the BATs first. (For an instruction in a segment with T = 1, the
	    601 doesn't use them, see above.)  */
	if (cpu->cd.ppc.cpu_type.flags & PPC_601 &&
	    cpu->cd.ppc.sr[(vaddr >> 28) & 15] & SR_TYPE)
		res = -1;
	else if (cpu->cd.ppc.bits == 32) {
		res = ppc_bat(cpu, vaddr, return_paddr, flags, user);
		if (res > 0)
			return res;
	}

	/*  Direct-store segments: XXX guess: no CPU supports them, except for the
	    601. Then all accesses cause a DSI. (PowerPC Programming Environments
	    Manual, 32-bit edition, 7.7; MPC750 manual, 5.1.3.)  */
	if (res < 0 && !instr && cpu->cd.ppc.bits == 32 &&
	    cpu->cd.ppc.sr[(vaddr >> 28) & 15] & SR_TYPE) {
		if (!(flags & FLAG_NOEXCEPTIONS))
			ppc_dsi(cpu, vaddr, DSISR_INVRX |
			    (writeflag? DSISR_STORE : 0));
		return 0;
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
		    flags, &isi_cause);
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
 *  can't do that. The smallest page is 1 KB on the 405.) The PC must be that of the instruction.
 *
 *  Returns 1, or 0 if there was an exception. Then nothing has been stored, and
 *  DAR is the first address which can't be accessed.
 */
int ppc_data_access(struct cpu *cpu, uint64_t addr, unsigned char *data,
	size_t len, int writeflag)
{
	size_t page = cpu->cd.ppc.cpu_type.flags & PPC_NOFP? 0x400 : 0x1000;
	size_t first = page - (addr & (page - 1));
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
 *  ppc_alignment_exception():
 *
 *  The PC must be that of the instruction. Bits 12-31 of DSISR tell the handler
 *  which instruction it is: the opcode, rD, and rA. (PowerPC Programming
 *  Environments Manual, table 6-12 in the 32-bit edition, and 6.4.8 in the 64-bit
 *  one.) The 405 doesn't have this. (PPC405 Core User's Manual, table 5-11.)
 */
void ppc_alignment_exception(struct cpu *cpu, uint64_t addr)
{
	uint32_t iword = ppc_iword_at_pc(cpu), dsisr = (iword >> 16) & 0x3ff;

	ppc_exception(cpu, PPC_EXCEPTION_ALI);

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		cpu->cd.ppc.spr[SPR_DEAR] = addr;
		return;
	}

	switch (iword >> 26) {
	case PPC_HI6_31:
		dsisr |= ((iword >> 1) & 3) << 15;
		dsisr |= ((iword >> 6) & 1) << 14;
		dsisr |= ((iword >> 7) & 15) << 10;
		break;
	case PPC_HI6_LD:
	case PPC_HI6_STD:
		dsisr |= (iword & 3) << 18;
		/*  FALLTHROUGH  */
	default:
		dsisr |= ((iword >> 26) & 1) << 14;
		dsisr |= ((iword >> 27) & 15) << 10;
	}

	cpu->cd.ppc.spr[SPR_DAR] = addr;
	cpu->cd.ppc.spr[SPR_DSISR] = dsisr;
}


/*
 *  ppc601_alignment():
 *
 *  Tells whether an access causes an Alignment exception on the 601. (PowerPC 601
 *  RISC Microprocessor User's Manual, 5.4.6.1 and tables 5-14 and 5-15.)
 *
 *  Its data paths can handle any alignment, but one translation is used for the
 *  whole access. Multiples and strings use another one for each page, if they are
 *  word-aligned.
 */
static int ppc601_alignment(struct cpu *cpu, uint32_t addr, int len, int access)
{
	uint32_t sr = cpu->cd.ppc.sr[addr >> 28], last = addr + len - 1;
	int crosses_page = (addr ^ last) >> 12 != 0;
	int crosses_segment = (addr ^ last) >> 28 != 0;
	uint64_t paddr;

	if (sr & SR_TYPE) {
		/*  T = 1: an I/O controller interface segment, or one which is
		    "memory-forced".  */
		if (ppc601_memory_forced(sr))
			return crosses_segment;
		return access == PPC_ACCESS_FP;
	}

	if (!(cpu->cd.ppc.msr & PPC_MSR_DR))
		return crosses_segment;
	if (!crosses_page || ppc_bat(cpu, addr, &paddr, FLAG_NOEXCEPTIONS,
	    cpu->cd.ppc.msr & PPC_MSR_PR) >= 0)
		return 0;

	if ((access == PPC_ACCESS_MULTIPLE || access == PPC_ACCESS_STRING) &&
	    !(addr & 3))
		return crosses_segment;
	return 1;
}


/*
 *  ppc_alignment():
 *
 *  Causes an Alignment exception, if an access should do that. The PC must be that
 *  of the instruction. Returns 1 if there was an exception.
 *
 *  Which accesses do it is different on each CPU:
 *
 *	405: Only lwarx and stwcx. which aren't word-aligned. (PPC405 Core User's
 *	Manual, table 5-10.)
 *
 *	601: See above. All misaligned accesses, multiples, and strings in little-
 *	endian mode. eciwx and ecowx which aren't word-aligned.
 *
 *	750: Floating-point, multiple, reservation, and external control accesses
 *	which aren't word-aligned; multiples and strings in little-endian mode;
 *	strings which cross a page and aren't word-aligned, or which cross a
 *	segment. All other accesses are handled by the hardware. (MPC750 RISC
 *	Microprocessor Family User's Manual, 4.5.6, 2.3.4.3.8, and table 4-3.)
 *
 *	XXX guess: the other 32-bit CPUs are like the 750. On 64-bit CPUs, the
 *	hardware handles everything except for misaligned reservations, and
 *	multiples and strings in little-endian mode.
 */
int ppc_alignment(struct cpu *cpu, uint64_t addr, int len, int access)
{
	const int flags = cpu->cd.ppc.cpu_type.flags;
	const int little_endian = (cpu->byte_order != EMUL_BIG_ENDIAN) ||
	    ((cpu->cd.ppc.msr & PPC_MSR_LE) != 0);
	const int many = access == PPC_ACCESS_MULTIPLE ||
	    access == PPC_ACCESS_STRING || access == PPC_ACCESS_LSCBX;
	uint64_t last = addr + len - 1;
	int cause = 0;

	if (len == 0)
		return 0;

	if (flags & PPC_NOFP)
		cause = access == PPC_ACCESS_RESERVE && addr & 3;
	else if (flags & PPC_601)
		cause = ppc601_alignment(cpu, addr, len, access) ||
		    (little_endian && (many || addr & (len - 1))) ||
		    (access == PPC_ACCESS_EXTERNAL && addr & 3);
	else if (many && little_endian)
		cause = 1;
	else if (cpu->cd.ppc.bits == 64)
		cause = (access == PPC_ACCESS_RESERVE && addr & (len - 1)) ||
		    (access == PPC_ACCESS_EXTERNAL && addr & 3);
	else if (access == PPC_ACCESS_STRING)
		cause = (addr ^ last) >> (addr & 3? 12 : 28) != 0;
	else if (access != PPC_ACCESS_INT)
		cause = addr & 3;

	if (cause)
		ppc_alignment_exception(cpu, addr);
	return cause != 0;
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

