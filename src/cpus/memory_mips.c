/*
 *  Copyright (C) 2003-2009  Anders Gavare.  All rights reserved.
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
 *  MIPS-specific memory routines. Included from cpu_mips.c.
 */

#include <sys/types.h>
#ifndef _WIN32
#include <sys/mman.h>
#endif


/*
 *  memory_cache_R3000():
 *
 *  R2000/R3000 specific cache handling.
 *
 *  The caches are emulated only while they are isolated (the status
 *  register's IsC bit), which is when a guest sizes, tests or flushes
 *  them.  Then no load or store reaches memory:
 *
 *	o)  A store of a whole word writes a cache line (lines are one word
 *	    long), and makes it valid for that address.  A store of a part
 *	    of a word makes the line invalid: this is how guests flush.
 *
 *	o)  A load returns what the line holds, whatever its address was,
 *	    and the status register's CM bit tells whether it was a miss
 *	    (the line is not valid, or for another address).
 *
 *	o)  With SwC (swap caches) set, this is done with the instruction
 *	    cache.
 *
 *  When the caches are not isolated, loads and stores go to memory, and
 *  the caches keep what they had.
 *
 *  Return value is 1 if a jump to do_return_ok is supposed to happen directly
 *  after this routine is finished, 0 otherwise.
 */
static void r3000_stale_isolated_store(struct cpu *cpu, int line,
	size_t len);

int memory_cache_R3000(struct cpu *cpu, int cache, uint64_t paddr,
	int writeflag, size_t len, unsigned char *data)
{
	uint64_t *status = &cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
	struct r3000_cache_line *lines;
	uint32_t tag;
	int which, addr, line;
	unsigned int i;

	if (len > 4 || cache != CACHE_DATA)
		return 0;

	if (!(*status & MIPS1_ISOL_CACHES))
		return 0;

	which = *status & MIPS1_SWAP_CACHES? CACHE_INSTRUCTION : CACHE_DATA;
	addr = paddr & cpu->cd.mips.cache_mask[which];
	line = addr / cpu->cd.mips.cache_linesize[which];
	tag = paddr & ~(uint64_t) cpu->cd.mips.cache_mask[which];
	lines = (struct r3000_cache_line *) cpu->cd.mips.cache_tags[which];

	if (writeflag == MEM_READ) {
		for (i=0; i<len; i++)
			data[i] = cpu->cd.mips.cache[which][(addr+i) &
			    cpu->cd.mips.cache_mask[which]];

		*status &= ~MIPS1_CACHE_MISS;
		if (!lines[line].tag_valid || lines[line].tag_paddr != tag)
			*status |= MIPS1_CACHE_MISS;
	} else {
		for (i=0; i<len; i++)
			cpu->cd.mips.cache[which][(addr+i) &
			    cpu->cd.mips.cache_mask[which]] = data[i];

		lines[line].tag_paddr = tag;
		lines[line].tag_valid = len == 4;

		if (which == CACHE_DATA && cpu->cd.mips.r3000_stale != NULL)
			r3000_stale_isolated_store(cpu, line, len);
	}

	return 1;
}


/*
 *  memory_r3000_stale():
 *
 *  A model of the one case where an R2000/R3000's data cache and memory
 *  are known to differ: a store through kseg1 (which does not go through
 *  the cache) to a word that the cache has.  The cache then keeps its
 *  (stale) word, and a cached load returns that, not what is in memory.
 *  Power-on tests check this (the SGI Personal IRIS PROM's data cache test).
 *
 *  Cached loads and stores are not seen here when they go straight to host
 *  memory.  So it is not known which words the cache really has, and this
 *  is assumed:
 *
 *	o)  A page of RAM which has had no cached access (since the last
 *	    flush of the whole cache) has nothing in the cache.
 *
 *	o)  Any other word is in the cache when a store through kseg1 hits
 *	    it.  The word then stays stale until a cached store to it (of a
 *	    whole word: cache and memory are the same again; of a part of
 *	    it: the cache line is invalid), until the line is flushed, or
 *	    until R3000_STALE_LIFETIME instructions have run (other words
 *	    have taken its cache line by then).
 *
 *  A guest which does not flush between such a store and a cached load
 *  can not rely on what it gets on a real machine either.
 *
 *  This is called by memory_rw, with the cache not isolated, for loads and
 *  stores of RAM.  Returns 1 if it has done a load.  *mapflags tells
 *  whether the page can be mapped for direct access (R3000_STALE_*).
 */
#define	R3000_STALE_LIFETIME	2000000

static void r3000_stale_remove(struct cpu *cpu, int line)
{
	struct r3000_stale *st = cpu->cd.mips.r3000_stale;

	if (!st->valid[line])
		return;

	st->valid[line] = 0;
	st->n_stale --;
	st->page_stale[st->paddr[line] >> 12] --;
}

static void r3000_stale_isolated_store(struct cpu *cpu, int line, size_t len)
{
	struct r3000_stale *st = cpu->cd.mips.r3000_stale;

	r3000_stale_remove(cpu, line);

	if (len == 4) {
		st->flush_run = 0;
		return;
	}

	/*  A flush of the whole cache goes from line to line:  */
	if (line == st->flush_line + 1 || line == st->flush_line - 1)
		st->flush_run ++;
	else if (line != st->flush_line)
		st->flush_run = 1;
	st->flush_line = line;

	if (st->flush_run < st->n_lines)
		return;

	/*  The cache is empty.  Start again to find the pages that have
	    cached accesses:  */
	st->flush_run = 0;
	memset(st->page_cached, 0, st->n_pages);
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}

int memory_r3000_stale(struct cpu *cpu, uint64_t vaddr, uint64_t paddr,
	int writeflag, size_t len, unsigned char *data, int *mapflags)
{
	struct r3000_stale *st = cpu->cd.mips.r3000_stale;
	uint32_t page = paddr >> 12, word = paddr & ~3;
	int line = (paddr & cpu->cd.mips.cache_mask[CACHE_DATA]) >> 2;
	int64_t now = cpu->ninstrs;
	int expired;

	if (page >= st->n_pages)
		return 0;

	/*  Forget old stale words now and then:  */
	if (st->n_stale > 0 && now - st->last_sweep > R3000_STALE_LIFETIME) {
		int i;
		for (i = 0; i < st->n_lines; i++)
			if (st->valid[i] &&
			    now - st->when[i] > R3000_STALE_LIFETIME)
				r3000_stale_remove(cpu, i);
		st->last_sweep = now;
	}

	expired = st->valid[line] &&
	    now - st->when[line] > R3000_STALE_LIFETIME;

	if ((vaddr & 0xe0000000ULL) == 0xa0000000ULL) {
		/*  Not through the cache:  */
		unsigned char *p;

		if (!st->page_cached[page])
			return 0;

		*mapflags |= R3000_STALE_READONLY;

		if (writeflag == MEM_READ || len > 4)
			return 0;

		if (st->valid[line] && st->paddr[line] == word && !expired)
			return 0;

		/*  The cache keeps what memory has now:  */
		r3000_stale_remove(cpu, line);
		p = memory_paddr_to_hostaddr(cpu->mem, word, MEM_READ);
		if (p != NULL)
			memcpy(&st->value[line], p, sizeof(uint32_t));
		else
			st->value[line] = 0;
		st->paddr[line] = word;
		st->when[line] = now;
		st->valid[line] = 1;
		st->n_stale ++;
		if (st->page_stale[page] ++ == 0)
			cpu->invalidate_translation_caches(cpu,
			    paddr & ~0xfffULL, INVALIDATE_PADDR);

		return 0;
	}

	/*  Through the cache:  */
	if (!st->page_cached[page]) {
		/*  From now on, stores through kseg1 to this page must
		    come here:  */
		st->page_cached[page] = 1;
		cpu->invalidate_translation_caches(cpu, paddr & ~0xfffULL,
		    INVALIDATE_PADDR);
	}

	if (st->page_stale[page] == 0)
		return 0;

	*mapflags |= R3000_STALE_NO_MAP;

	if (!st->valid[line] || st->paddr[line] != word || len > 4)
		return 0;

	if (expired) {
		r3000_stale_remove(cpu, line);
		return 0;
	}

	if (writeflag == MEM_READ) {
		unsigned char *p = memory_paddr_to_hostaddr(cpu->mem, word,
		    MEM_READ);

		if (p == NULL || memcmp(p, &st->value[line], 4) != 0)
			debugmsg_cpu(cpu, SUBSYS_CPU, "r3000 cache",
			    VERBOSITY_DEBUG, "stale word at 0x%08x "
			    "(vaddr 0x%08x)", (int) word, (int) vaddr);

		memcpy(data, (unsigned char *) &st->value[line] + (paddr & 3),
		    len);
		return 1;
	}

	/*  A store makes the cache line the same as memory, or invalid:  */
	r3000_stale_remove(cpu, line);
	return 0;
}


/*
 *  mips_segment():
 *
 *  MIPS R4000+ and MIPS64 Address Translation:
 *
 *  An address may be in one of the kernel segments, that are directly
 *  mapped to physical addresses, or the address needs to be looked up
 *  in the TLB entries.
 *
 *  KSU: EXL: ERL: X:  Name:   Range:
 *  ---- ---- ---- --  -----   ------
 *
 *   10   0    0    0  useg    0 - 0x7fffffff    (2GB)  (via TLB)
 *   10   0    0    1  xuseg   0 - 0xffffffffff  (1TB)  (via TLB)
 *
 *   01   0    0    0  suseg   0          - 0x7fffffff  (2GB via TLB)
 *   01   0    0    0  ssseg   0xc0000000 - 0xdfffffff  (0.5 GB via TLB)
 *   01   0    0    1  xsuseg  0 - 0xffffffffff         (1TB)  (via TLB)
 *   01   0    0    1  xsseg   0x4000000000000000 - 0x400000ffffffffff
 *					  (1TB)  (via TLB)
 *   01   0    0    1  csseg   0xffffffffc0000000 - 0xffffffffdfffffff
 *					  (0.5GB)  (via TLB)
 *
 *   00   x    x    0  kuseg   0 - 0x7fffffff  (2GB)  (via TLB)  (*)
 *   00   x    x    0  kseg0   0x80000000 - 0x9fffffff (0.5GB)
 *					  unmapped, cached
 *   00   x    x    0  kseg1   0xa0000000 - 0xbfffffff (0.5GB)
 *					  unmapped, uncached
 *   00   x    x    0  ksseg   0xc0000000 - 0xdfffffff (0.5GB) (via TLB)
 *   00   x    x    0  kseg3   0xe0000000 - 0xffffffff (0.5GB) (via TLB)
 *   00   x    x    1  xksuseg 0 - 0xffffffffff (1TB) (via TLB) (*)
 *   00   x    x    1  xksseg  0x4000000000000000 - 0x400000ffffffffff
 *					  (1TB)  (via TLB)
 *   00   x    x    1  xkphys  0x8000000000000000 - 0xbfffffffffffffff
 *   00   x    x    1  xkseg   0xc000000000000000 - 0xc00000ff7fffffff
 *   00   x    x    1  ckseg0  0xffffffff80000000 - 0xffffffff9fffffff
 *   00   x    x    1  ckseg1  0xffffffffa0000000 - 0xffffffffbfffffff
 *   00   x    x    1  cksseg  0xffffffffc0000000 - 0xffffffffdfffffff
 *   00   x    x    1  ckseg3  0xffffffffe0000000 - 0xffffffffffffffff
 *					  like 0x80000000 - 0xffffffff
 *
 *  (*) = if ERL=1 then kuseg (0 - 0x7fffffff) is not via TLB, but unmapped,
 *  uncached physical memory.
 *
 *  (KSU==0 or EXL=1 or ERL=1 is enough to use k*seg*.)
 *
 *  All other addresses cause an Address Error. (MIPS R4000 Microprocessor User's
 *  Manual, pages 65 to 79.)
 *
 *  Which CPU it is makes a difference:
 *
 *	o)  The R10000 has 44 address bits instead of 40, and xkseg ends at
 *	    0xc0000ffeffffffff. (VR10000 Series User's Manual, pages 289 to 297.)
 *
 *	o)  On the R10000, and with MIPS64, the 64-bit user segment needs UX also
 *	    if the CPU isn't in user mode, and the supervisor segment needs SX.
 *	    (The former; MIPS64 Architecture Specification, rev 1.0, table 48.) On
 *	    the R10000, nothing above kuseg is valid there while ERL is set.
 *
 *	o)  In xkphys, the bits above the physical address must be zero: bits 58 to
 *	    36 on the R4000, and 58 to 32 on the VR4100 series, R4300, and VR5432.
 *	    (VR4100 Series Architecture User's Manual, 5.2.4; VR4300, page 139;
 *	    VR5432, page 61.) On the R10000, these are bits 58 to 40, but bits 58
 *	    and 57 are an attribute of uncached accesses. XXX guess: the R8000 and
 *	    SB-1 have 40 bits, and all others 36.
 *
 *  If KX is 0, then addresses should be 32-bit numbers with their sign extended, or else
 *  the result is undefined on the R4000. XXX guess: xkphys can still be used, and the
 *  upper half of other addresses is ignored.
 *
 *  XXX guess: KSU==3, which is undefined, is user mode.
 *
 *  TODO: Magic on SGI machines... Cache control, NUMA, etc.:
 *        0x9000000080000000   = disable L2 cache (?)
 *        0x90000000a0000000   = something on IP30?
 *        0x92.... and 0x96... = NUMA on IP27
 *
 *  Returns what to do with the address. *vaddrp is sign-extended in 32-bit mode, *x_64 is
 *  non-zero in 64-bit mode, and *paddr is set if the segment is unmapped.
 */
#define	MIPS_SEGMENT_ERROR	0
#define	MIPS_SEGMENT_MAPPED	1
#define	MIPS_SEGMENT_UNMAPPED	2

static int mips_segment(struct cpu *cpu, uint64_t *vaddrp, uint64_t *paddr,
	int *x_64)
{
	const struct mips_cpu_type_def *type = &cpu->cd.mips.cpu_type;
	const int r10000 = type->mmu_model == MMU10K;
	const int needs_ux_sx = r10000 || type->exc_model == EXC64;
	const uint32_t status = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
	const uint64_t segment_size = (uint64_t)1 << (r10000? 44 : 40);
	uint64_t vaddr = *vaddrp, offset = vaddr & ~ENTRYHI_R_MASK;
	int ksu = (status & STATUS_KSU_MASK) >> STATUS_KSU_SHIFT;

	if (status & (STATUS_EXL | STATUS_ERL))
		ksu = KSU_KERNEL;
	*x_64 = status & (ksu == KSU_KERNEL? STATUS_KX :
	    ksu == KSU_SUPERVISOR? STATUS_SX : STATUS_UX);

	if (ksu == KSU_KERNEL && (vaddr & ENTRYHI_R_MASK) == ENTRYHI_R_XKPHYS) {
		int attribute = (vaddr >> 59) & 7, bits = 36;

		if (r10000 || type->mmu_model == MMU8K ||
		    type->rev == 0x400 + MIPS_SB1)
			bits = 40;
		else if (type->rev == MIPS_R4100 || type->rev == MIPS_R4300 ||
		    type->rev == MIPS_R5400)
			bits = 32;

		offset &= ((uint64_t)1 << 59) - 1;
		if (r10000 && (attribute == 2 || attribute == 7))
			offset &= ((uint64_t)1 << 57) - 1;
		if (*x_64 && offset >> bits)
			return MIPS_SEGMENT_ERROR;
		*paddr = vaddr & (((uint64_t)1 << 44) - 1);
		return MIPS_SEGMENT_UNMAPPED;
	}

	if (!*x_64)
		*vaddrp = vaddr = (int32_t) vaddr;

	/*  The segments which are also there in 32-bit mode:  */
	if (vaddr <= 0x7fffffff) {
		if (!(status & STATUS_ERL))
			return MIPS_SEGMENT_MAPPED;
		*paddr = vaddr;
		return MIPS_SEGMENT_UNMAPPED;
	}
	if (vaddr >= (uint64_t)0xffffffff80000000ULL) {
		if (((vaddr >> 29) & 3) == 2)
			return ksu == KSU_KERNEL || ksu == KSU_SUPERVISOR?
			    MIPS_SEGMENT_MAPPED : MIPS_SEGMENT_ERROR;
		if (ksu != KSU_KERNEL)
			return MIPS_SEGMENT_ERROR;
		if (vaddr & 0x40000000)
			return MIPS_SEGMENT_MAPPED;
		*paddr = vaddr & 0x1fffffff;
		return MIPS_SEGMENT_UNMAPPED;
	}

	/*  The other ones:  */
	if (offset >= segment_size)
		return MIPS_SEGMENT_ERROR;
	switch (vaddr >> 62) {
	case 0:	if (needs_ux_sx && !(status & STATUS_UX))
			return MIPS_SEGMENT_ERROR;
		if (r10000 && status & STATUS_ERL)
			return MIPS_SEGMENT_ERROR;
		return MIPS_SEGMENT_MAPPED;
	case 1:	if (ksu != KSU_KERNEL && ksu != KSU_SUPERVISOR)
			return MIPS_SEGMENT_ERROR;
		if (needs_ux_sx && !(status & STATUS_SX))
			return MIPS_SEGMENT_ERROR;
		return MIPS_SEGMENT_MAPPED;
	case 3:	if (ksu == KSU_KERNEL && offset < segment_size -
		    ((uint64_t)1 << (r10000? 32 : 31)))
			return MIPS_SEGMENT_MAPPED;
	}
	return MIPS_SEGMENT_ERROR;
}


#define TRANSLATE_ADDRESS	translate_v2p_mmu3k
#define	V2P_MMU3K
#include "memory_mips_v2p.c"
#undef TRANSLATE_ADDRESS
#undef V2P_MMU3K

#define TRANSLATE_ADDRESS	translate_v2p_mmu8k
#define	V2P_MMU8K
#include "memory_mips_v2p.c"
#undef TRANSLATE_ADDRESS
#undef V2P_MMU8K

#define TRANSLATE_ADDRESS	translate_v2p_mmu10k
#define	V2P_MMU10K
#include "memory_mips_v2p.c"
#undef TRANSLATE_ADDRESS
#undef V2P_MMU10K

/*  Almost generic  :-)  */
#define TRANSLATE_ADDRESS	translate_v2p_mmu4100
#define	V2P_MMU4100
#include "memory_mips_v2p.c"
#undef TRANSLATE_ADDRESS
#undef V2P_MMU4100

#define TRANSLATE_ADDRESS	translate_v2p_generic
#include "memory_mips_v2p.c"


