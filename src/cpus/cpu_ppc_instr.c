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
 *  POWER/PowerPC instructions.
 *
 *  Individual functions should keep track of cpu->n_translated_instrs.
 *  (If no instruction was executed, then it should be decreased. If, say, 4
 *  instructions were combined into one function and executed, then it should
 *  be increased by 3.)
 */



/*  vxor v19,v19,v19, which is the only one that is implemented:  */
#define	VXOR_V19		0x12739cc4


#define DOT0(n) X(n ## _dot) { instr(n)(cpu,ic); \
	update_cr0(cpu, reg(ic->arg[0])); }
#define DOT1(n) X(n ## _dot) { instr(n)(cpu,ic); \
	update_cr0(cpu, reg(ic->arg[1])); }
#define DOT2(n) X(n ## _dot) { instr(n)(cpu,ic); \
	update_cr0(cpu, reg(ic->arg[2])); }

/*
 *  Floating-point instructions with Rc = 1 copy FX, FEX, VX, and OX to CR1. This
 *  also happens if there is an enabled exception, but not if the FPU is
 *  unavailable. (PowerPC Programming Environments Manual, 2.1.3.2 and 3.3.6.)
 */
#define FPDOT(n) X(n ## _dot) { \
	int available = (cpu->cd.ppc.msr & PPC_MSR_FP) != 0; \
	instr(n)(cpu,ic); \
	if (available) \
		instr(set_cr_field)(cpu, 24, cpu->cd.ppc.fpscr >> 28); }

#ifndef CHECK_FOR_FPU_EXCEPTION
#define CHECK_FOR_FPU_EXCEPTION { if (!(cpu->cd.ppc.msr & PPC_MSR_FP)) { \
		/*  Synchronize the PC, and cause an FPU exception:  */  \
		uint64_t low_pc = ((size_t)ic -				 \
		    (size_t)cpu->cd.ppc.cur_ic_page)			 \
		    / sizeof(struct ppc_instr_call);			 \
		cpu->pc = (cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1) <<	 \
		    PPC_INSTR_ALIGNMENT_SHIFT)) + (low_pc <<		 \
		    PPC_INSTR_ALIGNMENT_SHIFT);				 \
		ppc_exception(cpu, PPC_EXCEPTION_FPU);			 \
		return; } }
#endif



/*
 *  Effective addresses. A 64-bit CPU in 32-bit mode uses only the low 32 bits to
 *  access memory and to fetch instructions, and clears the high half of what
 *  branches place in LR. The high half is kept in rA by load and store with
 *  update. (PowerPC Programming Environments Manual, 64-bit edition, 4.1.4.2.)
 */
#undef	EA
#ifdef MODE32
#define	EA(x)	((uint32_t)(x))
#else
#define	EA(x)	(cpu->cd.ppc.msr & PPC_MSR_SF? (uint64_t)(x) : (uint32_t)(x))
#endif


/*
 *  nop:  Do nothing.
 */
X(nop)
{
}


/*
 *  invalid:  To catch bugs.
 */
X(invalid)
{
	fatal_error(SUBSYS_CPU, "cpu", "PPC: invalid(): INTERNAL ERROR\n");
}


/*  Synchronizes the PC, so that it is the address of this instruction:  */
static void instr(sync_pc)(struct cpu *cpu, struct ppc_instr_call *ic)
{
	uint64_t low_pc = ((size_t)ic - (size_t)cpu->cd.ppc.cur_ic_page)
	    / sizeof(struct ppc_instr_call);

	cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
}


/*
 *  Program exception. cause is the SRR1 bit which tells the handler why.
 *
 *  SRR0 is the address of the instruction itself. (PowerPC Programming
 *  Environments Manual, 6.4.7 in the 32-bit and 6.4.9 in the 64-bit edition.)
 *
 *  The 405 has the cause in ESR instead. ESR[MCI] isn't changed, and the other
 *  bits are cleared. (PPC405 Core User's Manual, 5.5.5 and tables 5-12 and 5-13.)
 */
static void instr(program_exception)(struct cpu *cpu,
	struct ppc_instr_call *ic, uint32_t cause)
{
	instr(sync_pc)(cpu, ic);
	ppc_exception(cpu, PPC_EXCEPTION_PRG);

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		cpu->cd.ppc.spr[SPR_ESR] &= ESR_MCI;
		cpu->cd.ppc.spr[SPR_ESR] |= cause == PPC_SRR1_PRG_TRAP ?
		    ESR_PTR : cause == PPC_SRR1_PRG_PRIV ? ESR_PPR : ESR_PIL;
	} else
		cpu->cd.ppc.spr[SPR_SRR1] |= cause;
}


/*
 *  AltiVec instructions cause an exception if MSR[VEC] is 0. (PowerPC
 *  Microprocessor Family: AltiVec Technology Programming Environments Manual,
 *  5.4.)
 */
#undef	CHECK_FOR_VEC_EXCEPTION
#define	CHECK_FOR_VEC_EXCEPTION						\
	do {								\
		if (!(cpu->cd.ppc.msr & PPC_MSR_VEC)) {			\
			instr(sync_pc)(cpu, ic);			\
			ppc_exception(cpu, PPC_EXCEPTION_VEC);		\
			return;						\
		}							\
	} while (0)


/*
 *  Supervisor instructions cause an exception in user mode. (PowerPC Programming
 *  Environments Manual, 6.4.7 in the 32-bit and 6.4.9 in the 64-bit edition.)
 *  This is checked when they are executed, since a translation can be used in both
 *  modes.
 */
#undef	CHECK_PRIVILEGE
#define	CHECK_PRIVILEGE							\
	do {								\
		if (cpu->cd.ppc.msr & PPC_MSR_PR) {			\
			instr(program_exception)(cpu, ic,		\
			    PPC_SRR1_PRG_PRIV);				\
			return;						\
		}							\
	} while (0)


/*  At the end of a floating-point instruction: e tells whether it should cause a
    Program exception.  */
#undef	FP_EXCEPTION_IF
#define	FP_EXCEPTION_IF(e)						\
	do {								\
		if (e)							\
			instr(program_exception)(cpu, ic, PPC_SRR1_PRG_FP); \
	} while (0)


/*
 *  illegal:  An instruction which the emulated CPU doesn't have.
 *
 *  arg[0] = copy of the instruction word
 */
X(illegal)
{
	instr(program_exception)(cpu, ic, PPC_SRR1_PRG_ILLEGAL);
	debugmsg_cpu(cpu, SUBSYS_CPU, "", VERBOSITY_ERROR,
	    "illegal instruction 0x%08x at 0x%" PRIx64, (int) ic->arg[0],
	    cpu->cd.ppc.spr[SPR_SRR0]);
}


/*
 *  tw, twi:  Trap Word [Immediate]
 *  td, tdi:  Trap Doubleword [Immediate]  (64-bit CPUs only)
 *
 *  arg[0] = pointer to ra
 *  arg[1] = pointer to rb, or int32_t immediate
 *  arg[2] = the TO field: the conditions which cause a trap
 */
static void instr(trap_if)(struct cpu *cpu, struct ppc_instr_call *ic,
	int64_t a, int64_t b)
{
	int to = ic->arg[2];

	/*  (Words are sign-extended, which doesn't change their unsigned
	    order.)  */
	if ((to & 0x10 && a < b) || (to & 0x08 && a > b) ||
	    (to & 0x04 && a == b) ||
	    (to & 0x02 && (uint64_t)a < (uint64_t)b) ||
	    (to & 0x01 && (uint64_t)a > (uint64_t)b)) {
		/*  405: The debug event replaces the exception. (PPC405 Core
		    User's Manual, 8.5.10.)  */
		if (ppc405_debug_events(cpu) & DBCR0_TDE) {
			instr(sync_pc)(cpu, ic);
			ppc405_debug_interrupt(cpu, DBSR_TIE);
			return;
		}
		instr(program_exception)(cpu, ic, PPC_SRR1_PRG_TRAP);
	}
}
X(tw)
{
	instr(trap_if)(cpu, ic, (int32_t)reg(ic->arg[0]),
	    (int32_t)reg(ic->arg[1]));
}
X(twi)
{
	instr(trap_if)(cpu, ic, (int32_t)reg(ic->arg[0]),
	    (int32_t)ic->arg[1]);
}
#ifndef MODE32
X(td)
{
	instr(trap_if)(cpu, ic, reg(ic->arg[0]), reg(ic->arg[1]));
}
X(tdi)
{
	instr(trap_if)(cpu, ic, reg(ic->arg[0]), (int32_t)ic->arg[1]);
}
#endif


/*
 *  addi:  Add immediate.
 *
 *  arg[0] = pointer to source uint64_t
 *  arg[1] = immediate value (int32_t or larger)
 *  arg[2] = pointer to destination uint64_t
 */
X(addi)
{
	reg(ic->arg[2]) = reg(ic->arg[0]) + (int32_t)ic->arg[1];
}
/*
 *  addi_symmetric:  PReP BE<->LE transition palindrome (0x38010138,
 *  "addi r0, r1, 0x0138"). Commits the latched MPC105 byte-lane swap mode
 *  written to port 0x92 bit 1, swaps RAM doublewords into the new view,
 *  and invalidates translation caches.
 */
X(addi_symmetric)
{
	if (cpu->cd.ppc.bytelane_swap != cpu->cd.ppc.bytelane_swap_latch) {
		instr(sync_pc)(cpu, ic);
		cpu->cd.ppc.bytelane_swap = cpu->cd.ppc.bytelane_swap_latch;
		ppc_prep_swap_ram_doublewords(cpu);
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		reg(ic->arg[2]) = reg(ic->arg[0]) + (int32_t)ic->arg[1];
		cpu->pc += 4;
		quick_pc_to_pointers(cpu);
		return;
	}
	reg(ic->arg[2]) = reg(ic->arg[0]) + (int32_t)ic->arg[1];
}
X(li)
{
	reg(ic->arg[2]) = (int32_t)ic->arg[1];
}
X(li_0)
{
	reg(ic->arg[2]) = 0;
}


/*
 *  andi_dot:  AND immediate, update CR.
 *
 *  arg[0] = pointer to source uint64_t
 *  arg[1] = immediate value (uint32_t)
 *  arg[2] = pointer to destination uint64_t
 */
X(andi_dot)
{
	MODE_uint_t tmp = reg(ic->arg[0]) & (uint32_t)ic->arg[1];
	reg(ic->arg[2]) = tmp;
	update_cr0(cpu, tmp);
}


/*
 *  Add two values and a carry bit, and set XER[CA] to the carry out.
 *
 *  All the instructions that set the carry, except shifts, are such a sum: to
 *  subtract is to add the complement, plus 1. A 64-bit CPU in 32-bit mode has a
 *  64-bit result too, but the carry is that out of the low 32 bits. (PowerPC
 *  Programming Environments Manual, 64-bit edition, 4.2.1.1.)
 *
 *  arg[2] = pointer to destination register
 */
static void instr(add_carrying)(struct cpu *cpu, struct ppc_instr_call *ic,
	MODE_uint_t a, MODE_uint_t b, int carry_in)
{
	MODE_uint_t sum = a + b + carry_in;

	reg(ic->arg[2]) = sum;

#ifndef MODE32
	if (!(cpu->cd.ppc.msr & PPC_MSR_SF)) {
		a = (uint32_t)a;
		sum = (uint32_t)sum;
	}
#endif
	cpu->cd.ppc.spr[SPR_XER] &= ~PPC_XER_CA;
	if (sum < a || (carry_in && sum == a))
		cpu->cd.ppc.spr[SPR_XER] |= PPC_XER_CA;
}

#define	PPC_CARRY_IN ((cpu->cd.ppc.spr[SPR_XER] & PPC_XER_CA) != 0)


/*
 *  addic:  Add immediate, Carry.
 *  subfic:  Subtract from immediate, Carry.
 *
 *  arg[0] = pointer to source register
 *  arg[1] = immediate value (int32_t or larger)
 *  arg[2] = pointer to destination register
 */
X(addic)
{
	instr(add_carrying)(cpu, ic, reg(ic->arg[0]), (int32_t)ic->arg[1], 0);
}
DOT2(addic)
X(subfic)
{
	instr(add_carrying)(cpu, ic, ~reg(ic->arg[0]), (int32_t)ic->arg[1], 1);
}


/*
 *  bclr:  Branch Conditional to Link Register
 *
 *  arg[0] = bo
 *  arg[1] = 31 - bi
 *  arg[2] = bh
 */
X(bclr)
{
	unsigned int bo = ic->arg[0], bi31m = ic->arg[1];
	int ctr_ok, cond_ok;
	uint64_t old_pc = cpu->pc;
	MODE_uint_t tmp, addr = cpu->cd.ppc.spr[SPR_LR];
	if (!(bo & 4))
		cpu->cd.ppc.spr[SPR_CTR] --;
	ctr_ok = (bo >> 2) & 1;
	tmp = EA(cpu->cd.ppc.spr[SPR_CTR]);
	ctr_ok |= ( (tmp == 0) == ((bo >> 1) & 1) );
	cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) == ((cpu->cd.ppc.cr >> bi31m) & 1) );
	if (ctr_ok && cond_ok) {
		uint64_t mask_within_page =
		    ((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT)
		    | ((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		cpu->pc = EA(addr) & ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		/*  TODO: trace in separate (duplicate) function?  */
		if (cpu->machine->show_trace_tree)
			cpu_functioncall_trace_return(cpu);
		if ((old_pc  & ~mask_within_page) ==
		    (cpu->pc & ~mask_within_page)) {
			cpu->cd.ppc.next_ic =
			    cpu->cd.ppc.cur_ic_page +
			    ((cpu->pc & mask_within_page) >>
			    PPC_INSTR_ALIGNMENT_SHIFT);
		} else {
			/*  Find the new physical page and update pointers:  */
			quick_pc_to_pointers(cpu);
		}
	}
}
X(bclr_20)
{
	cpu->pc = EA(cpu->cd.ppc.spr[SPR_LR]) &
	    ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
	quick_pc_to_pointers(cpu);
}
X(bclr_l)
{
	uint64_t low_pc, old_pc = cpu->pc;
	unsigned int bo = ic->arg[0], bi31m = ic->arg[1]  /* ,bh = ic->arg[2]*/;
	int ctr_ok, cond_ok;
	MODE_uint_t tmp, addr = cpu->cd.ppc.spr[SPR_LR];
	if (!(bo & 4))
		cpu->cd.ppc.spr[SPR_CTR] --;
	ctr_ok = (bo >> 2) & 1;
	tmp = EA(cpu->cd.ppc.spr[SPR_CTR]);
	ctr_ok |= ( (tmp == 0) == ((bo >> 1) & 1) );
	cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) == ((cpu->cd.ppc.cr >> bi31m) & 1) );

	/*  Calculate return PC:  */
	low_pc = ((size_t)ic - (size_t)
	    cpu->cd.ppc.cur_ic_page) / sizeof(struct ppc_instr_call) + 1;
	cpu->cd.ppc.spr[SPR_LR] = cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] = EA(cpu->cd.ppc.spr[SPR_LR]);

	if (ctr_ok && cond_ok) {
		uint64_t mask_within_page =
		    ((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT)
		    | ((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		cpu->pc = EA(addr) & ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		/*  TODO: trace in separate (duplicate) function?  */
		if (cpu->machine->show_trace_tree)
			cpu_functioncall_trace_return(cpu);
		if (cpu->machine->show_trace_tree)
			cpu_functioncall_trace(cpu, cpu->pc);
		if ((old_pc  & ~mask_within_page) ==
		    (cpu->pc & ~mask_within_page)) {
			cpu->cd.ppc.next_ic =
			    cpu->cd.ppc.cur_ic_page +
			    ((cpu->pc & mask_within_page) >>
			    PPC_INSTR_ALIGNMENT_SHIFT);
		} else {
			/*  Find the new physical page and update pointers:  */
			quick_pc_to_pointers(cpu);
		}
	}
}


/*
 *  bcctr:  Branch Conditional to Count register
 *
 *  arg[0] = bo
 *  arg[1] = 31 - bi
 *  arg[2] = bh
 */
X(bcctr)
{
	unsigned int bo = ic->arg[0], bi31m = ic->arg[1];
	uint64_t old_pc = cpu->pc;
	MODE_uint_t addr = cpu->cd.ppc.spr[SPR_CTR];
	int cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) == ((cpu->cd.ppc.cr >> bi31m) & 1) );
	if (cond_ok) {
		uint64_t mask_within_page =
		    ((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT)
		    | ((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		cpu->pc = EA(addr) & ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		/*  TODO: trace in separate (duplicate) function?  */
		if (cpu->machine->show_trace_tree)
			cpu_functioncall_trace_return(cpu);
		if ((old_pc  & ~mask_within_page) ==
		    (cpu->pc & ~mask_within_page)) {
			cpu->cd.ppc.next_ic =
			    cpu->cd.ppc.cur_ic_page +
			    ((cpu->pc & mask_within_page) >>
			    PPC_INSTR_ALIGNMENT_SHIFT);
		} else {
			/*  Find the new physical page and update pointers:  */
			quick_pc_to_pointers(cpu);
		}
	}
}
X(bcctr_l)
{
	uint64_t low_pc, old_pc = cpu->pc;
	unsigned int bo = ic->arg[0], bi31m = ic->arg[1]  /*,bh = ic->arg[2] */;
	MODE_uint_t addr = cpu->cd.ppc.spr[SPR_CTR];
	int cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) == ((cpu->cd.ppc.cr >> bi31m) & 1) );

	/*  Calculate return PC:  */
	low_pc = ((size_t)ic - (size_t)
	    cpu->cd.ppc.cur_ic_page) / sizeof(struct ppc_instr_call) + 1;
	cpu->cd.ppc.spr[SPR_LR] = cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] = EA(cpu->cd.ppc.spr[SPR_LR]);

	if (cond_ok) {
		uint64_t mask_within_page =
		    ((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT)
		    | ((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		cpu->pc = EA(addr) & ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
		/*  TODO: trace in separate (duplicate) function?  */
		if (cpu->machine->show_trace_tree)
			cpu_functioncall_trace(cpu, cpu->pc);
		if ((old_pc  & ~mask_within_page) ==
		    (cpu->pc & ~mask_within_page)) {
			cpu->cd.ppc.next_ic =
			    cpu->cd.ppc.cur_ic_page +
			    ((cpu->pc & mask_within_page) >>
			    PPC_INSTR_ALIGNMENT_SHIFT);
		} else {
			/*  Find the new physical page and update pointers:  */
			quick_pc_to_pointers(cpu);
		}
	}
}


/*
 *  b:  Branch (to a different translated page)
 *
 *  arg[0] = relative offset (as an int32_t) from start of page
 */
X(b)
{
	cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->pc = EA(cpu->pc + (int32_t)ic->arg[0]);

	/*  Find the new physical page and update the translation pointers:  */
	quick_pc_to_pointers(cpu);
}
X(ba)
{
	cpu->pc = EA((int32_t)ic->arg[0]);
	quick_pc_to_pointers(cpu);
}


/*
 *  bc:  Branch Conditional (to a different translated page)
 *
 *  arg[0] = relative offset (as an int32_t) from start of page
 *  arg[1] = bo
 *  arg[2] = 31-bi
 */
X(bc)
{
	MODE_uint_t tmp;
	unsigned int ctr_ok, cond_ok, bi31m = ic->arg[2], bo = ic->arg[1];
	if (!(bo & 4))
		cpu->cd.ppc.spr[SPR_CTR] --;
	ctr_ok = (bo >> 2) & 1;
	tmp = EA(cpu->cd.ppc.spr[SPR_CTR]);
	ctr_ok |= ( (tmp == 0) == ((bo >> 1) & 1) );
	cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) ==
	    ((cpu->cd.ppc.cr >> (bi31m)) & 1)  );
	if (ctr_ok && cond_ok)
		instr(b)(cpu,ic);
}
X(bcl)
{
	MODE_uint_t tmp;
	unsigned int ctr_ok, cond_ok, bi31m = ic->arg[2], bo = ic->arg[1];
	int low_pc;

	/*  Calculate LR:  */
	low_pc = ((size_t)ic - (size_t)
	    cpu->cd.ppc.cur_ic_page) / sizeof(struct ppc_instr_call) + 1;
	cpu->cd.ppc.spr[SPR_LR] = cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] = EA(cpu->cd.ppc.spr[SPR_LR]);

	if (!(bo & 4))
		cpu->cd.ppc.spr[SPR_CTR] --;
	ctr_ok = (bo >> 2) & 1;
	tmp = EA(cpu->cd.ppc.spr[SPR_CTR]);
	ctr_ok |= ( (tmp == 0) == ((bo >> 1) & 1) );
	cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) ==
	    ((cpu->cd.ppc.cr >> bi31m) & 1)  );
	if (ctr_ok && cond_ok)
		instr(b)(cpu,ic);
}


/*
 *  bca, bcla:  Branch Conditional Absolute
 *
 *  arg[0] = the address (as an int32_t)
 *  arg[1] = bo
 *  arg[2] = 31-bi
 */
static int instr(branch_condition)(struct cpu *cpu, int bo, int bi31m)
{
	int ctr_ok = (bo >> 2) & 1, cond_ok = (bo >> 4) & 1;

	if (!ctr_ok) {
		cpu->cd.ppc.spr[SPR_CTR] --;
		ctr_ok = (EA(cpu->cd.ppc.spr[SPR_CTR]) == 0) ==
		    ((bo >> 1) & 1);
	}
	cond_ok |= ((bo >> 3) & 1) == ((cpu->cd.ppc.cr >> bi31m) & 1);
	return ctr_ok && cond_ok;
}
X(bca)
{
	if (instr(branch_condition)(cpu, ic->arg[1], ic->arg[2]))
		instr(ba)(cpu, ic);
}
X(bcla)
{
	instr(sync_pc)(cpu, ic);
	cpu->cd.ppc.spr[SPR_LR] = EA(cpu->pc + 4);

	if (instr(branch_condition)(cpu, ic->arg[1], ic->arg[2]))
		instr(ba)(cpu, ic);
}


/*
 *  bcctr[l], where BO tells that CTR should be decremented. This is an invalid
 *  form. The 601 and the 405 test the new value of CTR. The 601 uses the old value
 *  as the address, and the 405 the new one. (PowerPC 601 User's Manual, 3.6.5 and
 *  page 10-23; PPC405 Core User's Manual, page 9-26.)
 *
 *  XXX guess: the others are like the 601.
 *
 *  arg[0] = bo
 *  arg[1] = 31 - bi
 *  arg[2] = lk bit
 */
X(bcctr_decrement)
{
	uint64_t target = cpu->cd.ppc.spr[SPR_CTR];
	int taken = instr(branch_condition)(cpu, ic->arg[0], ic->arg[1]);

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
		target = cpu->cd.ppc.spr[SPR_CTR];

	instr(sync_pc)(cpu, ic);
	if (ic->arg[2])
		cpu->cd.ppc.spr[SPR_LR] = EA(cpu->pc + 4);
	if (taken) {
		cpu->pc = EA(target) & ~(uint64_t)3;
		quick_pc_to_pointers(cpu);
	}
}


/*
 *  b_samepage:  Branch (to within the same translated page)
 *
 *  arg[0] = pointer to new ppc_instr_call
 */
X(b_samepage)
{
	cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];
}


/*
 *  bc_samepage:  Branch Conditional (to within the same page)
 *
 *  arg[0] = new ic ptr
 *  arg[1] = bo
 *  arg[2] = 31-bi
 */
X(bc_samepage)
{
	MODE_uint_t tmp;
	unsigned int ctr_ok, cond_ok, bi31m = ic->arg[2], bo = ic->arg[1];
	if (!(bo & 4))
		cpu->cd.ppc.spr[SPR_CTR] --;
	ctr_ok = (bo >> 2) & 1;
	tmp = EA(cpu->cd.ppc.spr[SPR_CTR]);
	ctr_ok |= ( (tmp == 0) == ((bo >> 1) & 1) );
	cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) ==
	    ((cpu->cd.ppc.cr >> bi31m) & 1)  );
	if (ctr_ok && cond_ok)
		cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];
}
X(bc_samepage_simple0)
{
	int bi31m = ic->arg[2];
	if (!((cpu->cd.ppc.cr >> bi31m) & 1))
		cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];
}
X(bc_samepage_simple1)
{
	int bi31m = ic->arg[2];
	if ((cpu->cd.ppc.cr >> bi31m) & 1)
		cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];
}
X(bcl_samepage)
{
	MODE_uint_t tmp;
	unsigned int ctr_ok, cond_ok, bi31m = ic->arg[2], bo = ic->arg[1];
	int low_pc;

	/*  Calculate LR:  */
	low_pc = ((size_t)ic - (size_t)
	    cpu->cd.ppc.cur_ic_page) / sizeof(struct ppc_instr_call) + 1;
	cpu->cd.ppc.spr[SPR_LR] = cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] = EA(cpu->cd.ppc.spr[SPR_LR]);

	if (!(bo & 4))
		cpu->cd.ppc.spr[SPR_CTR] --;
	ctr_ok = (bo >> 2) & 1;
	tmp = EA(cpu->cd.ppc.spr[SPR_CTR]);
	ctr_ok |= ( (tmp == 0) == ((bo >> 1) & 1) );
	cond_ok = (bo >> 4) & 1;
	cond_ok |= ( ((bo >> 3) & 1) ==
	    ((cpu->cd.ppc.cr >> bi31m) & 1)  );
	if (ctr_ok && cond_ok)
		cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];
}


/*
 *  bl:  Branch and Link (to a different translated page)
 *
 *  arg[0] = relative offset (as an int32_t) from start of page
 *  arg[1] = lr offset (relative to start of current page)
 */
X(bl)
{
	/*  Calculate LR and new PC:  */
	cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.ppc.spr[SPR_LR] = EA(cpu->pc + ic->arg[1]);
	cpu->pc = EA(cpu->pc + (int32_t)ic->arg[0]);

	/*  Find the new physical page and update the translation pointers:  */
	quick_pc_to_pointers(cpu);
}
X(bla)
{
	/*  Calculate LR:  */
	cpu->cd.ppc.spr[SPR_LR] = EA((cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT)) + ic->arg[1]);

	cpu->pc = EA((int32_t)ic->arg[0]);
	quick_pc_to_pointers(cpu);
}


/*
 *  bl_trace:  Branch and Link (to a different translated page)  (with trace)
 *
 *  arg[0] = relative offset (as an int32_t) from start of page
 *  arg[1] = lr offset (relative to start of current page)
 */
X(bl_trace)
{
	/*  Calculate LR:  */
	cpu->cd.ppc.spr[SPR_LR] = EA((cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT)) + ic->arg[1]);

	/*  Calculate new PC from start of page + arg[0]  */
	cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->pc = EA(cpu->pc + (int32_t)ic->arg[0]);

	cpu_functioncall_trace(cpu, cpu->pc);

	/*  Find the new physical page and update the translation pointers:  */
	quick_pc_to_pointers(cpu);
}
X(bla_trace)
{
	/*  Calculate LR:  */
	cpu->cd.ppc.spr[SPR_LR] = EA((cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT)) + ic->arg[1]);

	cpu->pc = EA((int32_t)ic->arg[0]);
	cpu_functioncall_trace(cpu, cpu->pc);
	quick_pc_to_pointers(cpu);
}


/*
 *  bl_samepage:  Branch and Link (to within the same translated page)
 *
 *  arg[0] = pointer to new ppc_instr_call
 *  arg[1] = lr offset (relative to start of current page)
 */
X(bl_samepage)
{
	/*  Calculate LR:  */
	cpu->cd.ppc.spr[SPR_LR] = EA((cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT)) + ic->arg[1]);

	cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];
}


/*
 *  bl_samepage_trace:  Branch and Link (to within the same translated page)
 *
 *  arg[0] = pointer to new ppc_instr_call
 *  arg[1] = lr offset (relative to start of current page)
 */
X(bl_samepage_trace)
{
	uint32_t low_pc;

	/*  Calculate LR:  */
	cpu->cd.ppc.spr[SPR_LR] = EA((cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT)) + ic->arg[1]);

	cpu->cd.ppc.next_ic = (struct ppc_instr_call *) ic->arg[0];

	/*  Calculate new PC (for the trace)  */
	low_pc = ((size_t)cpu->cd.ppc.next_ic - (size_t)
	    cpu->cd.ppc.cur_ic_page) / sizeof(struct ppc_instr_call);
	cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu_functioncall_trace(cpu, cpu->pc);
}


/*
 *  cntlzw:  Count leading zeroes (32-bit word).
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to ra
 */
X(cntlzw)
{
	uint32_t tmp = reg(ic->arg[0]);
	int i;
	for (i=0; i<32; i++) {
		if (tmp & 0x80000000)
			break;
		tmp <<= 1;
	}
	reg(ic->arg[1]) = i;
}
DOT1(cntlzw)


/*
 *  Helper function: sets the four bits of a condition register field.
 *  bf_shift = 28 - 4*bf.
 */
static void instr(set_cr_field)(struct cpu *cpu, int bf_shift, uint32_t c)
{
	cpu->cd.ppc.cr &= ~((uint32_t)0xf << bf_shift);
	cpu->cd.ppc.cr |= c << bf_shift;
}


/*
 *  cmpd:  Compare Doubleword
 *
 *  arg[0] = ptr to ra
 *  arg[1] = ptr to rb
 *  arg[2] = 28 - 4*bf
 */
X(cmpd)
{
	int64_t tmp = reg(ic->arg[0]), tmp2 = reg(ic->arg[1]);
	int bf_shift = ic->arg[2], c;
	if (tmp < tmp2)
		c = 8;
	else if (tmp > tmp2)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}


/*
 *  cmpld:  Compare Doubleword, unsigned
 *
 *  arg[0] = ptr to ra
 *  arg[1] = ptr to rb
 *  arg[2] = 28 - 4*bf
 */
X(cmpld)
{
	uint64_t tmp = reg(ic->arg[0]), tmp2 = reg(ic->arg[1]);
	int bf_shift = ic->arg[2], c;
	if (tmp < tmp2)
		c = 8;
	else if (tmp > tmp2)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}


/*
 *  cmpdi:  Compare Doubleword immediate
 *
 *  arg[0] = ptr to ra
 *  arg[1] = int32_t imm
 *  arg[2] = 28 - 4*bf
 */
X(cmpdi)
{
	int64_t tmp = reg(ic->arg[0]), imm = (int32_t)ic->arg[1];
	int bf_shift = ic->arg[2], c;
	if (tmp < imm)
		c = 8;
	else if (tmp > imm)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}


/*
 *  cmpldi:  Compare Doubleword immediate, logical
 *
 *  arg[0] = ptr to ra
 *  arg[1] = int32_t imm
 *  arg[2] = 28 - 4*bf
 */
X(cmpldi)
{
	uint64_t tmp = reg(ic->arg[0]), imm = (uint32_t)ic->arg[1];
	int bf_shift = ic->arg[2], c;
	if (tmp < imm)
		c = 8;
	else if (tmp > imm)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}


/*
 *  cmpw:  Compare Word
 *
 *  arg[0] = ptr to ra
 *  arg[1] = ptr to rb
 *  arg[2] = 28 - 4*bf
 */
X(cmpw)
{
	int32_t tmp = reg(ic->arg[0]), tmp2 = reg(ic->arg[1]);
	int bf_shift = ic->arg[2], c;
	if (tmp < tmp2)
		c = 8;
	else if (tmp > tmp2)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}
X(cmpw_cr0)
{
	/*  arg[2] is assumed to be 28  */
	int32_t tmp = reg(ic->arg[0]), tmp2 = reg(ic->arg[1]);
	cpu->cd.ppc.cr &= ~(0xf0000000);
	if (tmp < tmp2)
		cpu->cd.ppc.cr |= 0x80000000;
	else if (tmp > tmp2)
		cpu->cd.ppc.cr |= 0x40000000;
	else
		cpu->cd.ppc.cr |= 0x20000000;
	cpu->cd.ppc.cr |= ((cpu->cd.ppc.spr[SPR_XER] >> 3) & 0x10000000);
}


/*
 *  cmplw:  Compare Word, unsigned
 *
 *  arg[0] = ptr to ra
 *  arg[1] = ptr to rb
 *  arg[2] = 28 - 4*bf
 */
X(cmplw)
{
	uint32_t tmp = reg(ic->arg[0]), tmp2 = reg(ic->arg[1]);
	int bf_shift = ic->arg[2], c;
	if (tmp < tmp2)
		c = 8;
	else if (tmp > tmp2)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}


/*
 *  cmpwi:  Compare Word immediate
 *
 *  arg[0] = ptr to ra
 *  arg[1] = int32_t imm
 *  arg[2] = 28 - 4*bf
 */
X(cmpwi)
{
	int32_t tmp = reg(ic->arg[0]), imm = ic->arg[1];
	int bf_shift = ic->arg[2], c;
	if (tmp < imm)
		c = 8;
	else if (tmp > imm)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}
X(cmpwi_cr0)
{
	/*  arg[2] is assumed to be 28  */
	int32_t tmp = reg(ic->arg[0]), imm = ic->arg[1];
	cpu->cd.ppc.cr &= ~(0xf0000000);
	if (tmp < imm)
		cpu->cd.ppc.cr |= 0x80000000;
	else if (tmp > imm)
		cpu->cd.ppc.cr |= 0x40000000;
	else
		cpu->cd.ppc.cr |= 0x20000000;
	cpu->cd.ppc.cr |= ((cpu->cd.ppc.spr[SPR_XER] >> 3) & 0x10000000);
}


/*
 *  cmplwi:  Compare Word immediate, logical
 *
 *  arg[0] = ptr to ra
 *  arg[1] = int32_t imm
 *  arg[2] = 28 - 4*bf
 */
X(cmplwi)
{
	uint32_t tmp = reg(ic->arg[0]), imm = ic->arg[1];
	int bf_shift = ic->arg[2], c;
	if (tmp < imm)
		c = 8;
	else if (tmp > imm)
		c = 4;
	else
		c = 2;
	/*  SO bit, copied from XER  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);
	instr(set_cr_field)(cpu, bf_shift, c);
}


/*
 *  dcbz:  Data-Cache Block Zero
 *
 *  This causes an Alignment exception if the page is write-through or caching-
 *  inhibited. Nothing is done in a direct-store segment. (PowerPC Programming
 *  Environments Manual, 32-bit edition, 6.4.6 and 7.7.5; PPC405 Core User's Manual,
 *  table 5-10.)
 *
 *  TODO: The 750, and probably others, also do so if the data cache is turned off
 *  in HID0. (MPC750 manual, table 2-53.) No cache is emulated, and programs which
 *  run without firmware may not have turned it on.
 *
 *  arg[0] = ptr to ra (or zero)
 *  arg[1] = ptr to rb
 */
X(dcbz)
{
	MODE_uint_t addr = EA(reg(ic->arg[0]) + reg(ic->arg[1]));
	unsigned char cacheline[128];
	size_t cacheline_size = 1 << cpu->cd.ppc.cpu_type.dlinesize;
	size_t cleared = 0;

	/*  Synchronize the PC first:  */
	cpu->pc = (cpu->pc & ~0xfff) + ic->arg[2];

	if (ppc_direct_store(cpu, addr))
		return;
	if (cpu->cd.ppc.msr & PPC_MSR_DR ||
	    cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		uint64_t paddr;

		if (!cpu->translate_v2p(cpu, addr, &paddr, FLAG_WRITEFLAG))
			return;
		if (cpu->cd.ppc.wimg & (PTE_W | PTE_I)) {
			ppc_alignment_exception(cpu, addr);
			return;
		}
	}

	addr &= ~(cacheline_size - 1);
	memset(cacheline, 0, sizeof(cacheline));

	while (cleared < cacheline_size) {
		int to_clear = cacheline_size < sizeof(cacheline)?
		    cacheline_size : sizeof(cacheline);
#ifdef MODE32
		unsigned char *page = cpu->cd.ppc.host_store[addr >> 12];
		if (page != NULL) {
			memset(page + (addr & 0xfff), 0, to_clear);
		} else
#endif
		if (cpu->memory_rw(cpu, cpu->mem, addr, cacheline,
		    to_clear, MEM_WRITE, CACHE_DATA) != MEMORY_ACCESS_OK) {
			/*  exception  */
			return;
		}

		cleared += to_clear;
		addr += to_clear;
	}
}


/*
 *  icbi:  Instruction Cache Block Invalidate
 *
 *  Treated as a load for address translation (PowerPC Programming Environments
 *  Manual, 32-bit edition, 8.2); invalidates cached dyntrans code translations
 *  for the target physical page so self-modifying and DMA-loaded code are
 *  re-decoded cleanly.
 *
 *  arg[0] = ptr to ra (or zero)
 *  arg[1] = ptr to rb
 */
X(icbi)
{
	MODE_uint_t addr = EA(reg(ic->arg[0]) + reg(ic->arg[1]));
	uint64_t paddr;

	if (ppc_direct_store(cpu, addr))
		return;
	if (cpu->cd.ppc.msr & PPC_MSR_DR ||
	    cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		if (!cpu->translate_v2p(cpu, addr, &paddr, FLAG_NOEXCEPTIONS))
			return;
	} else {
		paddr = addr;
	}
	cpu->invalidate_code_translation(cpu, paddr, INVALIDATE_PADDR);
}


/*
 *  dcbi:  Data Cache Block Invalidate
 *
 *  There is no cache, but this is a store for the address translation, except in
 *  a direct-store segment, where nothing is done. (PowerPC 601 User's Manual,
 *  3.8.1; MPC750 manual, 2.3.6.3.1.)
 *
 *  arg[0] = ptr to ra (or zero)
 *  arg[1] = ptr to rb
 */
X(dcbi)
{
	MODE_uint_t addr = EA(reg(ic->arg[0]) + reg(ic->arg[1]));
	uint64_t paddr;

	CHECK_PRIVILEGE;
	instr(sync_pc)(cpu, ic);
	if (!ppc_direct_store(cpu, addr))
		cpu->translate_v2p(cpu, addr, &paddr, FLAG_WRITEFLAG);
}


/*
 *  eciwx, ecowx:  External Control In/Out Word Indexed
 *
 *  These access a device which is selected by EAR, without an address on its bus.
 *  If EAR[E] is 0, then there is an exception. (PowerPC Programming Environments
 *  Manual, 32-bit edition, table 6-9 and chapter 8.)
 *
 *  In a direct-store segment, there is an exception on the 750 (its manual, table
 *  5-4), and the result is undefined on the 601 (6.10.5); nothing is done then.
 *
 *  XXX guess: if there is no such device, and none is emulated, then zero is read,
 *  and what is written is ignored.
 *
 *  arg[0] = copy of the instruction word
 */
X(external_control)
{
	uint32_t iw = ic->arg[0];
	int rt = (iw >> 21) & 31, ra = (iw >> 16) & 31, rb = (iw >> 11) & 31;
	int store = ((iw >> 1) & 1023) == PPC_31_ECOWX;
	uint32_t store_bit = store? DSISR_STORE : 0;
	MODE_uint_t addr = EA((ra == 0? 0 : cpu->cd.ppc.gpr[ra]) +
	    cpu->cd.ppc.gpr[rb]);
	uint64_t paddr;

	instr(sync_pc)(cpu, ic);

	if (!(cpu->cd.ppc.spr[SPR_EAR] & 0x80000000)) {
		ppc_dsi(cpu, addr, DSISR_EAR | store_bit);
		return;
	}
	if (ppc_alignment(cpu, addr, 4, PPC_ACCESS_EXTERNAL))
		return;
	if (ppc_direct_store(cpu, addr)) {
		if (!(cpu->cd.ppc.cpu_type.flags & PPC_601))
			ppc_dsi(cpu, addr, DSISR_INVRX | store_bit);
		return;
	}
	if (cpu->translate_v2p(cpu, addr, &paddr, store? FLAG_WRITEFLAG : 0) &&
	    !store)
		cpu->cd.ppc.gpr[rt] = 0;
}


/*
 *  mtfsf:   Copy FPR into the FPSCR.
 *  mtfsfi:  Copy an immediate value into a field of the FPSCR.
 *
 *  arg[0] = ptr to frb, or the value
 *  arg[1] = mask
 */
X(mtfsf)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fpscr_write(cpu, *(uint64_t *)ic->arg[0],
	    ic->arg[1]));
}
FPDOT(mtfsf)
X(mtfsfi)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fpscr_write(cpu, ic->arg[0], ic->arg[1]));
}
FPDOT(mtfsfi)


/*
 *  mtfsb0, mtfsb1:  Clear or set a bit in the FPSCR.
 *
 *  arg[0] = the bit
 */
X(mtfsb0)
{
	CHECK_FOR_FPU_EXCEPTION;
	cpu->cd.ppc.fpscr &= ~(uint32_t)ic->arg[0];
	ppc_fpscr_summary(cpu);
}
FPDOT(mtfsb0)
X(mtfsb1)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fpscr_set_bit(cpu, ic->arg[0]));
}
FPDOT(mtfsb1)


/*
 *  mcrfs:  Copy a field of the FPSCR to condition register, and clear the
 *          exception bits in it. (Chapter 8. FEX and VX only depend on the
 *          others.)
 *
 *  arg[0] = 28 - 4*bf
 *  arg[1] = 28 - 4*bfa
 */
X(mcrfs)
{
	uint32_t field = 0xfU << ic->arg[1];

	CHECK_FOR_FPU_EXCEPTION;
	instr(set_cr_field)(cpu, ic->arg[0],
	    (cpu->cd.ppc.fpscr >> ic->arg[1]) & 0xf);
	cpu->cd.ppc.fpscr &= ~(field & (PPC_FPSCR_FX | PPC_FPSCR_EXCEPTIONS));
	ppc_fpscr_summary(cpu);
}


/*
 *  mffs:  Copy FPSCR into a FPR.
 *
 *  arg[0] = ptr to frt
 */
X(mffs)
{
	CHECK_FOR_FPU_EXCEPTION;
	(*(uint64_t *)ic->arg[0]) = cpu->cd.ppc.fpscr;
}
FPDOT(mffs)


/*
 *  fmr:  Floating-point Move
 *
 *  arg[0] = ptr to frb
 *  arg[1] = ptr to frt
 */
X(fmr)
{
	/*
	 *  This works like a normal register to register copy, but
	 *  a) it can cause an FPU exception, and b) the move is always
	 *  64-bit, even when running in 32-bit mode.
	 */
	CHECK_FOR_FPU_EXCEPTION;
	*(uint64_t *)ic->arg[1] = *(uint64_t *)ic->arg[0];
}
FPDOT(fmr)


/*
 *  fabs, fnabs:  Floating-point [Negative] Absolute Value
 *
 *  arg[0] = ptr to frb
 *  arg[1] = ptr to frt
 */
X(fabs)
{
	uint64_t v;
	CHECK_FOR_FPU_EXCEPTION;
	v = *(uint64_t *)ic->arg[0];
	*(uint64_t *)ic->arg[1] = v & 0x7fffffffffffffffULL;
}
FPDOT(fabs)
X(fnabs)
{
	uint64_t v;
	CHECK_FOR_FPU_EXCEPTION;
	v = *(uint64_t *)ic->arg[0];
	*(uint64_t *)ic->arg[1] = v | 0x8000000000000000ULL;
}
FPDOT(fnabs)


/*
 *  fneg:  Floating-point Negate
 *
 *  arg[0] = ptr to frb
 *  arg[1] = ptr to frt
 */
X(fneg)
{
	uint64_t v;
	CHECK_FOR_FPU_EXCEPTION;
	v = *(uint64_t *)ic->arg[0];
	*(uint64_t *)ic->arg[1] = v ^ 0x8000000000000000ULL;
}
FPDOT(fneg)


/*
 *  fcmpu, fcmpo:  Floating-point Compare Unordered/Ordered
 *
 *  arg[0] = 28 - 4*bf  (bitfield shift)
 *  arg[1] = ptr to fra
 *  arg[2] = ptr to frb
 */
static void instr(fcmp)(struct cpu *cpu, struct ppc_instr_call *ic,
	int ordered)
{
	uint32_t c;
	int e = ppc_fp_compare(cpu, &c, *(uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[2], ordered);

	instr(set_cr_field)(cpu, ic->arg[0], c);
	FP_EXCEPTION_IF(e);
}
X(fcmpu)
{
	CHECK_FOR_FPU_EXCEPTION;
	instr(fcmp)(cpu, ic, 0);
}
X(fcmpo)
{
	CHECK_FOR_FPU_EXCEPTION;
	instr(fcmp)(cpu, ic, 1);
}


/*
 *  frsp:    Floating-point Round to Single Precision
 *  fctiw:   Floating-point Convert to Integer Word, according to FPSCR[RN]
 *  fctiwz:  Floating-point Convert to Integer Word, Round to Zero
 *  fctid:   Floating-point Convert to Integer Doubleword  (64-bit CPUs only)
 *  fctidz:  The same, Round to Zero  (64-bit CPUs only)
 *  fcfid:   Floating-point Convert From Integer Doubleword  (64-bit CPUs only)
 *
 *  arg[0] = ptr to frb
 *  arg[1] = ptr to frt
 */
X(frsp)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_round_single(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0]));
}
FPDOT(frsp)
X(fctiw)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_to_int(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0], cpu->cd.ppc.fpscr & PPC_FPSCR_RN, 32));
}
FPDOT(fctiw)
X(fctiwz)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_to_int(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0], 1, 32));
}
FPDOT(fctiwz)
X(fctid)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_to_int(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0], cpu->cd.ppc.fpscr & PPC_FPSCR_RN, 64));
}
FPDOT(fctid)
X(fctidz)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_to_int(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0], 1, 64));
}
FPDOT(fctidz)
X(fcfid)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_from_int64(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0]));
}
FPDOT(fcfid)


/*
 *  fmul, fmuls:  Floating-point Multiply
 *
 *  arg[0] = ptr to frt
 *  arg[1] = ptr to fra
 *  arg[2] = ptr to frc
 */
X(fmul)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_multiply(cpu, (uint64_t *)ic->arg[0],
	    *(uint64_t *)ic->arg[1], *(uint64_t *)ic->arg[2], 0));
}
FPDOT(fmul)
X(fmuls)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_multiply(cpu, (uint64_t *)ic->arg[0],
	    *(uint64_t *)ic->arg[1], *(uint64_t *)ic->arg[2], 1));
}
FPDOT(fmuls)


/*
 *  f[n]madd[s], f[n]msub[s]:  Floating-point [Negative] Multiply and Add/Subtract
 *
 *  arg[0] = ptr to frt
 *  arg[1] = ptr to fra
 *  arg[2] = copy of the instruction word
 */
static void instr(multiply_add)(struct cpu *cpu, struct ppc_instr_call *ic,
	int subtract, int negate, int single)
{
	uint32_t iw = ic->arg[2];
	int b = (iw >> 11) & 31, c = (iw >> 6) & 31;

	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_multiply_add(cpu, (uint64_t *)ic->arg[0],
	    *(uint64_t *)ic->arg[1], cpu->cd.ppc.fpr[c], cpu->cd.ppc.fpr[b],
	    subtract, negate, single));
}
X(fmadd)   { instr(multiply_add)(cpu, ic, 0, 0, 0); }
X(fmsub)   { instr(multiply_add)(cpu, ic, 1, 0, 0); }
X(fnmadd)  { instr(multiply_add)(cpu, ic, 0, 1, 0); }
X(fnmsub)  { instr(multiply_add)(cpu, ic, 1, 1, 0); }
X(fmadds)  { instr(multiply_add)(cpu, ic, 0, 0, 1); }
X(fmsubs)  { instr(multiply_add)(cpu, ic, 1, 0, 1); }
X(fnmadds) { instr(multiply_add)(cpu, ic, 0, 1, 1); }
X(fnmsubs) { instr(multiply_add)(cpu, ic, 1, 1, 1); }
FPDOT(fmadd)
FPDOT(fmsub)
FPDOT(fnmadd)
FPDOT(fnmsub)
FPDOT(fmadds)
FPDOT(fmsubs)
FPDOT(fnmadds)
FPDOT(fnmsubs)


/*
 *  fsel:  Floating-point Select. The FPSCR isn't changed.
 *
 *  arg[0] = ptr to frt
 *  arg[1] = ptr to fra
 *  arg[2] = copy of the instruction word
 */
X(fsel)
{
	uint32_t iw = ic->arg[2];
	int b = (iw >> 11) & 31, c = (iw >> 6) & 31;
	uint64_t a;

	CHECK_FOR_FPU_EXCEPTION;

	/*  -0 counts as 0, and a NaN isn't >= 0:  */
	a = *(uint64_t *)ic->arg[1];
	if (a <= 0x7ff0000000000000ULL || a == 0x8000000000000000ULL)
		b = c;
	*(uint64_t *)ic->arg[0] = cpu->cd.ppc.fpr[b];
}
FPDOT(fsel)


/*
 *  fres:     Floating-point Reciprocal Estimate Single
 *  frsqrte:  Floating-point Reciprocal Square Root Estimate
 *  fsqrt[s]: Floating-point Square Root  (64-bit CPUs only)
 *
 *  arg[0] = ptr to frb
 *  arg[1] = ptr to frt
 */
X(fres)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_reciprocal(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0]));
}
FPDOT(fres)
X(frsqrte)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_reciprocal_sqrt(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0]));
}
FPDOT(frsqrte)
X(fsqrt)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_sqrt(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0], 0));
}
FPDOT(fsqrt)
X(fsqrts)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_sqrt(cpu, (uint64_t *)ic->arg[1],
	    *(uint64_t *)ic->arg[0], 1));
}
FPDOT(fsqrts)


/*
 *  fadd[s], fsub[s], fdiv[s]:  Various Floating-point operations
 *
 *  arg[0] = ptr to fra
 *  arg[1] = ptr to frb
 *  arg[2] = ptr to frt
 */
X(fadd)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_add(cpu, (uint64_t *)ic->arg[2],
	    *(uint64_t *)ic->arg[0], *(uint64_t *)ic->arg[1], 0, 0));
}
FPDOT(fadd)
X(fadds)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_add(cpu, (uint64_t *)ic->arg[2],
	    *(uint64_t *)ic->arg[0], *(uint64_t *)ic->arg[1], 0, 1));
}
FPDOT(fadds)
X(fsub)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_add(cpu, (uint64_t *)ic->arg[2],
	    *(uint64_t *)ic->arg[0], *(uint64_t *)ic->arg[1], 1, 0));
}
FPDOT(fsub)
X(fsubs)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_add(cpu, (uint64_t *)ic->arg[2],
	    *(uint64_t *)ic->arg[0], *(uint64_t *)ic->arg[1], 1, 1));
}
FPDOT(fsubs)
X(fdiv)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_divide(cpu, (uint64_t *)ic->arg[2],
	    *(uint64_t *)ic->arg[0], *(uint64_t *)ic->arg[1], 0));
}
FPDOT(fdiv)
X(fdivs)
{
	CHECK_FOR_FPU_EXCEPTION;
	FP_EXCEPTION_IF(ppc_fp_divide(cpu, (uint64_t *)ic->arg[2],
	    *(uint64_t *)ic->arg[0], *(uint64_t *)ic->arg[1], 1));
}
FPDOT(fdivs)


/*
 *  llsc: Load-linked and store conditional
 *
 *  Direct-store segments aren't supported. (PowerPC Programming Environments
 *  Manual, 32-bit edition, 7.7.4.)
 *
 *  XXX guess: The lowest bit of the instruction word, which has only one valid
 *  value, is ignored.
 *
 *  arg[0] = copy of the instruction word.
 */
X(llsc)
{
	int iw = ic->arg[0], len = 4, load = 0, xo = (iw >> 1) & 1023;
	int i, rt, ra, rb;
	MODE_uint_t addr = 0;
	uint64_t value;
	unsigned char d[8];

	instr(sync_pc)(cpu, ic);

	switch (xo) {
	case PPC_31_LDARX:
		len = 8;
		// fall through
	case PPC_31_LWARX:
		load = 1;
		break;
	case PPC_31_STDCX_DOT:
		len = 8;
	case PPC_31_STWCX_DOT:
		break;
	}

	rt = (iw >> 21) & 31;
	ra = (iw >> 16) & 31;
	rb = (iw >> 11) & 31;

	if (ra != 0)
		addr = cpu->cd.ppc.gpr[ra];
	addr = EA(addr + cpu->cd.ppc.gpr[rb]);

	if (ppc_direct_store(cpu, addr)) {
		ppc_dsi(cpu, addr, DSISR_INVRX | (load? 0 : DSISR_STORE));
		return;
	}
	if (ppc_alignment(cpu, addr, len, PPC_ACCESS_RESERVE))
		return;

	{
		int byte_swap, addr_xor;
		uint64_t eff_addr;

		ppc_le_data_params(cpu, len, &byte_swap, &addr_xor);
		eff_addr = addr ^ (uint64_t) addr_xor;

		if (load) {
			if (cpu->memory_rw(cpu, cpu->mem, eff_addr, d, len,
			    MEM_READ, CACHE_DATA) != MEMORY_ACCESS_OK) {
				/*  Exception. There is no new reservation.  */
				if (!cpu->running)
					cpu->cd.ppc.next_ic = &nothing_call;
				return;
			}

			value = 0;
			for (i=0; i<len; i++) {
				value <<= 8;
				if (!byte_swap)
					value |= d[i];
				else
					value |= d[len - 1 - i];
			}

			cpu->cd.ppc.gpr[rt] = value;
			cpu->cd.ppc.ll_addr = addr;
			cpu->cd.ppc.ll_bit = 1;
		} else {
			uint32_t old_so = cpu->cd.ppc.spr[SPR_XER] & PPC_XER_SO;
			value = cpu->cd.ppc.gpr[rt];

			/*  "If the store is performed, bits 0-2 of Condition
			    Register Field 0 are set to 0b001, otherwise, they
			    are set to 0b000. The SO bit of the XER is copied
			    to bit 4 of Condition Register Field 0.  */
			if (!cpu->cd.ppc.ll_bit || cpu->cd.ppc.ll_addr != addr) {
				cpu->cd.ppc.cr &= 0x0fffffff;
				if (old_so)
					cpu->cd.ppc.cr |= 0x10000000;
				cpu->cd.ppc.ll_bit = 0;
				return;
			}

			for (i=0; i<len; i++) {
				if (!byte_swap)
					d[len - 1 - i] = value >> (8*i);
				else
					d[i] = value >> (8*i);
			}

			if (cpu->memory_rw(cpu, cpu->mem, eff_addr, d, len,
			    MEM_WRITE, CACHE_DATA) != MEMORY_ACCESS_OK) {
				/*  Exception. The reservation is kept, so that
				    the instruction can be restarted.  */
				if (!cpu->running)
					cpu->cd.ppc.next_ic = &nothing_call;
				return;
			}

			cpu->cd.ppc.cr &= 0x0fffffff;
			cpu->cd.ppc.cr |= 0x20000000;	/*  success!  */
			if (old_so)
				cpu->cd.ppc.cr |= 0x10000000;

			/*  Clear _all_ CPUs' ll_bits:  */
			for (i=0; i<cpu->machine->ncpus; i++)
				cpu->machine->cpus[i]->cd.ppc.ll_bit = 0;
		}
	}
}


/*
 *  mtsr, mtsrin:  Move To Segment Register [Indirect]
 *
 *  arg[0] = sr number, or for indirect mode: ptr to rb
 *  arg[1] = ptr to rt
 *
 *  (32-bit CPUs only. See slb below for the others.)
 */
X(mtsr)
{
	int sr_num = ic->arg[0];
	uint32_t old = cpu->cd.ppc.sr[sr_num];

	CHECK_PRIVILEGE;
	cpu->cd.ppc.sr[sr_num] = reg(ic->arg[1]);

	if (cpu->cd.ppc.sr[sr_num] != old)
		cpu->invalidate_translation_caches(cpu, ic->arg[0] << 28,
		    INVALIDATE_ALL | INVALIDATE_VADDR_UPPER4);
}
X(mtsrin)
{
	int sr_num = reg(ic->arg[0]) >> 28;
	uint32_t old = cpu->cd.ppc.sr[sr_num];

	CHECK_PRIVILEGE;
	cpu->cd.ppc.sr[sr_num] = reg(ic->arg[1]);

	if (cpu->cd.ppc.sr[sr_num] != old)
		cpu->invalidate_translation_caches(cpu, (uint32_t)sr_num << 28,
		    INVALIDATE_ALL | INVALIDATE_VADDR_UPPER4);
}


/*
 *  mfsrin, mtsrin:  Move From/To Segment Register Indirect
 *
 *  arg[0] = sr number, or for indirect mode: ptr to rb
 *  arg[1] = ptr to rt
 */
X(mfsr)
{
	CHECK_PRIVILEGE;
	reg(ic->arg[1]) = cpu->cd.ppc.sr[ic->arg[0]];
}
X(mfsrin)
{
	uint32_t sr_num = reg(ic->arg[0]) >> 28;

	CHECK_PRIVILEGE;
	reg(ic->arg[1]) = cpu->cd.ppc.sr[sr_num];
}


#ifndef MODE32
/*
 *  slb:  Instructions which access the Segment Lookaside Buffer
 *
 *  slbmte, slbmfev, slbmfee, slbie, slbia; and those of the "64-bit bridge", where
 *  the first 16 entries are the segment registers: mtsr, mtsrin, mfsr, mfsrin,
 *  mtsrd, mtsrdin. (PowerPC Programming Environments Manual, 64-bit edition,
 *  7.4.2.1, 7.6.2, and chapter 8.) That edition has removed mtsrd and mtsrdin. XXX
 *  guess: they are the opposite of mfsr, which moves the whole VSID.
 *
 *  XXX guess: the 620 has them too, and 64 entries. Only the low bits of an entry
 *  number matter.
 *
 *  TODO: The address translation of 64-bit CPUs isn't implemented, so nothing uses
 *  the entries yet.
 *
 *  arg[0] = copy of the instruction word
 */
X(slb)
{
	uint32_t iw = ic->arg[0];
	uint64_t *rt = &cpu->cd.ppc.gpr[(iw >> 21) & 31], x = *rt;
	uint64_t b = cpu->cd.ppc.gpr[(iw >> 11) & 31];
	int nr = b & (PPC_SLB_ENTRIES - 1), sr = (iw >> 16) & 15, i;

	CHECK_PRIVILEGE;

	switch ((iw >> 1) & 1023) {
	case PPC_31_SLBMFEV:
		*rt = cpu->cd.ppc.slb[nr].vsid;
		return;
	case PPC_31_SLBMFEE:
		*rt = cpu->cd.ppc.slb[nr].esid;
		return;
	case PPC_31_MFSRIN:
		sr = (b >> 28) & 15;
		/*  FALLTHROUGH  */
	case PPC_31_MFSR:
		/*  The high 25 bits of the VSID; Ks, Kp, N, and L; and the low 27
		    bits of the VSID. (Table 7-16.)  */
		x = cpu->cd.ppc.slb[sr].vsid;
		*rt = ((x >> 39) & 0x1ffffff) << 32 | (x & 0xf00) << 19 |
		    ((x >> 12) & 0x7ffffff);
		return;

	case PPC_31_SLBMTE:
		cpu->cd.ppc.slb[nr].esid = b & (PPC_SLB_ESID | PPC_SLB_V);
		cpu->cd.ppc.slb[nr].vsid = x & ~(uint64_t)0x7f;
		break;
	case PPC_31_SLBIE:
		for (i = 0; i < PPC_SLB_ENTRIES; i++)
			if (((cpu->cd.ppc.slb[i].esid ^ b) & PPC_SLB_ESID) == 0)
				cpu->cd.ppc.slb[i].esid &= ~(uint64_t)PPC_SLB_V;
		break;
	case PPC_31_SLBIA:	/*  Entry 0 isn't changed.  */
		for (i = 1; i < PPC_SLB_ENTRIES; i++)
			cpu->cd.ppc.slb[i].esid &= ~(uint64_t)PPC_SLB_V;
		break;

	case PPC_31_MTSRIN:
	case PPC_31_MTSRDIN:
		sr = (b >> 28) & 15;
		/*  FALLTHROUGH  */
	default:/*  mtsr, mtsrd  */
		cpu->cd.ppc.slb[sr].esid = (uint64_t)sr << 28 | PPC_SLB_V;
		cpu->cd.ppc.slb[sr].vsid = (x & 0x7ffffff) << 12 |
		    ((x >> 19) & 0xf00);
		i = (iw >> 1) & 1023;
		if (i == PPC_31_MTSRD || i == PPC_31_MTSRDIN)
			cpu->cd.ppc.slb[sr].vsid |= ((x >> 32) & 0x1ffffff) << 39;
	}

	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}
#endif


/*
 *  ROTL64, ROTL32 and MASK, as in the PowerPC Programming Environments Manual.
 *  Bit 0 is the highest bit. If mb > me, then the mask wraps around.
 */
static uint64_t instr(rotl64)(uint64_t x, int n)
{
	return n == 0 ? x : (x << n) | (x >> (64 - n));
}
static uint32_t instr(rotl32)(uint32_t x, int n)
{
	return n == 0 ? x : (x << n) | (x >> (32 - n));
}
static uint64_t instr(mask64)(int mb, int me)
{
	uint64_t from_mb = ~(uint64_t)0 >> mb, to_me = ~(uint64_t)0 << (63-me);
	return mb <= me ? from_mb & to_me : from_mb | to_me;
}


/*
 *  rldicl:
 *
 *  arg[0] = copy of the instruction word
 */
X(rldicl)
{
	int rs = (ic->arg[0] >> 21) & 31;
	int ra = (ic->arg[0] >> 16) & 31;
	int sh = ((ic->arg[0] >> 11) & 31) | ((ic->arg[0] & 2) << 4);
	int mb = ((ic->arg[0] >> 6) & 31) | (ic->arg[0] & 0x20);
	int rc = ic->arg[0] & 1;
	uint64_t tmp = instr(rotl64)(cpu->cd.ppc.gpr[rs], sh);
	cpu->cd.ppc.gpr[ra] = tmp & instr(mask64)(mb, 63);
	if (rc)
		update_cr0(cpu, cpu->cd.ppc.gpr[ra]);
}


/*
 *  rldicr:
 *
 *  arg[0] = copy of the instruction word
 */
X(rldicr)
{
	int rs = (ic->arg[0] >> 21) & 31;
	int ra = (ic->arg[0] >> 16) & 31;
	int sh = ((ic->arg[0] >> 11) & 31) | ((ic->arg[0] & 2) << 4);
	int me = ((ic->arg[0] >> 6) & 31) | (ic->arg[0] & 0x20);
	int rc = ic->arg[0] & 1;
	uint64_t tmp = cpu->cd.ppc.gpr[rs];
	/*  TODO: Fix this, its performance is awful:  */
	while (sh-- != 0) {
		int b = (tmp >> 63) & 1;
		tmp = (tmp << 1) | b;
	}
	while (me++ < 63)
		tmp &= ~((uint64_t)1 << (63-me));
	cpu->cd.ppc.gpr[ra] = tmp;
	if (rc)
		update_cr0(cpu, tmp);
}


/*
 *  rldimi:
 *
 *  arg[0] = copy of the instruction word
 */
X(rldimi)
{
	uint32_t iw = ic->arg[0];
	int rs = (iw >> 21) & 31, ra = (iw >> 16) & 31;
	int sh = ((iw >> 11) & 31) | ((iw & 2) << 4);
	int mb = ((iw >> 6) & 31) | (iw & 0x20);
	int rc = ic->arg[0] & 1;
	uint64_t mask = instr(mask64)(mb, 63 - sh);
	uint64_t tmp = instr(rotl64)(cpu->cd.ppc.gpr[rs], sh);
	cpu->cd.ppc.gpr[ra] = (cpu->cd.ppc.gpr[ra] & ~mask) | (tmp & mask);
	if (rc)
		update_cr0(cpu, cpu->cd.ppc.gpr[ra]);
}


#ifndef MODE32
/*
 *  rldic, rldcl, rldcr:  Rotate left doubleword, and clear the bits outside of
 *                        the mask. The count of the last two is in rb.
 *
 *  arg[0] = copy of the instruction word
 */
static void instr(rotate_doubleword)(struct cpu *cpu, uint32_t iw, int sh,
	int mb, int me)
{
	int rs = (iw >> 21) & 31, ra = (iw >> 16) & 31;

	cpu->cd.ppc.gpr[ra] = instr(rotl64)(cpu->cd.ppc.gpr[rs], sh) &
	    instr(mask64)(mb, me);
	if (iw & 1)
		update_cr0(cpu, cpu->cd.ppc.gpr[ra]);
}
X(rldic)
{
	uint32_t iw = ic->arg[0];
	int sh = ((iw >> 11) & 31) | ((iw & 2) << 4);

	instr(rotate_doubleword)(cpu, iw, sh, ((iw >> 6) & 31) | (iw & 0x20),
	    63 - sh);
}
X(rldcl)
{
	uint32_t iw = ic->arg[0];

	instr(rotate_doubleword)(cpu, iw, cpu->cd.ppc.gpr[(iw >> 11) & 31] & 63,
	    ((iw >> 6) & 31) | (iw & 0x20), 63);
}
X(rldcr)
{
	uint32_t iw = ic->arg[0];

	instr(rotate_doubleword)(cpu, iw, cpu->cd.ppc.gpr[(iw >> 11) & 31] & 63,
	    0, ((iw >> 6) & 31) | (iw & 0x20));
}
#endif


/*
 *  rlwnm:
 *
 *  arg[0] = ptr to ra
 *  arg[1] = mask
 *  arg[2] = copy of the instruction word
 */
X(rlwnm)
{
	uint32_t tmp, iword = ic->arg[2];
	int rs = (iword >> 21) & 31;
	int rb = (iword >> 11) & 31;
	int sh = cpu->cd.ppc.gpr[rb] & 0x1f;
	tmp = instr(rotl32)(cpu->cd.ppc.gpr[rs], sh);
	tmp &= (uint32_t)ic->arg[1];
	reg(ic->arg[0]) = tmp;
}
DOT0(rlwnm)


#ifdef MODE32
/*
 *  rlmi:  Rotate Left then Mask Insert  (601 only)
 *
 *  The arguments are those of rlwnm. (601 manual, page 10-153.)
 */
X(rlmi)
{
	uint32_t iword = ic->arg[2], mask = ic->arg[1];
	int rs = (iword >> 21) & 31, rb = (iword >> 11) & 31;
	uint32_t tmp = instr(rotl32)(cpu->cd.ppc.gpr[rs],
	    cpu->cd.ppc.gpr[rb] & 31);

	reg(ic->arg[0]) = (reg(ic->arg[0]) & ~mask) | (tmp & mask);
}
DOT0(rlmi)
#endif


/*
 *  rlwinm:
 *
 *  arg[0] = ptr to ra
 *  arg[1] = mask
 *  arg[2] = copy of the instruction word
 */
X(rlwinm)
{
	uint32_t tmp, iword = ic->arg[2];
	int rs = (iword >> 21) & 31;
	int sh = (iword >> 11) & 31;
	tmp = instr(rotl32)(cpu->cd.ppc.gpr[rs], sh);
	tmp &= (uint32_t)ic->arg[1];
	reg(ic->arg[0]) = tmp;
}
DOT0(rlwinm)


/*
 *  rlwimi:
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to ra
 *  arg[2] = copy of the instruction word
 */
X(rlwimi)
{
	MODE_uint_t ra = reg(ic->arg[1]);
	uint32_t tmp, iword = ic->arg[2];
	int sh = (iword >> 11) & 31;
	int mb = (iword >> 6) & 31;
	int me = (iword >> 1) & 31;   
	int rc = iword & 1;

	tmp = instr(rotl32)(reg(ic->arg[0]), sh);

	for (;;) {
		uint64_t mask;
		mask = (uint64_t)1 << (31-mb);
		ra &= ~mask;
		ra |= (tmp & mask);
		if (mb == me)
			break;
		mb ++;
		if (mb == 32)
			mb = 0;
	}
	reg(ic->arg[1]) = ra;
	if (rc)
		update_cr0(cpu, ra);
}


/*
 *  srawi:
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to ra
 *  arg[2] = sh (shift amount)
 */
X(srawi)
{
	uint32_t tmp = reg(ic->arg[0]);
	int i = 0, j = 0, sh = ic->arg[2];

	cpu->cd.ppc.spr[SPR_XER] &= ~PPC_XER_CA;
	if (tmp & 0x80000000)
		i = 1;
	while (sh-- > 0) {
		if (tmp & 1)
			j ++;
		tmp >>= 1;
		if (tmp & 0x40000000)
			tmp |= 0x80000000;
	}
	if (i && j>0)
		cpu->cd.ppc.spr[SPR_XER] |= PPC_XER_CA;
	reg(ic->arg[1]) = (int64_t)(int32_t)tmp;
}
DOT1(srawi)


/*
 *  mcrf:  Move inside condition register
 *
 *  arg[0] = 28-4*bf,  arg[1] = 28-4*bfa
 */
X(mcrf)
{
	instr(set_cr_field)(cpu, ic->arg[0],
	    (cpu->cd.ppc.cr >> ic->arg[1]) & 0xf);
}


/*
 *  mcrxr:  Move the four highest bits of XER to condition register, and clear them
 *
 *  arg[0] = 28-4*bf
 */
X(mcrxr)
{
	instr(set_cr_field)(cpu, ic->arg[0],
	    (cpu->cd.ppc.spr[SPR_XER] >> 28) & 0xf);
	cpu->cd.ppc.spr[SPR_XER] &= 0x0fffffff;
}


/*
 *  crand, crxor etc:  Condition Register operations
 *
 *  arg[0] = copy of the instruction word
 */
X(crand) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (ba & bb)
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(crandc) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (ba & !bb)
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(crnand) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (!(ba & bb))
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(creqv) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (!(ba ^ bb))
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(cror) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (ba | bb)
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(crorc) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (ba | !bb)
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(crnor) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (!(ba | bb))
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}
X(crxor) {
	uint32_t iword = ic->arg[0]; int bt = (iword >> 21) & 31;
	int ba = (iword >> 16) & 31, bb = (iword >> 11) & 31;
	ba = (cpu->cd.ppc.cr >> (31-ba)) & 1;
	bb = (cpu->cd.ppc.cr >> (31-bb)) & 1;
	cpu->cd.ppc.cr &= ~((uint32_t)1 << (31-bt));
	if (ba ^ bb)
		cpu->cd.ppc.cr |= ((uint32_t)1 << (31-bt));
}


/*
 *  spr_nop, spr_illegal:  mfspr or mtspr of an SPR which the CPU doesn't have, or
 *                         can't write
 *
 *  arg[0] = copy of the instruction word
 */
X(spr_nop)
{
	if (cpu->cd.ppc.msr & PPC_MSR_PR &&
	    ic->arg[0] & (PPC_SPR_SUPERVISOR << 16))
		instr(program_exception)(cpu, ic, PPC_SRR1_PRG_PRIV);
}
X(spr_illegal)
{
	if (cpu->cd.ppc.msr & PPC_MSR_PR &&
	    ic->arg[0] & (PPC_SPR_SUPERVISOR << 16))
		instr(program_exception)(cpu, ic, PPC_SRR1_PRG_PRIV);
	else
		instr(illegal)(cpu, ic);
}


/*
 *  mfspr: Move from SPR
 *
 *  arg[0] = pointer to destination register
 *  arg[1] = pointer to source SPR
 */
X(mfspr) {
	reg(ic->arg[0]) = reg(ic->arg[1]);
}
X(mfspr_supervisor) {
	CHECK_PRIVILEGE;
	reg(ic->arg[0]) = reg(ic->arg[1]);
}
X(mfspr_pmc1) {
	CHECK_PRIVILEGE;
	/*
	 *  TODO: This is a temporary hack to make NetBSD/ppc detect
	 *  a CPU of the correct (emulated) speed.
	 */
	reg(ic->arg[0]) = cpu->machine->emulated_hz / 10;
}
X(mfspr_rtcl) {
	/*  601: The low 7 bits aren't implemented. (Its manual, 2.2.5.3.1.) SPR 5
	    can be read in user mode, and SPR 21 can't.  */
	if (ic->arg[2])
		CHECK_PRIVILEGE;
	ppc_timers_update(cpu);
	reg(ic->arg[0]) = cpu->cd.ppc.spr[SPR_RTCL_W] & PPC601_RTCL_BITS;
}
X(mfspr_dec_601) {
	/*  SPR 6 can be read in user mode, and SPR 22 can't. (PowerPC 601 User's
	    Manual, 2.3.3.5.2.)  */
	if (ic->arg[2])
		CHECK_PRIVILEGE;
	ppc_timers_update(cpu);
	reg(ic->arg[0]) = cpu->cd.ppc.spr[SPR_DEC] & ~PPC601_NO_DEC_BITS;
}
X(mfspr_timer) {
	/*  DEC, or the 601's RTCU:  */
	if (ic->arg[2])
		CHECK_PRIVILEGE;
	ppc_timers_update(cpu);
	reg(ic->arg[0]) = reg(ic->arg[1]);
}
X(mftb) {
	uint64_t *spr = cpu->cd.ppc.spr;

	/*  Where the time base counts instructions, it is otherwise only
	    updated after each run of the CPU, so this increments it (slowly)
	    if it is being polled.  */
	if (!ppc_timers_update(cpu)) {
		spr[SPR_TBL] = (uint32_t) (spr[SPR_TBL] + 1);
		if (spr[SPR_TBL] == 0)
			spr[SPR_TBU] = (uint32_t) (spr[SPR_TBU] + 1);
	}

	/*  A 64-bit CPU reads the whole time base. (PowerPC Programming
	    Environments Manual, 64-bit edition, 2.2.1.1.)  */
	reg(ic->arg[0]) = spr[SPR_TBL];
	if (cpu->cd.ppc.bits == 64)
		reg(ic->arg[0]) = spr[SPR_TBU] << 32 | spr[SPR_TBL];
}
X(mftbu) {
	ppc_timers_update(cpu);
	reg(ic->arg[0]) = cpu->cd.ppc.spr[SPR_TBU];
}


/*
 *  mtspr: Move to SPR.
 *
 *  arg[0] = pointer to source register
 *  arg[1] = pointer to the SPR
 */
X(mtspr) {
	reg(ic->arg[1]) = reg(ic->arg[0]);
}
X(mtspr_supervisor) {
	CHECK_PRIVILEGE;
	reg(ic->arg[1]) = reg(ic->arg[0]);
}
X(mtspr_rtcl) {
	/*  601: The other bits are ignored. (Its manual, 2.2.5.3.1.)  */
	CHECK_PRIVILEGE;
	ppc_timers_update(cpu);
	cpu->cd.ppc.spr[SPR_RTCL_W] = reg(ic->arg[0]) & PPC601_RTCL_BITS;
}
X(mtspr_dec) {
	/*
	 *  "If the DEC is altered by software and the content of bit 0 is changed
	 *  from 0 to 1, an exception request is signaled." (PowerPC Programming
	 *  Environments Manual, 32-bit edition, 2.3.13.1; PowerPC 601 User's
	 *  Manual, 2.3.3.5.1.)
	 *
	 *  601: The low 7 bits aren't implemented, and bit 24 changes every 128 ns.
	 *  They are kept, as those of RTCL, but the guest can't see them. DEC
	 *  counts down, so they start at 127, for the value which the guest has
	 *  written to last for 128 ns.
	 */
	uint32_t old, value;

	CHECK_PRIVILEGE;
	ppc_timers_update(cpu);
	old = cpu->cd.ppc.spr[SPR_DEC];
	value = reg(ic->arg[0]);
	if (cpu->cd.ppc.cpu_type.flags & PPC_601)
		value |= PPC601_NO_DEC_BITS;
	cpu->cd.ppc.spr[SPR_DEC] = value;

	if (!(old >> 31) && value >> 31)
		ppc_request_dec_interrupt(cpu);
}
X(mtspr_timer) {
	/*  TBL, TBU, or the 601's RTCU, which have 32 bits. The time until now
	    must not be added to the new value later:  */
	CHECK_PRIVILEGE;
	ppc_timers_update(cpu);
	reg(ic->arg[1]) = (uint32_t) reg(ic->arg[0]);
}
X(mtspr_translation) {
	/*  A register which is used by the address translation:  */
	CHECK_PRIVILEGE;
	if (reg(ic->arg[1]) != reg(ic->arg[0])) {
		reg(ic->arg[1]) = reg(ic->arg[0]);
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	}
}
X(mtspr_clear_bits) {
	/*  A status register, whose bits are cleared by writing ones. (PPC405
	    Core User's Manual, 5.18 and 8.5.2.)  */
	CHECK_PRIVILEGE;
	reg(ic->arg[1]) &= ~reg(ic->arg[0]);
}
X(mtspr_tbl_405) {
	CHECK_PRIVILEGE;
	instr(sync_pc)(cpu, ic);
	ppc405_write_tbl(cpu, reg(ic->arg[0]));
}
X(mtspr_tcr) {
	/*  405: WRC can't be cleared, other than by a reset. (PPC405 Core User's
	    Manual, 6.5.)  */
	CHECK_PRIVILEGE;
	cpu->cd.ppc.spr[SPR_TCR] = (uint32_t)reg(ic->arg[0]) |
	    (cpu->cd.ppc.spr[SPR_TCR] & TCR_WRC_MASK);
}
X(mtspr_pit) {
	/*  405: This also writes to the reload register. (6.2.)  */
	CHECK_PRIVILEGE;
	cpu->cd.ppc.spr[SPR_PIT] = cpu->cd.ppc.pit_reload = reg(ic->arg[0]);
}
X(mtlr) {
	cpu->cd.ppc.spr[SPR_LR] = reg(ic->arg[0]);
}
X(mtctr) {
	cpu->cd.ppc.spr[SPR_CTR] = reg(ic->arg[0]);
}


/*
 *  waiting:  Do nothing, until the end of this run
 *
 *  waiting_call is the next instruction call after the 405's MSR[WE] has been set. The
 *  PC is that of the next instruction. (Unlike for "nothing", time passes.)
 */
X(waiting)
{
	cpu->cd.ppc.next_ic --;
}
static struct ppc_instr_call instr(waiting_call) = {
	instr(waiting), { 0, 0, 0 } };


/*
 *  trace:  Execute one instruction, and then cause a Trace exception
 *
 *  While MSR[SE] or MSR[BE] is set, trace_call is always the next instruction
 *  call, and the PC is that of the next instruction. So this costs nothing while
 *  they aren't set. (The PowerPC emulation has no instruction combinations, so
 *  each translated instruction is a single one.)
 */
X(trace);
static struct ppc_instr_call instr(trace_call) = { instr(trace), { 0, 0, 0 } };
X(trace)
{
	uint64_t trace_bits = ppc_trace_bits(cpu);
	uint32_t iword;

	/*  This may cause an exception, if there is no translation:  */
	cpu->cd.ppc.exception_taken = 0;
	quick_pc_to_pointers(cpu);
	if (cpu->cd.ppc.exception_taken || !cpu->running)
		return;

	iword = ppc_iword_at_pc(cpu);
	if (ppc405_debug_before(cpu, iword))
		return;
	ic = cpu->cd.ppc.next_ic ++;
	ic->f(cpu, ic);
	if (cpu->cd.ppc.exception_taken || !cpu->running)
		return;

	/*  Synchronize the PC (unless this was an mtmsr or rfi, which have
	    already done it):  */
	if (cpu->cd.ppc.next_ic != &instr(trace_call) &&
	    cpu->cd.ppc.next_ic != &instr(waiting_call)) {
		int low_pc = cpu->cd.ppc.next_ic - cpu->cd.ppc.cur_ic_page;

		cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) <<
		    PPC_INSTR_ALIGNMENT_SHIFT);
		cpu->pc = EA(cpu->pc + ((uint64_t)low_pc <<
		    PPC_INSTR_ALIGNMENT_SHIFT));
	}

	ppc_trace_exception(cpu, iword, trace_bits);
	if (cpu->cd.ppc.exception_taken)
		return;
	if (ppc405_is_waiting(cpu))
		cpu->cd.ppc.next_ic = &instr(waiting_call);
	else if (ppc_trace_bits(cpu) != 0)
		cpu->cd.ppc.next_ic = &instr(trace_call);
	else
		quick_pc_to_pointers(cpu);
}


/*
 *  rfi[d]:  Return from Interrupt
 *
 *  rfi is optional on a 64-bit CPU, where it is a part of the "64-bit bridge"
 *  for 32-bit operating systems. "Depending on the implementation, additional
 *  bits from SRR1 may be restored to the MSR." (PowerPC Programming Environments
 *  Manual, version 2.0, 7.9.2.)  XXX guess: SF is one of them. Exceptions always
 *  set it, so without this, 32-bit code would continue in 64-bit mode.
 *
 *  VEC is restored too, if there is AltiVec, since exceptions clear it. The 405
 *  restores the whole MSR. (PPC405 Core User's Manual, 5.5.) On the 603, TGPR is
 *  cleared; the same bit in SRR1 is something else. (MPC603e & EC603e RISC
 *  Microprocessors User's Manual, tables 2-1 and 4-4.)
 */
static void instr(return_from_interrupt)(struct cpu *cpu, uint64_t mask,
	uint64_t pc, uint64_t srr1)
{
	uint64_t tmp, old_msr = cpu->cd.ppc.msr;

	if (cpu->cd.ppc.cpu_type.altivec)
		mask |= PPC_MSR_VEC;

	reg_access_msr(cpu, &tmp, 0, 0);
	tmp &= ~mask;
	tmp |= srr1 & mask;
	if (cpu->cd.ppc.cpu_type.flags & PPC_603)
		tmp &= ~(uint64_t)PPC_MSR_TGPR;
	reg_access_msr(cpu, &tmp, 1, 0);

	cpu->pc = EA(pc) &
	    ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);
	if (ppc_fp_msr_changed(cpu, old_msr))
		return;
	if (ppc405_is_waiting(cpu))
		cpu->cd.ppc.next_ic = &instr(waiting_call);
	else if (ppc_trace_bits(cpu) != 0)
		cpu->cd.ppc.next_ic = &instr(trace_call);
	else
		quick_pc_to_pointers(cpu);
}
X(rfi)
{
	uint64_t mask = 0xffff;

	CHECK_PRIVILEGE;

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
		mask = 0xffffffff;
	if (!cpu->is_32bit)
		mask |= PPC_MSR_SF;
	instr(return_from_interrupt)(cpu, mask, cpu->cd.ppc.spr[SPR_SRR0],
	    cpu->cd.ppc.spr[SPR_SRR1]);
}
X(rfid)
{
	CHECK_PRIVILEGE;
	instr(return_from_interrupt)(cpu, 0x800000000000ff73ULL,
	    cpu->cd.ppc.spr[SPR_SRR0], cpu->cd.ppc.spr[SPR_SRR1]);
}
X(rfci)
{
	/*  405: the return from a critical interrupt.  */
	CHECK_PRIVILEGE;
	instr(return_from_interrupt)(cpu, 0xffffffff,
	    cpu->cd.ppc.spr[SPR_SRR2], cpu->cd.ppc.spr[SPR_SRR3]);
}


/*
 *  mfcr:  Move From Condition Register
 *
 *  arg[0] = pointer to destination register
 */
X(mfcr)
{
	reg(ic->arg[0]) = cpu->cd.ppc.cr;
}


/*
 *  mfmsr:  Move From MSR
 *
 *  arg[0] = pointer to destination register
 */
X(mfmsr)
{
	CHECK_PRIVILEGE;
	reg_access_msr(cpu, (uint64_t*)ic->arg[0], 0, 0);
}


/*
 *  mtmsr:  Move To MSR
 *
 *  arg[0] = pointer to source register
 *  arg[1] = page offset of the next instruction
 *  arg[2] = 0 for 32-bit (mtmsr), 1 for 64-bit (mtmsrd), or 2 for only EE and RI
 *           (64-bit CPUs, with the L bit set)
 */
X(mtmsr)
{
	MODE_uint_t old_pc;
	uint64_t x = reg(ic->arg[0]), old_msr = cpu->cd.ppc.msr;
	int tracing;

	CHECK_PRIVILEGE;

	/*  Synchronize the PC (pointing to _after_ this instruction)  */
	cpu->pc = (cpu->pc & ~0xfff) + ic->arg[1];
	old_pc = cpu->pc;

	if (ic->arg[2] != 1) {
		uint64_t y, mask = ic->arg[2] == 0? 0xffffffff :
		    PPC_MSR_EE | PPC_MSR_RI;
		reg_access_msr(cpu, &y, 0, 0);
		x = (y & ~mask) | (x & mask);
	}

	/*  If this mtmsr is traced, then that comes before an interrupt.
	    (6.1.5.)  */
	tracing = x & ppc_trace_bits(cpu) & PPC_MSR_SE;

	reg_access_msr(cpu, &x, 1, !tracing);

	/*
	 *  Super-ugly hack:  If the pc wasn't changed (i.e. if there was no
	 *  exception while accessing the msr), then we _decrease_ the PC by 4
	 *  again. This is because the next ic could be an end_of_page.
	 */
	if ((MODE_uint_t)cpu->pc == old_pc &&
	    !ppc_fp_msr_changed(cpu, old_msr)) {
		if (ppc405_is_waiting(cpu))
			cpu->cd.ppc.next_ic = &instr(waiting_call);
		else if (ppc_trace_bits(cpu) != 0)
			cpu->cd.ppc.next_ic = &instr(trace_call);
		else
			cpu->pc -= 4;
	}
}


/*
 *  wrtee, wrteei:  Write EE [Immediate]  (on PPC405GP)
 *
 *  arg[0] = pointer to source register, or for wrteei: either 0 or 0x8000
 *  arg[1] = page offset of the next instruction
 */
static void instr(write_ee)(struct cpu *cpu, struct ppc_instr_call *ic,
	uint32_t ee)
{
	MODE_uint_t old_pc;
	uint64_t x;

	CHECK_PRIVILEGE;

	/*  Synchronize the PC (pointing to _after_ this instruction)  */
	cpu->pc = (cpu->pc & ~0xfff) + ic->arg[1];
	old_pc = cpu->pc;

	reg_access_msr(cpu, &x, 0, 0);
	x = (x & ~(uint64_t)PPC_MSR_EE) | (ee & PPC_MSR_EE);
	reg_access_msr(cpu, &x, 1, 1);

	/*  If there was no exception, go back again, as in mtmsr above:  */
	if ((MODE_uint_t)cpu->pc == old_pc)
		cpu->pc -= 4;
}
X(wrtee)
{
	instr(write_ee)(cpu, ic, reg(ic->arg[0]));
}
X(wrteei)
{
	instr(write_ee)(cpu, ic, ic->arg[0]);
}


/*
 *  mtspr DBCR0:  (405 only)
 *
 *  This may turn on debug events, so it is similar to mtmsr. If the RST field isn't 0,
 *  it causes a reset. (PPC405 Core User's Manual, 3.1, and p. 10-10.)
 *
 *  arg[0] = pointer to source register
 *  arg[2] = page offset of the next instruction
 */
X(mtspr_dbcr0)
{
	CHECK_PRIVILEGE;
	cpu->cd.ppc.spr[SPR_DBCR0] = (uint32_t)reg(ic->arg[0]);

	if (cpu->cd.ppc.spr[SPR_DBCR0] & DBCR0_RST_MASK) {
		ppc405_reset(cpu, (cpu->cd.ppc.spr[SPR_DBCR0] &
		    DBCR0_RST_MASK) >> 28);
		return;
	}

	/*  (If it is traced already, then instr(trace) does this.)  */
	if (ppc_trace_bits(cpu) != 0) {
		cpu->pc = (cpu->pc & ~0xfff) + ic->arg[2];
		cpu->cd.ppc.next_ic = &instr(trace_call);
	}
}


/*
 *  mtcrf:  Move To Condition Register Fields
 *
 *  arg[0] = pointer to source register
 */
X(mtcrf)
{
	cpu->cd.ppc.cr &= ~ic->arg[1];
	cpu->cd.ppc.cr |= (reg(ic->arg[0]) & ic->arg[1]);
}


/*
 *  mulli:  Multiply Low Immediate.
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = int32_t immediate
 *  arg[2] = pointer to destination register rt
 */
X(mulli)
{
	reg(ic->arg[2]) = reg(ic->arg[0]) *
	    (MODE_uint_t)(int64_t)(int32_t)ic->arg[1];
}


/*
 *  Load/Store Multiple:
 *
 *  If there is an exception, then lmw changes no registers, so that it can be
 *  executed again.
 *
 *  If ra is one of the registers to be loaded, then this is an invalid form. The
 *  601 doesn't load it, and the 405 only does so if it is r31. (PowerPC 601 User's
 *  Manual, 3.5.5; PPC405 Core User's Manual, page 9-84.) XXX guess: the others are
 *  like the 601.
 *
 *  arg[0] = rs  (or rt for loads)  NOTE: not a pointer
 *  arg[1] = ptr to ra
 *  arg[2] = int32_t immediate offset
 */
X(lmw)
{
	MODE_uint_t addr = EA(reg(ic->arg[1]) + (int32_t)ic->arg[2]);
	unsigned char data[128], *d = data;
	int rt = ic->arg[0], len = 4 * (32 - rt), i;

	instr(sync_pc)(cpu, ic);
	if (ppc_alignment(cpu, addr, len, PPC_ACCESS_MULTIPLE))
		return;

	for (i = 0; i < len; i += 4)
		if (!ppc_data_access(cpu, addr + i, data + i, 4, MEM_READ)) {
			/*  exception  */
			if (!cpu->running)
				cpu->cd.ppc.next_ic = &nothing_call;
			return;
		}

	for (; rt <= 31; rt++, d += 4) {
		if (ic->arg[1] == (size_t)(&cpu->cd.ppc.gpr[rt]) &&
		    (rt != 31 || !(cpu->cd.ppc.cpu_type.flags & PPC_NOFP)))
			continue;
		if (cpu->byte_order == EMUL_BIG_ENDIAN)
			cpu->cd.ppc.gpr[rt] = ((uint32_t)d[0] << 24) +
			    (d[1] << 16) + (d[2] << 8) + d[3];
		else
			cpu->cd.ppc.gpr[rt] = ((uint32_t)d[3] << 24) +
			    (d[2] << 16) + (d[1] << 8) + d[0];
	}
}
X(stmw)
{
	MODE_uint_t addr = EA(reg(ic->arg[1]) + (int32_t)ic->arg[2]);
	unsigned char d[4];
	int rs = ic->arg[0];

	instr(sync_pc)(cpu, ic);
	if (ppc_alignment(cpu, addr, 4 * (32 - rs), PPC_ACCESS_MULTIPLE))
		return;

	while (rs <= 31) {
		uint32_t tmp = cpu->cd.ppc.gpr[rs];
		if (cpu->byte_order == EMUL_BIG_ENDIAN) {
			d[3] = tmp; d[2] = tmp >> 8;
			d[1] = tmp >> 16; d[0] = tmp >> 24;
		} else {
			d[0] = tmp; d[1] = tmp >> 8;
			d[2] = tmp >> 16; d[3] = tmp >> 24;
		}
		if (!ppc_data_access(cpu, addr, d, sizeof(d), MEM_WRITE)) {
			/*  exception  */
			if (!cpu->running)
				cpu->cd.ppc.next_ic = &nothing_call;
			return;
		}

		rs ++;
		addr += sizeof(uint32_t);
	}
}


/*
 *  Load/store string:
 *
 *  Each register has four bytes (in its low half, on a 64-bit CPU), and r0
 *  follows r31. A load changes no registers if there is an exception. A store may
 *  have written some of the bytes then. (PowerPC Programming Environments Manual,
 *  6.1.4.)
 *
 *  skip_ra and skip_rb are registers which aren't loaded, or -1.
 */
static void instr(set_string_registers)(struct cpu *cpu, const unsigned char *d,
	int rt, int nb, int skip_ra, int skip_rb)
{
	int i;

	/*  The bytes of the last register which aren't filled are cleared.
	    (Chapter 8, lswi.)  */
	for (i = 0; i < nb; i += 4) {
		uint32_t word = 0;
		int j;

		for (j = 0; j < 4 && i + j < nb; j++)
			word |= (uint32_t)d[i + j] << (24 - 8*j);
		if (rt != skip_ra && rt != skip_rb)
			cpu->cd.ppc.gpr[rt] = word;
		rt = (rt + 1) & 31;
	}
}
static void instr(load_string)(struct cpu *cpu, struct ppc_instr_call *ic,
	MODE_uint_t addr, int rt, int nb, int skip_ra, int skip_rb)
{
	unsigned char d[128];
	int i;

	instr(sync_pc)(cpu, ic);
	if (ppc_alignment(cpu, EA(addr), nb, PPC_ACCESS_STRING))
		return;

	for (i = 0; i < nb; i++)
		if (cpu->memory_rw(cpu, cpu->mem, EA(addr + i), &d[i], 1,
		    MEM_READ, CACHE_DATA) != MEMORY_ACCESS_OK) {
			/*  exception  */
			if (!cpu->running)
				cpu->cd.ppc.next_ic = &nothing_call;
			return;
		}

	instr(set_string_registers)(cpu, d, rt, nb, skip_ra, skip_rb);
}
static void instr(store_string)(struct cpu *cpu, struct ppc_instr_call *ic,
	MODE_uint_t addr, int rs, int nb)
{
	int i;

	instr(sync_pc)(cpu, ic);
	if (ppc_alignment(cpu, EA(addr), nb, PPC_ACCESS_STRING))
		return;

	for (i = 0; i < nb; i++) {
		unsigned char d = cpu->cd.ppc.gpr[(rs + i/4) & 31] >>
		    (24 - 8*(i & 3));

		if (cpu->memory_rw(cpu, cpu->mem, EA(addr + i), &d, 1,
		    MEM_WRITE, CACHE_DATA) != MEMORY_ACCESS_OK) {
			/*  exception  */
			if (!cpu->running)
				cpu->cd.ppc.next_ic = &nothing_call;
			return;
		}
	}
}


/*
 *  lswi, stswi:  Load/store string immediate
 *
 *  arg[0] = rs   (well, rt for lswi)
 *  arg[1] = ptr to ra (or ptr to zero)
 *  arg[2] = nb
 */
X(lswi)
{
	instr(load_string)(cpu, ic, reg(ic->arg[1]), ic->arg[0], ic->arg[2],
	    -1, -1);
}
X(stswi)
{
	instr(store_string)(cpu, ic, reg(ic->arg[1]), ic->arg[0], ic->arg[2]);
}


/*
 *  lswx, stswx:  Load/store string indexed. The number of bytes is in XER.
 *
 *  If it is zero, then there is no access, and no exception. (6.4.3.) The value of
 *  rt is undefined then; it isn't changed here.
 *
 *  If ra or rb is one of the registers to be loaded, then the result is undefined,
 *  or the instruction is illegal. The 601 and the 405 skip these registers. (601
 *  manual, page 10-110; 405 manual, page 9-87, which has the exception that the
 *  last register is always loaded; that isn't done here.) XXX guess: the others
 *  do so too.
 *
 *  arg[0] = copy of the instruction word
 */
X(lswx)
{
	uint32_t iw = ic->arg[0];
	int rt = (iw >> 21) & 31, ra = (iw >> 16) & 31, rb = (iw >> 11) & 31;

	instr(load_string)(cpu, ic, (ra == 0 ? 0 : cpu->cd.ppc.gpr[ra]) +
	    cpu->cd.ppc.gpr[rb], rt, cpu->cd.ppc.spr[SPR_XER] & 127,
	    ra == 0 ? -1 : ra, rb);
}
X(stswx)
{
	uint32_t iw = ic->arg[0];
	int rs = (iw >> 21) & 31, ra = (iw >> 16) & 31, rb = (iw >> 11) & 31;

	instr(store_string)(cpu, ic, (ra == 0 ? 0 : cpu->cd.ppc.gpr[ra]) +
	    cpu->cd.ppc.gpr[rb], rs, cpu->cd.ppc.spr[SPR_XER] & 127);
}


#ifdef MODE32
/*
 *  lscbx:  Load String and Compare Byte Indexed  (601 only)
 *
 *  This is like lswx, but it ends after a byte which is equal to XER[16-23]. If
 *  there is one, then XER[25-31] is set to the number of bytes which were loaded.
 *  Memory after that byte isn't accessed. (601 manual, page 10-106, and 3.5.6.)
 *
 *  XXX guess: the undefined values are those of lswx, i.e. the rest of the last
 *  register is cleared, and the ones after it aren't changed. CR0 is undefined if
 *  no bytes should be loaded; it is set as if there was no match.
 *
 *  arg[0] = copy of the instruction word
 */
X(lscbx)
{
	uint32_t iw = ic->arg[0], xer = cpu->cd.ppc.spr[SPR_XER];
	int rt = (iw >> 21) & 31, ra = (iw >> 16) & 31, rb = (iw >> 11) & 31;
	uint32_t addr = (ra == 0 ? 0 : cpu->cd.ppc.gpr[ra]) +
	    cpu->cd.ppc.gpr[rb];
	int n = 0, nb = xer & 127, match = 0;
	unsigned char d[128];

	instr(sync_pc)(cpu, ic);
	if (nb > 0 && ppc_direct_store(cpu, addr)) {
		ppc_dsi(cpu, addr, DSISR_INVRX);
		return;
	}
	if (ppc_alignment(cpu, addr, nb, PPC_ACCESS_LSCBX))
		return;

	while (n < nb && !match) {
		if (cpu->memory_rw(cpu, cpu->mem, EA(addr + n), &d[n], 1,
		    MEM_READ, CACHE_DATA) != MEMORY_ACCESS_OK) {
			/*  exception  */
			if (!cpu->running)
				cpu->cd.ppc.next_ic = &nothing_call;
			return;
		}
		match = d[n++] == ((xer >> 8) & 0xff);
	}

	instr(set_string_registers)(cpu, d, rt, n, ra == 0 ? -1 : ra, rb);
	cpu->cd.ppc.spr[SPR_XER] = (xer & ~127U) | n;
	if (iw & 1)
		instr(set_cr_field)(cpu, 28, match << 1 | xer >> 31);
}
#endif


/*
 *  Shifts, and, or, xor, etc.
 *
 *  arg[0] = pointer to source register rs
 *  arg[1] = pointer to source register rb
 *  arg[2] = pointer to destination register ra
 */
X(extsb) {
#ifdef MODE32
	reg(ic->arg[2]) = (int32_t)(int8_t)reg(ic->arg[0]);
#else
	reg(ic->arg[2]) = (int64_t)(int8_t)reg(ic->arg[0]);
#endif
}
DOT2(extsb)
X(extsh) {
#ifdef MODE32
	reg(ic->arg[2]) = (int32_t)(int16_t)reg(ic->arg[0]);
#else
	reg(ic->arg[2]) = (int64_t)(int16_t)reg(ic->arg[0]);
#endif
}
DOT2(extsh)
X(extsw) {
#ifdef MODE32
	/*  Never translated: a 32-bit CPU doesn't have this instruction.  */
#else
	reg(ic->arg[2]) = (int64_t)(int32_t)reg(ic->arg[0]);
#endif
}
DOT2(extsw)

/*
 *  The word shifts use the low 6 bits of rB as the shift count, so that all bits
 *  can be shifted out. On 64-bit CPUs, slw and srw clear the high 32 bits of ra,
 *  and sraw fills them with the sign bit. (PowerPC Programming Environments
 *  Manual, chapter 8.)
 */
X(slw)
{
	uint32_t tmp = reg(ic->arg[0]);
	int sh = reg(ic->arg[1]) & 63;
	reg(ic->arg[2]) = sh >= 32 ? 0 : (uint32_t)(tmp << sh);
}
DOT2(slw)
X(sld) {int sa = reg(ic->arg[1]) & 127;
	if (sa >= 64)	reg(ic->arg[2]) = 0;
	else reg(ic->arg[2]) = (uint64_t)reg(ic->arg[0]) << (sa & 63); }
DOT2(sld)
X(sraw)
{
	int32_t tmp = reg(ic->arg[0]);
	int sh = reg(ic->arg[1]) & 63;

	/*  Shifting by 31 leaves only sign bits; with a larger count, the sign
	    bit is shifted out too.  */
	int ca = tmp < 0 && (sh >= 32 ||
	    ((uint32_t)tmp & (((uint32_t)1 << sh) - 1)) != 0);

	cpu->cd.ppc.spr[SPR_XER] &= ~PPC_XER_CA;
	if (ca)
		cpu->cd.ppc.spr[SPR_XER] |= PPC_XER_CA;
	reg(ic->arg[2]) = (int64_t)(tmp >> (sh >= 32 ? 31 : sh));
}
DOT2(sraw)
X(srw)
{
	uint32_t tmp = reg(ic->arg[0]);
	int sh = reg(ic->arg[1]) & 63;
	reg(ic->arg[2]) = sh >= 32 ? 0 : tmp >> sh;
}
DOT2(srw)
X(and) {	reg(ic->arg[2]) = reg(ic->arg[0]) & reg(ic->arg[1]); }
DOT2(and)
X(nand) {	reg(ic->arg[2]) = ~(reg(ic->arg[0]) & reg(ic->arg[1])); }
DOT2(nand)
X(andc) {	reg(ic->arg[2]) = reg(ic->arg[0]) & (~reg(ic->arg[1])); }
DOT2(andc)
X(nor) {	reg(ic->arg[2]) = ~(reg(ic->arg[0]) | reg(ic->arg[1])); }
DOT2(nor)
X(mr) {		reg(ic->arg[2]) = reg(ic->arg[1]); }
X(or) {		reg(ic->arg[2]) = reg(ic->arg[0]) | reg(ic->arg[1]); }
DOT2(or)
X(orc) {	reg(ic->arg[2]) = reg(ic->arg[0]) | (~reg(ic->arg[1])); }
DOT2(orc)
X(xor) {	reg(ic->arg[2]) = reg(ic->arg[0]) ^ reg(ic->arg[1]); }
DOT2(xor)
X(eqv) {	reg(ic->arg[2]) = ~(reg(ic->arg[0]) ^ reg(ic->arg[1])); }
DOT2(eqv)


#ifndef MODE32
/*
 *  srd, srad[i], cntlzd:  64-bit CPUs only.
 *
 *  The low 7 bits of rB are the shift count, so that all bits can be shifted out.
 *  The carry doesn't depend on the mode. (PowerPC Programming Environments Manual,
 *  64-bit edition, chapter 8.)
 *
 *  The arguments are as above, except that arg[1] of sradi is the shift count.
 */
X(srd)
{
	int sh = reg(ic->arg[1]) & 127;
	reg(ic->arg[2]) = sh >= 64 ? 0 : reg(ic->arg[0]) >> sh;
}
DOT2(srd)
static void instr(shift_right_algebraic_doubleword)(struct cpu *cpu,
	struct ppc_instr_call *ic, int sh)
{
	int64_t tmp = reg(ic->arg[0]);

	/*  As in sraw:  */
	int ca = tmp < 0 && (sh >= 64 ||
	    ((uint64_t)tmp & (((uint64_t)1 << sh) - 1)) != 0);

	cpu->cd.ppc.spr[SPR_XER] &= ~PPC_XER_CA;
	if (ca)
		cpu->cd.ppc.spr[SPR_XER] |= PPC_XER_CA;
	reg(ic->arg[2]) = tmp >> (sh >= 64 ? 63 : sh);
}
X(srad)
{
	instr(shift_right_algebraic_doubleword)(cpu, ic,
	    reg(ic->arg[1]) & 127);
}
DOT2(srad)
X(sradi)
{
	instr(shift_right_algebraic_doubleword)(cpu, ic, ic->arg[1]);
}
DOT2(sradi)
X(cntlzd)
{
	uint64_t tmp = reg(ic->arg[0]);
	int i;

	for (i = 0; i < 64 && !(tmp >> 63); i++)
		tmp <<= 1;
	reg(ic->arg[2]) = i;
}
DOT2(cntlzd)
#endif


#ifdef MODE32
/*
 *  Shifts with MQ, and mask instructions:  601 only.
 *
 *  A shift is a rotation, and a mask which selects the bits that are still valid.
 *  Without a mask, the result is that of the rotation. The other bits of the
 *  result are zero, copies of the sign, or for shifts of more than 32 bits, those
 *  which a previous instruction left in MQ. Then, the rotated word is placed in MQ
 *  for the next one. (601 manual, table 3-9, and chapter 10.)
 *
 *  With a count of 32 or more in rB, slq, srq, and sraq have an empty mask. sle,
 *  sre etc. ignore that bit.
 *
 *  arg[0] = pointer to source register rs
 *  arg[1] = pointer to source register rb, or the count of sliq, slliq etc.
 *  arg[2] = pointer to destination register ra
 */
#define	PPC_MQ	((uint32_t)cpu->cd.ppc.spr[SPR_MQ])
static void instr(shift_left_mq)(struct cpu *cpu, struct ppc_instr_call *ic,
	int sh, uint32_t others)
{
	uint32_t rotated = instr(rotl32)(reg(ic->arg[0]), sh & 31);
	uint32_t mask = sh >= 32 ? 0 : 0xffffffffU << sh;

	reg(ic->arg[2]) = (rotated & mask) | (others & ~mask);
	cpu->cd.ppc.spr[SPR_MQ] = rotated;
}
static void instr(shift_right_mq)(struct cpu *cpu, struct ppc_instr_call *ic,
	int sh, uint32_t others)
{
	uint32_t rotated = instr(rotl32)(reg(ic->arg[0]), -sh & 31);
	uint32_t mask = sh >= 32 ? 0 : 0xffffffffU >> sh;

	reg(ic->arg[2]) = (rotated & mask) | (others & ~mask);
	cpu->cd.ppc.spr[SPR_MQ] = rotated;
}
static void instr(shift_right_algebraic_mq)(struct cpu *cpu,
	struct ppc_instr_call *ic, int sh)
{
	uint32_t s = reg(ic->arg[0]);
	uint32_t lost = sh >= 32 ? 0xffffffffU : ((uint32_t)1 << sh) - 1;

	cpu->cd.ppc.spr[SPR_XER] &= ~PPC_XER_CA;
	if (s >> 31 && s & lost)
		cpu->cd.ppc.spr[SPR_XER] |= PPC_XER_CA;
	instr(shift_right_mq)(cpu, ic, sh, s >> 31 ? 0xffffffffU : 0);
}
X(sle)   { instr(shift_left_mq)(cpu, ic, reg(ic->arg[1]) & 31, 0); }
X(sleq)  { instr(shift_left_mq)(cpu, ic, reg(ic->arg[1]) & 31, PPC_MQ); }
X(slq)   { instr(shift_left_mq)(cpu, ic, reg(ic->arg[1]) & 63, 0); }
X(sliq)  { instr(shift_left_mq)(cpu, ic, ic->arg[1], 0); }
X(slliq) { instr(shift_left_mq)(cpu, ic, ic->arg[1], PPC_MQ); }
X(sre)   { instr(shift_right_mq)(cpu, ic, reg(ic->arg[1]) & 31, 0); }
X(sreq)  { instr(shift_right_mq)(cpu, ic, reg(ic->arg[1]) & 31, PPC_MQ); }
X(srq)   { instr(shift_right_mq)(cpu, ic, reg(ic->arg[1]) & 63, 0); }
X(sriq)  { instr(shift_right_mq)(cpu, ic, ic->arg[1], 0); }
X(srliq) { instr(shift_right_mq)(cpu, ic, ic->arg[1], PPC_MQ); }
X(srea)  { instr(shift_right_algebraic_mq)(cpu, ic, reg(ic->arg[1]) & 31); }
X(sraq)  { instr(shift_right_algebraic_mq)(cpu, ic, reg(ic->arg[1]) & 63); }
X(sraiq) { instr(shift_right_algebraic_mq)(cpu, ic, ic->arg[1]); }
DOT2(sle)
DOT2(sleq)
DOT2(slq)
DOT2(sliq)
DOT2(slliq)
DOT2(sre)
DOT2(sreq)
DOT2(srq)
DOT2(sriq)
DOT2(srliq)
DOT2(srea)
DOT2(sraq)
DOT2(sraiq)

/*
 *  sllq, srlq:  These don't change MQ. With a count of 32 or more, the result is
 *  MQ, without the bits which the first 32 don't shift out.
 *
 *  (This is how table 3-9 in the 601 manual describes sllq. On page 10-164, there
 *  are words missing or wrong in both cases.)
 */
X(sllq)
{
	int sh = reg(ic->arg[1]) & 63;
	uint32_t mask = 0xffffffffU << (sh & 31);

	reg(ic->arg[2]) = sh >= 32 ? PPC_MQ & mask :
	    (reg(ic->arg[0]) << sh) | (PPC_MQ & ~mask);
}
DOT2(sllq)
X(srlq)
{
	int sh = reg(ic->arg[1]) & 63;
	uint32_t mask = 0xffffffffU >> (sh & 31);

	reg(ic->arg[2]) = sh >= 32 ? PPC_MQ & mask :
	    (reg(ic->arg[0]) >> sh) | (PPC_MQ & ~mask);
}
DOT2(srlq)

/*
 *  maskg:   Generate a mask from bit rs to bit rb. (On page 10-116 in the manual,
 *           the condition for a mask of 32 ones is misprinted; see table 3-8.)
 *  maskir:  Insert rs into ra, where the mask in rb is set.
 *  rrib:    Insert bit 0 of rs into ra, at bit rb.
 */
X(maskg)
{
	reg(ic->arg[2]) = instr(mask64)(32 + (reg(ic->arg[0]) & 31),
	    32 + (reg(ic->arg[1]) & 31));
}
DOT2(maskg)
X(maskir)
{
	uint32_t mask = reg(ic->arg[1]);
	reg(ic->arg[2]) = (reg(ic->arg[2]) & ~mask) | (reg(ic->arg[0]) & mask);
}
DOT2(maskir)
X(rrib)
{
	int sh = reg(ic->arg[1]) & 31;
	reg(ic->arg[2]) = (reg(ic->arg[2]) & ~(0x80000000U >> sh)) |
	    (reg(ic->arg[0]) & 0x80000000U) >> sh;
}
DOT2(rrib)
#endif


/*
 *  neg:
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to destination register rt
 */
X(neg) {	reg(ic->arg[1]) = -reg(ic->arg[0]); }
DOT1(neg)


/*
 *  mullw, mulhw[u], divw[u]:
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to source register rb
 *  arg[2] = pointer to destination register rt
 */
X(mullw)
{
	/*  On a 64-bit CPU, the result is the whole 64-bit product.  */
	int64_t product = (int64_t)(int32_t)reg(ic->arg[0])
	    * (int64_t)(int32_t)reg(ic->arg[1]);
	reg(ic->arg[2]) = product;
}
DOT2(mullw)
X(mulhw)
{
	int64_t sum;
	sum = (int64_t)(int32_t)reg(ic->arg[0])
	    * (int64_t)(int32_t)reg(ic->arg[1]);
	reg(ic->arg[2]) = sum >> 32;
}
DOT2(mulhw)
X(mulhwu)
{
	uint64_t sum;
	sum = (uint64_t)(uint32_t)reg(ic->arg[0])
	    * (uint64_t)(uint32_t)reg(ic->arg[1]);
	reg(ic->arg[2]) = sum >> 32;
}
DOT2(mulhwu)

/*
 *  The result of a division by zero, or of 0x80000000 / -1, is undefined, and
 *  neither causes an exception. (PowerPC Programming Environments Manual,
 *  chapter 8.)  XXX guess: it is zero.
 */
X(divw)
{
	int32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	int32_t sum;
	if (b == 0 || (a == INT32_MIN && b == -1))
		sum = 0;
	else
		sum = a / b;
	reg(ic->arg[2]) = (uint32_t)sum;
}
DOT2(divw)
X(divwu)
{
	uint32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	uint32_t sum;
	if (b == 0)
		sum = 0;
	else
		sum = a / b;
	reg(ic->arg[2]) = sum;
}
DOT2(divwu)


/*
 *  add:  Add.
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to source register rb
 *  arg[2] = pointer to destination register rt
 */
X(add)     { reg(ic->arg[2]) = reg(ic->arg[0]) + reg(ic->arg[1]); }
DOT2(add)


/*
 *  addc, adde, addme, addze:  Add carrying, extended, to -1, and to zero.
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to source register rb (addc and adde)
 *  arg[2] = pointer to destination register rt
 */
X(addc)
{
	instr(add_carrying)(cpu, ic, reg(ic->arg[0]), reg(ic->arg[1]), 0);
}
DOT2(addc)
X(adde)
{
	instr(add_carrying)(cpu, ic, reg(ic->arg[0]), reg(ic->arg[1]),
	    PPC_CARRY_IN);
}
DOT2(adde)
X(addme)
{
	instr(add_carrying)(cpu, ic, reg(ic->arg[0]), -1, PPC_CARRY_IN);
}
DOT2(addme)
X(addze)
{
	instr(add_carrying)(cpu, ic, reg(ic->arg[0]), 0, PPC_CARRY_IN);
}
DOT2(addze)


/*
 *  subf:  Subf, etc.
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to source register rb
 *  arg[2] = pointer to destination register rt
 */
X(subf)
{
	reg(ic->arg[2]) = reg(ic->arg[1]) - reg(ic->arg[0]);
}
DOT2(subf)
X(subfc)
{
	instr(add_carrying)(cpu, ic, ~reg(ic->arg[0]), reg(ic->arg[1]), 1);
}
DOT2(subfc)
X(subfe)
{
	instr(add_carrying)(cpu, ic, ~reg(ic->arg[0]), reg(ic->arg[1]),
	    PPC_CARRY_IN);
}
DOT2(subfe)
X(subfme)
{
	instr(add_carrying)(cpu, ic, ~reg(ic->arg[0]), -1, PPC_CARRY_IN);
}
DOT2(subfme)
X(subfze)
{
	instr(add_carrying)(cpu, ic, ~reg(ic->arg[0]), 0, PPC_CARRY_IN);
}
DOT2(subfze)


/*
 *  Set XER[OV] to ov. XER[SO] is sticky.
 */
static void instr(set_overflow)(struct cpu *cpu, int ov)
{
	cpu->cd.ppc.spr[SPR_XER] &= ~PPC_XER_OV;
	if (ov)
		cpu->cd.ppc.spr[SPR_XER] |= PPC_XER_OV | PPC_XER_SO;
}


/*
 *  Set XER[OV] if a + b + carry_in overflows, as a signed number. A 64-bit CPU in
 *  32-bit mode looks at the low 32 bits. (PowerPC Programming Environments
 *  Manual, 64-bit edition, 4.2.1.1 and table 2-6.)
 */
static void instr(sum_overflow)(struct cpu *cpu, MODE_uint_t a, MODE_uint_t b,
	int carry_in)
{
	MODE_uint_t sum = a + b + carry_in;

	/*  The sign of the sum differs from that of both a and b:  */
	uint64_t ov = (a ^ sum) & (b ^ sum);

#ifndef MODE32
	if (cpu->cd.ppc.msr & PPC_MSR_SF)
		ov >>= 32;
#endif
	instr(set_overflow)(cpu, ov >> 31 & 1);
}


/*
 *  addo etc.:  Add and subtract with the OE bit set.
 *
 *  The arguments are those of the instructions without it. XER[OV] is set first,
 *  since the destination register can be a source too. As above, to subtract is
 *  to add the complement, plus 1.
 */
#define	SUM_OE(n, a, b, carry_in)					\
	X(n ## o)							\
	{								\
		instr(sum_overflow)(cpu, a, b, carry_in);		\
		instr(n)(cpu, ic);					\
	}
SUM_OE(add, reg(ic->arg[0]), reg(ic->arg[1]), 0)
DOT2(addo)
SUM_OE(addc, reg(ic->arg[0]), reg(ic->arg[1]), 0)
DOT2(addco)
SUM_OE(adde, reg(ic->arg[0]), reg(ic->arg[1]), PPC_CARRY_IN)
DOT2(addeo)
SUM_OE(addme, reg(ic->arg[0]), -1, PPC_CARRY_IN)
DOT2(addmeo)
SUM_OE(addze, reg(ic->arg[0]), 0, PPC_CARRY_IN)
DOT2(addzeo)
SUM_OE(subf, ~reg(ic->arg[0]), reg(ic->arg[1]), 1)
DOT2(subfo)
SUM_OE(subfc, ~reg(ic->arg[0]), reg(ic->arg[1]), 1)
DOT2(subfco)
SUM_OE(subfe, ~reg(ic->arg[0]), reg(ic->arg[1]), PPC_CARRY_IN)
DOT2(subfeo)
SUM_OE(subfme, ~reg(ic->arg[0]), -1, PPC_CARRY_IN)
DOT2(subfmeo)
SUM_OE(subfze, ~reg(ic->arg[0]), 0, PPC_CARRY_IN)
DOT2(subfzeo)
SUM_OE(neg, ~reg(ic->arg[0]), 0, 1)
DOT1(nego)


/*
 *  mullwo, divwo, divwuo:  Multiply and divide with the OE bit set.
 *
 *  XER[OV] is set if the result doesn't fit into 32 bits, in both modes of a
 *  64-bit CPU, or if it is undefined (see divw). (4.2.1.1, and chapter 8.)
 */
X(mullwo)
{
	int64_t product = (int64_t)(int32_t)reg(ic->arg[0])
	    * (int64_t)(int32_t)reg(ic->arg[1]);
	instr(set_overflow)(cpu, product != (int32_t)product);
	instr(mullw)(cpu, ic);
}
DOT2(mullwo)
X(divwo)
{
	int32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	instr(set_overflow)(cpu, b == 0 || (a == INT32_MIN && b == -1));
	instr(divw)(cpu, ic);
}
DOT2(divwo)
X(divwuo)
{
	instr(set_overflow)(cpu, (uint32_t)reg(ic->arg[1]) == 0);
	instr(divwu)(cpu, ic);
}
DOT2(divwuo)


#ifndef MODE32
/*
 *  mulld, mulhd[u], divd[u]:  64-bit CPUs only.
 *
 *  The overflow is that of the 64-bit result, in both modes. The undefined results
 *  are the same as for words, see divw. (4.2.1.1, and chapter 8.)
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to source register rb
 *  arg[2] = pointer to destination register rt
 */
static uint64_t instr(multiply_high_signed)(uint64_t a, uint64_t b)
{
	uint64_t hi, lo;

	fp_multiply_64(a, b, &hi, &lo);

	/*  A negative factor was taken as one which is 2^64 larger:  */
	if (a >> 63)
		hi -= b;
	if (b >> 63)
		hi -= a;
	return hi;
}
X(mulld)
{
	reg(ic->arg[2]) = reg(ic->arg[0]) * reg(ic->arg[1]);
}
DOT2(mulld)
X(mulldo)
{
	uint64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);

	/*  The high half must be a copy of the sign bit:  */
	instr(set_overflow)(cpu, instr(multiply_high_signed)(a, b) !=
	    ((a * b) >> 63 ? ~(uint64_t)0 : 0));
	instr(mulld)(cpu, ic);
}
DOT2(mulldo)
X(mulhd)
{
	reg(ic->arg[2]) = instr(multiply_high_signed)(reg(ic->arg[0]),
	    reg(ic->arg[1]));
}
DOT2(mulhd)
X(mulhdu)
{
	uint64_t hi, lo;

	fp_multiply_64(reg(ic->arg[0]), reg(ic->arg[1]), &hi, &lo);
	reg(ic->arg[2]) = hi;
}
DOT2(mulhdu)
X(divd)
{
	int64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);

	reg(ic->arg[2]) = b == 0 || (a == INT64_MIN && b == -1) ? 0 : a / b;
}
DOT2(divd)
X(divdo)
{
	int64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);

	instr(set_overflow)(cpu, b == 0 || (a == INT64_MIN && b == -1));
	instr(divd)(cpu, ic);
}
DOT2(divdo)
X(divdu)
{
	uint64_t b = reg(ic->arg[1]);

	reg(ic->arg[2]) = b == 0 ? 0 : reg(ic->arg[0]) / b;
}
DOT2(divdu)
X(divduo)
{
	instr(set_overflow)(cpu, reg(ic->arg[1]) == 0);
	instr(divdu)(cpu, ic);
}
DOT2(divduo)
#endif


#ifdef MODE32
/*
 *  abs, nabs, doz, dozi, mul, div, divs, clcs:  601 only.  (601 manual, chapter 10.)
 *
 *  With Rc = 1, mul, div, and divs compare MQ with zero, i.e. the low half of the
 *  product, or the remainder.
 *
 *  arg[0] = pointer to source register ra
 *  arg[1] = pointer to source register rb, or the immediate value of dozi
 *  arg[2] = pointer to destination register rt
 */
#define DOTMQ(n) X(n ## _dot) { instr(n)(cpu,ic); update_cr0(cpu, PPC_MQ); }
X(abs)
{
	uint32_t a = reg(ic->arg[0]);
	reg(ic->arg[2]) = a >> 31 ? -a : a;
}
DOT2(abs)
X(abso)
{
	instr(set_overflow)(cpu, reg(ic->arg[0]) == 0x80000000);
	instr(abs)(cpu, ic);
}
DOT2(abso)
X(nabs)
{
	uint32_t a = reg(ic->arg[0]);
	reg(ic->arg[2]) = a >> 31 ? a : -a;
}
DOT2(nabs)
X(nabso)
{
	instr(set_overflow)(cpu, 0);
	instr(nabs)(cpu, ic);
}
DOT2(nabso)

/*  Difference or zero: b - a, or 0 if a > b. The difference isn't negative, so if
    its highest bit is set, then this is an overflow.  */
static uint32_t instr(difference_or_zero)(uint32_t a, uint32_t b)
{
	return (int32_t)a > (int32_t)b ? 0 : b - a;
}
X(doz)
{
	reg(ic->arg[2]) = instr(difference_or_zero)(reg(ic->arg[0]),
	    reg(ic->arg[1]));
}
DOT2(doz)
X(dozo)
{
	instr(set_overflow)(cpu, instr(difference_or_zero)(reg(ic->arg[0]),
	    reg(ic->arg[1])) >> 31);
	instr(doz)(cpu, ic);
}
DOT2(dozo)
X(dozi)
{
	reg(ic->arg[2]) = instr(difference_or_zero)(reg(ic->arg[0]),
	    ic->arg[1]);
}

/*  The product is in rt || MQ.  */
X(mul)
{
	int64_t product = (int64_t)(int32_t)reg(ic->arg[0])
	    * (int64_t)(int32_t)reg(ic->arg[1]);
	cpu->cd.ppc.spr[SPR_MQ] = (uint32_t)product;
	reg(ic->arg[2]) = (uint64_t)product >> 32;
}
DOTMQ(mul)
X(mulo)
{
	int64_t product = (int64_t)(int32_t)reg(ic->arg[0])
	    * (int64_t)(int32_t)reg(ic->arg[1]);
	instr(set_overflow)(cpu, product != (int32_t)product);
	instr(mul)(cpu, ic);
}
DOTMQ(mulo)

/*
 *  The quotient is placed in rt, and the remainder, which has the sign of the
 *  dividend, in MQ. This returns 1 if the quotient doesn't fit into rt.
 *
 *  If the dividend is -2^31 and the divisor -1, then the results are -2^31 and 0.
 *  They are undefined for other overflows. XXX guess: the results are the same
 *  ones. (The description of divs can be read like that.)
 */
static int instr(divide_mq)(struct cpu *cpu, struct ppc_instr_call *ic,
	int64_t dividend)
{
	int32_t divisor = reg(ic->arg[1]);
	int64_t quotient = INT64_MIN, remainder = 0;
	int overflow;

	if (divisor != 0 && !(dividend == INT64_MIN && divisor == -1)) {
		quotient = dividend / divisor;
		remainder = dividend % divisor;
	}
	overflow = quotient != (int32_t)quotient;
	cpu->cd.ppc.spr[SPR_MQ] = overflow ? 0 : (uint32_t)remainder;
	reg(ic->arg[2]) = overflow ? 0x80000000 : (uint32_t)quotient;
	return overflow;
}
#define	DIVIDEND_MQ	((int64_t)((uint64_t)reg(ic->arg[0]) << 32 | PPC_MQ))
X(div)
{
	instr(divide_mq)(cpu, ic, DIVIDEND_MQ);
}
DOTMQ(div)
X(divo)
{
	instr(set_overflow)(cpu, instr(divide_mq)(cpu, ic, DIVIDEND_MQ));
}
DOTMQ(divo)
X(divs)
{
	instr(divide_mq)(cpu, ic, (int32_t)reg(ic->arg[0]));
}
DOTMQ(divs)
X(divso)
{
	instr(set_overflow)(cpu, instr(divide_mq)(cpu, ic,
	    (int32_t)reg(ic->arg[0])));
}
DOTMQ(divso)

/*  Cache Line Compute Size: 64 for all the defined values of ra, and undefined for
    the others. CR0 is undefined if Rc = 1; it isn't changed here. (Page 10-24.)  */
X(clcs)
{
	reg(ic->arg[2]) = 64;
}
#endif


/*
 *  ori, xori etc.:
 *
 *  arg[0] = pointer to source uint64_t
 *  arg[1] = immediate value (uint32_t or larger)
 *  arg[2] = pointer to destination uint64_t
 */
X(ori)  { reg(ic->arg[2]) = reg(ic->arg[0]) | (uint32_t)ic->arg[1]; }
X(xori) { reg(ic->arg[2]) = reg(ic->arg[0]) ^ (uint32_t)ic->arg[1]; }


/*  For loads and stores in little-endian byte order:  */
static void instr(reverse_bytes)(unsigned char *data, int len)
{
	int i;

	for (i = 0; i < len / 2; i++) {
		unsigned char tmp = data[i];
		data[i] = data[len - 1 - i];
		data[len - 1 - i] = tmp;
	}
}


#include "tmp_ppc_loadstore.c"


/*  The functions in tmp_ppc_loadstore.c. The index is size + 4*zero + 8*load, and
    then + 32*update, or + 16*update for the indexed ones:  */
#undef	LOADSTORE
#undef	LOADSTORE_INDEXED
#ifdef MODE32
#define	LOADSTORE		ppc32_loadstore
#define	LOADSTORE_INDEXED	ppc32_loadstore_indexed
#else
#define	LOADSTORE		ppc_loadstore
#define	LOADSTORE_INDEXED	ppc_loadstore_indexed
#endif


/*
 *  Load/Store Floating-point Single or Double precision:
 *
 *  lfs[u][x], lfd[u][x], stfs[u][x], stfd[u][x]
 *
 *  f does the access. If it fails, then neither the target register nor the base
 *  register is changed.
 *
 *  offset is what is added to the base register.
 */
static int instr(fp_alignment)(struct cpu *cpu, struct ppc_instr_call *ic,
	MODE_uint_t offset, int len)
{
	MODE_uint_t addr = EA(reg(ic->arg[1]) + offset);

	/*  Quick check. An aligned access only causes an exception in a segment
	    with T = 1 on the 601.  */
	if (!(addr & 3) && !(cpu->cd.ppc.cpu_type.flags & PPC_601))
		return 0;

	instr(sync_pc)(cpu, ic);
	return ppc_alignment(cpu, addr, len, PPC_ACCESS_FP);
}
static void instr(load_single)(struct cpu *cpu, struct ppc_instr_call *ic,
	void (*f)(struct cpu *, struct ppc_instr_call *), MODE_uint_t offset)
{
	/*  Sync. PC in case of an exception, and remember it:  */
	uint64_t old_pc, low_pc = ((size_t)ic - (size_t)
	    cpu->cd.ppc.cur_ic_page) / sizeof(struct ppc_instr_call);
	old_pc = cpu->pc = (cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1) <<
	    PPC_INSTR_ALIGNMENT_SHIFT)) + (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	if (!(cpu->cd.ppc.msr & PPC_MSR_FP)) {
		ppc_exception(cpu, PPC_EXCEPTION_FPU);
		return;
	}
	if (instr(fp_alignment)(cpu, ic, offset, 4))
		return;

	/*  Perform a 32-bit load:  */
	f(cpu, ic);

	if (old_pc == cpu->pc) {
		/*  The load succeeded. Let's convert the value:  */
		(*(uint64_t *)ic->arg[0]) =
		    ppc_fp_single_to_double(*(uint64_t *)ic->arg[0]);
	}
}
static void instr(store_single)(struct cpu *cpu, struct ppc_instr_call *ic,
	void (*f)(struct cpu *, struct ppc_instr_call *), MODE_uint_t offset)
{
	uint64_t *old_arg0 = (uint64_t *) ic->arg[0];
	uint64_t tmp_val;

	CHECK_FOR_FPU_EXCEPTION;
	if (instr(fp_alignment)(cpu, ic, offset, 4))
		return;

	tmp_val = ppc_fp_double_to_single(*old_arg0);

	ic->arg[0] = (size_t)&tmp_val;

	/*  Perform a 32-bit store:  */
	f(cpu, ic);

	ic->arg[0] = (size_t)old_arg0;
}
static void instr(loadstore_double)(struct cpu *cpu, struct ppc_instr_call *ic,
	void (*f)(struct cpu *, struct ppc_instr_call *), MODE_uint_t offset)
{
	CHECK_FOR_FPU_EXCEPTION;
	if (instr(fp_alignment)(cpu, ic, offset, 8))
		return;
	f(cpu, ic);
}
#undef	FP_IMM
#undef	FP_INDEXED
#define	FP_IMM(name, kind, nr)						\
	X(name) { instr(kind)(cpu, ic, LOADSTORE[nr],			\
	    (int32_t)ic->arg[2]); }
#define	FP_INDEXED(name, kind, nr)					\
	X(name) { instr(kind)(cpu, ic, LOADSTORE_INDEXED[nr],		\
	    reg(ic->arg[2])); }
FP_IMM(lfs, load_single, 2 + 4 + 8)
FP_IMM(lfsu, load_single, 2 + 4 + 8 + 32)
FP_INDEXED(lfsx, load_single, 2 + 4 + 8)
FP_INDEXED(lfsux, load_single, 2 + 4 + 8 + 16)
FP_IMM(lfd, loadstore_double, 3 + 4 + 8)
FP_IMM(lfdu, loadstore_double, 3 + 4 + 8 + 32)
FP_INDEXED(lfdx, loadstore_double, 3 + 4 + 8)
FP_INDEXED(lfdux, loadstore_double, 3 + 4 + 8 + 16)
FP_IMM(stfs, store_single, 2 + 4)
FP_IMM(stfsu, store_single, 2 + 4 + 32)
FP_INDEXED(stfsx, store_single, 2 + 4)
FP_INDEXED(stfsux, store_single, 2 + 4 + 16)
FP_IMM(stfd, loadstore_double, 3 + 4)
FP_IMM(stfdu, loadstore_double, 3 + 4 + 32)
FP_INDEXED(stfdx, loadstore_double, 3 + 4)
FP_INDEXED(stfdux, loadstore_double, 3 + 4 + 16)


/*
 *  stfiwx:  Store Floating-point as Integer Word Indexed
 *
 *  This is the low half of the register, without any conversion.
 */
X(stfiwx)
{
	CHECK_FOR_FPU_EXCEPTION;
	if (instr(fp_alignment)(cpu, ic, reg(ic->arg[2]), 4))
		return;
	LOADSTORE_INDEXED[2 + 4](cpu, ic);
}


/*
 *  lvx, stvx:  Vector (16-byte) load/store  (slow implementation)
 *
 *  The low 4 bits of the address are ignored.
 *
 *  arg[0] = v-register nr of rs
 *  arg[1] = pointer to ra
 *  arg[2] = pointer to rb
 */
X(lvx)
{
	MODE_uint_t addr = EA(reg(ic->arg[1]) + reg(ic->arg[2]));
	uint8_t data[16];
	uint64_t hi, lo;
	int rs = ic->arg[0];

	CHECK_FOR_VEC_EXCEPTION;

	addr &= ~(MODE_uint_t)15;
	instr(sync_pc)(cpu, ic);
	if (cpu->memory_rw(cpu, cpu->mem, addr, data, sizeof(data),
	    MEM_READ, CACHE_DATA) != MEMORY_ACCESS_OK) {
		/*  exception  */
		if (!cpu->running)
			cpu->cd.ppc.next_ic = &nothing_call;
		return;
	}

	hi = ((uint64_t)data[0] << 56) +
	     ((uint64_t)data[1] << 48) +
	     ((uint64_t)data[2] << 40) +
	     ((uint64_t)data[3] << 32) +
	     ((uint64_t)data[4] << 24) +
	     ((uint64_t)data[5] << 16) +
	     ((uint64_t)data[6] << 8) +
	     ((uint64_t)data[7]);
	lo = ((uint64_t)data[8] << 56) +
	     ((uint64_t)data[9] << 48) +
	     ((uint64_t)data[10] << 40) +
	     ((uint64_t)data[11] << 32) +
	     ((uint64_t)data[12] << 24) +
	     ((uint64_t)data[13] << 16) +
	     ((uint64_t)data[14] << 8) +
	     ((uint64_t)data[15]);

	cpu->cd.ppc.vr_hi[rs] = hi; cpu->cd.ppc.vr_lo[rs] = lo;
}
X(stvx)
{
	uint8_t data[16];
	MODE_uint_t addr = EA(reg(ic->arg[1]) + reg(ic->arg[2]));
	int rs = ic->arg[0];
	uint64_t hi = cpu->cd.ppc.vr_hi[rs], lo = cpu->cd.ppc.vr_lo[rs];

	CHECK_FOR_VEC_EXCEPTION;

	data[0] = hi >> 56;
	data[1] = hi >> 48;
	data[2] = hi >> 40;
	data[3] = hi >> 32;
	data[4] = hi >> 24;
	data[5] = hi >> 16;
	data[6] = hi >> 8;
	data[7] = hi;
	data[8] = lo >> 56;
	data[9] = lo >> 48;
	data[10] = lo >> 40;
	data[11] = lo >> 32;
	data[12] = lo >> 24;
	data[13] = lo >> 16;
	data[14] = lo >> 8;
	data[15] = lo;

	addr &= ~(MODE_uint_t)15;
	instr(sync_pc)(cpu, ic);
	if (cpu->memory_rw(cpu, cpu->mem, addr, data, sizeof(data),
	    MEM_WRITE, CACHE_DATA) != MEMORY_ACCESS_OK && !cpu->running)
		cpu->cd.ppc.next_ic = &nothing_call;
}


/*
 *  vxor:  Vector (16-byte) XOR
 *
 *  arg[0] = v-register nr of source 1
 *  arg[1] = v-register nr of source 2
 *  arg[2] = v-register nr of destination
 */
X(vxor)
{
	CHECK_FOR_VEC_EXCEPTION;

	cpu->cd.ppc.vr_hi[ic->arg[2]] =
	    cpu->cd.ppc.vr_hi[ic->arg[0]] ^ cpu->cd.ppc.vr_hi[ic->arg[1]];
	cpu->cd.ppc.vr_lo[ic->arg[2]] =
	    cpu->cd.ppc.vr_lo[ic->arg[0]] ^ cpu->cd.ppc.vr_lo[ic->arg[1]];
}


/*
 *  tlbia:  TLB invalidate all
 */
X(tlbia)
{
	CHECK_PRIVILEGE;
	debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ tlbia ]\n");
	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		int i;

		/*  405: only the V bits are changed. (Its manual, 7.5.3.)  */
		for (i = 0; i < PPC405_TLB_ENTRIES; i++)
			cpu->cd.ppc.tlb405[i].hi &= ~PPC405_TLBHI_V;
	}
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*
 *  tlbsync etc.:  Nothing is done, except for the check
 */
X(nop_supervisor)
{
	CHECK_PRIVILEGE;
}


/*
 *  mfdcr, mtdcr:  Move From/To Device Control Register  (405 only)
 *
 *  These registers are not in the core, but in the devices of a system on a chip,
 *  so what they do depends on that. (PPC405 Core User's Manual, 2.3.6.) No such
 *  devices are emulated. XXX guess: a register is just what was written to it.
 *
 *  arg[0] = pointer to the general purpose register
 *  arg[1] = number of the DCR
 */
X(mfdcr)
{
	CHECK_PRIVILEGE;
	reg(ic->arg[0]) = cpu->cd.ppc.dcr[ic->arg[1]];
}
X(mtdcr)
{
	CHECK_PRIVILEGE;
	cpu->cd.ppc.dcr[ic->arg[1]] = reg(ic->arg[0]);
}


/*
 *  tlbie:  TLB invalidate
 *
 *  On a 32-bit CPU, the TLB entries are selected by EA[4-19], so the segment doesn't
 *  matter. (PowerPC Programming Environments Manual, 32-bit edition, page 8-213.)
 */
X(tlbie)
{
	CHECK_PRIVILEGE;
	/*  debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ tlbie ]\n");  */
	if (cpu->cd.ppc.cpu_type.flags & PPC_603)
		ppc603_tlb_invalidate(cpu, reg(ic->arg[0]));
#ifdef MODE32
	{
		uint32_t i, addr = reg(ic->arg[0]) & 0x0ffff000;

		for (i = 0; i < 16; i++)
			cpu->invalidate_translation_caches(cpu, i << 28 | addr,
			    INVALIDATE_VADDR);
	}
#else
	cpu->invalidate_translation_caches(cpu, EA(reg(ic->arg[0])),
	    INVALIDATE_VADDR);
#endif
}


/*
 *  sc: Syscall.
 */
X(sc)
{
	/*  Synchronize the PC (pointing to _after_ this instruction)  */
	cpu->pc = (cpu->pc & ~0xfff) + ic->arg[1];

	ppc_exception(cpu, PPC_EXCEPTION_SC);

	/*  601: The low half of the instruction is in the high half of SRR1. The
	    LK bit works as in a branch. (PowerPC 601 User's Manual, 5.4.11, and
	    the instruction's description in chapter 10.)  */
	if (cpu->cd.ppc.cpu_type.flags & PPC_601) {
		cpu->cd.ppc.spr[SPR_SRR1] &= 0xffff;
		cpu->cd.ppc.spr[SPR_SRR1] |= (uint32_t)ic->arg[2] << 16;
		if (ic->arg[2] & 1)
			cpu->cd.ppc.spr[SPR_LR] = cpu->cd.ppc.spr[SPR_SRR0];
	}

	/*  This caused an update to the PC register, so there is no need
	    to worry about the next instruction being an end_of_page.  */
}


/*
 *  openfirmware:
 */
X(openfirmware)
{
	of_emul(cpu);

	cpu->pc = EA(cpu->cd.ppc.spr[SPR_LR]);
	if (cpu->machine->show_trace_tree)
		cpu_functioncall_trace_return(cpu);

	quick_pc_to_pointers(cpu);

	if (!cpu->running) {
		cpu->n_translated_instrs --;
		cpu->cd.ppc.next_ic = &nothing_call;
	}
}


/*
 *  tlbsx[.]:  TLB Search Indexed  (405 only)
 *  tlbre:  TLB Read Entry
 *  tlbwe:  TLB Write Entry
 *
 *  The WS field, where other instructions have rb, selects the high (0) or low
 *  (1) half of the entry. TID is in the PID register. (PPC405 Core User's Manual,
 *  7.5 and pages 9-184 to 9-189.)
 *
 *  XXX guess: only the lowest bit of WS matters. If tlbsx finds nothing, then rt
 *  isn't changed.
 *
 *  arg[0] = copy of the instruction word
 */
X(tlbsx)
{
	uint32_t iw = ic->arg[0];
	int rt = (iw >> 21) & 31, ra = (iw >> 16) & 31, rb = (iw >> 11) & 31, i;

	CHECK_PRIVILEGE;
	i = ppc405_tlb_lookup(cpu, (ra == 0? 0 : cpu->cd.ppc.gpr[ra]) +
	    cpu->cd.ppc.gpr[rb]);
	if (i >= 0)
		cpu->cd.ppc.gpr[rt] = i;
	if (iw & 1) {
		cpu->cd.ppc.cr &= 0x0fffffff;
		if (i >= 0)
			cpu->cd.ppc.cr |= 0x20000000;
		if (cpu->cd.ppc.spr[SPR_XER] & PPC_XER_SO)
			cpu->cd.ppc.cr |= 0x10000000;
	}
}
X(tlbre)
{
	uint32_t iw = ic->arg[0];
	int rt = (iw >> 21) & 31, ra = (iw >> 16) & 31;
	struct ppc405_tlb_entry *e;

	CHECK_PRIVILEGE;
	e = &cpu->cd.ppc.tlb405[cpu->cd.ppc.gpr[ra] & (PPC405_TLB_ENTRIES-1)];
	if (iw & 0x800) {
		cpu->cd.ppc.gpr[rt] = e->lo;
		return;
	}
	cpu->cd.ppc.gpr[rt] = e->hi;
	if (cpu->cd.ppc.spr[SPR_PID] != e->tid) {
		cpu->cd.ppc.spr[SPR_PID] = e->tid;
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	}
}
X(tlbwe)
{
	uint32_t iw = ic->arg[0];
	int rs = (iw >> 21) & 31, ra = (iw >> 16) & 31;
	struct ppc405_tlb_entry *e;

	CHECK_PRIVILEGE;
	e = &cpu->cd.ppc.tlb405[cpu->cd.ppc.gpr[ra] & (PPC405_TLB_ENTRIES-1)];
	if (iw & 0x800)
		e->lo = cpu->cd.ppc.gpr[rs];
	else {
		e->hi = cpu->cd.ppc.gpr[rs] & PPC405_TLBHI_MASK;
		e->tid = cpu->cd.ppc.spr[SPR_PID];
	}
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*
 *  dcread:  Data Cache Read  (405 only)
 *
 *  The address must be word-aligned. (PPC405 Core User's Manual, table 5-10.)
 *  There is no cache. XXX guess: rt is 0.
 *
 *  arg[0] = copy of the instruction word
 */
X(dcread)
{
	uint32_t iw = ic->arg[0];
	int rt = (iw >> 21) & 31, ra = (iw >> 16) & 31, rb = (iw >> 11) & 31;
	uint32_t addr = (ra == 0? 0 : cpu->cd.ppc.gpr[ra]) +
	    cpu->cd.ppc.gpr[rb];

	CHECK_PRIVILEGE;
	instr(sync_pc)(cpu, ic);
	if (addr & 3)
		ppc_alignment_exception(cpu, addr);
	else
		cpu->cd.ppc.gpr[rt] = 0;
}


/*
 *  tlbli:  Load Instruction TLB Entry  (603 only)
 *  tlbld:  Load Data TLB Entry  (603 only)
 *
 *  arg[0] = ptr to rb
 */
X(tlbli)
{
	CHECK_PRIVILEGE;
	ppc603_tlb_load(cpu, reg(ic->arg[0]), 1);
}
X(tlbld)
{
	CHECK_PRIVILEGE;
	ppc603_tlb_load(cpu, reg(ic->arg[0]), 0);
}


/*****************************************************************************/


X(end_of_page)
{
	/*  Update the PC:  (offset 0, but on the next page)  */
	cpu->pc &= ~((PPC_IC_ENTRIES_PER_PAGE-1) << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->pc = EA(cpu->pc +
	    (PPC_IC_ENTRIES_PER_PAGE << PPC_INSTR_ALIGNMENT_SHIFT));

	/*  Find the new physical page and update the translation pointers:  */
	quick_pc_to_pointers(cpu);

	/*  end_of_page doesn't count as an executed instruction:  */
	cpu->n_translated_instrs --;
}


/*****************************************************************************/


#ifndef MODE32
/*
 *  ppc_has_instruction():
 *
 *  Tells whether an instruction which to_be_translated doesn't know exists on
 *  the emulated CPU. If so, then it is something that should be implemented, and
 *  the emulation stops, which shows it to the user. Otherwise, it causes a
 *  Program exception, as on a real CPU.
 *
 *  Only instructions which can get here are listed. The sources are:
 *
 *	The Programming Environments Manuals: 4.1.3 (illegal and reserved
 *	instructions), and appendix A (all opcodes), of the 32-bit and the 64-bit
 *	edition; appendix A of the one for AltiVec.
 *	PowerPC 601 RISC Microprocessor User's Manual, tables 10-6 and 10-8
 *	(instructions which it doesn't have).
 *	PowerPC 405 Embedded Processor Core User's Manual, table A-2.
 *
 *  In doubt, this returns 1.
 */
static int ppc_has_instruction(struct cpu *cpu, uint32_t iword)
{
	struct ppc_cpu_type_def *type = &cpu->cd.ppc.cpu_type;
	int is_405 = type->flags & PPC_NOFP;
	int xo = (iword >> 1) & 1023;

	switch (iword >> 26) {

	case 4:			/*  AltiVec, or the 405's multiply-add  */
		return type->altivec || is_405;

	case 31:
		switch (xo) {

		case PPC_31_LVSL: case PPC_31_LVEBX: case PPC_31_LVSR:
		case PPC_31_LVEHX: case PPC_31_LVEWX: case PPC_31_STVEBX:
		case PPC_31_STVEHX: case PPC_31_STVEWX:
			return type->altivec;
		}
		return 0;
	}

	return 0;
}


/*
 *  ppc_unimplemented_altivec_instr():
 *
 *  Returns 1 for AltiVec instructions which aren't implemented. They should still
 *  cause the exception if MSR[VEC] is 0, so that an operating system can turn it
 *  on, or start without it. (AltiVec Technology Programming Environments Manual,
 *  5.4.)
 *
 *  XXX guess: undefined instructions with primary opcode 4 are included.
 */
static int ppc_unimplemented_altivec_instr(struct cpu *cpu, uint32_t iword)
{
	if (!cpu->cd.ppc.cpu_type.altivec)
		return 0;
	if (iword >> 26 == 4)
		return 1;
	if (iword >> 26 != PPC_HI6_31)
		return 0;

	switch ((iword >> 1) & 1023) {
	case PPC_31_LVSL: case PPC_31_LVEBX: case PPC_31_LVSR:
	case PPC_31_LVEHX: case PPC_31_LVEWX: case PPC_31_STVEBX:
	case PPC_31_STVEHX: case PPC_31_STVEWX:
		return 1;
	}
	return 0;
}


/*
 *  ppc_spr_access():
 *
 *  Tells what an mfspr, or mtspr if write is true, does with an SPR number on the
 *  emulated CPU. The sources are:
 *
 *	405: PPC405 Core User's Manual, table 2-1. Other numbers are invalid forms,
 *	which are executed, with an undefined result. (9.2.) XXX guess: they do
 *	nothing.
 *
 *	601: PowerPC 601 User's Manual, page 10-125 (mfspr) and 10-136 (mtspr).
 *	Other numbers do nothing.
 *
 *	750: MPC750 User's Manual, tables 2-48 and 2-49. Other numbers are illegal.
 *	(2.3.2.4.3.)
 *
 *	XXX guess: All others have everything, except for the registers which only
 *	the 601 has, which are illegal.
 *
 *  Numbers which the CPU doesn't have still cause a privileged instruction
 *  exception in user mode, if they are in the range for the supervisor.
 */
#define	SPR_ACCESS_OK		0
#define	SPR_ACCESS_NOP		1
#define	SPR_ACCESS_ILLEGAL	2
static int ppc_spr_access(struct cpu *cpu, int spr, int write)
{
	static const struct { int16_t first, last; } sprs_405[] = {
		{ 1, 1 }, { 8, 9 }, { 26, 27 }, { 0x100, 0x100 },
		{ 0x104, 0x107 }, { 0x110, 0x117 }, { 0x11c, 0x11d },
		{ 0x11f, 0x11f }, { 0x3b0, 0x3bd }, { 0x3d3, 0x3df },
		{ 0x3f0, 0x3f0 }, { 0x3f2, 0x3f2 }, { 0x3f4, 0x3f7 },
		{ 0x3fa, 0x3fb }, { -1, -1 }
	}, sprs_601[] = {
		{ 0, 1 }, { 4, 6 }, { 8, 9 }, { 18, 22 }, { 25, 27 },
		{ 272, 275 }, { 282, 282 }, { 287, 287 }, { 528, 535 },
		{ 1008, 1010 }, { 1013, 1013 }, { 1023, 1023 }, { -1, -1 }
	}, sprs_750[] = {
		{ 1, 1 }, { 8, 9 }, { 18, 19 }, { 22, 22 }, { 25, 27 },
		{ 268, 269 }, { 272, 275 }, { 282, 282 }, { 284, 285 },
		{ 287, 287 }, { 528, 543 }, { 936, 942 }, { 952, 958 },
		{ 1008, 1010 }, { 1013, 1013 }, { 1017, 1017 },
		{ 1019, 1022 }, { -1, -1 }
	}, *sprs;
	struct ppc_cpu_type_def *type = &cpu->cd.ppc.cpu_type;
	int i, otherwise = SPR_ACCESS_NOP;

	/*  PVR is read-only:  */
	if (write && spr == SPR_PVR)
		return SPR_ACCESS_NOP;

	if (type->flags & PPC_NOFP) {
		/*  USPRG1.. (as the user reads SPRG4 to SPRG7):  */
		if (write && spr >= 0x104 && spr <= 0x107)
			return SPR_ACCESS_NOP;
		sprs = sprs_405;
	} else if (type->flags & PPC_601) {
		/*  RTCU, RTCL, and DEC are written with 20 to 22:  */
		if (write && spr >= 4 && spr <= 6)
			return SPR_ACCESS_NOP;
		sprs = sprs_601;
	} else if (type->pvr >> 16 == 0x0008) {
		/*  UMMCR0 etc. are read-only copies. HID1 is read-only too.  */
		if (write && spr >= 936 && spr <= 942)
			return SPR_ACCESS_ILLEGAL;
		if (write && spr == 1009)
			return SPR_ACCESS_NOP;
		sprs = sprs_750;
		otherwise = SPR_ACCESS_ILLEGAL;
	} else
		return spr == 0 || (spr >= 4 && spr <= 6) || spr == 20 ||
		    spr == 21? SPR_ACCESS_ILLEGAL : SPR_ACCESS_OK;

	for (i = 0; sprs[i].first >= 0; i++)
		if (spr >= sprs[i].first && spr <= sprs[i].last)
			return SPR_ACCESS_OK;
	return otherwise;
}


/*
 *  ppc_spr_storage():
 *
 *  The number of the register that an SPR number means, since some registers have
 *  a second number for reading in user mode, or for writing the time base.
 */
static int ppc_spr_storage(struct cpu *cpu, int spr)
{
	int flags = cpu->cd.ppc.cpu_type.flags;

	if (flags & PPC_601 && spr >= 4 && spr <= 6)
		return spr + 16;	/*  RTCU, RTCL, DEC  */
	if (flags & PPC_NOFP && spr >= 0x104 && spr <= 0x107)
		return spr + 16;	/*  SPRG4 to SPRG7  */
	if (spr == TBR_TBL || spr == TBR_TBU)
		return spr + 16;
	if (cpu->cd.ppc.cpu_type.pvr >> 16 == 0x0008 && spr >= 936 && spr <= 942)
		return spr + 16;	/*  UMMCR0 etc.  */
	return spr;
}
#endif


/*
 *  ppc_instr_to_be_translated():
 *
 *  Translate an instruction word into a ppc_instr_call. ic is filled in with
 *  valid data for the translated instruction, or a "nothing" instruction if
 *  there was a translation failure. The newly translated instruction is then
 *  executed.
 */
X(to_be_translated)
{
	uint64_t addr, low_pc, tmp_addr;
	uint32_t iword, mask;
	unsigned char *page;
	unsigned char ib[4];
	const int is_405 = cpu->cd.ppc.cpu_type.flags & PPC_NOFP;
	const int is_601 = cpu->cd.ppc.cpu_type.flags & PPC_601;
	const int is_750 = cpu->cd.ppc.cpu_type.pvr >> 16 == 0x0008;
	int main_opcode, rt, rs, ra, rb, rc, aa_bit, l_bit, lk_bit, spr, sh,
	    xo, imm, load, size, update, zero, bf, bo, bi, bh,
	    bfa, fp, byterev, nb, mb, me;
	void (*samepage_function)(struct cpu *, struct ppc_instr_call *);
	void (*rc_f)(struct cpu *, struct ppc_instr_call *);

	/*  Figure out the (virtual) address of the instruction:  */
	low_pc = ((size_t)ic - (size_t)cpu->cd.ppc.cur_ic_page)
	    / sizeof(struct ppc_instr_call);
	addr = cpu->pc & ~((PPC_IC_ENTRIES_PER_PAGE-1)
	    << PPC_INSTR_ALIGNMENT_SHIFT);
	addr += (low_pc << PPC_INSTR_ALIGNMENT_SHIFT);
	cpu->pc = addr;
	addr &= ~((1 << PPC_INSTR_ALIGNMENT_SHIFT) - 1);

	/*  Read the instruction word from memory:  */
	{
		int byte_swap, addr_xor;
		uint64_t fetch_addr;

		ppc_le_instr_params(cpu, &byte_swap, &addr_xor);
		fetch_addr = addr ^ (uint64_t) addr_xor;

#ifdef MODE32
		page = cpu->cd.ppc.host_load[((uint32_t)fetch_addr) >> 12];
#else
		{
			const uint32_t mask1 = (1 << DYNTRANS_L1N) - 1;
			const uint32_t mask2 = (1 << DYNTRANS_L2N) - 1;
			const uint32_t mask3 = (1 << DYNTRANS_L3N) - 1;
			uint32_t x1 = (fetch_addr >> (64-DYNTRANS_L1N)) & mask1;
			uint32_t x2 = (fetch_addr >> (64-DYNTRANS_L1N-
			    DYNTRANS_L2N)) & mask2;
			uint32_t x3 = (fetch_addr >> (64-DYNTRANS_L1N-
			    DYNTRANS_L2N-DYNTRANS_L3N)) & mask3;
			struct DYNTRANS_L2_64_TABLE *l2 = cpu->cd.ppc.l1_64[x1];
			struct DYNTRANS_L3_64_TABLE *l3 = l2->l3[x2];
			page = l3->host_load[x3];
		}
#endif

		if (page != NULL) {
			memcpy(ib, page + (fetch_addr & 0xfff), sizeof(ib));
		} else {
			/*  Read-ahead just ends where there is no translation,
			    since the program may never go there:  */
			if (cpu->translation_readahead && !cpu->translate_v2p(
			    cpu, fetch_addr, &tmp_addr,
			    FLAG_INSTR | FLAG_NOEXCEPTIONS))
				return;

			if (!cpu->memory_rw(cpu, cpu->mem, fetch_addr, ib,
			    sizeof(ib), MEM_READ, CACHE_INSTRUCTION)) {
				if (!cpu->translation_readahead &&
				    cpu->running && cpu->pc == addr)
					fatal_error_cpu(cpu, SUBSYS_CPU, "cpu",
					    "PPC to_be_translated(): couldn't "
					    "read the instruction at 0x%" PRIx64
					    "\n", addr);
				if (!cpu->running)
					cpu->cd.ppc.next_ic = &nothing_call;
				return;
			}
		}

		if (byte_swap)
			iword = (uint32_t) ib[0] | ((uint32_t) ib[1] << 8) |
			    ((uint32_t) ib[2] << 16) | ((uint32_t) ib[3] << 24);
		else
			iword = ((uint32_t) ib[0] << 24) |
			    ((uint32_t) ib[1] << 16) |
			    ((uint32_t) ib[2] << 8) | (uint32_t) ib[3];
	}

#define DYNTRANS_TO_BE_TRANSLATED_HEAD
#include "cpu_dyntrans.c"
#undef  DYNTRANS_TO_BE_TRANSLATED_HEAD


	/*
	 *  Translate the instruction:
	 */

	main_opcode = iword >> 26;

	if (!(cpu->cd.ppc.msr & PPC_MSR_VEC) && !cpu->translation_readahead &&
	    ppc_unimplemented_altivec_instr(cpu, iword) && iword != VXOR_V19) {
		ppc_exception(cpu, PPC_EXCEPTION_VEC);
		return;
	}

	switch (main_opcode) {

	case 0x04:
		if (iword == VXOR_V19 && cpu->cd.ppc.cpu_type.altivec) {
			/*  vxor v19,v19,v19  */
			ic->f = instr(vxor);
			ic->arg[0] = 19;
			ic->arg[1] = 19;
			ic->arg[2] = 19;
		} else {
			if (!cpu->translation_readahead)
				debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ TODO: Unimplemented ALTIVEC, iword"
				    " = 0x%08" PRIx32"x ]", iword);
			goto unknown;
		}
		break;

#ifndef MODE32
	case PPC_HI6_TDI:
#endif
	case PPC_HI6_TWI:
		ra = (iword >> 16) & 31;
		ic->f = instr(twi);
#ifndef MODE32
		if (main_opcode == PPC_HI6_TDI)
			ic->f = instr(tdi);
#endif
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = (int16_t)(iword & 0xffff);
		ic->arg[2] = (iword >> 21) & 31;
		break;

	case PPC_HI6_MULLI:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		ic->f = instr(mulli);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = (ssize_t)imm;
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
		break;

#ifdef MODE32
	case PPC_HI6_DOZI:
		if (!(cpu->cd.ppc.cpu_type.flags & PPC_601))
			goto unknown;
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		ic->f = instr(dozi);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = (ssize_t)imm;
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
		break;
#endif

	case PPC_HI6_SUBFIC:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		ic->f = instr(subfic);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = (ssize_t)imm;
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
		break;

	case PPC_HI6_CMPLI:
	case PPC_HI6_CMPI:
		bf = (iword >> 23) & 7;
		l_bit = (iword >> 21) & 1;
		/*  L must be 0 on a 32-bit CPU. The 601 ignores it (601 manual,
		    3.3.2), and so does the 405, which executes all invalid
		    forms (405 manual, 9.2). XXX guess: the others too.  */
		if (cpu->cd.ppc.bits == 32)
			l_bit = 0;
		ra = (iword >> 16) & 31;
		if (main_opcode == PPC_HI6_CMPLI) {
			imm = iword & 0xffff;
			if (l_bit)
				ic->f = instr(cmpldi);
			else
				ic->f = instr(cmplwi);
		} else {
			imm = (int16_t)(iword & 0xffff);
			if (l_bit)
				ic->f = instr(cmpdi);
			else {
				if (bf == 0)
					ic->f = instr(cmpwi_cr0);
				else
					ic->f = instr(cmpwi);
			}
		}
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = (ssize_t)imm;
		ic->arg[2] = 28 - 4 * bf;
		break;

	case PPC_HI6_ADDIC:
	case PPC_HI6_ADDIC_DOT:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		if (main_opcode == PPC_HI6_ADDIC)
			ic->f = instr(addic);
		else
			ic->f = instr(addic_dot);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = imm;
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
		break;

	case PPC_HI6_ADDI:
	case PPC_HI6_ADDIS:
		rt = (iword >> 21) & 31; ra = (iword >> 16) & 31;
		if (iword == 0x38010138U) {
			ic->f = instr(addi_symmetric);
			if (cpu->translation_readahead > 1)
				cpu->translation_readahead = 1;
		} else
			ic->f = instr(addi);
		if (ra == 0)
			ic->f = instr(li);
		else
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = (int16_t)(iword & 0xffff);
		if (main_opcode == PPC_HI6_ADDIS)
			ic->arg[1] <<= 16;
		if (ra == 0 && ic->arg[1] == 0)
			ic->f = instr(li_0);
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
		break;

	case PPC_HI6_ANDI_DOT:
	case PPC_HI6_ANDIS_DOT:
		rs = (iword >> 21) & 31; ra = (iword >> 16) & 31;
		ic->f = instr(andi_dot);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
		ic->arg[1] = iword & 0xffff;
		if (main_opcode == PPC_HI6_ANDIS_DOT)
			ic->arg[1] <<= 16;
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		break;

	case PPC_HI6_ORI:
	case PPC_HI6_ORIS:
	case PPC_HI6_XORI:
	case PPC_HI6_XORIS:
		rs = (iword >> 21) & 31; ra = (iword >> 16) & 31;
		if (main_opcode == PPC_HI6_ORI ||
		    main_opcode == PPC_HI6_ORIS)
			ic->f = instr(ori);
		else
			ic->f = instr(xori);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
		ic->arg[1] = iword & 0xffff;
		if (main_opcode == PPC_HI6_ORIS ||
		    main_opcode == PPC_HI6_XORIS)
			ic->arg[1] <<= 16;
		ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		break;

	case PPC_HI6_LBZ:
	case PPC_HI6_LBZU:
	case PPC_HI6_LHZ:
	case PPC_HI6_LHZU:
	case PPC_HI6_LHA:
	case PPC_HI6_LHAU:
	case PPC_HI6_LWZ:
	case PPC_HI6_LWZU:
	case PPC_HI6_LD:
	case PPC_HI6_LFD:
	case PPC_HI6_LFDU:
	case PPC_HI6_LFS:
	case PPC_HI6_LFSU:
	case PPC_HI6_STB:
	case PPC_HI6_STBU:
	case PPC_HI6_STH:
	case PPC_HI6_STHU:
	case PPC_HI6_STW:
	case PPC_HI6_STWU:
	case PPC_HI6_STD:
	case PPC_HI6_STFD:
	case PPC_HI6_STFDU:
	case PPC_HI6_STFS:
	case PPC_HI6_STFSU:
		rs = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)iword;
		load = 0; zero = 1; size = 0; update = 0; fp = 0;
		ic->f = NULL;

		/*  With update, rA = 0 is an invalid form. The 601 executes it,
		    and doesn't change r0. (PowerPC 601 User's Manual, 3.5.2 and
		    3.5.3.) XXX guess: the others do so too.  */
		if (ra == 0 && main_opcode & 1)
			main_opcode &= ~1;

		switch (main_opcode) {
		case PPC_HI6_LBZ:  load=1; break;
		case PPC_HI6_LBZU: load=1; update=1; break;
		case PPC_HI6_LHA:  load=1; size=1; zero=0; break;
		case PPC_HI6_LHAU: load=1; size=1; zero=0; update=1; break;
		case PPC_HI6_LHZ:  load=1; size=1; break;
		case PPC_HI6_LHZU: load=1; size=1; update=1; break;
		case PPC_HI6_LWZ:  load=1; size=2; break;
		case PPC_HI6_LWZU: load=1; size=2; update=1; break;
		case PPC_HI6_LD:
			/*  Bits 30-31 tell which one it is, and are not a part
			    of the offset:  */
			if (cpu->cd.ppc.bits == 32)
				goto unknown;
			imm &= ~3;
			load = 1;
			switch (iword & 3) {
			case 0:	/*  ld  */  size = 3; break;
			case 1:	/*  ldu  */ size = 3; update = ra != 0; break;
			case 2:	/*  lwa  */ size = 2; zero = 0; break;
			default:goto unknown;
			}
			break;
		case PPC_HI6_LFD:  load=1; size=3; fp=1;ic->f=instr(lfd);break;
		case PPC_HI6_LFDU: load=1; size=3; fp=1; update=1;
				   ic->f = instr(lfdu); break;
		case PPC_HI6_LFS:  load=1; size=2; fp=1;ic->f=instr(lfs);break;
		case PPC_HI6_LFSU: load=1; size=2; fp=1; update=1;
				   ic->f = instr(lfsu); break;
		case PPC_HI6_STB:  break;
		case PPC_HI6_STBU: update=1; break;
		case PPC_HI6_STH:  size=1; break;
		case PPC_HI6_STHU: size=1; update=1; break;
		case PPC_HI6_STW:  size=2; break;
		case PPC_HI6_STWU: size=2; update=1; break;
		case PPC_HI6_STD:
			if (cpu->cd.ppc.bits == 32)
				goto unknown;
			imm &= ~3;
			size = 3;
			switch (iword & 3) {
			case 0:	/*  std  */  break;
			case 1:	/*  stdu  */ update = ra != 0; break;
			default:goto unknown;
			}
			break;
		case PPC_HI6_STFD: size=3; fp=1; ic->f = instr(stfd); break;
		case PPC_HI6_STFDU:size=3; fp=1; update=1;
				   ic->f = instr(stfdu); break;
		case PPC_HI6_STFS: size=2; fp=1; ic->f = instr(stfs); break;
		case PPC_HI6_STFSU:size=2; fp=1; update=1;
				   ic->f = instr(stfsu); break;
		}
		if (ic->f == NULL) {
			ic->f =
#ifdef MODE32
			    ppc32_loadstore
#else
			    ppc_loadstore
#endif
			    [size + 4*zero + 8*load + (imm==0? 16 : 0)
			    + 32*update];
		}
		if (fp && cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
			goto unknown;
		if (fp)
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rs]);
		else
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
		if (ra == 0)
			ic->arg[1] = (size_t)(&cpu->cd.ppc.zero);
		else
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[2] = (ssize_t)imm;
		break;

	case PPC_HI6_BC:
		aa_bit = (iword >> 1) & 1;
		lk_bit = iword & 1;
		bo = (iword >> 21) & 31;
		bi = (iword >> 16) & 31;
		tmp_addr = (int64_t)(int16_t)(iword & 0xfffc);
		if (aa_bit) {
			ic->f = lk_bit? instr(bcla) : instr(bca);
			ic->arg[0] = (ssize_t)tmp_addr;
			ic->arg[1] = bo;
			ic->arg[2] = 31-bi;
			break;
		}
		if (lk_bit) {
			ic->f = instr(bcl);
			samepage_function = instr(bcl_samepage);
		} else {
			ic->f = instr(bc);
			if ((bo & 0x14) == 0x04) {
				samepage_function = bo & 8?
				    instr(bc_samepage_simple1) :
				    instr(bc_samepage_simple0);
			} else
				samepage_function = instr(bc_samepage);
		}
		ic->arg[0] = (ssize_t)(tmp_addr + (addr & 0xffc));
		ic->arg[1] = bo;
		ic->arg[2] = 31-bi;
		/*  Branches are calculated as cur PC + offset.  */
		/*  Special case: branch within the same page:  */
		{
			uint64_t mask_within_page =
			    ((PPC_IC_ENTRIES_PER_PAGE-1) << 2) | 3;
			uint64_t old_pc = addr;
			uint64_t new_pc = old_pc + (int32_t)tmp_addr;
			if ((old_pc & ~mask_within_page) ==
			    (new_pc & ~mask_within_page)) {
				ic->f = samepage_function;
				ic->arg[0] = (size_t) (
				    cpu->cd.ppc.cur_ic_page +
				    ((new_pc & mask_within_page) >> 2));
			}
		}
		break;

	case PPC_HI6_SC:
		ic->arg[0] = (iword >> 5) & 0x7f;
		ic->arg[1] = (addr & 0xfff) + 4;
		ic->arg[2] = iword & 0xffff;
		if (iword == 0x44ee0002) {
			/*  Special case/magic hack for OpenFirmware emul:  */
			ic->f = instr(openfirmware);
		} else
			ic->f = instr(sc);
		break;

	case PPC_HI6_B:
		aa_bit = (iword & 2) >> 1;
		lk_bit = iword & 1;
		tmp_addr = (int64_t)(int32_t)((iword & 0x03fffffc) << 6);
		tmp_addr = (int64_t)tmp_addr >> 6;
		if (lk_bit) {
			if (cpu->machine->show_trace_tree) {
				ic->f = instr(bl_trace);
				samepage_function = instr(bl_samepage_trace);
			} else {
				ic->f = instr(bl);
				samepage_function = instr(bl_samepage);
			}
		} else {
			ic->f = instr(b);
			samepage_function = instr(b_samepage);
		}
		ic->arg[0] = (ssize_t)(tmp_addr + (addr & 0xffc));
		ic->arg[1] = (addr & 0xffc) + 4;
		/*  Branches are calculated as cur PC + offset.  */
		/*  Special case: branch within the same page:  */
		{
			uint64_t mask_within_page =
			    ((PPC_IC_ENTRIES_PER_PAGE-1) << 2) | 3;
			uint64_t old_pc = addr;
			uint64_t new_pc = old_pc + (int32_t)tmp_addr;
			if ((old_pc & ~mask_within_page) ==
			    (new_pc & ~mask_within_page)) {
				ic->f = samepage_function;
				ic->arg[0] = (size_t) (
				    cpu->cd.ppc.cur_ic_page +
				    ((new_pc & mask_within_page) >> 2));
			}
		}
		if (aa_bit) {
			if (lk_bit) {
				if (cpu->machine->show_trace_tree) {
					ic->f = instr(bla_trace);
				} else {
					ic->f = instr(bla);
				}
			} else {
				ic->f = instr(ba);
			}
			ic->arg[0] = (ssize_t)tmp_addr;
		}
		break;

	case PPC_HI6_19:
		xo = (iword >> 1) & 1023;
		switch (xo) {

		case PPC_19_BCLR:
		case PPC_19_BCCTR:
			bo = (iword >> 21) & 31;
			bi = (iword >> 16) & 31;
			bh = (iword >> 11) & 3;
			lk_bit = iword & 1;
			if (xo == PPC_19_BCLR) {
				if (lk_bit)
					ic->f = instr(bclr_l);
				else {
					ic->f = instr(bclr);
					if (!cpu->machine->show_trace_tree &&
					    (bo & 0x14) == 0x14)
						ic->f = instr(bclr_20);
				}
			} else {
				if (!(bo & 4)) {
					ic->f = instr(bcctr_decrement);
					ic->arg[0] = bo;
					ic->arg[1] = 31 - bi;
					ic->arg[2] = lk_bit;
					break;
				}
				if (lk_bit)
					ic->f = instr(bcctr_l);
				else
					ic->f = instr(bcctr);
			}
			ic->arg[0] = bo;
			ic->arg[1] = 31 - bi;
			ic->arg[2] = bh;
			break;

		case PPC_19_ISYNC:
			/*  TODO  */
			ic->f = instr(nop);
			break;

		case PPC_19_RFI:
			ic->f = instr(rfi);
			break;

		case PPC_19_RFCI:
			if (!is_405)
				goto unknown;
			ic->f = instr(rfci);
			break;

		case PPC_19_RFID:
			if (cpu->cd.ppc.bits == 32)
				goto unknown;
			ic->f = instr(rfid);
			break;

		case PPC_19_MCRF:
			bf = (iword >> 23) & 7;
			bfa = (iword >> 18) & 7;
			ic->arg[0] = 28 - 4*bf;
			ic->arg[1] = 28 - 4*bfa;
			ic->f = instr(mcrf);
			break;

		case PPC_19_CRAND:
		case PPC_19_CRANDC:
		case PPC_19_CRNAND:
		case PPC_19_CREQV:
		case PPC_19_CROR:
		case PPC_19_CRORC:
		case PPC_19_CRNOR:
		case PPC_19_CRXOR:
			switch (xo) {
			case PPC_19_CRAND:  ic->f = instr(crand); break;
			case PPC_19_CRANDC: ic->f = instr(crandc); break;
			case PPC_19_CRNAND: ic->f = instr(crnand); break;
			case PPC_19_CREQV:  ic->f = instr(creqv); break;
			case PPC_19_CROR:   ic->f = instr(cror); break;
			case PPC_19_CRORC:  ic->f = instr(crorc); break;
			case PPC_19_CRNOR:  ic->f = instr(crnor); break;
			case PPC_19_CRXOR:  ic->f = instr(crxor); break;
			}
			ic->arg[0] = iword;
			break;

		default:goto unknown;
		}
		break;

#ifdef MODE32
	case PPC_HI6_RLMI:
#endif
	case PPC_HI6_RLWNM:
	case PPC_HI6_RLWINM:
		ra = (iword >> 16) & 31;
		mb = (iword >> 6) & 31;
		me = (iword >> 1) & 31;   
		rc = iword & 1;
		mask = 0;
		for (;;) {
			mask |= ((uint32_t)0x80000000 >> mb);
			if (mb == me)
				break;
			mb ++; mb &= 31;
		}
		switch (main_opcode) {
		case PPC_HI6_RLWNM:
			ic->f = rc? instr(rlwnm_dot) : instr(rlwnm); break;
		case PPC_HI6_RLWINM:
			ic->f = rc? instr(rlwinm_dot) : instr(rlwinm); break;
#ifdef MODE32
		case PPC_HI6_RLMI:
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_601))
				goto unknown;
			ic->f = rc? instr(rlmi_dot) : instr(rlmi); break;
#endif
		}
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[1] = mask;
		ic->arg[2] = (uint32_t)iword;
		break;

	case PPC_HI6_RLWIMI:
		rs = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		ic->f = instr(rlwimi);
		ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
		ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[2] = (uint32_t)iword;
		break;

	case PPC_HI6_LMW:
	case PPC_HI6_STMW:
		/*  NOTE: Loads use rt, not rs.  */
		rs = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		ic->arg[0] = rs;
		if (ra == 0)
			ic->arg[1] = (size_t)(&cpu->cd.ppc.zero);
		else
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
		ic->arg[2] = (int32_t)(int16_t)iword;
		switch (main_opcode) {
		case PPC_HI6_LMW:
			ic->f = instr(lmw);
			break;
		case PPC_HI6_STMW:
			ic->f = instr(stmw);
			break;
		}
		break;

	case PPC_HI6_30:
		xo = (iword >> 2) & 7;
		switch (xo) {

		case PPC_30_RLDICL:
		case PPC_30_RLDICR:
		case PPC_30_RLDIMI:
			switch (xo) {
			case PPC_30_RLDICL: ic->f = instr(rldicl); break;
			case PPC_30_RLDICR: ic->f = instr(rldicr); break;
			case PPC_30_RLDIMI: ic->f = instr(rldimi); break;
			}
			ic->arg[0] = iword;
			if (cpu->cd.ppc.bits == 32)
				goto unknown;
			break;

#ifndef MODE32
		case PPC_30_RLDIC:
			ic->f = instr(rldic);
			ic->arg[0] = iword;
			break;

		case PPC_30_RLDCL_RLDCR:
			ic->f = iword & 2? instr(rldcr) : instr(rldcl);
			ic->arg[0] = iword;
			break;
#endif

		default:goto unknown;
		}
		break;

/*  With Rc = 1, the result is compared with zero, or FPSCR[0-3] is copied to CR1:  */
#undef	RC_INSTR
#define	RC_INSTR(n)	(rc? instr(n ## _dot) : instr(n))

	case PPC_HI6_31:
		xo = (iword >> 1) & 1023;
		switch (xo) {

		case PPC_31_CMPL:
		case PPC_31_CMP:
			bf = (iword >> 23) & 7;
			l_bit = (iword >> 21) & 1;
			if (cpu->cd.ppc.bits == 32)
				l_bit = 0;	/*  as for cmpi  */
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			if (xo == PPC_31_CMPL) {
				if (l_bit)
					ic->f = instr(cmpld);
				else
					ic->f = instr(cmplw);
			} else {
				if (l_bit)
					ic->f = instr(cmpd);
				else {
					if (bf == 0)
						ic->f = instr(cmpw_cr0);
					else
						ic->f = instr(cmpw);
				}
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = 28 - 4*bf;
			break;

#ifndef MODE32
		case PPC_31_TD:
#endif
		case PPC_31_TW:
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			ic->f = instr(tw);
#ifndef MODE32
			if (xo == PPC_31_TD)
				ic->f = instr(td);
#endif
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (iword >> 21) & 31;
			break;

		case PPC_31_CNTLZW:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->f = RC_INSTR(cntlzw);
			break;

		case PPC_31_MFSPR:
mfspr:
			rt = (iword >> 21) & 31;
			spr = ((iword >> 6) & 0x3e0) + ((iword >> 16) & 31);
			if (ppc_spr_access(cpu, spr, 0) != SPR_ACCESS_OK) {
				ic->arg[0] = iword;
				ic->f = ppc_spr_access(cpu, spr, 0) ==
				    SPR_ACCESS_NOP? instr(spr_nop) :
				    instr(spr_illegal);
				break;
			}
			debug_spr_usage(cpu->pc, spr);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.spr[
			    ppc_spr_storage(cpu, spr)]);
			ic->f = spr & PPC_SPR_SUPERVISOR?
			    instr(mfspr_supervisor) : instr(mfspr);
			switch (spr) {
			case SPR_RTCL_R:
			case SPR_RTCL_W:
				ic->arg[2] = spr & PPC_SPR_SUPERVISOR;
				ic->f = instr(mfspr_rtcl);
				break;
			case SPR_RTCU_R:
			case SPR_RTCU_W:
				ic->arg[2] = spr & PPC_SPR_SUPERVISOR;
				ic->f = instr(mfspr_timer);
				break;
			case 6:	/*  DEC, for user mode  */
			case SPR_DEC:
				ic->arg[2] = spr & PPC_SPR_SUPERVISOR;
				ic->f = is_601? instr(mfspr_dec_601) :
				    instr(mfspr_timer);
				break;
			// Reuse SPR_TB* for TBR_TB*:
			case TBR_TBL: ic->f = instr(mftb); break;
			case TBR_TBU: ic->f = instr(mftbu); break;
			case SPR_PMC1:
				/*  (The same number is SGR on the 405.)  */
				if (!is_405)
					ic->f = instr(mfspr_pmc1);
				break;
			}
			break;

		case PPC_31_MTSPR:
			rs = (iword >> 21) & 31;
			spr = ((iword >> 6) & 0x3e0) + ((iword >> 16) & 31);
			if (ppc_spr_access(cpu, spr, 1) != SPR_ACCESS_OK) {
				ic->arg[0] = iword;
				ic->f = ppc_spr_access(cpu, spr, 1) ==
				    SPR_ACCESS_NOP? instr(spr_nop) :
				    instr(spr_illegal);
				break;
			}
			debug_spr_usage(cpu->pc, spr);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.spr[
			    ppc_spr_storage(cpu, spr)]);
			ic->f = spr & PPC_SPR_SUPERVISOR?
			    instr(mtspr_supervisor) : instr(mtspr);
			switch (spr) {
			case SPR_LR:
				ic->f = instr(mtlr);
				break;
			case SPR_CTR:
				ic->f = instr(mtctr);
				break;
			case TBR_TBL:
			case TBR_TBU:
				/*  Only the supervisor may write these. (MPC750
				    manual, table 2-48.)  */
			case SPR_RTCU_W:
				ic->f = instr(mtspr_timer);
				break;
			case SPR_RTCL_W:
				ic->f = instr(mtspr_rtcl);
				break;
			case SPR_DEC:
				ic->f = instr(mtspr_dec);
				break;
			case SPR_SDR1:
				ic->f = instr(mtspr_translation);
				break;
			case SPR_PID:
			case SPR_ZPR:
				if (is_405)
					ic->f = instr(mtspr_translation);
				break;
			case SPR_DBSR:
			case SPR_TSR:
				if (is_405)
					ic->f = instr(mtspr_clear_bits);
				break;
			case SPR_TBL:
				ic->f = is_405? instr(mtspr_tbl_405) :
				    instr(mtspr_timer);
				break;
			case SPR_TBU:
				ic->f = instr(mtspr_timer);
				break;
			case SPR_TCR:
				if (is_405)
					ic->f = instr(mtspr_tcr);
				break;
			case SPR_PIT:
				if (is_405)
					ic->f = instr(mtspr_pit);
				break;
			case SPR_DBCR0:
				if (is_405) {
					ic->f = instr(mtspr_dbcr0);
					ic->arg[2] = (addr & 0xfff) + 4;
				}
				break;
			default:if (spr >= SPR_IBAT0U && spr <= SPR_DBAT3L)
					ic->f = instr(mtspr_translation);
			}
			break;

		case PPC_31_MFCR:
			rt = (iword >> 21) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			ic->f = instr(mfcr);
			break;

		case PPC_31_MFMSR:
			rt = (iword >> 21) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			ic->f = instr(mfmsr);
			break;

		case PPC_31_MTMSR:
		case PPC_31_MTMSRD:
			if (xo == PPC_31_MTMSRD && cpu->cd.ppc.bits == 32)
				goto unknown;
			rs = (iword >> 21) & 31;
			/*  L is a reserved bit on 32-bit CPUs, which is ignored.
			    XXX guess: mtmsr has it too on 64-bit ones.  */
			l_bit = (iword >> 16) & 1 && cpu->cd.ppc.bits == 64;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (addr & 0xfff) + 4;
			ic->arg[2] = l_bit? 2 : xo == PPC_31_MTMSRD;
			ic->f = instr(mtmsr);
			break;

		case PPC_31_MCRXR:
			/*  XXX guess: the 970 has it too. It is obsolete since
			    version 2.01 of the architecture. (64-bit edition,
			    revision log.)  */
			bf = (iword >> 23) & 7;
			ic->arg[0] = 28 - 4*bf;
			ic->f = instr(mcrxr);
			break;

		case PPC_31_MTCRF:
			rs = (iword >> 21) & 31;
			{
				int i, fxm = (iword >> 12) & 255;
				uint32_t tmp = 0;
				for (i=0; i<8; i++, fxm <<= 1) {
					tmp <<= 4;
					if (fxm & 128)
						tmp |= 0xf;
				}
				ic->arg[1] = (uint32_t)tmp;
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->f = instr(mtcrf);
			break;

		case PPC_31_MFSRIN:
		case PPC_31_MTSRIN:
			if (is_405)
				goto unknown;	/*  405 manual, table A-2  */
			rt = (iword >> 21) & 31;
			rb = (iword >> 11) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			switch (xo) {
			case PPC_31_MFSRIN: ic->f = instr(mfsrin); break;
			case PPC_31_MTSRIN: ic->f = instr(mtsrin); break;
			}
#ifndef MODE32
			ic->arg[0] = iword;
			ic->f = instr(slb);
#endif
			break;

		case PPC_31_MFSR:
		case PPC_31_MTSR:
			if (is_405)
				goto unknown;
			rt = (iword >> 21) & 31;
			ic->arg[0] = (iword >> 16) & 15;
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			switch (xo) {
			case PPC_31_MFSR:   ic->f = instr(mfsr); break;
			case PPC_31_MTSR:   ic->f = instr(mtsr); break;
			}
#ifndef MODE32
			ic->arg[0] = iword;
			ic->f = instr(slb);
#endif
			break;

#ifndef MODE32
		case PPC_31_MTSRD:
		case PPC_31_MTSRDIN:
		case PPC_31_SLBMTE:
		case PPC_31_SLBIE:
		case PPC_31_SLBIA:
		case PPC_31_SLBMFEV:
		case PPC_31_SLBMFEE:
			ic->arg[0] = iword;
			ic->f = instr(slb);
			break;

		case PPC_31_TLBIEL:
			/*  Only on this CPU, which is no difference here.  */
			rb = (iword >> 11) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = instr(tlbie);
			break;
#endif

		case PPC_31_SRAWI:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			sh = (iword >> 11) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[2] = sh;
			if (rc)
				ic->f = instr(srawi_dot);
			else
				ic->f = instr(srawi);
			break;

		case PPC_31_SYNC:
		case PPC_31_DSSALL:
		case PPC_31_EIEIO:
		case PPC_31_DCBST:
		case PPC_31_DCBTST:
		case PPC_31_DCBF:
		case PPC_31_DCBT:
			ic->f = instr(nop);
			break;

		case PPC_31_ICBI:
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			if (ra == 0)
				ic->arg[0] = (size_t)(&cpu->cd.ppc.zero);
			else
				ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = instr(icbi);
			if (cpu->translation_readahead > 1)
				cpu->translation_readahead = 1;
			break;

		case PPC_31_DCBZ:
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			if (ra == 0)
				ic->arg[0] = (size_t)(&cpu->cd.ppc.zero);
			else
				ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = addr & 0xfff;
			ic->f = instr(dcbz);
			break;

		case PPC_31_DCBI:
		case PPC_31_DCCCI:
			/*  dccci, which only the 405 has, is a store too, even
			    though it isn't address-specific. (405 manual,
			    7.7.2)  */
			if (xo == PPC_31_DCCCI && !is_405)
				goto unknown;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			ic->arg[0] = ra == 0? (size_t)(&cpu->cd.ppc.zero) :
			    (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = instr(dcbi);
			break;

		case PPC_31_DCBA:
			/*  This is only a hint. The 601 and the 750 don't have
			    it. (601 manual, table 10-6; 750 manual, 2.3.6.) XXX
			    guess: the 603 and 604 don't either; the others do. */
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP) &&
			    !cpu->cd.ppc.cpu_type.altivec &&
			    cpu->cd.ppc.bits == 32)
				goto unknown;
			ic->f = instr(nop);
			break;

		case PPC_31_ECIWX:
		case PPC_31_ECOWX:
			if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
				goto unknown;
			ic->arg[0] = iword;
			ic->f = instr(external_control);
			break;

		case PPC_31_DST:
		case PPC_31_DSTST:
			/*  Only hints, which don't cause an AltiVec Unavailable
			    exception. (AltiVec manual, 5.4.)  */
			if (!cpu->cd.ppc.cpu_type.altivec)
				goto unknown;
			ic->f = instr(nop);
			break;

		case PPC_31_TLBIA:
			/*  Optional. The 601, 750 and others don't have it. (601
			    manual, table 10-6; 750 manual, 2.3.6.3.3.) XXX
			    guess: 64-bit CPUs do.  */
			if (cpu->cd.ppc.bits == 32 && !is_405)
				goto unknown;
			ic->f = instr(tlbia);
			break;

		case PPC_31_TLBSYNC:
			if (is_601)
				goto unknown;	/*  601 manual, table 10-6  */
			/*  According to IBM, "Ensures that a tlbie and
			    tlbia instruction executed by one processor has
			    completed on all other processors.", which in
			    GXemul means a nop :-)  */
			ic->f = instr(nop_supervisor);
			break;

		case PPC_31_TLBIE:
			if (is_405)
				goto unknown;	/*  405 manual, table A-2  */
			/*  TODO: POWER also uses ra?  */
			rb = (iword >> 11) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = instr(tlbie);
			break;

		case PPC_31_TLBLD:	/*  takes an arg  */
			if (is_405) {
				/*  The same opcode is tlbwe there.  */
				ic->arg[0] = iword;
				ic->f = instr(tlbwe);
				break;
			}
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_603))
				goto unknown;
			rb = (iword >> 11) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = instr(tlbld);
			break;

		case PPC_31_TLBLI:	/*  takes an arg  */
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_603))
				goto unknown;
			rb = (iword >> 11) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = instr(tlbli);
			break;

		case PPC_31_TLBSX_DOT:
			if (!is_405)
				goto unknown;
			ic->arg[0] = iword;
			ic->f = instr(tlbsx);
			break;

		case PPC_31_TLBRE:
			if (!is_405)
				goto unknown;
			ic->arg[0] = iword;
			ic->f = instr(tlbre);
			break;

		case PPC_31_MFTB:
			if (is_601)
				goto unknown;	/*  601 manual, table 10-6  */
			/*  The 750 doesn't distinguish this from mfspr. (Its
			    manual, 2.3.5.1.)  */
			if (is_750)
				goto mfspr;
			rt = (iword >> 21) & 31;
			spr = ((iword >> 6) & 0x3e0) + ((iword >> 16) & 31);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			switch (spr) {
			case 268: ic->f = instr(mftb); break;
			case 269: ic->f = instr(mftbu); break;
			default:/*  An invalid form, which the 405 executes. (Its
				    manual, 9.2.) XXX guess: nothing happens
				    there, and the others are like the 750, where
				    it is illegal. (2.3.2.4.3)  */
				if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP))
					goto unknown;
				ic->f = instr(nop);
			}
			break;

		case PPC_31_NEG:
		case PPC_31_NEGO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			if (xo == PPC_31_NEGO)
				ic->f = rc? instr(nego_dot) : instr(nego);
			else
				ic->f = rc? instr(neg_dot) : instr(neg);
			break;

		case PPC_31_LWARX:
		case PPC_31_LDARX:
		case PPC_31_STWCX_DOT:
		case PPC_31_STDCX_DOT:
			if ((xo == PPC_31_LDARX || xo == PPC_31_STDCX_DOT) &&
			    cpu->cd.ppc.bits == 32)
				goto unknown;
			ic->arg[0] = iword;
			ic->f = instr(llsc);
			break;

		case PPC_31_LSWI:
		case PPC_31_STSWI:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			nb = (iword >> 11) & 31;
			ic->arg[0] = rs;
			if (ra == 0)
				ic->arg[1] = (size_t)(&cpu->cd.ppc.zero);
			else
				ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[2] = nb == 0? 32 : nb;
			switch (xo) {
			case PPC_31_LSWI:  ic->f = instr(lswi); break;
			case PPC_31_STSWI: ic->f = instr(stswi); break;
			}
			break;

		case PPC_31_LSWX:
		case PPC_31_STSWX:
			ic->arg[0] = iword;
			ic->f = xo == PPC_31_LSWX? instr(lswx) : instr(stswx);
			break;

		case PPC_31_DCREAD:
			if (!is_405)
				goto unknown;
			ic->arg[0] = iword;
			ic->f = instr(dcread);
			break;

		case PPC_31_ICBT:
		case PPC_31_ICCCI:
		case PPC_31_ICREAD:
			/*  No cache is emulated. XXX guess: the TLB miss which
			    iccci can cause doesn't matter. (405 manual, 7.7.2) */
			if (!is_405)
				goto unknown;
			ic->f = xo == PPC_31_ICBT? instr(nop) :
			    instr(nop_supervisor);
			break;

		case PPC_31_WRTEE:
			if (!is_405)
				goto unknown;
			rs = (iword >> 21) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (addr & 0xfff) + 4;
			ic->f = instr(wrtee);
			break;

		case PPC_31_WRTEEI:
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP))
				goto unknown;	/*  Only the 405 has it.  */
			ic->arg[0] = iword & 0x8000;
			ic->arg[1] = (addr & 0xfff) + 4;
			ic->f = instr(wrteei);
			break;

		case PPC_31_MFDCR:
		case PPC_31_MTDCR:
			if (!is_405)
				goto unknown;
			rt = (iword >> 21) & 31;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			ic->arg[1] = ((iword >> 6) & 0x3e0) +
			    ((iword >> 16) & 31);
			ic->f = xo == PPC_31_MFDCR? instr(mfdcr) : instr(mtdcr);
			break;

		case PPC_31_LBZX:
		case PPC_31_LBZUX:
		case PPC_31_LHAX:
		case PPC_31_LHAUX:
		case PPC_31_LHZX:
		case PPC_31_LHZUX:
		case PPC_31_LWZX:
		case PPC_31_LWZUX:
		case PPC_31_LWAX:
		case PPC_31_LWAUX:
		case PPC_31_LDX:
		case PPC_31_LDUX:
		case PPC_31_LHBRX:
		case PPC_31_LWBRX:
		case PPC_31_LFDX:
		case PPC_31_LFDUX:
		case PPC_31_LFSX:
		case PPC_31_LFSUX:
		case PPC_31_STBX:
		case PPC_31_STBUX:
		case PPC_31_STHX:
		case PPC_31_STHUX:
		case PPC_31_STWX:
		case PPC_31_STWUX:
		case PPC_31_STDX:
		case PPC_31_STDUX:
		case PPC_31_STHBRX:
		case PPC_31_STWBRX:
		case PPC_31_STFDX:
		case PPC_31_STFDUX:
		case PPC_31_STFSX:
		case PPC_31_STFSUX:
		case PPC_31_STFIWX:
			if ((xo == PPC_31_STDX || xo == PPC_31_STDUX ||
			    xo == PPC_31_LDX || xo == PPC_31_LDUX ||
			    xo == PPC_31_LWAX || xo == PPC_31_LWAUX) &&
			    cpu->cd.ppc.bits == 32)
				goto unknown;
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			if (ra == 0)
				ic->arg[1] = (size_t)(&cpu->cd.ppc.zero);
			else
				ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			load = 0; zero = 1; size = 0; update = 0;
			byterev = 0; fp = 0;
			ic->f = NULL;

			/*  rA = 0: without update, as above  */
			if (ra == 0)
				xo &= ~(PPC_31_LBZUX - PPC_31_LBZX);

			switch (xo) {
			case PPC_31_LBZX:  load = 1; break;
			case PPC_31_LBZUX: load=update=1; break;
			case PPC_31_LHAX:  size=1; load=1; zero=0; break;
			case PPC_31_LHAUX: size=1; load=update=1; zero=0; break;
			case PPC_31_LHZX:  size=1; load=1; break;
			case PPC_31_LHZUX: size=1; load=update = 1; break;
			case PPC_31_LWZX:  size=2; load=1; break;
			case PPC_31_LWZUX: size=2; load=update = 1; break;
			case PPC_31_LWAX:  size=2; load=1; zero=0; break;
			case PPC_31_LWAUX: size=2; load=update=1; zero=0; break;
			case PPC_31_LDX:   size=3; load=1; break;
			case PPC_31_LDUX:  size=3; load=update = 1; break;
			case PPC_31_LHBRX: size=1; load=1; byterev=1;
					   ic->f = instr(lhbrx); break;
			case PPC_31_LWBRX: size=2; load=1; byterev=1;
					   ic->f = instr(lwbrx); break;
			case PPC_31_LFDX:  size=3; load=1; fp=1;
					   ic->f = instr(lfdx); break;
			case PPC_31_LFSX:  size=2; load=1; fp=1;
					   ic->f = instr(lfsx); break;
			case PPC_31_LFDUX: size=3; load=update=1; fp=1;
					   ic->f = instr(lfdux); break;
			case PPC_31_LFSUX: size=2; load=update=1; fp=1;
					   ic->f = instr(lfsux); break;
			case PPC_31_STBX:  break;
			case PPC_31_STBUX: update = 1; break;
			case PPC_31_STHX:  size=1; break;
			case PPC_31_STHUX: size=1; update = 1; break;
			case PPC_31_STWX:  size=2; break;
			case PPC_31_STWUX: size=2; update = 1; break;
			case PPC_31_STDX:  size=3; break;
			case PPC_31_STDUX: size=3; update = 1; break;
			case PPC_31_STHBRX:size=1; byterev = 1;
					   ic->f = instr(sthbrx); break;
			case PPC_31_STWBRX:size=2; byterev = 1;
					   ic->f = instr(stwbrx); break;
			case PPC_31_STFDX: size=3; fp=1;
					   ic->f = instr(stfdx); break;
			case PPC_31_STFSX: size=2; fp=1;
					   ic->f = instr(stfsx); break;
			case PPC_31_STFDUX:size=3; fp=1; update=1;
					   ic->f = instr(stfdux); break;
			case PPC_31_STFSUX:size=2; fp=1; update=1;
					   ic->f = instr(stfsux); break;
			case PPC_31_STFIWX:
					   if (cpu->cd.ppc.cpu_type.flags &
					       PPC_601)
						goto unknown;
					   size=2; fp=1;
					   ic->f = instr(stfiwx); break;
			}
			if (fp && cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
				goto unknown;
			if (fp)
				ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rs]);
			else
				ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			if (!byterev && ic->f == NULL) {
				ic->f =
#ifdef MODE32
				    ppc32_loadstore_indexed
#else
				    ppc_loadstore_indexed
#endif
				    [size + 4*zero + 8*load + 16*update];
			}
			break;

		case PPC_31_EXTSB:
		case PPC_31_EXTSH:
		case PPC_31_EXTSW:
		case PPC_31_SLW:
		case PPC_31_SLD:
		case PPC_31_SRAW:
		case PPC_31_SRW:
		case PPC_31_AND:
		case PPC_31_NAND:
		case PPC_31_ANDC:
		case PPC_31_NOR:
		case PPC_31_OR:
		case PPC_31_ORC:
		case PPC_31_XOR:
		case PPC_31_EQV:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			rc_f = NULL;
			switch (xo) {
			case PPC_31_EXTSB:ic->f = instr(extsb);
					  rc_f  = instr(extsb_dot); break;
			case PPC_31_EXTSH:ic->f = instr(extsh);
					  rc_f  = instr(extsh_dot); break;
			case PPC_31_EXTSW:
					  if (cpu->cd.ppc.bits == 32)
						goto unknown;
					  ic->f = instr(extsw);
					  rc_f  = instr(extsw_dot); break;
			case PPC_31_SLW:  ic->f = instr(slw);
					  rc_f  = instr(slw_dot); break;
			case PPC_31_SLD:
					  if (cpu->cd.ppc.bits == 32)
						goto unknown;
					  ic->f = instr(sld);
					  rc_f  = instr(sld_dot); break;
			case PPC_31_SRAW: ic->f = instr(sraw);
					  rc_f  = instr(sraw_dot); break;
			case PPC_31_SRW:  ic->f = instr(srw);
					  rc_f  = instr(srw_dot); break;
			case PPC_31_AND:  ic->f = instr(and);
					  rc_f  = instr(and_dot); break;
			case PPC_31_NAND: ic->f = instr(nand);
					  rc_f  = instr(nand_dot); break;
			case PPC_31_ANDC: ic->f = instr(andc);
					  rc_f  = instr(andc_dot); break;
			case PPC_31_NOR:  ic->f = instr(nor);
					  rc_f  = instr(nor_dot); break;
			case PPC_31_OR:   ic->f = rs == rb? instr(mr)
						: instr(or);
					  rc_f  = instr(or_dot); break;
			case PPC_31_ORC:  ic->f = instr(orc);
					  rc_f  = instr(orc_dot); break;
			case PPC_31_XOR:  ic->f = instr(xor);
					  rc_f  = instr(xor_dot); break;
			case PPC_31_EQV:  ic->f = instr(eqv);
					  rc_f  = instr(eqv_dot); break;
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			if (rc)
				ic->f = rc_f;
			break;

		case PPC_31_MULLW:
		case PPC_31_MULHW:
		case PPC_31_MULHWU:
		case PPC_31_DIVW:
		case PPC_31_DIVWU:
		case PPC_31_ADD:
		case PPC_31_ADDC:
		case PPC_31_ADDE:
		case PPC_31_ADDME:
		case PPC_31_ADDZE:
		case PPC_31_SUBF:
		case PPC_31_SUBFC:
		case PPC_31_SUBFE:
		case PPC_31_SUBFME:
		case PPC_31_SUBFZE:
		case PPC_31_MULLWO:
		case PPC_31_DIVWO:
		case PPC_31_DIVWUO:
		case PPC_31_ADDO:
		case PPC_31_ADDCO:
		case PPC_31_ADDEO:
		case PPC_31_ADDMEO:
		case PPC_31_ADDZEO:
		case PPC_31_SUBFO:
		case PPC_31_SUBFCO:
		case PPC_31_SUBFEO:
		case PPC_31_SUBFMEO:
		case PPC_31_SUBFZEO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			rc_f = NULL;
			switch (xo) {
			case PPC_31_MULLW:   ic->f = instr(mullw);
					  rc_f  = instr(mullw_dot); break;
			case PPC_31_MULHW:   ic->f = instr(mulhw);
					  rc_f  = instr(mulhw_dot); break;
			case PPC_31_MULHWU:  ic->f = instr(mulhwu);
					  rc_f  = instr(mulhwu_dot); break;
			case PPC_31_DIVW:    ic->f = instr(divw);
					  rc_f  = instr(divw_dot); break;
			case PPC_31_DIVWU:   ic->f = instr(divwu);
					  rc_f  = instr(divwu_dot); break;
			case PPC_31_ADD:     ic->f = instr(add);
					  rc_f  = instr(add_dot); break;
			case PPC_31_ADDC:    ic->f = instr(addc);
					  rc_f  = instr(addc_dot); break;
			case PPC_31_ADDE:    ic->f = instr(adde);
					  rc_f  = instr(adde_dot); break;
			case PPC_31_ADDME:   ic->f = instr(addme);
					  rc_f  = instr(addme_dot); break;
			case PPC_31_ADDZE:   ic->f = instr(addze);
					  rc_f  = instr(addze_dot); break;
			case PPC_31_SUBF:    ic->f = instr(subf);
					  rc_f  = instr(subf_dot); break;
			case PPC_31_SUBFC:   ic->f = instr(subfc);
					  rc_f  = instr(subfc_dot); break;
			case PPC_31_SUBFE:   ic->f = instr(subfe);
					  rc_f  = instr(subfe_dot); break;
			case PPC_31_SUBFME:  ic->f = instr(subfme);
					  rc_f  = instr(subfme_dot); break;
			case PPC_31_SUBFZE:  ic->f = instr(subfze);
					  rc_f  = instr(subfze_dot); break;
			case PPC_31_MULLWO:  ic->f = instr(mullwo);
					  rc_f  = instr(mullwo_dot); break;
			case PPC_31_DIVWO:   ic->f = instr(divwo);
					  rc_f  = instr(divwo_dot); break;
			case PPC_31_DIVWUO:  ic->f = instr(divwuo);
					  rc_f  = instr(divwuo_dot); break;
			case PPC_31_ADDO:    ic->f = instr(addo);
					  rc_f  = instr(addo_dot); break;
			case PPC_31_ADDCO:   ic->f = instr(addco);
					  rc_f  = instr(addco_dot); break;
			case PPC_31_ADDEO:   ic->f = instr(addeo);
					  rc_f  = instr(addeo_dot); break;
			case PPC_31_ADDMEO:  ic->f = instr(addmeo);
					  rc_f  = instr(addmeo_dot); break;
			case PPC_31_ADDZEO:  ic->f = instr(addzeo);
					  rc_f  = instr(addzeo_dot); break;
			case PPC_31_SUBFO:   ic->f = instr(subfo);
					  rc_f  = instr(subfo_dot); break;
			case PPC_31_SUBFCO:  ic->f = instr(subfco);
					  rc_f  = instr(subfco_dot); break;
			case PPC_31_SUBFEO:  ic->f = instr(subfeo);
					  rc_f  = instr(subfeo_dot); break;
			case PPC_31_SUBFMEO: ic->f = instr(subfmeo);
					  rc_f  = instr(subfmeo_dot); break;
			case PPC_31_SUBFZEO: ic->f = instr(subfzeo);
					  rc_f  = instr(subfzeo_dot); break;
			}
			if (rc)
				ic->f = rc_f;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			break;

#ifndef MODE32
		case PPC_31_SRD:
		case PPC_31_SRAD:
		case PPC_31_CNTLZD:
		case PPC_31_SRADI:
		case PPC_31_SRADI + 1:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			switch (xo) {
			case PPC_31_SRD:    ic->f = RC_INSTR(srd); break;
			case PPC_31_SRAD:   ic->f = RC_INSTR(srad); break;
			case PPC_31_CNTLZD: ic->f = RC_INSTR(cntlzd); break;
			default:/*  sradi  */
				ic->f = RC_INSTR(sradi);
				ic->arg[1] = rb | ((iword & 2) << 4);
			}
			break;

		case PPC_31_MULLD:
		case PPC_31_MULLDO:
		case PPC_31_MULHD:
		case PPC_31_MULHDU:
		case PPC_31_DIVD:
		case PPC_31_DIVDO:
		case PPC_31_DIVDU:
		case PPC_31_DIVDUO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			switch (xo) {
			case PPC_31_MULLD:  ic->f = RC_INSTR(mulld); break;
			case PPC_31_MULLDO: ic->f = RC_INSTR(mulldo); break;
			case PPC_31_MULHD:  ic->f = RC_INSTR(mulhd); break;
			case PPC_31_MULHDU: ic->f = RC_INSTR(mulhdu); break;
			case PPC_31_DIVD:   ic->f = RC_INSTR(divd); break;
			case PPC_31_DIVDO:  ic->f = RC_INSTR(divdo); break;
			case PPC_31_DIVDU:  ic->f = RC_INSTR(divdu); break;
			case PPC_31_DIVDUO: ic->f = RC_INSTR(divduo); break;
			}
			break;
#endif

#ifdef MODE32
		case PPC_31_SLE:
		case PPC_31_SLEQ:
		case PPC_31_SLQ:
		case PPC_31_SLLQ:
		case PPC_31_SRE:
		case PPC_31_SREQ:
		case PPC_31_SRQ:
		case PPC_31_SRLQ:
		case PPC_31_SREA:
		case PPC_31_SRAQ:
		case PPC_31_MASKG:
		case PPC_31_MASKIR:
		case PPC_31_RRIB:
		case PPC_31_SLIQ:
		case PPC_31_SLLIQ:
		case PPC_31_SRIQ:
		case PPC_31_SRLIQ:
		case PPC_31_SRAIQ:
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_601))
				goto unknown;
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[rs]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			switch (xo) {
			case PPC_31_SLE:    ic->f = RC_INSTR(sle); break;
			case PPC_31_SLEQ:   ic->f = RC_INSTR(sleq); break;
			case PPC_31_SLQ:    ic->f = RC_INSTR(slq); break;
			case PPC_31_SLLQ:   ic->f = RC_INSTR(sllq); break;
			case PPC_31_SRE:    ic->f = RC_INSTR(sre); break;
			case PPC_31_SREQ:   ic->f = RC_INSTR(sreq); break;
			case PPC_31_SRQ:    ic->f = RC_INSTR(srq); break;
			case PPC_31_SRLQ:   ic->f = RC_INSTR(srlq); break;
			case PPC_31_SREA:   ic->f = RC_INSTR(srea); break;
			case PPC_31_SRAQ:   ic->f = RC_INSTR(sraq); break;
			case PPC_31_MASKG:  ic->f = RC_INSTR(maskg); break;
			case PPC_31_MASKIR: ic->f = RC_INSTR(maskir); break;
			case PPC_31_RRIB:   ic->f = RC_INSTR(rrib); break;
			case PPC_31_SLIQ:   ic->f = RC_INSTR(sliq); break;
			case PPC_31_SLLIQ:  ic->f = RC_INSTR(slliq); break;
			case PPC_31_SRIQ:   ic->f = RC_INSTR(sriq); break;
			case PPC_31_SRLIQ:  ic->f = RC_INSTR(srliq); break;
			case PPC_31_SRAIQ:  ic->f = RC_INSTR(sraiq); break;
			}
			switch (xo) {
			case PPC_31_SLIQ:
			case PPC_31_SLLIQ:
			case PPC_31_SRIQ:
			case PPC_31_SRLIQ:
			case PPC_31_SRAIQ:
				ic->arg[1] = rb;	/*  the count  */
			}
			break;

		case PPC_31_ABS:
		case PPC_31_ABSO:
		case PPC_31_NABS:
		case PPC_31_NABSO:
		case PPC_31_DOZ:
		case PPC_31_DOZO:
		case PPC_31_MUL:
		case PPC_31_MULO:
		case PPC_31_DIV:
		case PPC_31_DIVO:
		case PPC_31_DIVS:
		case PPC_31_DIVSO:
		case PPC_31_CLCS:
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_601))
				goto unknown;
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			ic->arg[0] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rt]);
			switch (xo) {
			case PPC_31_ABS:    ic->f = RC_INSTR(abs); break;
			case PPC_31_ABSO:   ic->f = RC_INSTR(abso); break;
			case PPC_31_NABS:   ic->f = RC_INSTR(nabs); break;
			case PPC_31_NABSO:  ic->f = RC_INSTR(nabso); break;
			case PPC_31_DOZ:    ic->f = RC_INSTR(doz); break;
			case PPC_31_DOZO:   ic->f = RC_INSTR(dozo); break;
			case PPC_31_MUL:    ic->f = RC_INSTR(mul); break;
			case PPC_31_MULO:   ic->f = RC_INSTR(mulo); break;
			case PPC_31_DIV:    ic->f = RC_INSTR(div); break;
			case PPC_31_DIVO:   ic->f = RC_INSTR(divo); break;
			case PPC_31_DIVS:   ic->f = RC_INSTR(divs); break;
			case PPC_31_DIVSO:  ic->f = RC_INSTR(divso); break;
			case PPC_31_CLCS:   ic->f = instr(clcs); break;
			}
			break;

		case PPC_31_LSCBX:
			if (!(cpu->cd.ppc.cpu_type.flags & PPC_601))
				goto unknown;
			ic->arg[0] = iword;
			ic->f = instr(lscbx);
			break;
#endif

		case PPC_31_LVX:
		case PPC_31_LVXL:
		case PPC_31_STVX:
		case PPC_31_STVXL:
			if (!cpu->cd.ppc.cpu_type.altivec)
				goto unknown;
			load = 0;
			switch (xo) {
			case PPC_31_LVX:
			case PPC_31_LVXL:
				load = 1; break;
			}
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			ic->arg[0] = rs;
			if (ra == 0)
				ic->arg[1] = (size_t)(&cpu->cd.ppc.zero);
			else
				ic->arg[1] = (size_t)(&cpu->cd.ppc.gpr[ra]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.gpr[rb]);
			ic->f = load? instr(lvx) : instr(stvx);
			break;

		default:goto unknown;
		}
		break;

	case PPC_HI6_59:
		xo = (iword >>  1) & 1023;
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		rb = (iword >> 11) & 31;
		rs = (iword >>  6) & 31;	/*  actually frc  */
		rc = iword & 1;

		/*  The 405 has no FPU:  */
		if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
			goto unknown;

		/*  NOTE: Some floating-point instructions are selected
		    using only the lowest 5 bits, not all 10!  */
		switch (xo & 31) {
		case PPC_59_FDIVS:
		case PPC_59_FSUBS:
		case PPC_59_FADDS:
			switch (xo & 31) {
			case PPC_59_FDIVS: ic->f = RC_INSTR(fdivs); break;
			case PPC_59_FSUBS: ic->f = RC_INSTR(fsubs); break;
			case PPC_59_FADDS: ic->f = RC_INSTR(fadds); break;
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			break;
		case PPC_59_FMULS:
			ic->f = RC_INSTR(fmuls);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.fpr[rs]); /* frc */
			break;
		case PPC_59_FSQRTS:
			/*  fsqrt[s] is optional. The 601 (table 10-6), 603e
			    (2.3.1.4), 604e, 750, and 7410 (2.3.1.2 in their
			    manuals) don't have it. XXX guess: the 620 does, as
			    the 970.  */
			if (cpu->cd.ppc.bits == 32)
				goto unknown;
			ic->f = RC_INSTR(fsqrts);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rb]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			break;
		case PPC_59_FRES:
			if (cpu->cd.ppc.cpu_type.flags & PPC_601)
				goto unknown;
			ic->f = RC_INSTR(fres);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rb]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			break;
		case PPC_59_FMSUBS:
		case PPC_59_FMADDS:
		case PPC_59_FNMSUBS:
		case PPC_59_FNMADDS:
			switch (xo & 31) {
			case PPC_59_FMSUBS:  ic->f = RC_INSTR(fmsubs); break;
			case PPC_59_FMADDS:  ic->f = RC_INSTR(fmadds); break;
			case PPC_59_FNMSUBS: ic->f = RC_INSTR(fnmsubs); break;
			case PPC_59_FNMADDS: ic->f = RC_INSTR(fnmadds); break;
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[2] = iword;
			break;
		default:/*  Use all 10 bits of xo:  */
			switch (xo) {
			default:goto unknown;
			}
		}
		break;

	case PPC_HI6_63:
		xo = (iword >>  1) & 1023;
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		rb = (iword >> 11) & 31;
		rs = (iword >>  6) & 31;	/*  actually frc  */
		rc = iword & 1;

		/*  The 405 has no FPU:  */
		if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
			goto unknown;

		/*  NOTE: Some floating-point instructions are selected
		    using only the lowest 5 bits, not all 10!  */
		switch (xo & 31) {
		case PPC_63_FDIV:
		case PPC_63_FSUB:
		case PPC_63_FADD:
			switch (xo & 31) {
			case PPC_63_FDIV: ic->f = RC_INSTR(fdiv); break;
			case PPC_63_FSUB: ic->f = RC_INSTR(fsub); break;
			case PPC_63_FADD: ic->f = RC_INSTR(fadd); break;
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rb]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			break;
		case PPC_63_FMUL:
			ic->f = RC_INSTR(fmul);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[2] = (size_t)(&cpu->cd.ppc.fpr[rs]); /* frc */
			break;
		case PPC_63_FSQRT:
			if (cpu->cd.ppc.bits == 32)
				goto unknown;
			ic->f = RC_INSTR(fsqrt);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rb]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			break;
		case PPC_63_FRSQRTE:
			if (cpu->cd.ppc.cpu_type.flags & PPC_601)
				goto unknown;
			ic->f = RC_INSTR(frsqrte);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rb]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			break;
		case PPC_63_FSEL:
			if (cpu->cd.ppc.cpu_type.flags & PPC_601)
				goto unknown;
			ic->f = RC_INSTR(fsel);
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[2] = iword;
			break;
		case PPC_63_FMSUB:
		case PPC_63_FMADD:
		case PPC_63_FNMSUB:
		case PPC_63_FNMADD:
			switch (xo & 31) {
			case PPC_63_FMSUB:  ic->f = RC_INSTR(fmsub); break;
			case PPC_63_FMADD:  ic->f = RC_INSTR(fmadd); break;
			case PPC_63_FNMSUB: ic->f = RC_INSTR(fnmsub); break;
			case PPC_63_FNMADD: ic->f = RC_INSTR(fnmadd); break;
			}
			ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rt]);
			ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[ra]);
			ic->arg[2] = iword;
			break;
		default:/*  Use all 10 bits of xo:  */
			switch (xo) {
			case PPC_63_FCMPU:
			case PPC_63_FCMPO:
				if (rc)
					goto unknown;
				ic->f = xo == PPC_63_FCMPU?
				    instr(fcmpu) : instr(fcmpo);
				ic->arg[0] = 28 - 4*(rt >> 2);
				ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[ra]);
				ic->arg[2] = (size_t)(&cpu->cd.ppc.fpr[rb]);
				break;
			case PPC_63_FCTID:
			case PPC_63_FCTIDZ:
			case PPC_63_FCFID:
				if (cpu->cd.ppc.bits == 32)
					goto unknown;
				/*  FALLTHROUGH  */
			case PPC_63_FRSP:
			case PPC_63_FCTIW:
			case PPC_63_FCTIWZ:
			case PPC_63_FNEG:
			case PPC_63_FABS:
			case PPC_63_FNABS:
			case PPC_63_FMR:
				switch (xo) {
				case PPC_63_FRSP:
				    ic->f = RC_INSTR(frsp); break;
				case PPC_63_FCTIW:
				    ic->f = RC_INSTR(fctiw); break;
				case PPC_63_FCTIWZ:
				    ic->f = RC_INSTR(fctiwz); break;
				case PPC_63_FCTID:
				    ic->f = RC_INSTR(fctid); break;
				case PPC_63_FCTIDZ:
				    ic->f = RC_INSTR(fctidz); break;
				case PPC_63_FCFID:
				    ic->f = RC_INSTR(fcfid); break;
				case PPC_63_FNEG:
				    ic->f = RC_INSTR(fneg); break;
				case PPC_63_FABS:
				    ic->f = RC_INSTR(fabs); break;
				case PPC_63_FNABS:
				    ic->f = RC_INSTR(fnabs); break;
				case PPC_63_FMR:
				    ic->f = RC_INSTR(fmr); break;
				}
				ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rb]);
				ic->arg[1] = (size_t)(&cpu->cd.ppc.fpr[rt]);
				break;
			case PPC_63_MFFS:
				ic->f = RC_INSTR(mffs);
				ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rt]);
				break;
			case PPC_63_MTFSF:
				ic->f = RC_INSTR(mtfsf);
				ic->arg[0] = (size_t)(&cpu->cd.ppc.fpr[rb]);
				ic->arg[1] = 0;
				for (bi=7; bi>=0; bi--) {
					ic->arg[1] <<= 4;
					if (iword & (1 << (17+bi)))
						ic->arg[1] |= 0xf;
				}
				break;
			case PPC_63_MTFSFI:
				ic->f = RC_INSTR(mtfsfi);
				ic->arg[0] = ((iword >> 12) & 0xf) <<
				    (28 - 4*(rt >> 2));
				ic->arg[1] = 0xfU << (28 - 4*(rt >> 2));
				break;
			case PPC_63_MTFSB0:
			case PPC_63_MTFSB1:
				ic->f = xo == PPC_63_MTFSB0?
				    RC_INSTR(mtfsb0) : RC_INSTR(mtfsb1);
				ic->arg[0] = 0x80000000U >> rt;
				break;
			case PPC_63_MCRFS:
				if (rc)
					goto unknown;
				ic->f = instr(mcrfs);
				ic->arg[0] = 28 - 4*(rt >> 2);
				ic->arg[1] = 28 - 4*(ra >> 2);
				break;
			default:goto unknown;
			}
		}
		break;

	default:goto unknown;
	}

	if (0) {
unknown:
		/*  Stop, if this should have been implemented:  */
		if (ppc_has_instruction(cpu, iword))
			goto bad;

		ic->f = instr(illegal);
		ic->arg[0] = iword;
	}

	/*  In a 1 KB page of the 405, execute the instruction only once, as after
	    a breakpoint, since the next time, there may be something else. See
	    ppc405_translate().  */
	if (is_405 && ((struct DYNTRANS_TC_PHYSPAGE *)
	    cpu->cd.ppc.cur_ic_page)->physaddr == PPC405_SMALL_PAGE)
		single_step_breakpoint = 1;


#define	DYNTRANS_TO_BE_TRANSLATED_TAIL
#include "cpu_dyntrans.c"
#undef	DYNTRANS_TO_BE_TRANSLATED_TAIL
}

