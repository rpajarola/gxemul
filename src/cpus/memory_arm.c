/*
 *  Copyright (C) 2005-2020  Anders Gavare.  All rights reserved.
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
 *  TODO/NOTE:  The B and/or C bits could also cause the return value to
 *  be MEMORY_NOT_FULL_PAGE, to make sure it doesn't get entered into the
 *  translation arrays. TODO: Find out if this is a good thing to do.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arm_cpu_types.h"
#include "cpu.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/armreg.h"




/*
 *  arm_translate_v2p():
 *
 *  Address translation with the MMU disabled. (Just treat the virtual address
 *  as a physical address.)
 */
int arm_translate_v2p(struct cpu *cpu, uint64_t vaddr64,
	uint64_t *return_paddr, int flags)
{
	*return_paddr = vaddr64 & 0xffffffff;

	return 2;
}


/*
 *  arm_check_access():
 *
 *  Helper function.  Returns 0 for no access, 1 for read-only, and 2 for
 *  read/write.
 */
static int arm_check_access(struct cpu *cpu, int ap, int dav, int user)
{
	int s, r;

	switch (dav) {
	case 0:	/*  No access at all.  */
		return 0;
	case 1:	/*  Normal access check.  */
		break;
	case 2:	fatal_error_cpu(cpu, SUBSYS_CPU, "cpu", "arm_check_access(): 1 shouldn't be used");
		break;
	case 3:	/*  Anything is allowed.  */
		return 2;
	}

	switch (ap) {
	case 0:	s = (cpu->cd.arm.control & ARM_CONTROL_S)? 1 : 0;
		r = (cpu->cd.arm.control & ARM_CONTROL_R)? 2 : 0;
		switch (s + r) {
		case 0:	return 0;
		case 1:	return user? 0 : 1;
		case 2:	return 1;
		}
		fatal_error_cpu(cpu, SUBSYS_CPU, "cpu", "arm_check_access: UNPREDICTABLE s+r value!\n");
		return 0;
	case 1:	return user? 0 : 2;
	case 2:	return user? 1 : 2;
	}

	/*  "case 3":  */
	return 2;
}


/*
 *  arm_translate_v2p_mmu():
 *
 *  Return values:
 *	0  Failure
 *	1  Success, the page is readable only
 *	2  Success, the page is read/write
 *
 *  If this is a 1KB page access, then the return value is ORed with
 *  MEMORY_NOT_FULL_PAGE.
 *
 *  Code in such pages: dyntrans checks the permissions only when it enters a 4 KB
 *  page, and then adds that page to the translation arrays. So it gets an address
 *  in ARM_SUBPAGE_CODE instead, where there is no memory, so that it can't do that.
 *  There, instr(to_be_translated) doesn't keep what it has translated, and reads
 *  each instruction with arm_fetch_instr(), which gets the real address. That's slow,
 *  but costs nothing where there are no such pages.
 */
int arm_translate_v2p_mmu(struct cpu *cpu, uint64_t vaddr64,
	uint64_t *return_paddr, int flags)
{
	unsigned char *q;
	uint32_t addr, d=0, d2 = (uint32_t)(int32_t)-1, ptba, vaddr = vaddr64;
	int instr = flags & FLAG_INSTR;
	int writeflag = (flags & FLAG_WRITEFLAG)? 1 : 0;
	int useraccess = flags & MEMORY_USER_ACCESS;
	int no_exceptions = flags & FLAG_NOEXCEPTIONS;
	int user = (cpu->cd.arm.cpsr & ARM_FLAG_MODE) == ARM_MODE_USR32;
	int domain, dav, ap0,ap1,ap2,ap3, ap = 0, access = 0;
	int fs = 2;		/*  fault status (2 = terminal exception)  */
	int subpage = 0;
	bool for_dyntrans = false;

	if (useraccess)
		user = 1;

	if (instr) {
		for_dyntrans = !no_exceptions && !cpu->cd.arm.fetching_instr;

		/*  (An exception below translates the address of its handler.)  */
		cpu->cd.arm.fetching_instr = false;
	}

	addr = ((vaddr & 0xfff00000ULL) >> 18);

	if (cpu->cd.arm.translation_table == NULL ||
	    cpu->cd.arm.ttb != cpu->cd.arm.last_ttb) {
		cpu->cd.arm.translation_table = memory_paddr_to_hostaddr(
		    cpu->mem, cpu->cd.arm.ttb & 0x0fffffff, 0);
		cpu->cd.arm.last_ttb = cpu->cd.arm.ttb;
	}

	if (cpu->cd.arm.translation_table != NULL) {
		d = *(uint32_t *)(cpu->cd.arm.translation_table + addr);
#ifdef HOST_LITTLE_ENDIAN
		if (cpu->byte_order == EMUL_BIG_ENDIAN)
#else
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
#endif
			d = ((d & 0xff) << 24) | ((d & 0xff00) << 8) |
			    ((d & 0xff0000) >> 8) | ((d & 0xff000000) >> 24);
	}

	/*  Get the domain from the descriptor, and the Domain Access Value:  */
	domain = (d >> 5) & 15;
	dav = (cpu->cd.arm.dacr >> (domain * 2)) & 3;

	switch (d & 3) {

	case 0:	domain = 0;
		fs = FAULT_TRANS_S;
		goto exception_return;

	case 1:	/*  Course Pagetable:  */
		if (dav == 0) {
			fs = FAULT_DOMAIN_P;
			goto exception_return;
		}
		ptba = d & 0xfffffc00;
		addr = ptba + ((vaddr & 0x000ff000) >> 10);

		q = memory_paddr_to_hostaddr(cpu->mem, addr & 0x0fffffff, 0);
		if (q == NULL) {
			fatal_error_cpu(cpu, SUBSYS_CPU, "arm", "arm memory: no host address for paddr");
		}
		d2 = *(uint32_t *)(q);
#ifdef HOST_LITTLE_ENDIAN
		if (cpu->byte_order == EMUL_BIG_ENDIAN)
#else
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
#endif
			d2 = ((d2 & 0xff) << 24) | ((d2 & 0xff00) << 8) |
			     ((d2 & 0xff0000) >> 8) | ((d2 & 0xff000000) >> 24);

		switch (d2 & 3) {
		case 0:	fs = FAULT_TRANS_P;
			goto exception_return;
		case 1:	/*  16KB page:  */
			ap = (d2 >> 4) & 255;
			switch (vaddr & 0x0000c000) {
			case 0x4000:	ap >>= 2; break;
			case 0x8000:	ap >>= 4; break;
			case 0xc000:	ap >>= 6; break;
			}
			ap &= 3;
			*return_paddr = (d2 & 0xffff0000)|(vaddr & 0x0000ffff);
			break;
		case 3:	if (cpu->cd.arm.cpu_type.flags & ARM_XSCALE) {
				/*  4KB page (Xscale)  */
				subpage = 0;
			} else {
				/*  1KB page  */
				subpage = 1;
				ap = (d2 >> 4) & 3;
				*return_paddr = (d2 & 0xfffffc00) |
				    (vaddr & 0x000003ff);
				break;
			}
			/*  NOTE: Fall-through for XScale!  */
			// fall through
		case 2:	/*  4KB page:  */
			ap3 = (d2 >> 10) & 3;
			ap2 = (d2 >>  8) & 3;
			ap1 = (d2 >>  6) & 3;
			ap0 = (d2 >>  4) & 3;
			switch (vaddr & 0x00000c00) {
			case 0x000: ap = ap0; break;
			case 0x400: ap = ap1; break;
			case 0x800: ap = ap2; break;
			default:    ap = ap3;
			}
			/*  NOTE: Ugly hack for XScale:  */
			if ((d2 & 3) == 3) {
				/*  Treated as 4KB page:  */
				ap = ap0;
			} else {
				if (ap0 != ap1 || ap0 != ap2 || ap0 != ap3)
					subpage = 1;
			}
			*return_paddr = (d2 & 0xfffff000)|(vaddr & 0x00000fff);
			break;
		}
		access = arm_check_access(cpu, ap, dav, user);
		if (access > writeflag) {
			if (subpage && for_dyntrans)
				*return_paddr = ARM_SUBPAGE_CODE |
				    (vaddr & 0x00000fff);
			return access | (subpage? MEMORY_NOT_FULL_PAGE : 0);
		}
		fs = FAULT_PERM_P;
		goto exception_return;

	case 2:	/*  Section descriptor:  */
		if (dav == 0) {
			fs = FAULT_DOMAIN_S;
			goto exception_return;
		}
		*return_paddr = (d & 0xfff00000) | (vaddr & 0x000fffff);
		ap = (d >> 10) & 3;
		access = arm_check_access(cpu, ap, dav, user);
		if (access > writeflag)
			return access;
		fs = FAULT_PERM_S;
		goto exception_return;

	default:debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: descriptor for vaddr 0x%08x: 0x%08x ("
		    "unimplemented type %i)", vaddr, d, d&3);
	}

exception_return:
	if (no_exceptions)
		return 0;

	/*
	 *  This is normal (e.g. demand paging), so it isn't an error, or worth
	 *  a warning.
	 */
	debugmsg_cpu(cpu, SUBSYS_CPU, "arm", VERBOSITY_DEBUG,
	    "memory fault: vaddr=0x%08x domain=%i dav=%i ap=%i access=%i "
	    "user=%i write=%i instr=%i d=0x%08x d2=0x%08x pc=0x%08x",
	    (int)vaddr, domain, dav, ap, access, user, writeflag,
	    instr? 1 : 0, d, d2, (int)cpu->pc);

	/*
	 *  If the prefetch abort handler itself can't be executed, then the CPU
	 *  would get prefetch aborts forever. (The handler of a data abort not
	 *  being mapped ends here, too.)
	 */
	if (instr && !user && vaddr == ARM_EXCEPTION_PREF_ABT * 4 +
	    ((cpu->cd.arm.control & ARM_CONTROL_V)? 0xffff0000 : 0)) {
		if (cpu->running)
			fatal_error_cpu(cpu, SUBSYS_CPU, "arm", "the prefetch "
			    "abort handler at 0x%08x isn't mapped, or not "
			    "accessible: d=0x%08x d2=0x%08x, last fault address"
			    " 0x%08x", vaddr, d, d2, cpu->cd.arm.far_reg);
		return 0;
	}

	if (instr)
		arm_exception(cpu, ARM_EXCEPTION_PREF_ABT);
	else {
		cpu->cd.arm.far_reg = vaddr;
		cpu->cd.arm.fsr = (domain << 4) | fs;
		arm_exception(cpu, ARM_EXCEPTION_DATA_ABT);
	}

	return 0;
}


/*
 *  arm_fetch_instr():
 *
 *  Read (a part of) an instruction, also from a 1 KB subpage; see
 *  arm_translate_v2p_mmu(). The return value is the same as for memory_rw().
 */
int arm_fetch_instr(struct cpu *cpu, uint32_t vaddr, unsigned char *data,
	size_t len)
{
	int ok;

	cpu->cd.arm.fetching_instr = true;
	ok = cpu->memory_rw(cpu, cpu->mem, vaddr, data, len, MEM_READ,
	    CACHE_INSTRUCTION);

	/*  (Without the MMU, it is still set.)  */
	cpu->cd.arm.fetching_instr = false;
	return ok;
}


/*
 *  arm_alignment_fault():
 *
 *  Causes a data abort for an address which isn't aligned.
 */
void arm_alignment_fault(struct cpu *cpu, uint32_t vaddr)
{
	debugmsg_cpu(cpu, SUBSYS_CPU, "arm", VERBOSITY_DEBUG,
	    "alignment fault: vaddr=0x%08x pc=0x%08x", (int) vaddr,
	    (int) cpu->pc);

	cpu->cd.arm.far_reg = vaddr;
	cpu->cd.arm.fsr = FAULT_ALIGN_0;
	arm_exception(cpu, ARM_EXCEPTION_DATA_ABT);
}


/*
 *  arm_architecture():
 *
 *  Returns the version of the CPU's architecture, from 3 to 7.
 */
int arm_architecture(struct cpu *cpu)
{
	uint32_t id = cpu->cd.arm.cpu_type.cpu_id;
	int arch = (id >> 16) & 15;

	/*
	 *  ARM7 and older CPUs have something else in the bits of the
	 *  architecture code: for ARM7, bit 23 is set for ARMv4T. Later CPUs than
	 *  ARMv6 have code 15. (ARM DDI 0100I, B3.3.1.)
	 */
	if (arch == 15)
		return 7;
	if ((arch & 8) == 0 && (id & 0xf000) == 0)
		return 3;
	if ((arch & 8) == 0 && (id & 0xf000) == 0x7000)
		return id & 0x00800000 ? 4 : 3;

	return arch <= 2 ? 4 : (arch <= 6 ? 5 : 6);
}


/*
 *  arm_unaligned_ok():
 *
 *  Returns true if the CPU can access unaligned halfwords and words: always in
 *  ARMv7, and with the U bit in the control register in ARMv6.
 */
static bool arm_unaligned_ok(struct cpu *cpu)
{
	int arch = arm_architecture(cpu);

	return arch >= 7 ||
	    (arch == 6 && cpu->cd.arm.control & ARM_CONTROL_U);
}


/*
 *  arm_multiple_aligned():
 *
 *  Called before a load or store of multiple registers, where vaddr is the lowest
 *  address. Returns false if that isn't aligned, and caused an alignment fault.
 *
 *  Unlike for a single word, there is no unaligned access: a CPU which could do
 *  that causes an alignment fault even without the A bit. Otherwise, the lowest
 *  bits of the address are ignored. (ARM DDI 0100I, table A2-10; ARM DDI
 *  0406C.d, table A3-1.)
 *
 *  XXX guess: the fault address is the lowest one also before ARMv6, and if the
 *  registers are stored downwards.
 */
bool arm_multiple_aligned(struct cpu *cpu, uint32_t vaddr)
{
	if ((vaddr & 3) == 0 || (!(cpu->cd.arm.control & ARM_CONTROL_ALIGN) &&
	    !arm_unaligned_ok(cpu)))
		return true;

	arm_alignment_fault(cpu, vaddr);
	return false;
}


/*
 *  arm_unaligned_rw():
 *
 *  Load or store a halfword, word, or doubleword at an address which isn't
 *  aligned to its size. (With swap, it is one of the accesses of swp.)
 *
 *  Before ARMv6, and later if the U bit in the control register is clear, the
 *  lowest bits of the address are ignored, and a loaded word is rotated. With
 *  the U bit set (always, in ARMv7), the bytes at the address are accessed. In
 *  both cases, the A bit causes alignment faults instead. (ARM DDI 0100I, A2.8
 *  and table A2-10; ARM DDI 0406C.d, A3.2.1.)
 *
 *  The return value is the same as for memory_rw().
 */
int arm_unaligned_rw(struct cpu *cpu, uint32_t vaddr, unsigned char *data,
	int len, int writeflag, int misc_flags, bool swap)
{
	unsigned char tmp[4];
	int i, n;
	bool unaligned_ok = arm_unaligned_ok(cpu);
	bool word_aligned = (vaddr & 3) == 0;

	/*  ldrd and strd need only word-alignment with the U bit.  */
	if ((cpu->cd.arm.control & ARM_CONTROL_ALIGN &&
	    !(unaligned_ok && len == 8 && word_aligned)) ||
	    (unaligned_ok && (swap || (len == 8 && !word_aligned)))) {
		arm_alignment_fault(cpu, vaddr);
		return MEMORY_ACCESS_FAILED;
	}

	if (unaligned_ok) {
		/*  The parts may be on two pages, or 1 KB subpages:  */
		if (writeflag == MEM_READ)
			memset(data, 0, len);
		n = 0x400 - (vaddr & 0x3ff);
		if (n >= len)
			return cpu->memory_rw(cpu, cpu->mem, vaddr, data, len,
			    writeflag, misc_flags);
		return cpu->memory_rw(cpu, cpu->mem, vaddr, data, n, writeflag,
		    misc_flags) && cpu->memory_rw(cpu, cpu->mem,
		    (uint32_t) (vaddr + n), data + n, len - n, writeflag,
		    misc_flags);
	}

	/*  Halfwords and doublewords are UNPREDICTABLE, but the memory system
	    sees an aligned address (A2.8).  */
	if (!cpu->memory_rw(cpu, cpu->mem, vaddr & ~(len - 1), data, len,
	    writeflag, misc_flags))
		return MEMORY_ACCESS_FAILED;

	/*  Rotate the value right by 8 * the lowest bits of the address:  */
	if (writeflag == MEM_READ && len == 4) {
		n = vaddr & 3;
		if (cpu->byte_order == EMUL_BIG_ENDIAN)
			n = 4 - n;
		memcpy(tmp, data, 4);
		for (i = 0; i < 4; i++)
			data[i] = tmp[(i + n) & 3];
	}

	return MEMORY_ACCESS_OK;
}
