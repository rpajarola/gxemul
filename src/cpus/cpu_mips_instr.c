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
 *  MIPS instructions.
 *
 *  Individual functions should keep track of cpu->n_translated_instrs.
 *  (If no instruction was executed, then it should be decreased. If, say, 4
 *  instructions were combined into one function and executed, then it should
 *  be increased by 3.)
 */


/*
 *  COPROC_AVAILABILITY_CHECK(n) checks for the coprocessor available bit for
 *  coprocessor number n, and causes a CoProcessor Unusable exception if it
 *  is not set.  (Note: For coprocessor 0 checks, use cop0_availability_check!)
 */
#ifndef	COPROC_AVAILABILITY_CHECK
#define	COPROC_AVAILABILITY_CHECK(x)		{		\
		const int cpnr = (x);					\
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page) \
		    / sizeof(struct mips_instr_call);			\
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)		\
		    << MIPS_INSTR_ALIGNMENT_SHIFT);			\
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);	\
		if (!(cpu->cd.mips.coproc[0]->reg[COP0_STATUS] &	\
		    ((uint32_t)1 << (STATUS_CU_SHIFT + cpnr))) ) {		\
			mips_cpu_exception(cpu, EXCEPTION_CPU,		\
			    0, 0, cpnr, 0, 0, 0);			\
			return;						\
		}							\
	}
#endif


#ifndef	COP0_AVAILABILITY_CHECK_INCLUDED
#define	COP0_AVAILABILITY_CHECK_INCLUDED
/*
 *  cop0_is_usable():
 *
 *  Returns 0 if we are currently running in usermode, and the coprocessor
 *  available bit for coprocessor 0 is not set, 1 otherwise.  (R4000
 *  Microprocessor User's Manual, 2nd ed., p. 140; IDT R30xx Family Software
 *  Reference Manual, p. 3-5 and 3-6.)
 */
static inline int cop0_is_usable(struct cpu *cpu)
{
	int in_usermode = 0;
	struct mips_coproc *cp0 = cpu->cd.mips.coproc[0];

	switch (cpu->cd.mips.cpu_type.exc_model) {
	case EXC3K:
		/*
		 *  NOTE: If only the KU bit is checked, Linux crashes.
		 *  The PC counts, too.
		 *
		 *  TODO: Check whether this is true or not for R4000 as well.
		 */
		if (cp0->reg[COP0_STATUS] & MIPS1_SR_KU_CUR &&
		    cpu->pc <= 0x7fffffff)
			in_usermode = 1;
		break;
	default:
		/*  R4000 etc:  (TODO: How about supervisor mode?)  */
		if (((cp0->reg[COP0_STATUS] &
		    STATUS_KSU_MASK) >> STATUS_KSU_SHIFT) != KSU_KERNEL)
			in_usermode = 1;
		if (cp0->reg[COP0_STATUS] & (STATUS_ERL | STATUS_EXL))
			in_usermode = 0;
		break;
	}

	return !in_usermode ||
	    cp0->reg[COP0_STATUS] & (1 << STATUS_CU_SHIFT);
}


/*
 *  cop0_availability_check() causes a CoProcessor Unusable exception if
 *  coprocessor 0 isn't usable (see above).
 *
 *  Returns 1 if ok (i.e. if the coprocessor was usable), 0 on exceptions, with
 *  the PC synchronized.
 */
int cop0_availability_check(struct cpu *cpu, struct mips_instr_call *ic)
{
	int low_pc;

	if (cop0_is_usable(cpu))
		return 1;

	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	mips_cpu_exception(cpu, EXCEPTION_CPU, 0, 0, /* cpnr */ 0, 0, 0, 0);
	return 0;
}
#endif


/*
 *  invalid:  For catching bugs.
 */
X(invalid)
{
	fatal_error(SUBSYS_CPU, "cpu", "FATAL ERROR: An internal error occured in the MIPS"
	    " dyntrans code. Please contact the author with detailed"
	    " repro steps on how to trigger this bug.\n");
}


/*
 *  reserved:  Attempt to execute a reserved instruction (e.g. a 64-bit
 *             instruction on an emulated 32-bit processor).
 */
X(reserved)
{
	/*  Synchronize the PC and cause an exception:  */
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	mips_cpu_exception(cpu, EXCEPTION_RI, 0, 0, 0, 0, 0, 0);
}


/*
 *  cop0_reserved:  A coprocessor 0 instruction which the CPU doesn't have.
 *  As on a real CPU, it gives a CoProcessor Unusable exception where
 *  coprocessor 0 isn't usable (in user mode, without CU0), and a Reserved
 *  Instruction exception otherwise.  (Ultrix 3.1D runs one in user mode.)
 */
X(cop0_reserved)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	instr(reserved)(cpu, ic);
}


/*
 *  unimplemented:  An instruction which the CPU has, but the emulator doesn't.
 *  The emulation stops.
 *
 *  This is for those which cause an exception in some modes.  For the others,
 *  to_be_translated does it.
 *
 *  arg[0] = the instruction word
 */
X(unimplemented)
{
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);

	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	fatal_error_cpu(cpu, SUBSYS_CPU, "cpu", "UNIMPLEMENTED instruction"
	    " %08" PRIx32, (uint32_t) ic->arg[0]);

	/*  Don't go on with the branch, if this is its delay slot:  */
	if (cpu->delay_slot)
		cpu->delay_slot |= EXCEPTION_IN_DELAY_SLOT;
	cpu->cd.mips.next_ic = &nothing_call;
}


/*
 *  cop0_unimplemented:  The same for a coprocessor 0 instruction, except where
 *  coprocessor 0 isn't usable: that causes an exception, as for the others.
 *
 *  arg[0] = the instruction word
 */
X(cop0_unimplemented)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	instr(unimplemented)(cpu, ic);
}


/*
 *  cpu:  Cause a CoProcessor Unusable exception.
 *
 *  arg[0] = the number of the coprocessor
 */
X(cpu)
{
	/*  Synchronize the PC and cause an exception:  */
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	mips_cpu_exception(cpu, EXCEPTION_CPU, 0, 0, ic->arg[0], 0, 0, 0);
}


/*
 *  nop:  Do nothing.
 */
X(nop)
{
}


/*
 *  beq:  Branch if equal
 *  bne:  Branch if not equal
 *  b:  Branch (comparing a register to itself, always true)
 *
 *  arg[0] = pointer to rs
 *  arg[1] = pointer to rt
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(beq)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs == rt;
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(beq_samepage)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs == rt;
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(beq_samepage_addiu)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	cpu->n_translated_instrs ++;
	reg(ic[1].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[1].arg[0]) + (uint32_t)ic[1].arg[2]);
	if (rs == rt)
		cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
	else
		cpu->cd.mips.next_ic ++;
}
X(beq_samepage_nop)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	cpu->n_translated_instrs ++;
	if (rs == rt)
		cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
	else
		cpu->cd.mips.next_ic ++;
}
X(bne)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs != rt;
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bne_samepage)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs != rt;
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bne_samepage_addiu)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	cpu->n_translated_instrs ++;
	reg(ic[1].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[1].arg[0]) + (uint32_t)ic[1].arg[2]);
	if (rs != rt)
		cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
	else
		cpu->cd.mips.next_ic ++;
}
X(bne_samepage_nop)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	cpu->n_translated_instrs ++;
	if (rs != rt)
		cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
	else
		cpu->cd.mips.next_ic ++;
}
X(b)
{
	MODE_int_t old_pc = cpu->pc;
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
		    MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc = old_pc + (int32_t)ic->arg[2];
		quick_pc_to_pointers(cpu);
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(b_samepage)
{
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT)))
		cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  beql:  Branch if equal likely
 *  bnel:  Branch if not equal likely
 *
 *  arg[0] = pointer to rs
 *  arg[1] = pointer to rt
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(beql)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs == rt;
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(beql_samepage)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs == rt;
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bnel)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs != rt;
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bnel_samepage)
{
	MODE_uint_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	int x = rs != rt;
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  blez:   Branch if less than or equal
 *  blezl:  Branch if less than or equal likely
 *
 *  arg[0] = pointer to rs
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(blez)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs <= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(blez_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs <= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(blezl)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs <= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(blezl_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs <= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  bltz:   Branch if less than
 *  bltzl:  Branch if less than likely
 *
 *  arg[0] = pointer to rs
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(bltz)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bltz_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bltzl)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bltzl_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  bgez:   Branch if greater than or equal
 *  bgezl:  Branch if greater than or equal likely
 *
 *  arg[0] = pointer to rs
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(bgez)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bgez_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bgezl)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bgezl_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  bgezal:   Branch if greater than or equal (and link)
 *  bgezall:  Branch if greater than or equal (and link) likely
 *
 *  arg[0] = pointer to rs
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(bgezal)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bgezal_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bgezall)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bgezall_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs >= 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  bltzal:   Branch if less than zero (and link)
 *  bltzall:  Branch if less than zero (and link) likely
 *
 *  arg[0] = pointer to rs
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(bltzal)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bltzal_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bltzall)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bltzall_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs < 0), low_pc;

	cpu->delay_slot = TO_BE_DELAYED;
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[MIPS_GPR_RA] = cpu->pc + 8;

	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  bgtz:   Branch if greater than zero
 *  bgtzl:  Branch if greater than zero likely
 *
 *  arg[0] = pointer to rs
 *  arg[2] = (int32_t) relative offset from the next instruction
 */
X(bgtz)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs > 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bgtz_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs > 0);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}
X(bgtzl)
{
	MODE_int_t old_pc = cpu->pc;
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs > 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(bgtzl_samepage)
{
	MODE_int_t rs = reg(ic->arg[0]);
	int x = (rs > 0);
	cpu->delay_slot = TO_BE_DELAYED;
	if (x)
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		if (x)
			cpu->cd.mips.next_ic = (struct mips_instr_call *)
			    ic->arg[2];
		else
			cpu->cd.mips.next_ic ++;
	}
	cpu->delay_slot = NOT_DELAYED;
}


#ifndef	RFE_INTERRUPT_INCLUDED
#define	RFE_INTERRUPT_INCLUDED
/*
 *  rfe_interrupt():  An rfe in the delay slot of a jr enabled a pending
 *  interrupt (X(rfe)); the jr has jumped, and the interrupt is taken before
 *  the instruction there, if it is still pending and enabled.
 */
static void rfe_interrupt(struct cpu *cpu)
{
	uint32_t status = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
	uint32_t cause = cpu->cd.mips.coproc[0]->reg[COP0_CAUSE];

	cpu->cd.mips.rfe_interrupt = 0;
	if (status & MIPS_SR_INT_IE && status & cause & STATUS_IM_MASK)
		mips_cpu_exception(cpu, EXCEPTION_INT, 0, 0, 0, 0, 0, 0);
}
#endif


/*
 *  jr, jalr: Jump to a register [and link].
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to rd (for jalr)
 *  arg[2] = (int32_t) relative offset of the next instruction
 */
X(jr)
{
	MODE_int_t rs = reg(ic->arg[0]);
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		cpu->pc = rs;
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		quick_pc_to_pointers(cpu);
		if (unlikely(cpu->cd.mips.rfe_interrupt))
			rfe_interrupt(cpu);
	} else {
		cpu->delay_slot = NOT_DELAYED;
		cpu->cd.mips.rfe_interrupt = 0;
	}
}
X(jr_ra)
{
	MODE_int_t rs = cpu->cd.mips.gpr[MIPS_GPR_RA];
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		cpu->pc = rs;
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		quick_pc_to_pointers(cpu);
		if (unlikely(cpu->cd.mips.rfe_interrupt))
			rfe_interrupt(cpu);
	} else {
		cpu->delay_slot = NOT_DELAYED;
		cpu->cd.mips.rfe_interrupt = 0;
	}
}
X(jr_ra_addiu)
{
	/*  jr ra, followed by an addiu  */
	MODE_int_t rs = cpu->cd.mips.gpr[MIPS_GPR_RA];
	reg(ic[1].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[1].arg[0]) + (uint32_t)ic[1].arg[2]);
	cpu->pc = rs;
	quick_pc_to_pointers(cpu);
	cpu->n_translated_instrs ++;
}
X(jr_ra_trace)
{
	MODE_int_t rs = cpu->cd.mips.gpr[MIPS_GPR_RA];
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		cpu->pc = rs;
		cpu_functioncall_trace_return(cpu);
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		quick_pc_to_pointers(cpu);
		if (unlikely(cpu->cd.mips.rfe_interrupt))
			rfe_interrupt(cpu);
	} else {
		cpu->delay_slot = NOT_DELAYED;
		cpu->cd.mips.rfe_interrupt = 0;
	}
}
X(jalr)
{
	MODE_int_t rs = reg(ic->arg[0]), rd;
	cpu->delay_slot = TO_BE_DELAYED;
	rd = cpu->pc & ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
	    MIPS_INSTR_ALIGNMENT_SHIFT);
	rd += (int32_t)ic->arg[2];
	reg(ic->arg[1]) = rd;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		cpu->pc = rs;
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		quick_pc_to_pointers(cpu);
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(jalr_trace)
{
	MODE_int_t rs = reg(ic->arg[0]), rd;
	cpu->delay_slot = TO_BE_DELAYED;
	rd = cpu->pc & ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
	    MIPS_INSTR_ALIGNMENT_SHIFT);
	rd += (int32_t)ic->arg[2];
	reg(ic->arg[1]) = rd;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		cpu->pc = rs;
		cpu_functioncall_trace(cpu, cpu->pc);
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		quick_pc_to_pointers(cpu);
	} else
		cpu->delay_slot = NOT_DELAYED;
}


/*
 *  j, jal:  Jump [and link].
 *
 *  arg[0] = lowest 28 bits of new pc (the 4 highest bits stay as they are;
 *           IRIX 4's X server calls from a display module at 0x05c00000
 *           into its own code at 0x00400000).
 *  arg[1] = offset from start of page to the jal instruction + 8
 */
X(j)
{
	MODE_int_t old_pc = cpu->pc;
	cpu->delay_slot = TO_BE_DELAYED;
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		old_pc &= ~0x0fffffff;
		cpu->pc = old_pc | (uint32_t)ic->arg[0];
		quick_pc_to_pointers(cpu);
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(jal)
{
	MODE_int_t old_pc = cpu->pc;
	cpu->delay_slot = TO_BE_DELAYED;
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[31] = (MODE_int_t)cpu->pc + (int32_t)ic->arg[1];
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		old_pc &= ~0x0fffffff;
		cpu->pc = old_pc | (int32_t)ic->arg[0];
		quick_pc_to_pointers(cpu);
	} else
		cpu->delay_slot = NOT_DELAYED;
}
X(jal_trace)
{
	MODE_int_t old_pc = cpu->pc;
	cpu->delay_slot = TO_BE_DELAYED;
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->cd.mips.gpr[31] = (MODE_int_t)cpu->pc + (int32_t)ic->arg[1];
	ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;
	if (likely(!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT))) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		old_pc &= ~0x0fffffff;
		cpu->pc = old_pc | (int32_t)ic->arg[0];
		cpu_functioncall_trace(cpu, cpu->pc);
		quick_pc_to_pointers(cpu);
	} else
		cpu->delay_slot = NOT_DELAYED;
}


/*
 *  cache:  Cache operation.  It needs coprocessor 0 (VR5000/VR10000 Instruction
 *  manual, p. 72; TX39 Family Core Architecture User's Manual, p. 133).
 *
 *  Most operations translate the address like a load, but a page that isn't dirty is
 *  ok, and so is an unaligned address (MIPS32, vol. II-A, rev 3.02, p. 92; R4000
 *  Microprocessor User's Manual, 2nd ed., p. A-43).
 *
 *  arg[0] = pointer to rs (the base register)
 *  arg[1] = the exceptions that the address can cause (see mips_cache_translates())
 *  arg[2] = (int32_t) offset
 */
X(cache)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	if (ic->arg[1]) {
		MODE_int_t addr = reg(ic->arg[0]) + (int32_t)ic->arg[2];
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		uint64_t paddr;

		/*  Synchronize the PC, since this can cause an exception:  */
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

		if ((ic->arg[1] == 1 || mips_is_address_error(cpu, addr)) &&
		    !cpu->translate_v2p(cpu, addr, &paddr, 0))
			return;
	}

	/*  TODO: Implement cache operations.  */

	/*  Make sure the rmw bit is cleared:  */
	cpu->cd.mips.rmw = 0;
}


/*
 *  synci:  Synchronize caches to make instruction writes effective (MIPS32/64 rev 2).
 *
 *  Stores invalidate code translations, so nothing has to be done here. But the
 *  address is translated like that of a load (MIPS32, vol. II-A, rev 3.02, p. 259).
 *  In user mode, a kernel address "may" cause an Address Error, as it does here.
 *
 *  arg[0] = pointer to rs (the base register)
 *  arg[2] = (int32_t) offset
 */
X(synci)
{
	MODE_int_t addr = reg(ic->arg[0]) + (int32_t)ic->arg[2];
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	uint64_t paddr;

	/*  Synchronize the PC, since this can cause an exception:  */
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	cpu->translate_v2p(cpu, addr, &paddr, 0);
}


/*
 *  tgei:  Trap if Greater-or-Equal Immediate.
 *  tgeiu:  Trap if Greater-or-Equal Immediate Unsigned.
 *  tlti:  Trap if Less-Than Immediate.
 *  tltiu:  Trap if Less-Than Immediate Unsigned.
 *  teqi:  Trap if Equal Immediate.
 *  tnei:  Trap if Not-Equal Immediate.
 *
 *  arg[0] = pointer to rs
 *  arg[2] = immediate value, sign-extended to native word size
 */
X(tgei)
{
	MODE_int_t rs = reg(ic->arg[0]);
	MODE_int_t imm = ic->arg[2];

	if (rs >= imm) {
		/*  Synchronize the PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tgeiu)
{
	MODE_uint_t rs = reg(ic->arg[0]);
	MODE_uint_t imm = ic->arg[2];

	if (rs >= imm) {
		/*  Synchronize the PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tlti)
{
	MODE_int_t rs = reg(ic->arg[0]);
	MODE_int_t imm = ic->arg[2];

	if (rs < imm) {
		/*  Synchronize the PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tltiu)
{
	MODE_uint_t rs = reg(ic->arg[0]);
	MODE_uint_t imm = ic->arg[2];

	if (rs < imm) {
		/*  Synchronize the PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(teqi)
{
	MODE_uint_t rs = reg(ic->arg[0]);
	MODE_uint_t imm = ic->arg[2];

	if (rs == imm) {
		/*  Synchronize the PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tnei)
{
	MODE_uint_t rs = reg(ic->arg[0]);
	MODE_uint_t imm = ic->arg[2];

	if (rs != imm) {
		/*  Synchronize the PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}


/*
 *  ins: Insert bitfield.
 *
 *  arg[0] = pointer to rt
 *  arg[1] = pointer to rs
 *  arg[2] = (msb << 5) + lsb
 */
X(ins)
{
	int msb = ic->arg[2] >> 5, pos = ic->arg[2] & 0x1f;
	int size = msb + 1 - pos;
	uint32_t rt = reg(ic->arg[0]);
	uint32_t rs = reg(ic->arg[1]);
	uint32_t mask = (uint32_t)(-1) << pos;

	mask <<= (32 - pos - size);
	mask >>= (32 - pos - size);

	reg(ic->arg[0]) = (int32_t) ((rt & ~mask) | ((rs << pos) & mask));
}


/*
 *  ext:  Extract bitfield.
 *
 *  arg[0] = pointer to rt
 *  arg[1] = pointer to rs
 *  arg[2] = (msbd << 5) + lsb
 *
 *  The result is "unpredictable" if lsb + msbd > 31 (MIPS32 Architecture For
 *  Programmers, vol. II-A, rev 3.02, p. 123); here, the missing bits are 0.
 */
X(ext)
{
	int msbd = ic->arg[2] >> 5, lsb = ic->arg[2] & 0x1f;
	uint32_t rs = reg(ic->arg[1]);
	reg(ic->arg[0]) = (int32_t) ((rs >> lsb) & (0xffffffffU >> (31-msbd)));
}


/*
 *  dext:  Extract bitfield (64-bit).
 *
 *  arg[0] = pointer to rt
 *  arg[1] = pointer to rs
 *  arg[2] = (msbd << 6) + lsb
 *
 *  (As for ext, bits that rs doesn't have are 0.)
 */
X(dext)
{
	int msbd = ic->arg[2] >> 6, lsb = ic->arg[2] & 0x3f;
	uint64_t rs = reg(ic->arg[1]);
	reg(ic->arg[0]) = (rs >> lsb) & (~(uint64_t)0 >> (63 - msbd));
}


/*
 *  dins:  Insert bitfield (64-bit).
 *
 *  arg[0] = pointer to rt
 *  arg[1] = pointer to rs
 *  arg[2] = (msb << 6) + lsb
 */
X(dins)
{
	int msb = ic->arg[2] >> 6, lsb = ic->arg[2] & 0x3f;
	uint64_t rt = reg(ic->arg[0]), rs = reg(ic->arg[1]);

	/*  (If lsb > msb, which is "unpredictable", rt isn't changed.)  */
	uint64_t mask = (~(uint64_t)0 << lsb) & (~(uint64_t)0 >> (63 - msb));

	reg(ic->arg[0]) = (rt & ~mask) | ((rs << lsb) & mask);
}


/*
 *  dsbh:  Doubleword swap bytes within half-word
 *  dshd:  Doubleword swap half-words within double-word
 *  wsbh:  Word swap bytes within half-word
 *  wsbw:  Word swap bytes within word (Allegrex)
 *  bitrev: Reverse the bits of a word (Allegrex)
 *  seb:   Sign-extend byte
 *  seh:   Sign-extend half-word
 *
 *  arg[0] = pointer to rt
 *  arg[1] = pointer to rd
 */
X(dsbh)
{
	uint64_t x = reg(ic->arg[0]);
	x = ((x & 0x00ff00ff00ff00ffULL) << 8)
	  | ((x & 0xff00ff00ff00ff00ULL) >> 8);
	reg(ic->arg[1]) = x;
}
X(dshd)
{
	uint64_t x = reg(ic->arg[0]);
	x = ((x & 0x000000000000ffffULL) << 48)
	  | ((x & 0x00000000ffff0000ULL) << 16)
	  | ((x & 0x0000ffff00000000ULL) >> 16)
	  | ((x & 0xffff000000000000ULL) >> 48);
	reg(ic->arg[1]) = x;
}
X(wsbh)
{
	uint32_t x = reg(ic->arg[0]);
	x = ((x & 0x00ff00ff) << 8) | ((x & 0xff00ff00) >> 8);
	reg(ic->arg[1]) = (int32_t) x;
}
X(wsbw)
{
	uint32_t x = reg(ic->arg[0]);
	x = (x << 24) | ((x & 0xff00) << 8) | ((x >> 8) & 0xff00) | (x >> 24);
	reg(ic->arg[1]) = (int32_t) x;
}
X(bitrev)
{
	uint32_t x = reg(ic->arg[0]), result = 0;
	int i;
	for (i = 0; i < 32; i++)
		result |= ((x >> i) & 1) << (31 - i);
	reg(ic->arg[1]) = (int32_t) result;
}
X(seb) { reg(ic->arg[1]) = (int8_t)reg(ic->arg[0]); }
X(seh) { reg(ic->arg[1]) = (int16_t)reg(ic->arg[0]); }


/*
 *  2-register + immediate:
 *
 *  arg[0] = pointer to rs
 *  arg[1] = pointer to rt
 *  arg[2] = uint32_t immediate value
 */
X(andi) { reg(ic->arg[1]) = reg(ic->arg[0]) & (uint32_t)ic->arg[2]; }
X(ori)  { reg(ic->arg[1]) = reg(ic->arg[0]) | (uint32_t)ic->arg[2]; }
X(xori) { reg(ic->arg[1]) = reg(ic->arg[0]) ^ (uint32_t)ic->arg[2]; }


/*
 *  2-register:
 *
 *  When the lowest number is divided by -1, the quotient is the lowest number
 *  (the overflow isn't noticed), and the remainder is 0:  EE Core Instruction
 *  Set Manual, p. 51.
 *  XXX guess: other CPUs, whose manuals don't say it, do the same.
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to rt
 */
X(div)
{
	int32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	int32_t res, rem;
	if (b == 0)
		res = 0, rem = a;
	else if (a == (int32_t)0x80000000U && b == -1)
		res = a, rem = 0;	/*  see above  */
	else
		res = a / b, rem = a - b*res;
	cpu->cd.mips.lo = (int32_t)res;
	cpu->cd.mips.hi = (int32_t)rem;
}
X(divu)
{
	uint32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	uint32_t res, rem;
	if (b == 0)
		res = 0, rem = a;
	else
		res = a / b, rem = a - b*res;
	cpu->cd.mips.lo = (int32_t)res;
	cpu->cd.mips.hi = (int32_t)rem;
}
X(ddiv)
{
	int64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	int64_t res, rem;
	if (b == 0)
		res = 0, rem = a;
	else if (a == (int64_t)0x8000000000000000ULL && b == -1)
		res = a, rem = 0;	/*  see above  */
	else
		res = a / b, rem = a - b*res;
	cpu->cd.mips.lo = res;
	cpu->cd.mips.hi = rem;
}
X(ddivu)
{
	uint64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	uint64_t res, rem;
	if (b == 0)
		res = 0;
	else
		res = a / b;
	rem = a - b*res;
	cpu->cd.mips.lo = res;
	cpu->cd.mips.hi = rem;
}
X(mult)
{
	int32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	int64_t res = (int64_t)a * (int64_t)b;
	cpu->cd.mips.lo = (int32_t)res;
	cpu->cd.mips.hi = (int32_t)(res >> 32);
}
X(mult_rd)
{
	/*  R5900, TX79/C790, and TX39 multiplication, stores result in
	    hi, lo, and a third register  */
	int32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	int64_t res = (int64_t)a * (int64_t)b;
	cpu->cd.mips.lo = (int32_t)res;
	cpu->cd.mips.hi = (int32_t)(res >> 32);
	reg(ic->arg[2]) = (int32_t)res;
}
X(multu)
{
	uint32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	uint64_t res = (uint64_t)a * (uint64_t)b;
	cpu->cd.mips.lo = (int32_t)res;
	cpu->cd.mips.hi = (int32_t)(res >> 32);
}
X(multu_rd)
{
	/*  R5900, TX79/C790, and TX39 multiplication, stores result in
	    hi, lo, and a third register  */
	uint32_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	uint64_t res = (uint64_t)a * (uint64_t)b;
	cpu->cd.mips.lo = (int32_t)res;
	cpu->cd.mips.hi = (int32_t)(res >> 32);
	reg(ic->arg[2]) = (int32_t)res;
}

/*
 *  The VR5432's multiplications (User's Manual, vol. 2, p. 459 to 490, 497):
 *  the product is copied to hi and lo, or is added to or subtracted from them,
 *  and the new hi or lo is also written to a third register.
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to rt
 *  arg[2] = ptr to rd
 */
#define	VR5432_MULT(name,type,op,old_hilo,to_rd)			\
X(name)									\
{									\
	uint64_t product = (int64_t)(type)reg(ic->arg[0]) *		\
	    (int64_t)(type)reg(ic->arg[1]);				\
	uint64_t hilo = (old_hilo) op product;				\
	cpu->cd.mips.lo = (int32_t)hilo;				\
	cpu->cd.mips.hi = (int32_t)(hilo >> 32);			\
	reg(ic->arg[2]) = cpu->cd.mips.to_rd;				\
}
#define	HILO	((cpu->cd.mips.hi << 32) | (uint32_t)cpu->cd.mips.lo)
VR5432_MULT(vr5432_mul,     int32_t,  +, 0,    lo)
VR5432_MULT(vr5432_mulu,    uint32_t, +, 0,    lo)
VR5432_MULT(vr5432_muls,    int32_t,  -, 0,    lo)
VR5432_MULT(vr5432_mulsu,   uint32_t, -, 0,    lo)
VR5432_MULT(vr5432_macc,    int32_t,  +, HILO, lo)
VR5432_MULT(vr5432_maccu,   uint32_t, +, HILO, lo)
VR5432_MULT(vr5432_msac,    int32_t,  -, HILO, lo)
VR5432_MULT(vr5432_msacu,   uint32_t, -, HILO, lo)
VR5432_MULT(vr5432_mulhi,   int32_t,  +, 0,    hi)
VR5432_MULT(vr5432_mulhiu,  uint32_t, +, 0,    hi)
VR5432_MULT(vr5432_mulshi,  int32_t,  -, 0,    hi)
VR5432_MULT(vr5432_mulshiu, uint32_t, -, 0,    hi)
VR5432_MULT(vr5432_macchi,  int32_t,  +, HILO, hi)
VR5432_MULT(vr5432_macchiu, uint32_t, +, HILO, hi)
VR5432_MULT(vr5432_msachi,  int32_t,  -, HILO, hi)
VR5432_MULT(vr5432_msachiu, uint32_t, -, HILO, hi)
#undef	HILO
#undef	VR5432_MULT

/*  In bits 10..6 there is 2 * the index + 1.  The second one is for multu.  */
static void (*instr(vr5432_mults)[8][2])(struct cpu *,
	struct mips_instr_call *) = {
	{ instr(vr5432_mul),	instr(vr5432_mulu) },
	{ instr(vr5432_muls),	instr(vr5432_mulsu) },
	{ instr(vr5432_macc),	instr(vr5432_maccu) },
	{ instr(vr5432_msac),	instr(vr5432_msacu) },
	{ instr(vr5432_mulhi),	instr(vr5432_mulhiu) },
	{ instr(vr5432_mulshi),	instr(vr5432_mulshiu) },
	{ instr(vr5432_macchi),	instr(vr5432_macchiu) },
	{ instr(vr5432_msachi),	instr(vr5432_msachiu) } };

X(dmult)
{
	uint64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]), c = 0;
	uint64_t hi = 0, lo = 0;
	int neg = 0;
	if (a >> 63)
		neg = !neg, a = -a;
	if (b >> 63)
		neg = !neg, b = -b;
	for (; a; a >>= 1) {
		if (a & 1) {
			uint64_t old_lo = lo;
			hi += c;
			lo += b;
			if (lo < old_lo)
				hi ++;
		}
		c = (c << 1) | (b >> 63); b <<= 1;
	}
	if (neg) {
		if (lo == 0)
			hi --;
		lo --;
		hi ^= (int64_t) -1;
		lo ^= (int64_t) -1;
	}
	cpu->cd.mips.lo = lo;
	cpu->cd.mips.hi = hi;
}
X(dmultu)
{
	uint64_t a = reg(ic->arg[0]), b = reg(ic->arg[1]), c = 0;
	uint64_t hi = 0, lo = 0;
	for (; a; a >>= 1) {
		if (a & 1) {
			uint64_t old_lo = lo;
			hi += c;
			lo += b;
			if (lo < old_lo)
				hi ++;
		}
		c = (c << 1) | (b >> 63); b <<= 1;
	}
	cpu->cd.mips.lo = lo;
	cpu->cd.mips.hi = hi;
}
X(tge)
{
	MODE_int_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	if (a >= b) {
		/*  Synch. PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tgeu)
{
	MODE_uint_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	if (a >= b) {
		/*  Synch. PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tlt)
{
	MODE_int_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	if (a < b) {
		/*  Synch. PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tltu)
{
	MODE_uint_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	if (a < b) {
		/*  Synch. PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(teq)
{
	MODE_uint_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	if (a == b) {
		/*  Synch. PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}
X(tne)
{
	MODE_uint_t a = reg(ic->arg[0]), b = reg(ic->arg[1]);
	if (a != b) {
		/*  Synch. PC and cause an exception:  */
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_TR, 0, 0, 0, 0, 0, 0);
	}
}


/*
 *  overflow:  Synchronize the PC and cause an integer overflow exception.
 *
 *  Called by add, addi, sub, dadd, daddi, and dsub, which must not modify their
 *  destination register in this case.
 */
X(overflow)
{
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	mips_cpu_exception(cpu, EXCEPTION_OV, 0, 0, 0, 0, 0, 0);
}


/*
 *  3-register arithmetic instructions:
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to rt
 *  arg[2] = ptr to rd
 */
X(addu) { reg(ic->arg[2]) = (int32_t)(reg(ic->arg[0]) + reg(ic->arg[1])); }
X(add)
{
	int32_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]), rd;

	if (unlikely(__builtin_add_overflow(rs, rt, &rd)))
		instr(overflow)(cpu, ic);
	else
		reg(ic->arg[2]) = rd;
}
X(daddu){ reg(ic->arg[2]) = reg(ic->arg[0]) + reg(ic->arg[1]); }
X(dadd)
{
	int64_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]), rd;

	if (unlikely(__builtin_add_overflow(rs, rt, &rd)))
		instr(overflow)(cpu, ic);
	else
		reg(ic->arg[2]) = rd;
}
X(subu) { reg(ic->arg[2]) = (int32_t)(reg(ic->arg[0]) - reg(ic->arg[1])); }
X(sub)
{
	int32_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]), rd;

	if (unlikely(__builtin_sub_overflow(rs, rt, &rd)))
		instr(overflow)(cpu, ic);
	else
		reg(ic->arg[2]) = rd;
}
X(dsubu){ reg(ic->arg[2]) = reg(ic->arg[0]) - reg(ic->arg[1]); }
X(dsub)
{
	int64_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]), rd;

	if (unlikely(__builtin_sub_overflow(rs, rt, &rd)))
		instr(overflow)(cpu, ic);
	else
		reg(ic->arg[2]) = rd;
}
X(slt) {
	reg(ic->arg[2]) =
	    (MODE_int_t)reg(ic->arg[0]) < (MODE_int_t)reg(ic->arg[1]);
}
X(sltu) {
	reg(ic->arg[2]) =
	    (MODE_uint_t)reg(ic->arg[0]) < (MODE_uint_t)reg(ic->arg[1]);
}
X(and) { reg(ic->arg[2]) = reg(ic->arg[0]) & reg(ic->arg[1]); }
X(or)  { reg(ic->arg[2]) = reg(ic->arg[0]) | reg(ic->arg[1]); }
X(xor) { reg(ic->arg[2]) = reg(ic->arg[0]) ^ reg(ic->arg[1]); }
X(nor) { reg(ic->arg[2]) = ~(reg(ic->arg[0]) | reg(ic->arg[1])); }
X(sll) { reg(ic->arg[2]) = (int32_t)(reg(ic->arg[0]) << (int32_t)ic->arg[1]); }
X(sllv){ int32_t sa = reg(ic->arg[1]) & 31;
	 reg(ic->arg[2]) = (int32_t)(reg(ic->arg[0]) << sa); }
X(srl) { reg(ic->arg[2]) = (int32_t)((uint32_t)reg(ic->arg[0]) >> ic->arg[1]); }
X(srlv){ int32_t sa = reg(ic->arg[1]) & 31;
	 reg(ic->arg[2]) = (int32_t)((uint32_t)reg(ic->arg[0]) >> sa); }
X(sra) { reg(ic->arg[2]) = (int32_t)((int32_t)reg(ic->arg[0]) >> ic->arg[1]); }
X(srav){ int32_t sa = reg(ic->arg[1]) & 31;
	 reg(ic->arg[2]) = (int32_t)((int32_t)reg(ic->arg[0]) >> sa); }
X(dsll) { reg(ic->arg[2]) = (uint64_t)reg(ic->arg[0]) << ic->arg[1]; }
X(dsllv){ int64_t sa = reg(ic->arg[1]) & 63;
	 reg(ic->arg[2]) = reg(ic->arg[0]) << sa; }
X(dsrl) { reg(ic->arg[2]) = (int64_t)((uint64_t)reg(ic->arg[0]) >>
	(uint64_t) ic->arg[1]);}
X(dsrlv){ int64_t sa = reg(ic->arg[1]) & 63;
	 reg(ic->arg[2]) = (uint64_t)reg(ic->arg[0]) >> sa; }
X(dsra) { reg(ic->arg[2]) = (int64_t)reg(ic->arg[0]) >> (int64_t)ic->arg[1]; }
X(dsrav){ int64_t sa = reg(ic->arg[1]) & 63;
	 reg(ic->arg[2]) = (int64_t)reg(ic->arg[0]) >> sa; }
X(mul) { reg(ic->arg[2]) = (int32_t)
	( (uint32_t)reg(ic->arg[0]) * (uint32_t)reg(ic->arg[1]) ); }
X(movn) { if (reg(ic->arg[1])) reg(ic->arg[2]) = reg(ic->arg[0]); }
X(movz) { if (!reg(ic->arg[1])) reg(ic->arg[2]) = reg(ic->arg[0]); }

X(ror)
{
	uint32_t result = reg(ic->arg[0]);
	int sa = ic->arg[1];

	result = (result >> sa) | (result << (-sa & 31));

	reg(ic->arg[2]) = (int32_t) result;
}

X(rorv)
{
	uint32_t result = reg(ic->arg[0]);
	int sa = reg(ic->arg[1]) & 31;

	result = (result >> sa) | (result << (-sa & 31));

	reg(ic->arg[2]) = (int32_t) result;
}

X(dror)
{
	uint64_t result = reg(ic->arg[0]);
	int sa = ic->arg[1];

	result = (result >> sa) | (result << (-sa & 63));

	reg(ic->arg[2]) = result;
}

/*
 *  NOTE: The VR5432 User's Manual, vol. 2, p. 408, has only the low 5 bits of
 *  rs as the amount.
 *  XXX guess: this is a mistake there, since the VR5432's dsrlv, etc. use 6
 *  bits, as drotrv of MIPS64 release 2 does.
 */
X(drorv)
{
	uint64_t result = reg(ic->arg[0]);
	int sa = reg(ic->arg[1]) & 63;

	result = (result >> sa) | (result << (-sa & 63));

	reg(ic->arg[2]) = result;
}


/*
 *  p*:  128-bit C790/TX79/R5900 stuff
 *
 *  arg[0] = rs (note: not a pointer)
 *  arg[1] = rt (note: not a pointer)
 *  arg[2] = rd (note: not a pointer)
 */
X(por)
{
	cpu->cd.mips.gpr[ic->arg[2]] = cpu->cd.mips.gpr[ic->arg[0]] |
	    cpu->cd.mips.gpr[ic->arg[1]];
	cpu->cd.mips.gpr_quadhi[ic->arg[2]] =
	    cpu->cd.mips.gpr_quadhi[ic->arg[0]] |
	    cpu->cd.mips.gpr_quadhi[ic->arg[1]];
}
X(pextlw)
{
	uint64_t lo, hi;

	lo = (uint32_t)cpu->cd.mips.gpr[ic->arg[1]] |
	    (uint64_t)((uint64_t)cpu->cd.mips.gpr[ic->arg[0]] << 32);
	hi = (cpu->cd.mips.gpr[ic->arg[0]] & 0xffffffff00000000ULL) |
	    (uint32_t)((uint64_t)cpu->cd.mips.gpr[ic->arg[1]] >> 32);

	cpu->cd.mips.gpr[ic->arg[2]] = lo;
	cpu->cd.mips.gpr_quadhi[ic->arg[2]] = hi;
}


/*
 *  madd, maddu, msub, msubu: Multiply-and-add/subtract
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to rt
 *  arg[2] = ptr to rd (only for madd_rd and maddu_rd: R5900, TX79, and TX39)
 */
X(madd)
{
	int64_t rs = (int32_t)reg(ic->arg[0]), rt = (int32_t)reg(ic->arg[1]);
	uint64_t sum = rs * rt,
	    hilo = (cpu->cd.mips.hi << 32) | (uint32_t)(cpu->cd.mips.lo);
	hilo += sum;
	cpu->cd.mips.hi = (int32_t)(hilo>>32); cpu->cd.mips.lo = (int32_t)hilo;
}
X(madd_rd)
{
	int64_t rs = (int32_t)reg(ic->arg[0]), rt = (int32_t)reg(ic->arg[1]);
	uint64_t sum = rs * rt,
	    hilo = (cpu->cd.mips.hi << 32) | (uint32_t)(cpu->cd.mips.lo);
	hilo += sum;
	cpu->cd.mips.hi = (int32_t)(hilo>>32); cpu->cd.mips.lo = (int32_t)hilo;
	reg(ic->arg[2]) = (int32_t)hilo;
}
X(msub)
{
	int64_t rs = (int32_t)reg(ic->arg[0]), rt = (int32_t)reg(ic->arg[1]);
	uint64_t sum = rs * rt,
	    hilo = (cpu->cd.mips.hi << 32) | (uint32_t)(cpu->cd.mips.lo);
	hilo -= sum;
	cpu->cd.mips.hi = (int32_t)(hilo>>32); cpu->cd.mips.lo = (int32_t)hilo;
}
X(maddu)
{
	uint64_t rs = (uint32_t)reg(ic->arg[0]), rt = (uint32_t)reg(ic->arg[1]);
	uint64_t sum = rs * rt,
	    hilo = (cpu->cd.mips.hi << 32) | (uint32_t)(cpu->cd.mips.lo);
	hilo += sum;
	cpu->cd.mips.hi = (int32_t)(hilo>>32); cpu->cd.mips.lo = (int32_t)hilo;
}
X(maddu_rd)
{
	uint64_t rs = (uint32_t)reg(ic->arg[0]), rt = (uint32_t)reg(ic->arg[1]);
	uint64_t sum = rs * rt,
	    hilo = (cpu->cd.mips.hi << 32) | (uint32_t)(cpu->cd.mips.lo);
	hilo += sum;
	cpu->cd.mips.hi = (int32_t)(hilo>>32); cpu->cd.mips.lo = (int32_t)hilo;
	reg(ic->arg[2]) = (int32_t)hilo;
}
X(msubu)
{
	uint64_t rs = (uint32_t)reg(ic->arg[0]), rt = (uint32_t)reg(ic->arg[1]);
	uint64_t sum = rs * rt,
	    hilo = (cpu->cd.mips.hi << 32) | (uint32_t)(cpu->cd.mips.lo);
	hilo -= sum;
	cpu->cd.mips.hi = (int32_t)(hilo>>32); cpu->cd.mips.lo = (int32_t)hilo;
}


/*
 *  max, min:  The larger or smaller of two signed numbers (Allegrex).
 *
 *  arg[0] = ptr to rs
 *  arg[1] = ptr to rt
 *  arg[2] = ptr to rd
 */
X(max)
{
	int32_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	reg(ic->arg[2]) = rs > rt ? rs : rt;
}
X(min)
{
	int32_t rs = reg(ic->arg[0]), rt = reg(ic->arg[1]);
	reg(ic->arg[2]) = rs < rt ? rs : rt;
}


/*
 *  mov:  Move one register into another.
 *
 *  arg[0] = pointer to source
 *  arg[2] = pointer to destination
 */
X(mov)  { reg(ic->arg[2]) = reg(ic->arg[0]); }


/*
 *  clz, clo, dclz, dclo: Count leading zeroes/ones.
 *
 *  arg[0] = pointer to rs
 *  arg[1] = pointer to rd
 */
X(clz)
{
	uint32_t x = reg(ic->arg[0]);
	int count;
	for (count=0; count<32; count++) {
		if (x & 0x80000000UL)
			break;
		x <<= 1;
	}
	reg(ic->arg[1]) = count;
}
X(clo)
{
	uint32_t x = reg(ic->arg[0]);
	int count;
	for (count=0; count<32; count++) {
		if (!(x & 0x80000000UL))
			break;
		x <<= 1;
	}
	reg(ic->arg[1]) = count;
}
X(dclz)
{
	uint64_t x = reg(ic->arg[0]);
	int count;
	for (count=0; count<64; count++) {
		if (x & 0x8000000000000000ULL)
			break;
		x <<= 1;
	}
	reg(ic->arg[1]) = count;
}
X(dclo)
{
	uint64_t x = reg(ic->arg[0]);
	int count;
	for (count=0; count<64; count++) {
		if (!(x & 0x8000000000000000ULL))
			break;
		x <<= 1;
	}
	reg(ic->arg[1]) = count;
}


/*
 *  addi, daddi: Add immediate, overflow detection.
 *  addiu, daddiu: Add immediate.
 *  slti:   Set if less than immediate (signed 32-bit)
 *  sltiu:  Set if less than immediate (signed 32-bit, but unsigned compare)
 *
 *  arg[0] = pointer to rs
 *  arg[1] = pointer to rt
 *  arg[2] = (int32_t) immediate value
 */
X(addi)
{
	int32_t rs = reg(ic->arg[0]), imm = (int32_t)ic->arg[2], rt;

	if (unlikely(__builtin_add_overflow(rs, imm, &rt)))
		instr(overflow)(cpu, ic);
	else
		reg(ic->arg[1]) = rt;
}
X(addiu)
{
	reg(ic->arg[1]) = (int32_t)
	    ((uint32_t)reg(ic->arg[0]) + (uint32_t)ic->arg[2]);
}
X(daddi)
{
	int64_t rs = reg(ic->arg[0]), imm = (int32_t)ic->arg[2], rt;

	if (unlikely(__builtin_add_overflow(rs, imm, &rt)))
		instr(overflow)(cpu, ic);
	else
		reg(ic->arg[1]) = rt;
}
X(daddiu)
{
	reg(ic->arg[1]) = reg(ic->arg[0]) + (int32_t)ic->arg[2];
}
X(slti)
{
	reg(ic->arg[1]) = (MODE_int_t)reg(ic->arg[0]) < (int32_t)ic->arg[2];
}
X(sltiu)
{
	reg(ic->arg[1]) = (MODE_uint_t)reg(ic->arg[0]) <
	   ((MODE_uint_t)(int32_t)ic->arg[2]);
}


/*
 *  set:  Set a register to an immediate (signed) 32-bit value.
 *        (This is the actual implementation of the lui instruction.)
 *
 *  arg[0] = pointer to the register
 *  arg[1] = (int32_t) immediate value
 */
X(set)
{
	reg(ic->arg[0]) = (int32_t)ic->arg[1];
}


/*
 *  cfc0:         Copy from Coprocessor 0.
 *  mfc0, dmfc0:  Move from Coprocessor 0.
 *  mtc0, dmtc0:  Move to Coprocessor 0.
 *
 *  arg[0] = pointer to GPR (rt)
 *  arg[1] = coprocessor 0 register number | (select << 5)   (or for the
 *           cfc0 instruction, the coprocessor control register number)
 *  arg[2] = relative addr of this instruction within the page
 */
X(cfc0)
{
	int fs = ic->arg[1] & 31;
	if (!cop0_availability_check(cpu, ic))
		return;
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	reg(ic->arg[0]) = (int32_t)cpu->cd.mips.coproc[0]->fcr[fs];
}
X(mfc0)
{
	int rd = ic->arg[1] & 31, select = ic->arg[1] >> 5;
	uint64_t tmp;
	if (!cop0_availability_check(cpu, ic))
		return;
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	coproc_register_read(cpu, cpu->cd.mips.coproc[0], rd, &tmp, select);
	reg(ic->arg[0]) = (int32_t)tmp;
}
X(cop0_nop)
{
	/*  Only checks whether coprocessor 0 is usable.  */
	cop0_availability_check(cpu, ic);
}
X(mfc0_select0)
{
	/*  Fast int32_t read, with no side effects:  */
	int rd = ic->arg[1] & 31;
	if (!cop0_availability_check(cpu, ic))
		return;
	reg(ic->arg[0]) = (int32_t)cpu->cd.mips.coproc[0]->reg[rd];
}
X(mtc0)
{
	int rd = ic->arg[1] & 31, select = ic->arg[1] >> 5;
	uint64_t tmp = (int32_t) reg(ic->arg[0]);

	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];

	coproc_register_write(cpu, cpu->cd.mips.coproc[0], rd, &tmp, 0, select);

	/*
	 *  Interrupts enabled, and any interrupt pending? (Note/TODO: This
	 *  code is duplicated in cpu_dyntrans.c. Fix this?)
	 */
	if (rd == COP0_STATUS && !cpu->delay_slot) {
		uint32_t status = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
		uint32_t cause = cpu->cd.mips.coproc[0]->reg[COP0_CAUSE];
		/*  NOTE: STATUS_IE happens to match the enable bit also
		    on R2000/R3000, so this is ok.  */
		if (cpu->cd.mips.cpu_type.exc_model != EXC3K) {
			if (status & (STATUS_EXL | STATUS_ERL))
				status &= ~STATUS_IE;
		}
		/*  Ugly R5900 special case:  (TODO: move this?)  */
		if (cpu->cd.mips.cpu_type.rev == MIPS_R5900 &&
		    !(status & R5900_STATUS_EIE))
			status &= ~STATUS_IE;
		if (status & STATUS_IE && (status & cause & STATUS_IM_MASK)) {
			cpu->pc += sizeof(uint32_t);
			mips_cpu_exception(cpu, EXCEPTION_INT, 0, 0,0,0,0,0);
		}
	}
}
X(dmfc0)
{
	int rd = ic->arg[1] & 31, select = ic->arg[1] >> 5;
	if (!cop0_availability_check(cpu, ic))
		return;
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	coproc_register_read(cpu, cpu->cd.mips.coproc[0], rd,
	    (uint64_t *)ic->arg[0], select);
}
X(dmfc0_select0)
{
	/*  Fast int64_t read, with no side effects:  */
	int rd = ic->arg[1] & 31;
	if (!cop0_availability_check(cpu, ic))
		return;
	reg(ic->arg[0]) = cpu->cd.mips.coproc[0]->reg[rd];
}
X(dmtc0)
{
	int rd = ic->arg[1] & 31, select = ic->arg[1] >> 5;
	if (!cop0_availability_check(cpu, ic))
		return;
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	coproc_register_write(cpu, cpu->cd.mips.coproc[0], rd,
	    (uint64_t *)ic->arg[0], 1, select);
}


/*
 *  cop0_bc:  Branch on the coprocessor 0 condition (BC0F, BC0T)
 *
 *  On an R2000/R3000, the condition is the CpCond0 input pin.  The boards
 *  that use it have it tell that the write buffer is empty, which it
 *  always is here: BC0T branches, and BC0F doesn't.
 *
 *  arg[1] = nd and tf bits
 *  arg[2] = offset from the start of the current page
 */
X(cop0_bc)
{
	MODE_int_t old_pc = cpu->pc;
	int x = 1;

	if (!cop0_availability_check(cpu, ic))
		return;

	/*  Branch on false? Then invert the truth value.  */
	if (!(ic->arg[1] & 1))
		x ^= 1;

	/*  Execute the delay slot (except if it is nullified):  */
	cpu->delay_slot = TO_BE_DELAYED;
	if (x || !(ic->arg[1] & 2))
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;

	if (!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT)) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}


/*
 *  cop1_bc:  Floating point conditional branch.
 *
 *  arg[0] = cc
 *  arg[1] = nd (=2) and tf (=1) bits
 *  arg[2] = offset (relative to start of this page)
 */
X(cop1_bc)
{
	MODE_int_t old_pc = cpu->pc;
	int x, cc = ic->arg[0];

	COPROC_AVAILABILITY_CHECK(1);

	/*  Get the correct condition code bit:  */
	if (cc == 0)
		x = (cpu->cd.mips.coproc[1]->fcr[MIPS_FPU_FCSR]
		    >> MIPS_FCSR_FCC0_SHIFT) & 1;
	else
		x = (cpu->cd.mips.coproc[1]->fcr[MIPS_FPU_FCSR]
		    >> (MIPS_FCSR_FCC1_SHIFT + cc-1)) & 1;

	/*  Branch on false? Then invert the truth value.  */
	if (!(ic->arg[1] & 1))
		x ^= 1;

	/*  Execute the delay slot (except if it is nullified):  */
	cpu->delay_slot = TO_BE_DELAYED;
	if (x || !(ic->arg[1] & 2))
		ic[1].f(cpu, ic+1);
	cpu->n_translated_instrs ++;

	if (!(cpu->delay_slot & EXCEPTION_IN_DELAY_SLOT)) {
		/*  Note: Must be non-delayed when jumping to the new pc:  */
		cpu->delay_slot = NOT_DELAYED;
		if (x) {
			old_pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
			    MIPS_INSTR_ALIGNMENT_SHIFT);
			cpu->pc = old_pc + (int32_t)ic->arg[2];
			quick_pc_to_pointers(cpu);
		} else
			cpu->cd.mips.next_ic ++;
	} else
		cpu->delay_slot = NOT_DELAYED;
}


/*
 *  cop1_slow:  Fallback to legacy cop1 code. (Slow, but it should work.)
 */
X(cop1_slow)
{
	COPROC_AVAILABILITY_CHECK(1);

	coproc_function(cpu, cpu->cd.mips.coproc[1], 1, ic->arg[0]);
}


/*
 *  cop1_reserved:  A coprocessor 1 instruction which the CPU doesn't have.
 *
 *  arg[0] = the instruction word
 */
X(cop1_reserved)
{
	COPROC_AVAILABILITY_CHECK(1);

	coproc_cop1_reserved(cpu, ic->arg[0]);
}


/*
 *  cop1x:  COP1X instruction, on a CPU that has some.
 *
 *  They use coprocessor 1, not 3.  An undefined one is a Reserved Instruction
 *  (VR10000 Series User's Manual, table 14-4; MIPS32 Architecture For
 *  Programmers, vol. II-A, rev 3.02, table A.20).
 *
 *  XXX guess: this is so on all MIPS IV CPUs.
 *
 *  TODO: Implement them.
 *
 *  arg[0] = the instruction word
 */
X(cop1x)
{
	const struct mips_cpu_type_def *type = &cpu->cd.mips.cpu_type;

	COPROC_AVAILABILITY_CHECK(1);

	/*  In release 2, they are only legal if FR = 1 (table A.20):  */
	if (!mips_has_instruction(cpu, ic->arg[0]) ||
	    (type->isa_level >= 32 && type->isa_revision >= 2 &&
	    !(cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & STATUS_FR))) {
		mips_cpu_exception(cpu, EXCEPTION_RI, 0, 0, 0, 0, 0, 0);
		return;
	}

	fatal_error_cpu(cpu, SUBSYS_CPU, "cpu", "UNIMPLEMENTED COP1X instruction"
	    " %08" PRIx32, (uint32_t) ic->arg[0]);
	cpu->cd.mips.next_ic = &nothing_call;
}


/*
 *  cop3:  An instruction for coprocessor 3, on a machine that has one.
 *
 *  The write buffers which are coprocessor 3 only have its condition, for bc3f and
 *  bc3t (see below).
 *
 *  arg[0] = the instruction word
 */
X(cop3)
{
	COPROC_AVAILABILITY_CHECK(3);

	instr(unimplemented)(cpu, ic);
}


/*
 *  bc3f, bc3t:  Branch on the coprocessor 3 condition.
 *
 *  As in cop0_bc, it tells that the write buffer is empty, which it always is here:
 *  bc3t branches, and bc3f doesn't.  Like all coprocessor 3 instructions, they
 *  need CU3, also in kernel mode (IDT R30xx Family Software Reference Manual, p.
 *  3-5 and 3-6).
 *
 *  arg[0] and arg[1] = pointer to the same register (for bc3t)
 *  arg[2] = offset from the start of the current page (for bc3t)
 */
X(bc3f)
{
	COPROC_AVAILABILITY_CHECK(3);
}
X(bc3t)
{
	COPROC_AVAILABILITY_CHECK(3);

	instr(beq)(cpu, ic);
}


/*
 *  dbreak:  VR5432 debug break.  It is a Reserved Instruction unless DME is set
 *  in the Status register (VR5432 User's Manual, vol. 2, p. 393 and 747).
 *
 *  TODO: Implement Debug mode.  mfdr, mtdr, and dret are Reserved Instructions
 *  outside of it (p. 744).
 *
 *  arg[0] = the instruction word
 */
X(dbreak)
{
	if (cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & VR5432_STATUS_DME)
		instr(unimplemented)(cpu, ic);
	else
		instr(reserved)(cpu, ic);
}


/*
 *  syscall, break:  Synchronize the PC and cause an exception.
 */
X(syscall)
{
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<< MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	mips_cpu_exception(cpu, EXCEPTION_SYS, 0, 0, 0, 0, 0, 0);
}
X(break)
{
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<< MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	mips_cpu_exception(cpu, EXCEPTION_BP, 0, 0, 0, 0, 0, 0);
}
X(reboot)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->running = false;
	cpu->cd.mips.next_ic = &nothing_call;
}


/*
 *  cop2_reserved:  An instruction for coprocessor 2 on the R10000, which has a CU2
 *  bit in the Status register, but no coprocessor 2.  If CU2 is set, it is a
 *  Reserved Instruction, also the loads and stores (VR10000 Series User's Manual,
 *  p. 225 and 327).
 *
 *  cop2_nop:  The same on the R4400, where COP2 instructions are nops if CU2 is set
 *  (p. 327).  The loads and stores are "undefined" then, so they stay Coprocessor
 *  Unusable here.
 */
X(cop2_reserved)
{
	COPROC_AVAILABILITY_CHECK(2);

	instr(reserved)(cpu, ic);
}
X(cop2_nop)
{
	COPROC_AVAILABILITY_CHECK(2);
}


/*
 *  promemul:  PROM software emulation.
 */
X(promemul)
{
	/*  Synchronize the PC and call the correct emulation layer:  */
	MODE_int_t old_pc;
	int res = 0, low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<< MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	old_pc = cpu->pc;

	switch (cpu->machine->machine_type) {
	case MACHINE_PMAX:
		res = decstation_prom_emul(cpu);
		break;
	case MACHINE_PS2:
		res = playstation2_sifbios_emul(cpu);
		break;
	case MACHINE_ARC:
	case MACHINE_SGI:
		res = arcbios_emul(cpu);
		break;
	case MACHINE_EVBMIPS:
		res = yamon_emul(cpu);
		break;
	default:debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: Unimplemented machine type for PROM magic trap");
		res = 0;
		break;
	}

	if (res) {
		/*  Return from the PROM call:  */
		cpu->pc = (MODE_int_t)cpu->cd.mips.gpr[MIPS_GPR_RA];
		cpu->delay_slot = NOT_DELAYED;

		if (cpu->machine->show_trace_tree)
			cpu_functioncall_trace_return(cpu);
	} else {
		/*  The PROM call blocks.  */
		cpu->n_translated_instrs += 10;
		cpu->pc = old_pc;
	}

	quick_pc_to_pointers(cpu);
}


/*
 *  tlbw: TLB write indexed and random
 *
 *  arg[0] = 1 for random, 0 for indexed
 *  arg[2] = relative addr of this instruction within the page
 */
X(tlbw)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	coproc_tlbwri(cpu, ic->arg[0]);
}


/*
 *  tlbp: TLB probe
 *  tlbr: TLB read
 *
 *  arg[2] = relative addr of this instruction within the page
 */
X(tlbp)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	coproc_tlbpr(cpu, 0);
}
X(tlbr)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)<<MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc |= ic->arg[2];
	coproc_tlbpr(cpu, 1);
}


/*
 *  ei_or_di:  MIPS32/64 rev 2, Enable or disable interrupts
 *
 *  arg[0] = ptr to rt
 *  arg[1] = non-zero to enable interrupts
 */
X(ei_or_di)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	reg(ic->arg[0]) = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
	if (ic->arg[1])
		cpu->cd.mips.coproc[0]->reg[COP0_STATUS] |= STATUS_IE;
	else
		cpu->cd.mips.coproc[0]->reg[COP0_STATUS] &= ~STATUS_IE;
}


/*
 *  rfe: Return from exception handler (R2000/R3000)
 */
X(rfe)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	/*  Just rotate the interrupt/user bits:  */
	cpu->cd.mips.coproc[0]->reg[COP0_STATUS] =
	    (cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & ~0x3f) |
	    ((cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & 0x3c) >> 2);

	/*
	 *  Note: no pc to pointers conversion is necessary here. Usually the
	 *  rfe instruction resides in the delay slot of a jr k0/k1, and
	 *  it is up to that instruction to do the pointer conversion.
	 *
	 *  An interrupt that is pending and enabled now is taken before the
	 *  next instruction, as on the R3000: at the target of that jr (which
	 *  raises it, X(jr)), or after this rfe outside a delay slot.  The
	 *  dyntrans loop would see it only at the start of its next run, and
	 *  an operating system that posts a software interrupt for the return
	 *  to user mode (an APC) would run user code first.
	 */
	{
		uint32_t status = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
		uint32_t cause = cpu->cd.mips.coproc[0]->reg[COP0_CAUSE];

		if (!(status & MIPS_SR_INT_IE && status & cause & STATUS_IM_MASK))
			return;
		if (cpu->delay_slot) {
			cpu->cd.mips.rfe_interrupt = 1;
			return;
		}
		int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
		    / sizeof(struct mips_instr_call);
		cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT);
		cpu->pc += ((low_pc + 1) << MIPS_INSTR_ALIGNMENT_SHIFT);
		mips_cpu_exception(cpu, EXCEPTION_INT, 0, 0, 0, 0, 0, 0);
	}
}


/*
 *  eret: Return from exception handler (non-R3000 style)
 */
X(eret)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	if (cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & STATUS_ERL) {
		cpu->pc = cpu->cd.mips.coproc[0]->reg[COP0_ERROREPC];
		cpu->cd.mips.coproc[0]->reg[COP0_STATUS] &= ~STATUS_ERL;
	} else {
		cpu->pc = cpu->cd.mips.coproc[0]->reg[COP0_EPC];
		cpu->delay_slot = 0;             
		cpu->cd.mips.coproc[0]->reg[COP0_STATUS] &= ~STATUS_EXL;
	}

	quick_pc_to_pointers(cpu);

	cpu->cd.mips.rmw = 0;   /*  the "LL bit"  */
}


/*
 *  idle:  Called from the implementation of wait, or netbsd_pmax_idle.
 */
X(idle)
{
	/*
	 *  If there is an interrupt, then just return. Otherwise
	 *  re-run the wait instruction (after a delay).
	 */
	uint32_t status = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];
	uint32_t cause = cpu->cd.mips.coproc[0]->reg[COP0_CAUSE];

	if (cpu->cd.mips.cpu_type.exc_model != EXC3K) {
		if (status & (STATUS_EXL | STATUS_ERL))
			status &= ~STATUS_IE;
	}

	/*  Ugly R5900 special case:  (TODO: move this?)  */
	if (cpu->cd.mips.cpu_type.rev == MIPS_R5900 &&
	    !(status & R5900_STATUS_EIE))
		status &= ~STATUS_IE;
	if (status & STATUS_IE && (status & cause & STATUS_IM_MASK))
		return;

	// Sync pc:
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	cpu->cd.mips.next_ic = ic;
	cpu->is_halted = true;

	cpu->wants_to_idle = true;
	cpu->n_translated_instrs += N_DYNTRANS_IDLE_BREAK;
	cpu->cd.mips.next_ic = &nothing_call;
}


/*
 *  wait: Wait for external interrupt.
 */
X(wait)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	instr(idle)(cpu, ic);
}


/*
 *  rdhwr: Read hardware register into gpr (MIPS32/64 rev 2).
 *
 *  Where coprocessor 0 isn't usable, it is a Reserved Instruction, unless the
 *  register's bit in HWREna is set (MIPS32, vol. II-A, rev 3.02, p. 211 and 212).
 *
 *  arg[0] = ptr to rt (destination register)
 *  arg[1] = the hardware register, 0..3
 */
X(rdhwr)
{
	int nr = ic->arg[1];

	if (!(cpu->cd.mips.coproc[0]->reg[COP0_HWRENA] >> nr & 1) &&
	    !cop0_is_usable(cpu)) {
		instr(reserved)(cpu, ic);
		return;
	}

	switch (nr) {

	case MIPS_HWR_CPUNUM:
		reg(ic->arg[0]) = cpu->cpu_id;
		break;

	case MIPS_HWR_SYNCI_STEP:
		/*  The smallest line size of the caches (MIPS64, vol. III, rev
		    3.12, table 9.21), as in the Config1 register:  */
		reg(ic->arg[0]) = cpu->cd.mips.cache_linesize[CACHE_DATA] <
		    cpu->cd.mips.cache_linesize[CACHE_INSTRUCTION] ?
		    cpu->cd.mips.cache_linesize[CACHE_DATA] :
		    cpu->cd.mips.cache_linesize[CACHE_INSTRUCTION];
		break;

	case MIPS_HWR_CC:
		if (mips_count_is_host_time(cpu))
			mips_count_update(cpu, true);
		reg(ic->arg[0]) = cpu->cd.mips.coproc[0]->reg[COP0_COUNT];
		break;

	case MIPS_HWR_CCRES:
		/*  CPU cycles per count.  Without count_half_speed, count runs
		    at emulated_hz, or counts instructions.  */
		reg(ic->arg[0]) = cpu->cd.mips.count_half_speed ? 2 : 1;
		break;
	}
}


#include "tmp_mips_loadstore.c"


/*
 *  Helper for ll, etc.:  An unaligned address causes the same exception as for
 *  the ordinary load or store of 1 << size bytes, which has the same arguments.
 */
static void instr(linked_unaligned)(struct cpu *cpu,
	struct mips_instr_call *ic, int size, int store)
{
#ifdef MODE32
	mips32_loadstore
#else
	mips_loadstore
#endif
	    [ (cpu->byte_order == EMUL_LITTLE_ENDIAN? 0 : 16) +
	    store * 8 + size * 2 + !store]
	    (cpu, ic);
}


/*
 *  Helper for ll and lld, after a load from addr:  Starts the sequence.
 *
 *  LLAddr is for diagnostics only.  It has bits 35..4 of the physical address
 *  (MIPS R4000 Microprocessor User's Manual, 2nd ed., p. 93; VR4300 User's
 *  Manual, p. 154), but on the SB-1 the whole address (SB-1 User's Manual, p.
 *  127).  An R10000 doesn't change the register (VR10000 Series User's Manual,
 *  p. 231).
 *
 *  XXX guess: the others are like the R4000.  (In MIPS32/64, the format
 *  depends on the implementation.)
 */
static void instr(set_linked)(struct cpu *cpu, MODE_int_t addr, int len)
{
	uint64_t paddr;

	cpu->cd.mips.rmw = 1;
	cpu->cd.mips.rmw_addr = addr;
	cpu->cd.mips.rmw_len = len;
	cpu->cd.mips.rmw_paddr = IMPOSSIBLE_PADDR;

	if (!cpu->translate_v2p(cpu, addr, &paddr, FLAG_NOEXCEPTIONS))
		return;

	cpu->cd.mips.rmw_paddr = paddr;

	if (cpu->cd.mips.cpu_type.mmu_model == MMU10K)
		return;

	if (cpu->cd.mips.cpu_type.rev == 0x400 + MIPS_SB1)
		cpu->cd.mips.coproc[0]->reg[COP0_LLADDR] = paddr;
	else
		cpu->cd.mips.coproc[0]->reg[COP0_LLADDR] =
		    (paddr >> 4) & 0xffffffffULL;
}


/*
 *  Helper for sc and scd, when the store fails:  The address is translated
 *  nevertheless, and that may cause an exception (MIPS IV Instruction Set, rev
 *  3.2, p. A-121 and A-124).  Otherwise, rt is set to 0.
 */
static void instr(sc_fails)(struct cpu *cpu, struct mips_instr_call *ic,
	MODE_int_t addr)
{
	uint64_t paddr;

	if (!cpu->translate_v2p(cpu, addr, &paddr, FLAG_WRITEFLAG)) {
		/*  An exception occurred.  */
		return;
	}

	reg(ic->arg[0]) = 0;
	cpu->cd.mips.gpr[MIPS_GPR_ZERO] = 0;
	cpu->cd.mips.rmw = 0;
}


/*
 *  Helper for sc and scd, after a store to addr:  Breaks everybody else's link to
 *  this cache line.  Its physical address counts:  each CPU may use another
 *  virtual one (MIPS IV Instruction Set, rev 3.2, p. A-120 and A-123).
 */
static void instr(break_links)(struct cpu *cpu, MODE_int_t addr)
{
	uint64_t paddr;
	int i;

	if (cpu->machine->ncpus < 2 ||
	    !cpu->translate_v2p(cpu, addr, &paddr, FLAG_NOEXCEPTIONS))
		return;

	for (i = 0; i < cpu->machine->ncpus; i++) {
		struct mips_cpu *other = &cpu->machine->cpus[i]->cd.mips;
		uint64_t mask = ~(uint64_t)
		    (other->cache_linesize[CACHE_DATA] - 1);

		if (((other->rmw_paddr ^ paddr) & mask) == 0)
			other->rmw = 0;
	}
}


/*
 *  Load linked / store conditional:
 *
 *  A Load-linked instruction initiates a RMW (read-modify-write) sequence.
 *
 *  A Store-conditional instruction ends the sequence.
 *
 *  An unaligned address causes an exception, with or without a sequence (MIPS IV
 *  Instruction Set, rev 3.2, p. A-89 and A-121).
 *
 *  arg[0] = ptr to rt (for sc and scd: also if it is $0, which is what they
 *           store then. They set it to 0 again after writing the result.)
 *  arg[1] = ptr to rs
 *  arg[2] = int32_t imm
 */
X(ll)
{
	MODE_int_t addr = reg(ic->arg[1]) + (int32_t)ic->arg[2];
	int low_pc;
	uint8_t word[sizeof(uint32_t)];

	/*  Synch. PC and load using slow memory_rw():  */
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	if (addr & (sizeof(word)-1)) {
		instr(linked_unaligned)(cpu, ic, 2, 0);
		return;
	}

	if (!cpu->memory_rw(cpu, cpu->mem, addr, word,
	    sizeof(word), MEM_READ, CACHE_DATA)) {
		/*  An exception occurred.  */
		return;
	}

	instr(set_linked)(cpu, addr, sizeof(word));

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		reg(ic->arg[0]) = (int32_t) (word[0] + (word[1] << 8)
		    + (word[2] << 16) + ((uint32_t)word[3] << 24));
	else
		reg(ic->arg[0]) = (int32_t) (word[3] + (word[2] << 8)
		    + (word[1] << 16) + ((uint32_t)word[0] << 24));
}
X(lld)
{
	MODE_int_t addr = reg(ic->arg[1]) + (int32_t)ic->arg[2];
	int low_pc;
	uint8_t word[sizeof(uint64_t)];

	/*  Synch. PC and load using slow memory_rw():  */
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	if (addr & (sizeof(word)-1)) {
		instr(linked_unaligned)(cpu, ic, 3, 0);
		return;
	}

	if (!cpu->memory_rw(cpu, cpu->mem, addr, word,
	    sizeof(word), MEM_READ, CACHE_DATA)) {
		/*  An exception occurred.  */
		return;
	}

	instr(set_linked)(cpu, addr, sizeof(word));

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		reg(ic->arg[0]) = word[0] + (word[1] << 8)
		    + (word[2] << 16) + ((uint64_t)word[3] << 24) +
		    + ((uint64_t)word[4] << 32) + ((uint64_t)word[5] << 40)
		    + ((uint64_t)word[6] << 48) + ((uint64_t)word[7] << 56);
	else
		reg(ic->arg[0]) = word[7] + (word[6] << 8)
		    + (word[5] << 16) + ((uint64_t)word[4] << 24) +
		    + ((uint64_t)word[3] << 32) + ((uint64_t)word[2] << 40)
		    + ((uint64_t)word[1] << 48) + ((uint64_t)word[0] << 56);
}
X(sc)
{
	MODE_int_t addr = reg(ic->arg[1]) + (int32_t)ic->arg[2];
	uint64_t r = reg(ic->arg[0]);
	int low_pc;
	uint8_t word[sizeof(uint32_t)];

	/*  Synch. PC and store using slow memory_rw():  */
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	if (addr & (sizeof(word)-1)) {
		instr(linked_unaligned)(cpu, ic, 2, 1);
		return;
	}

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN) {
		word[0]=r; word[1]=r>>8; word[2]=r>>16; word[3]=r>>24;
	} else {
		word[3]=r; word[2]=r>>8; word[1]=r>>16; word[0]=r>>24;
	}

	/*  If rmw is 0, then the store failed.  (This cache-line was written
	    to by someone else.)  */
	if (cpu->cd.mips.rmw == 0 || (MODE_int_t)cpu->cd.mips.rmw_addr != addr
	    || cpu->cd.mips.rmw_len != sizeof(word)) {
		instr(sc_fails)(cpu, ic, addr);
		return;
	}

	if (!cpu->memory_rw(cpu, cpu->mem, addr, word,
	    sizeof(word), MEM_WRITE, CACHE_DATA)) {
		/*  An exception occurred.  */
		return;
	}

	/*  We succeeded.  */
	instr(break_links)(cpu, addr);

	reg(ic->arg[0]) = 1;
	cpu->cd.mips.gpr[MIPS_GPR_ZERO] = 0;
	cpu->cd.mips.rmw = 0;
}
X(scd)
{
	MODE_int_t addr = reg(ic->arg[1]) + (int32_t)ic->arg[2];
	uint64_t r = reg(ic->arg[0]);
	int low_pc;
	uint8_t word[sizeof(uint64_t)];

	/*  Synch. PC and store using slow memory_rw():  */
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	if (addr & (sizeof(word)-1)) {
		instr(linked_unaligned)(cpu, ic, 3, 1);
		return;
	}

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN) {
		word[0]=r;     word[1]=r>>8; word[2]=r>>16; word[3]=r>>24;
		word[4]=r>>32; word[5]=r>>40; word[6]=r>>48; word[7]=r>>56;
	} else {
		word[7]=r;     word[6]=r>>8; word[5]=r>>16; word[4]=r>>24;
		word[3]=r>>32; word[2]=r>>40; word[1]=r>>48; word[0]=r>>56;
	}

	/*  If rmw is 0, then the store failed.  (This cache-line was written
	    to by someone else.)  */
	if (cpu->cd.mips.rmw == 0 || (MODE_int_t)cpu->cd.mips.rmw_addr != addr
	    || cpu->cd.mips.rmw_len != sizeof(word)) {
		instr(sc_fails)(cpu, ic, addr);
		return;
	}

	if (!cpu->memory_rw(cpu, cpu->mem, addr, word,
	    sizeof(word), MEM_WRITE, CACHE_DATA)) {
		/*  An exception occurred.  */
		return;
	}

	/*  We succeeded.  */
	instr(break_links)(cpu, addr);

	reg(ic->arg[0]) = 1;
	cpu->cd.mips.gpr[MIPS_GPR_ZERO] = 0;
	cpu->cd.mips.rmw = 0;
}


/*
 *  lwc1, swc1:  Coprocessor 1 load/store (32-bit)
 *  ldc1, sdc1:  Coprocessor 1 load/store (64-bit)
 *
 *  arg[0] = ptr to coprocessor register
 *  arg[1] = ptr to rs (base pointer register)
 *  arg[2] = int32_t imm
 *
 *  With FR=0, the high half of a 64-bit value is in the next register (after
 *  register 31: 0; that such a pair is undefined doesn't matter here).
 */
X(lwc1)
{
	COPROC_AVAILABILITY_CHECK(1);

#ifdef MODE32
	mips32_loadstore
#else
	mips_loadstore
#endif
	    [ (cpu->byte_order == EMUL_LITTLE_ENDIAN? 0 : 16) + 2 * 2 + 1]
	    (cpu, ic);
}
X(swc1)
{
	COPROC_AVAILABILITY_CHECK(1);

#ifdef MODE32
	mips32_loadstore
#else
	mips_loadstore
#endif
	    [ (cpu->byte_order == EMUL_LITTLE_ENDIAN? 0 : 16) + 8 + 2 * 2]
	    (cpu, ic);
}
X(ldc1)
{
	int use_fp_pairs =
	    !(cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & STATUS_FR);
	uint64_t fpr, old, *backup_ptr, *regs = cpu->cd.mips.coproc[1]->reg;

	COPROC_AVAILABILITY_CHECK(1);

	backup_ptr = (uint64_t *) ic->arg[0];
	ic->arg[0] = (size_t) &fpr;

	old = *backup_ptr;
	if (use_fp_pairs)
		old = (uint32_t) old |
		    (regs[(backup_ptr - regs + 1) & 31] << 32);
	fpr = old;

#ifdef MODE32
	mips32_loadstore
#else
	mips_loadstore
#endif
	    [ (cpu->byte_order == EMUL_LITTLE_ENDIAN? 0 : 16) + 3 * 2 + 1]
	    (cpu, ic);

	/*  If the load caused an exception, then fpr still has the old value,
	    and the register isn't changed.  */
	if (fpr == old) {
		/*  Nothing to do.  */
	} else if (use_fp_pairs) {
		backup_ptr[0] = (int64_t)(int32_t) fpr;
		regs[(backup_ptr - regs + 1) & 31] = (int64_t)(int32_t) (fpr >> 32);
	} else {
		*backup_ptr = fpr;
	}

	ic->arg[0] = (size_t) backup_ptr;
}
X(sdc1)
{
	int use_fp_pairs =
	    !(cpu->cd.mips.coproc[0]->reg[COP0_STATUS] & STATUS_FR);
	uint64_t fpr, *backup_ptr, *regs = cpu->cd.mips.coproc[1]->reg;

	COPROC_AVAILABILITY_CHECK(1);

	backup_ptr = (uint64_t *) ic->arg[0];
	ic->arg[0] = (size_t) &fpr;

	if (use_fp_pairs) {
		uint32_t lo = backup_ptr[0];
		uint32_t hi = regs[(backup_ptr - regs + 1) & 31];
		fpr = (((uint64_t)hi) << 32) | lo;
	} else {
		fpr = *backup_ptr;
	}

#ifdef MODE32
	mips32_loadstore
#else
	mips_loadstore
#endif
	    [ (cpu->byte_order == EMUL_LITTLE_ENDIAN? 0 : 16) + 8 + 3 * 2]
	    (cpu, ic);

	ic->arg[0] = (size_t) backup_ptr;
}


/*
 *  Unaligned loads/stores:
 *
 *  arg[0] = ptr to rt
 *  arg[1] = ptr to rs
 *  arg[2] = int32_t imm
 */
X(lwl) { mips_unaligned_loadstore(cpu, ic, 1, sizeof(uint32_t), 0); }
X(lwr) { mips_unaligned_loadstore(cpu, ic, 0, sizeof(uint32_t), 0); }
X(ldl) { mips_unaligned_loadstore(cpu, ic, 1, sizeof(uint64_t), 0); }
X(ldr) { mips_unaligned_loadstore(cpu, ic, 0, sizeof(uint64_t), 0); }
X(swl) { mips_unaligned_loadstore(cpu, ic, 1, sizeof(uint32_t), 1); }
X(swr) { mips_unaligned_loadstore(cpu, ic, 0, sizeof(uint32_t), 1); }
X(sdl) { mips_unaligned_loadstore(cpu, ic, 1, sizeof(uint64_t), 1); }
X(sdr) { mips_unaligned_loadstore(cpu, ic, 0, sizeof(uint64_t), 1); }


/*
 *  di, ei: R5900 interrupt enable/disable.
 *
 *  TODO: check the R5900_STATUS_EDI bit in the status register. If it is
 *  cleared, and we are not running in kernel mode, then both the EI and DI
 *  instructions should be treated as NOPs!
 */
X(di_r5900)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->cd.mips.coproc[0]->reg[COP0_STATUS] &= ~R5900_STATUS_EIE;
}
X(ei_r5900)
{
	if (!cop0_availability_check(cpu, ic))
		return;

	cpu->cd.mips.coproc[0]->reg[COP0_STATUS] |= R5900_STATUS_EIE;
}


/*****************************************************************************/


/*
 *  memset_addiu_bne_sw:
 *
 *  s:	addiu	rX,rX,4			rX = arg[0] and arg[1]
 *	bne	rY,rX,s  (or rX,rY,s)	rt=arg[1], rs=arg[0]
 *	sw	rZ,-4(rX)		rt=arg[0], rs=arg[1]
 */
X(memset_addiu_bne_sw)
{
	MODE_uint_t rX = reg(ic->arg[0]), rZ = reg(ic[2].arg[0]);
	uint64_t *rYp = (uint64_t *) ic[1].arg[0];
	MODE_uint_t rY, bytes_to_write;
	unsigned char *page;
	int partial = 0;

#ifdef MODE32
	page = cpu->cd.mips.host_store[rX >> 12];
#else
	{
		const uint32_t mask1 = (1 << DYNTRANS_L1N) - 1;
		const uint32_t mask2 = (1 << DYNTRANS_L2N) - 1;
		const uint32_t mask3 = (1 << DYNTRANS_L3N) - 1;
		uint32_t x1 = (rX >> (64-DYNTRANS_L1N)) & mask1;
		uint32_t x2 = (rX >> (64-DYNTRANS_L1N-DYNTRANS_L2N)) & mask2;
		uint32_t x3 = (rX >> (64-DYNTRANS_L1N-DYNTRANS_L2N-DYNTRANS_L3N)) & mask3;
		struct DYNTRANS_L2_64_TABLE *l2 = cpu->cd.mips.l1_64[x1];
		struct DYNTRANS_L3_64_TABLE *l3 = l2->l3[x2];
		page = l3->host_store[x3];
	}
#endif

	/*  Fallback:  */
	if (cpu->delay_slot || page == NULL || (rX & 3) != 0 || rZ != 0) {
		instr(addiu)(cpu, ic);
		return;
	}

	if (rYp == (uint64_t *) ic->arg[0])
		rYp = (uint64_t *) ic[1].arg[1];

	rY = reg(rYp);

	bytes_to_write = rY - rX;
	if ((rX & 0xfff) + bytes_to_write > 0x1000) {
		bytes_to_write = 0x1000 - (rX & 0xfff);
		partial = 1;
	}

	/*  printf("rX = %08x\n", (int)rX);
	    printf("rY = %08x\n", (int)rY);
	    printf("rZ = %08x\n", (int)rZ);
	    printf("%i bytes\n", (int)bytes_to_write);  */

	memset(page + (rX & 0xfff), 0, bytes_to_write);

	reg(ic->arg[0]) = rX + bytes_to_write;

	cpu->n_translated_instrs += bytes_to_write / 4 * 3 - 1;
	cpu->cd.mips.next_ic = partial?
	    (struct mips_instr_call *) &ic[0] :
	    (struct mips_instr_call *) &ic[3];
}


/*  multi_{l,s}w_2, _3, etc.  */
#include "tmp_mips_loadstore_multi.c"


/*
 *  multi_addu_3:
 */
X(multi_addu_3)
{
	/*  Fallback:  */
	if (cpu->delay_slot) {
		instr(addu)(cpu, ic);
		return;
	}

	reg(ic[0].arg[2]) = (int32_t)(reg(ic[0].arg[0]) + reg(ic[0].arg[1]));
	reg(ic[1].arg[2]) = (int32_t)(reg(ic[1].arg[0]) + reg(ic[1].arg[1]));
	reg(ic[2].arg[2]) = (int32_t)(reg(ic[2].arg[0]) + reg(ic[2].arg[1]));
	cpu->n_translated_instrs += 2;
	cpu->cd.mips.next_ic = ic + 3;
}


/*
 *  netbsd_r3k_picache_do_inv:
 *
 *  ic[0]	mtc0	rV,status
 *     1	nop
 *     2	nop
 *     3  s:	addiu	rX,rX,4
 *     4	bne	rY,rX,s
 *     5	sb	zr,-4(rX)
 *     6	nop
 *     7	nop
 *     8	mtc0	rT,status
 */
X(netbsd_r3k_picache_do_inv)
{
	MODE_uint_t rx = reg(ic[3].arg[0]), ry = reg(ic[4].arg[1]);

	/*  Fallback if the environment isn't exactly right:  */
	if (!(reg(ic[0].arg[0]) & MIPS1_ISOL_CACHES) ||
	    (rx & 3) || (ry & 3) || cpu->delay_slot) {
		instr(mtc0)(cpu, ic);
		return;
        }

	reg(ic[3].arg[0]) = ry;
	cpu->n_translated_instrs += (ry - rx + 4) / 4 * 3 + 4;

	/*  Run the last mtc0 instruction:  */
	cpu->cd.mips.next_ic = ic + 8;
}


#ifdef MODE32
/*
 *  netbsd_pmax_idle():
 *
 *  s:  lui     rX, hi
 *      lw      rY, lo(rX)
 *      nop
 *      beq     zr, rY, s
 *      nop
 */
X(netbsd_pmax_idle)
{
	uint32_t addr, pageindex, i;
	int32_t *page;

	reg(ic[0].arg[0]) = (int32_t)ic[0].arg[1];

	addr = reg(ic[0].arg[0]) + (int32_t)ic[1].arg[2];
	pageindex = addr >> 12;
	i = (addr & 0xfff) >> 2;
	page = (int32_t *) cpu->cd.mips.host_load[pageindex];

	/*  Fallback:  */
	if (cpu->delay_slot || page == NULL || page[i] != 0)
		return;

	instr(idle)(cpu, ic);
}


/*
 *  linux_pmax_idle():
 *
 *  s:  lui     rX, hi
 *      lw      rX, lo(rX)
 *      nop
 *      bne     zr, rX, ...
 *      nop
 *      lw      rX, ofs(gp)
 *      nop
 *      beq     zr, rX, s
 *      nop
 */
X(linux_pmax_idle)
{
	uint32_t addr, addr2, pageindex, pageindex2, i, i2;
	int32_t *page, *page2;

	reg(ic[0].arg[0]) = (int32_t)ic[0].arg[1];

	addr = reg(ic[0].arg[0]) + (int32_t)ic[1].arg[2];
	pageindex = addr >> 12;
	i = (addr & 0xfff) >> 2;
	page = (int32_t *) cpu->cd.mips.host_load[pageindex];

	addr2 = reg(ic[5].arg[1]) + (int32_t)ic[5].arg[2];
	pageindex2 = addr2 >> 12;
	i2 = (addr2 & 0xfff) >> 2;
	page2 = (int32_t *) cpu->cd.mips.host_load[pageindex2];

	/*  Fallback:  */
	if (cpu->delay_slot || page == NULL || page[i] != 0 || page2[i2] != 0)
		return;

	instr(idle)(cpu, ic);
}
#endif


/*
 *  strlen_lb_addiu_bne_nop():
 *
 *  Used by some versions of NetBSD.
 *
 *  s:	lb      rV,0(rX)	(lb = signed, lbu = unsigned)
 *	addiu   rX,rX,1
 *	bne	zr,rV,s
 *	nop
 */
X(strlen_lb_addiu_bne_nop)
{
	MODE_uint_t rx = reg(ic[0].arg[1]);
	MODE_int_t rv;
	signed char *page;
	int i;

#ifdef MODE32
	page = (signed char *) cpu->cd.mips.host_load[rx >> 12];
#else
	{
		const uint32_t mask1 = (1 << DYNTRANS_L1N) - 1;
		const uint32_t mask2 = (1 << DYNTRANS_L2N) - 1;
		const uint32_t mask3 = (1 << DYNTRANS_L3N) - 1;
		uint32_t x1 = (rx >> (64-DYNTRANS_L1N)) & mask1;
		uint32_t x2 = (rx >> (64-DYNTRANS_L1N-DYNTRANS_L2N)) & mask2;
		uint32_t x3 = (rx >> (64-DYNTRANS_L1N-DYNTRANS_L2N-DYNTRANS_L3N)) & mask3;
		struct DYNTRANS_L2_64_TABLE *l2 = cpu->cd.mips.l1_64[x1];
		struct DYNTRANS_L3_64_TABLE *l3 = l2->l3[x2];
		page = (signed char *) l3->host_load[x3];
	}
#endif

	/*
	 *  Fallback:
	 *
	 *  If the first instruction (the lb/lbu) is in the delay slot of a
	 *  branch instruction, we bail out.
	 *
	 *  Also, if the page for the strlen string to measure is not in the
	 *  fast host_load arrays, we bail out and let the normal lb/lbu
	 *  implementation handle it (and if the string is long enough, we
	 *  will get back into this instruction combination code anyway).
	 *
	 *  The reason why we can run a fixed load instruction as the fall-
	 *  back (say, signed lb) rather than checking whether to run lb or
	 *  lbu, is as follows:
	 *
	 *  If the loaded byte is 0x00, we break out of the strlen loop. This
	 *  value would be the same regardless of whether lb or lbu is used.
	 *
	 *  If the loaded byte is not 0x00, say, 0x8a, it does not matter
	 *  whether the loaded rV value is 0xffffffffffffff8a or
	 *  0x000000000000008a. The only way to get out of the strlen loop is
	 *  to read rV as 0x00, _except_ for CPU exceptions (either interrupts
	 *  or page-fault exceptions). But it is extremely unlikely that any
	 *  exception handling code in any guest OS would do anything other
	 *  than preserve rV (whatever its value is) and restore it when the
	 *  exception handling is done. So this discrepancy should be ok.
	 */
	if (cpu->delay_slot || page == NULL) {
#ifdef MODE32
		mips32_loadstore[1](cpu, ic);
#else
		mips_loadstore[1](cpu, ic);
#endif
		return;
	}

	i = rx & 0xfff;

	/*
	 *  TODO: This loop can be optimized further for optimal
	 *  performance on the host, e.g. by reading full words...
	 */
	do {
		rv = page[i ++];
	} while (i < 0x1000 && rv != 0);

	cpu->n_translated_instrs += (i - (rx & 0xfff)) * 4 - 1;

	reg(ic[0].arg[1]) = (rx & ~0xfff) + i;
	reg(ic[2].arg[0]) = rv;

	/*  Done with the loop? Or continue on the next rx page?  */
	if (rv == 0)
		cpu->cd.mips.next_ic = ic + 4;
	else
		cpu->cd.mips.next_ic = ic;
}


/*
 *  addiu_bne_samepage_addiu:
 */
X(addiu_bne_samepage_addiu)
{
	MODE_uint_t rs, rt;

	if (cpu->delay_slot) {
		instr(addiu)(cpu, ic);
		return;
	}

	cpu->n_translated_instrs += 2;
	reg(ic[0].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[0].arg[0]) + (uint32_t)ic[0].arg[2]);
	rs = reg(ic[1].arg[0]);
	rt = reg(ic[1].arg[1]);
	reg(ic[2].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[2].arg[0]) + (uint32_t)ic[2].arg[2]);
	if (rs != rt)
		cpu->cd.mips.next_ic = (struct mips_instr_call *) ic[1].arg[2];
	else
		cpu->cd.mips.next_ic = ic + 3;
}


/*
 *  xor_andi_sll:
 */
X(xor_andi_sll)
{
	/*  Fallback:  */
	if (cpu->delay_slot) {
		instr(xor)(cpu, ic);
		return;
	}

	reg(ic[0].arg[2]) = reg(ic[0].arg[0]) ^ reg(ic[0].arg[1]);
	reg(ic[1].arg[1]) = reg(ic[1].arg[0]) & (uint32_t)ic[1].arg[2];
	reg(ic[2].arg[2]) = (int32_t)(reg(ic[2].arg[0])<<(int32_t)ic[2].arg[1]);

	cpu->n_translated_instrs += 2;
	cpu->cd.mips.next_ic = ic + 3;
}


/*
 *  andi_sll:
 */
X(andi_sll)
{
	/*  Fallback:  */
	if (cpu->delay_slot) {
		instr(andi)(cpu, ic);
		return;
	}

	reg(ic[0].arg[1]) = reg(ic[0].arg[0]) & (uint32_t)ic[0].arg[2];
	reg(ic[1].arg[2]) = (int32_t)(reg(ic[1].arg[0])<<(int32_t)ic[1].arg[1]);

	cpu->n_translated_instrs ++;
	cpu->cd.mips.next_ic = ic + 2;
}


/*
 *  lui_ori:
 */
X(lui_ori)
{
	/*  Fallback:  */
	if (cpu->delay_slot) {
		instr(set)(cpu, ic);
		return;
	}

	reg(ic[0].arg[0]) = (int32_t)ic[0].arg[1];
	reg(ic[1].arg[1]) = reg(ic[1].arg[0]) | (uint32_t)ic[1].arg[2];

	cpu->n_translated_instrs ++;
	cpu->cd.mips.next_ic = ic + 2;
}


/*
 *  lui_addiu:
 */
X(lui_addiu)
{
	/*  Fallback:  */
	if (cpu->delay_slot) {
		instr(set)(cpu, ic);
		return;
	}

	reg(ic[0].arg[0]) = (int32_t)ic[0].arg[1];
	reg(ic[1].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[1].arg[0]) + (uint32_t)ic[1].arg[2]);

	cpu->n_translated_instrs ++;
	cpu->cd.mips.next_ic = ic + 2;
}


/*
 *  b_samepage_addiu:
 *
 *  Combination of branch within the same page, followed by addiu.
 */
X(b_samepage_addiu)
{
	reg(ic[1].arg[1]) = (int32_t)
	    ((uint32_t)reg(ic[1].arg[0]) + (uint32_t)ic[1].arg[2]);
	cpu->n_translated_instrs ++;
	cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
}


/*
 *  b_samepage_daddiu:
 *
 *  Combination of branch within the same page, followed by daddiu.
 */
X(b_samepage_daddiu)
{
	*(uint64_t *)ic[1].arg[1] = *(uint64_t *)ic[1].arg[0] +
	    (int32_t)ic[1].arg[2];
	cpu->n_translated_instrs ++;
	cpu->cd.mips.next_ic = (struct mips_instr_call *) ic->arg[2];
}


/*****************************************************************************/


X(end_of_page)
{
	/*  Update the PC:  (offset 0, but on the next page)  */
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1) <<
	    MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (MIPS_IC_ENTRIES_PER_PAGE << MIPS_INSTR_ALIGNMENT_SHIFT);

	/*  end_of_page doesn't count as an executed instruction:  */
	cpu->n_translated_instrs --;

	/*
	 *  Find the new physpage and update translation pointers.
	 *
	 *  Note: This may cause an exception, if e.g. the new page is
	 *  not accessible.
	 */
	quick_pc_to_pointers(cpu);

	/*  Simple jump to the next page (if we are lucky):  */
	if (cpu->delay_slot == NOT_DELAYED)
		return;

	/*
	 *  If we were in a delay slot, and we got an exception while doing
	 *  quick_pc_to_pointers, then return. The function which called
	 *  end_of_page should handle this case.
	 */
	if (cpu->delay_slot == EXCEPTION_IN_DELAY_SLOT)
		return;

	/*
	 *  Tricky situation; the delay slot is on the next virtual page.
	 *  Calling to_be_translated will translate one instruction manually,
	 *  execute it, and then discard it.
	 */
	/*  debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ end_of_page: delay slot across page boundary! ]\n");  */

	instr(to_be_translated)(cpu, cpu->cd.mips.next_ic);

	/*  The instruction in the delay slot has now executed.  */
	/*  debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ end_of_page: back from executing the delay slot, %i ]",
	    cpu->delay_slot);  */

	/*  Find the physpage etc of the instruction in the delay slot
	    (or, if there was an exception, the exception handler):  */
	quick_pc_to_pointers(cpu);
}


X(end_of_page2)
{
	/*  Synchronize PC on the _second_ instruction on the next page:  */
	int low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);
	cpu->pc &= ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);

	/*  This doesn't count as an executed instruction.  */
	cpu->n_translated_instrs --;

	quick_pc_to_pointers(cpu);

	if (cpu->delay_slot == NOT_DELAYED)
		return;

	fatal_error(SUBSYS_CPU, "cpu", "end_of_page2: fatal error, we're in a delay slot\n");
}


/*****************************************************************************/


/*
 *  Combine:  Multiple SW in a row using the same base register
 *
 *	sw	r?,???(rX)
 *	sw	r?,???(rX)
 *	sw	r?,???(rX)
 *	...
 *
 *  and memset loops, etc.
 */
void COMBINE(sw)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 4)
		return;

	/*  Convert a multi_sw_4 to a multi_sw_5:  */
	if ((ic[-4].f == instr(multi_sw_4_be) ||
	    ic[-4].f == instr(multi_sw_4_le)) &&
	    ic[-4].arg[1] == ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-4].f = instr(multi_sw_5_le);
		else
			ic[-4].f = instr(multi_sw_5_be);
	}

	/*  Convert a multi_sw_3 to a multi_sw_4:  */
	if ((ic[-3].f == instr(multi_sw_3_be) ||
	    ic[-3].f == instr(multi_sw_3_le)) &&
	    ic[-3].arg[1] == ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-3].f = instr(multi_sw_4_le);
		else
			ic[-3].f = instr(multi_sw_4_be);
	}

	/*  Convert a multi_sw_2 to a multi_sw_3:  */
	if ((ic[-2].f == instr(multi_sw_2_be) ||
	    ic[-2].f == instr(multi_sw_2_le)) &&
	    ic[-2].arg[1] == ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-2].f = instr(multi_sw_3_le);
		else
			ic[-2].f = instr(multi_sw_3_be);
	}

	if (ic[-1].f == ic[0].f && ic[-1].arg[1] == ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-1].f = instr(multi_sw_2_le);
		else
			ic[-1].f = instr(multi_sw_2_be);
	}

	if (ic[-2].f == instr(addiu) && ic[-2].arg[0] == ic[-2].arg[1] &&
	    (int32_t)ic[-2].arg[2] == 4 &&
	    ic[-1].f == instr(bne_samepage) &&
	    (ic[-1].arg[0] == ic[-2].arg[0] ||
		ic[-1].arg[1] == ic[-2].arg[0]) &&
	    ic[-1].arg[0] != ic[-1].arg[1] &&
	    ic[-1].arg[2] == (size_t) &ic[-2] &&
	    ic[0].arg[0] != ic[0].arg[1] &&
	    ic[0].arg[1] == ic[-2].arg[0] && (int32_t)ic[0].arg[2] == -4) {
		ic[-2].f = instr(memset_addiu_bne_sw);
	}
}


/*
 *  Combine:  Multiple LW in a row using the same base register
 *
 *	lw	r?,???(rX)
 *	lw	r?,???(rX)
 *	lw	r?,???(rX)
 *	...
 */
void COMBINE(lw)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 4)
		return;

	/*  Convert a multi_lw_4 to a multi_lw_5:  */
	if ((ic[-4].f == instr(multi_lw_4_be) ||
	    ic[-4].f == instr(multi_lw_4_le)) &&
	    ic[-4].arg[1] == ic[0].arg[1] &&
	    ic[-1].arg[0] != ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-4].f = instr(multi_lw_5_le);
		else
			ic[-4].f = instr(multi_lw_5_be);
	}

	/*  Convert a multi_lw_3 to a multi_lw_4:  */
	if ((ic[-3].f == instr(multi_lw_3_be) ||
	    ic[-3].f == instr(multi_lw_3_le)) &&
	    ic[-3].arg[1] == ic[0].arg[1] &&
	    ic[-1].arg[0] != ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-3].f = instr(multi_lw_4_le);
		else
			ic[-3].f = instr(multi_lw_4_be);
	}

	/*  Convert a multi_lw_2 to a multi_lw_3:  */
	if ((ic[-2].f == instr(multi_lw_2_be) ||
	    ic[-2].f == instr(multi_lw_2_le)) &&
	    ic[-2].arg[1] == ic[0].arg[1] &&
	    ic[-1].arg[0] != ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-2].f = instr(multi_lw_3_le);
		else
			ic[-2].f = instr(multi_lw_3_be);
	}

	/*  Note: Loads to the base register are not allowed in slot -1.  */
	if (ic[-1].f == ic[0].f &&
	    ic[-1].arg[1] == ic[0].arg[1] &&
	    ic[-1].arg[0] != ic[0].arg[1]) {
		if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
			ic[-1].f = instr(multi_lw_2_le);
		else
			ic[-1].f = instr(multi_lw_2_be);
	}
}


/*
 *  Combine:  NetBSD/pmax 3.0 R2000/R3000 physical cache invalidation loop
 *
 *  Instruction cache loop:
 *
 *  ic[-8]	mtc0	rV,status
 *     -7	nop
 *     -6	nop
 *     -5  s:	addiu	rX,rX,4
 *     -4	bne	rY,rX,s
 *     -3	sb	zr,-4(rX)
 *     -2	nop
 *     -1	nop
 *      0	mtc0	rT,status
 */
void COMBINE(netbsd_r3k_cache_inv)(struct cpu *cpu,
	struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 8)
		return;

	if (ic[-8].f == instr(mtc0) && ic[-8].arg[1] == COP0_STATUS &&
	    ic[-7].f == instr(nop) && ic[-6].f == instr(nop) &&
	    ic[-5].f == instr(addiu) && ic[-5].arg[0] == ic[-5].arg[1] &&
	    (int32_t)ic[-5].arg[2] == 4 && ic[-4].f == instr(bne_samepage) &&
	    ic[-4].arg[0] == ic[-5].arg[0] && ic[-4].arg[0] != ic[-4].arg[1] &&
	    ic[-4].arg[2] == (size_t) &ic[-5] &&
	    ic[-3].arg[1] == ic[-5].arg[0] &&
	    ic[-2].f == instr(nop) && ic[-1].f == instr(nop)) {
		ic[-8].f = instr(netbsd_r3k_picache_do_inv);
	}
}


/*
 *  Combine: something ending with a nop.
 *
 *	NetBSD's strlen core.
 *	[Conditional] branch, followed by nop.
 *	NetBSD/pmax' idle loop (and possibly others as well).
 *	Linux/pmax' idle loop.
 */
void COMBINE(nop)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 8)
		return;

#ifdef MODE32
	if (ic[-8].f == instr(set) &&
	    ic[-7].f == mips32_loadstore[4 + 1] &&
	    ic[-7].arg[0] == ic[-1].arg[0] &&
	    ic[-7].arg[0] == ic[-3].arg[0] &&
	    ic[-7].arg[0] == ic[-5].arg[0] &&
	    ic[-7].arg[0] == ic[-7].arg[1] &&
	    ic[-7].arg[0] == ic[-8].arg[0] &&
	    ic[-6].f == instr(nop) &&
	    ic[-5].arg[1] == (size_t) &cpu->cd.mips.gpr[MIPS_GPR_ZERO] &&
	    ic[-5].f == instr(bne_samepage_nop) &&
	    ic[-4].f == instr(nop) &&
	    ic[-3].f == mips32_loadstore[4 + 1] &&
	    ic[-2].f == instr(nop) &&
	    ic[-1].arg[1] == (size_t) &cpu->cd.mips.gpr[MIPS_GPR_ZERO] &&
	    ic[-1].arg[2] == (size_t) &ic[-8] &&
	    ic[-1].f == instr(beq_samepage)) {
		ic[-8].f = instr(linux_pmax_idle);
		return;
	}

	if (ic[-4].f == instr(set) &&
	    ic[-3].f == mips32_loadstore[4 + 1] &&
	    ic[-3].arg[0] == ic[-1].arg[0] &&
	    ic[-3].arg[1] == ic[-4].arg[0] &&
	    ic[-2].f == instr(nop) &&
	    ic[-1].arg[1] == (size_t) &cpu->cd.mips.gpr[MIPS_GPR_ZERO] &&
	    ic[-1].arg[2] == (size_t) &ic[-4] &&
	    ic[-1].f == instr(beq_samepage)) {
		ic[-4].f = instr(netbsd_pmax_idle);
		return;
	}

	if ((ic[-3].f == mips32_loadstore[1] || ic[-3].f == mips32_loadstore[1+16]) &&
	    ic[-3].arg[2] == 0 &&
	    ic[-3].arg[0] == ic[-1].arg[0] && ic[-3].arg[1] == ic[-2].arg[0] &&
	    ic[-2].arg[0] == ic[-2].arg[1] && ic[-2].arg[2] == 1 &&
	    ic[-2].f == instr(addiu) && ic[-1].arg[2] == (size_t) &ic[-3] &&
	    ic[-1].arg[1] == (size_t) &cpu->cd.mips.gpr[MIPS_GPR_ZERO] &&
	    ic[-1].f == instr(bne_samepage)) {
		ic[-3].f = instr(strlen_lb_addiu_bne_nop);
		return;
	}
#else
	if ((ic[-3].f == mips_loadstore[1] || ic[-3].f == mips_loadstore[1+16]) &&
	    ic[-3].arg[2] == 0 &&
	    ic[-3].arg[0] == ic[-1].arg[0] && ic[-3].arg[1] == ic[-2].arg[0] &&
	    ic[-2].arg[0] == ic[-2].arg[1] && ic[-2].arg[2] == 1 &&
	    ic[-2].f == instr(addiu) && ic[-1].arg[2] == (size_t) &ic[-3] &&
	    ic[-1].arg[1] == (size_t) &cpu->cd.mips.gpr[MIPS_GPR_ZERO] &&
	    ic[-1].f == instr(bne_samepage)) {
		ic[-3].f = instr(strlen_lb_addiu_bne_nop);
		return;
	}
#endif

	if (ic[-1].f == instr(bne_samepage)) {
		ic[-1].f = instr(bne_samepage_nop);
		return;
	}

	if (ic[-1].f == instr(beq_samepage)) {
		ic[-1].f = instr(beq_samepage_nop);
		return;
	}

	/*  TODO: other branches that are followed by nop should be here  */
}


/*
 *  Combine:
 *
 *	xor + andi + sll
 *	andi + sll
 */
void COMBINE(sll)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 2)
		return;

	if (ic[-2].f == instr(xor) && ic[-1].f == instr(andi)) {
		ic[-2].f = instr(xor_andi_sll);
		return;
	}

	if (ic[-1].f == instr(andi)) {
		ic[-1].f = instr(andi_sll);
		return;
	}
}


/*
 *  lui + ori
 */
void COMBINE(ori)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 1)
		return;

	if (ic[-1].f == instr(set)) {
		ic[-1].f = instr(lui_ori);
		return;
	}
}


/*
 *  addu + addu + addu
 */
void COMBINE(addu)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 4)
		return;

	/*  Avoid "overlapping" instruction combinations:  */
	if (ic[-4].f == instr(multi_addu_3) ||
	    ic[-3].f == instr(multi_addu_3))
		return;

	if (ic[-2].f == instr(addu) && ic[-1].f == instr(addu)) {
		ic[-2].f = instr(multi_addu_3);
		return;
	}
}


/*
 *  Combine:
 *
 *	[Conditional] branch, followed by addiu.
 */
void COMBINE(addiu)(struct cpu *cpu, struct mips_instr_call *ic, int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 2)
		return;

	if (ic[-2].f == instr(addiu) &&
	    ic[-1].f == instr(bne_samepage)) {
		ic[-2].f = instr(addiu_bne_samepage_addiu);
		return;
	}

	if (ic[-1].f == instr(set)) {
		ic[-1].f = instr(lui_addiu);
		return;
	}

	if (ic[-1].f == instr(b_samepage)) {
		ic[-1].f = instr(b_samepage_addiu);
		return;
	}

	if (ic[-1].f == instr(beq_samepage)) {
		ic[-1].f = instr(beq_samepage_addiu);
		return;
	}

	if (ic[-1].f == instr(bne_samepage)) {
		ic[-1].f = instr(bne_samepage_addiu);
		return;
	}

	if (ic[-1].f == instr(jr_ra)) {
		ic[-1].f = instr(jr_ra_addiu);
		return;
	}

	/*  TODO: other branches that are followed by addiu should be here  */
}


/*
 *  Combine: [Conditional] branch, followed by daddiu.
 */
void COMBINE(b_daddiu)(struct cpu *cpu, struct mips_instr_call *ic,
	int low_addr)
{
	int n_back = (low_addr >> MIPS_INSTR_ALIGNMENT_SHIFT)
	    & (MIPS_IC_ENTRIES_PER_PAGE - 1);

	if (n_back < 1)
		return;

	if (ic[-1].f == instr(b_samepage)) {
		ic[-1].f = instr(b_samepage_daddiu);
	}

	/*  TODO: other branches that are followed by daddiu should be here  */
}


/*****************************************************************************/


/*
 *  mips_instr_to_be_translated():
 *
 *  Translate an instruction word into a mips_instr_call. ic is filled in with
 *  valid data for the translated instruction, or a "nothing" instruction if
 *  there was a translation failure. The newly translated instruction is then
 *  executed.
 */
X(to_be_translated)
{
	uint64_t addr, low_pc;
	uint32_t iword, imm;
	unsigned char *page;
	unsigned char ib[4];
	int main_opcode, rt, rs, rd, sa, s6, x64 = 0, s10;
	int in_crosspage_delayslot = 0;
	void (*samepage_function)(struct cpu *, struct mips_instr_call *);
	int store, signedness, size;

	/*  Figure out the (virtual) address of the instruction:  */
	low_pc = ((size_t)ic - (size_t)cpu->cd.mips.cur_ic_page)
	    / sizeof(struct mips_instr_call);

	/*  Special case for branch with delayslot on the next page:  */
	if (cpu->delay_slot == TO_BE_DELAYED && low_pc == 0) {
		/*  debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ delay-slot translation across page "
		    "boundary ]\n");  */
		in_crosspage_delayslot = 1;
	}

	addr = cpu->pc & ~((MIPS_IC_ENTRIES_PER_PAGE-1)
	    << MIPS_INSTR_ALIGNMENT_SHIFT);
	addr += (low_pc << MIPS_INSTR_ALIGNMENT_SHIFT);
	cpu->pc = (MODE_int_t)addr;
	addr &= ~((1 << MIPS_INSTR_ALIGNMENT_SHIFT) - 1);

	/*  Read the instruction word from memory:  */
#ifdef MODE32
	page = cpu->cd.mips.host_load[(uint32_t)addr >> 12];
#else
	{
		const uint32_t mask1 = (1 << DYNTRANS_L1N) - 1;
		const uint32_t mask2 = (1 << DYNTRANS_L2N) - 1;
		const uint32_t mask3 = (1 << DYNTRANS_L3N) - 1;
		uint32_t x1 = (addr >> (64-DYNTRANS_L1N)) & mask1;
		uint32_t x2 = (addr >> (64-DYNTRANS_L1N-DYNTRANS_L2N)) & mask2;
		uint32_t x3 = (addr >> (64-DYNTRANS_L1N-DYNTRANS_L2N-
		    DYNTRANS_L3N)) & mask3;
		struct DYNTRANS_L2_64_TABLE *l2 = cpu->cd.mips.l1_64[x1];
		struct DYNTRANS_L3_64_TABLE *l3 = l2->l3[x2];
		page = l3->host_load[x3];
	}
#endif

	if (page != NULL) {
		/*  fatal_error(SUBSYS_CPU, "cpu", "TRANSLATION HIT!\n");  */
		memcpy(ib, page + (addr & 0xffc), sizeof(ib));
	} else {
		/*  fatal_error(SUBSYS_CPU, "cpu", "TRANSLATION MISS!\n");  */
		if (!cpu->memory_rw(cpu, cpu->mem, addr, ib,
		    sizeof(ib), MEM_READ, CACHE_INSTRUCTION)) {
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "to_be_translated(): read failed: TODO\n");
			goto bad;
		}
	}

	{
		uint32_t *p = (uint32_t *) ib;
		iword = *p;
	}

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		iword = LE32_TO_HOST(iword);
	else
		iword = BE32_TO_HOST(iword);


#define DYNTRANS_TO_BE_TRANSLATED_HEAD
#include "cpu_dyntrans.c"
#undef  DYNTRANS_TO_BE_TRANSLATED_HEAD


	/*
	 *  Translate the instruction:
 	 *
	 *  NOTE: _NEVER_ allow writes to the zero register; all instructions
	 *  that use the zero register as their destination should be treated
	 *  as NOPs, except those that access memory or can cause an integer
	 *  overflow exception (they should use the scratch register instead).
	 */

	main_opcode = iword >> 26;
	rs = (iword >> 21) & 31;
	rt = (iword >> 16) & 31;
	rd = (iword >> 11) & 31;
	sa = (iword >>  6) & 31;
	imm = (int16_t)iword;
	s6 = iword & 63;
	s10 = (rs << 5) | sa;

	switch (main_opcode) {

	case HI6_SPECIAL:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		/*  The Allegrex has other instructions instead of some of the
		    64-bit ones:  */
		if (mips_is_allegrex(&cpu->cd.mips.cpu_type)) {
			void (*f)(struct cpu *, struct mips_instr_call *) =
			    NULL;
			int has_rd = 1;

			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];

			switch (s6) {
			case ALLEGREX_CLZ:   f = instr(clz); break;
			case ALLEGREX_CLO:   f = instr(clo); break;
			case ALLEGREX_MAX:   f = instr(max); break;
			case ALLEGREX_MIN:   f = instr(min); break;
			case ALLEGREX_MADD:  f = instr(madd); has_rd = 0; break;
			case ALLEGREX_MADDU: f = instr(maddu); has_rd = 0;
					     break;
			case ALLEGREX_MSUB:  f = instr(msub); has_rd = 0; break;
			case ALLEGREX_MSUBU: f = instr(msubu); has_rd = 0;
					     break;
			}
			if (f != NULL) {
				if (s6 == ALLEGREX_CLZ || s6 == ALLEGREX_CLO)
					ic->arg[1] = ic->arg[2];
				if (has_rd && rd == MIPS_GPR_ZERO)
					f = instr(nop);
				ic->f = f;
				break;
			}
		}

		switch (s6) {

		case SPECIAL_SLL:
		case SPECIAL_SLLV:
		case SPECIAL_SRL:
		case SPECIAL_SRLV:
		case SPECIAL_SRA:
		case SPECIAL_SRAV:
		case SPECIAL_DSRL:
		case SPECIAL_DSRLV:
		case SPECIAL_DSRL32:
		case SPECIAL_DSLL:
		case SPECIAL_DSLLV:
		case SPECIAL_DSLL32:
		case SPECIAL_DSRA:
		case SPECIAL_DSRAV:
		case SPECIAL_DSRA32:
			switch (s6) {
			case SPECIAL_SLL:  ic->f = instr(sll); break;
			case SPECIAL_SLLV: ic->f = instr(sllv); sa = -1; break;
			case SPECIAL_SRL:  ic->f = instr(srl); break;
			case SPECIAL_SRLV: ic->f = instr(srlv); sa = -1; break;
			case SPECIAL_SRA:  ic->f = instr(sra); break;
			case SPECIAL_SRAV: ic->f = instr(srav); sa = -1; break;
			case SPECIAL_DSRL: ic->f = instr(dsrl); x64=1; break;
			case SPECIAL_DSRLV:ic->f = instr(dsrlv);
					   x64 = 1; sa = -1; break;
			case SPECIAL_DSRL32:ic->f= instr(dsrl); x64=1;
					   sa += 32; break;
			case SPECIAL_DSLL: ic->f = instr(dsll); x64=1; break;
			case SPECIAL_DSLLV:ic->f = instr(dsllv);
					   x64 = 1; sa = -1; break;
			case SPECIAL_DSLL32:ic->f= instr(dsll); x64=1;
					   sa += 32; break;
			case SPECIAL_DSRA: ic->f = instr(dsra); x64=1; break;
			case SPECIAL_DSRAV:ic->f = instr(dsrav);
					   x64 = 1; sa = -1; break;
			case SPECIAL_DSRA32:ic->f = instr(dsra); x64=1;
					   sa += 32; break;
			}

			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			if (sa >= 0)
				ic->arg[1] = sa;
			else
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];

			/*  Rotates have a 1 in the field which is otherwise
			    unused. (See mips_has_instruction().)  */
			if (sa >= 0 && rs != 0x00) {
				if (rs != 0x01)
					goto bad;
				switch (s6) {
				case SPECIAL_SRL:	/*  ror (aka. rotr)  */
					ic->f = instr(ror);
					break;
				case SPECIAL_DSRL:
				case SPECIAL_DSRL32:	/*  dror, dror32  */
					ic->f = instr(dror);
					break;
				default:goto bad;
				}
			}
			if (sa < 0 && (s10 & 0x1f) != 0) {
				int is_rotate = (s10 & 0x1f) == 0x01;
				switch (s6) {
				case SPECIAL_SRLV:	/*  rorv (aka. rotrv)  */
					if (is_rotate)
						ic->f = instr(rorv);
					break;
				case SPECIAL_DSRLV:	/*  drorv  */
					if (!is_rotate)
						goto bad;
					ic->f = instr(drorv);
					break;
				default:goto bad;
				}
			}

			if (rd == MIPS_GPR_ZERO)
				ic->f = instr(nop);
			if (ic->f == instr(sll))
				cpu->cd.mips.combination_check = COMBINE(sll);
			if (ic->f == instr(nop))
				cpu->cd.mips.combination_check = COMBINE(nop);
			break;

		case SPECIAL_ADD:
		case SPECIAL_ADDU:
		case SPECIAL_SUB:
		case SPECIAL_SUBU:
		case SPECIAL_DADD:
		case SPECIAL_DADDU:
		case SPECIAL_DSUB:
		case SPECIAL_DSUBU:
		case SPECIAL_SLT:
		case SPECIAL_SLTU:
		case SPECIAL_AND:
		case SPECIAL_OR:
		case SPECIAL_XOR:
		case SPECIAL_NOR:
		case SPECIAL_MOVN:
		case SPECIAL_MOVZ:
		case SPECIAL_MFHI:
		case SPECIAL_MFLO:
		case SPECIAL_MTHI:
		case SPECIAL_MTLO:
		case SPECIAL_DIV:
		case SPECIAL_DIVU:
		case SPECIAL_DDIV:
		case SPECIAL_DDIVU:
		case SPECIAL_MULT:
		case SPECIAL_MULTU:
		case SPECIAL_DMULT:
		case SPECIAL_DMULTU:
		case SPECIAL_TGE:
		case SPECIAL_TGEU:
		case SPECIAL_TLT:
		case SPECIAL_TLTU:
		case SPECIAL_TEQ:
		case SPECIAL_TNE:
			switch (s6) {
			case SPECIAL_ADD:   ic->f = instr(add); break;
			case SPECIAL_ADDU:  ic->f = instr(addu); break;
			case SPECIAL_SUB:   ic->f = instr(sub); break;
			case SPECIAL_SUBU:  ic->f = instr(subu); break;
			case SPECIAL_DADD:  ic->f = instr(dadd); x64=1; break;
			case SPECIAL_DADDU: ic->f = instr(daddu); x64=1; break;
			case SPECIAL_DSUB:  ic->f = instr(dsub); x64=1; break;
			case SPECIAL_DSUBU: ic->f = instr(dsubu); x64=1; break;
			case SPECIAL_SLT:   ic->f = instr(slt); break;
			case SPECIAL_SLTU:  ic->f = instr(sltu); break;
			case SPECIAL_AND:   ic->f = instr(and); break;
			case SPECIAL_OR:    ic->f = instr(or); break;
			case SPECIAL_XOR:   ic->f = instr(xor); break;
			case SPECIAL_NOR:   ic->f = instr(nor); break;
			case SPECIAL_MFHI:  ic->f = instr(mov); break;
			case SPECIAL_MFLO:  ic->f = instr(mov); break;
			case SPECIAL_MTHI:  ic->f = instr(mov); break;
			case SPECIAL_MTLO:  ic->f = instr(mov); break;
			case SPECIAL_DIV:   ic->f = instr(div); break;
			case SPECIAL_DIVU:  ic->f = instr(divu); break;
			case SPECIAL_DDIV:  ic->f = instr(ddiv); x64=1; break;
			case SPECIAL_DDIVU: ic->f = instr(ddivu); x64=1; break;
			case SPECIAL_MULT : ic->f = instr(mult); break;
			case SPECIAL_MULTU: ic->f = instr(multu); break;
			case SPECIAL_DMULT: ic->f = instr(dmult); x64=1; break;
			case SPECIAL_DMULTU:ic->f = instr(dmultu); x64=1; break;
			case SPECIAL_TGE:   ic->f = instr(tge); break;
			case SPECIAL_TGEU:  ic->f = instr(tgeu); break;
			case SPECIAL_TLT:   ic->f = instr(tlt); break;
			case SPECIAL_TLTU:  ic->f = instr(tltu); break;
			case SPECIAL_TEQ:   ic->f = instr(teq); break;
			case SPECIAL_TNE:   ic->f = instr(tne); break;
			case SPECIAL_MOVN:  ic->f = instr(movn); break;
			case SPECIAL_MOVZ:  ic->f = instr(movz); break;
			}

			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];

			switch (s6) {
			case SPECIAL_MFHI:
				ic->arg[0] = (size_t)&cpu->cd.mips.hi;
				break;
			case SPECIAL_MFLO:
				ic->arg[0] = (size_t)&cpu->cd.mips.lo;
				break;
			case SPECIAL_MTHI:
				ic->arg[2] = (size_t)&cpu->cd.mips.hi;
				break;
			case SPECIAL_MTLO:
				ic->arg[2] = (size_t)&cpu->cd.mips.lo;
				break;
			}
			/*  Special cases for rd:  */
			switch (s6) {
			case SPECIAL_MTHI:
			case SPECIAL_MTLO:
			case SPECIAL_DIV:
			case SPECIAL_DIVU:
			case SPECIAL_DDIV:
			case SPECIAL_DDIVU:
			case SPECIAL_MULT:
			case SPECIAL_MULTU:
			case SPECIAL_DMULT:
			case SPECIAL_DMULTU:
				if ((s6 == SPECIAL_MULT ||
				    s6 == SPECIAL_MULTU) &&
				    mips_vr5432_mult_name(
				    &cpu->cd.mips.cpu_type, iword) != NULL) {
					ic->f = instr(vr5432_mults)[sa >> 1]
					    [s6 == SPECIAL_MULTU];
					if (rd == MIPS_GPR_ZERO)
						ic->arg[2] = (size_t)
						    &cpu->cd.mips.scratch;
					break;
				}
				if ((s6 == SPECIAL_MULT ||
				    s6 == SPECIAL_MULTU) &&
				    rd != MIPS_GPR_ZERO &&
				    mips_has_mult_rd(&cpu->cd.mips.cpu_type)) {
					ic->f = s6 == SPECIAL_MULT ?
					    instr(mult_rd) : instr(multu_rd);
					break;
				}
				/*  XXX guess: mult ignores rd elsewhere.  */
				if (s6 == SPECIAL_MULT)
					break;
				if (rd != MIPS_GPR_ZERO) {
					if (!cpu->translation_readahead)
						debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: rd NON-zero\n");
					goto bad;
				}
				/*  These instructions don't use rd.  */
				break;
			case SPECIAL_TGE:
			case SPECIAL_TGEU:
			case SPECIAL_TLT:
			case SPECIAL_TLTU:
			case SPECIAL_TEQ:
			case SPECIAL_TNE:
				/*  In these instructions, rd is a 'code',
				    only read by trap handling software.  */
				break;
			case SPECIAL_ADD:
			case SPECIAL_SUB:
			case SPECIAL_DADD:
			case SPECIAL_DSUB:
				/*  These can still cause an exception:  */
				if (rd == MIPS_GPR_ZERO)
					ic->arg[2] = (size_t)
					    &cpu->cd.mips.scratch;
				break;
			default:if (rd == MIPS_GPR_ZERO)
					ic->f = instr(nop);
			}

			if (ic->f == instr(addu))
				cpu->cd.mips.combination_check = COMBINE(addu);

			break;

		case SPECIAL_JR:
		case SPECIAL_JALR:
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rd];
			if (s6 == SPECIAL_JALR && rd == MIPS_GPR_ZERO)
				s6 = SPECIAL_JR;
			ic->arg[2] = (addr & 0xffc) + 8;
			switch (s6) {
			case SPECIAL_JR:
				if (rs == MIPS_GPR_RA) {
					if (cpu->machine->show_trace_tree)
						ic->f = instr(jr_ra_trace);
					else
						ic->f = instr(jr_ra);
				} else {
					ic->f = instr(jr);
				}
				if (cpu->translation_readahead > 2)
					cpu->translation_readahead = 2;
				break;
			case SPECIAL_JALR:
				if (cpu->machine->show_trace_tree)
					ic->f = instr(jalr_trace);
				else
					ic->f = instr(jalr);
				break;
			}
			if (cpu->delay_slot) {
				if (!cpu->translation_readahead)
					debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: branch in delay "
					    "slot? (1)\n");
				goto bad;
			}
			break;

		case SPECIAL_SYSCALL:
			if (((iword >> 6) & 0xfffff) == 0x30378) {
				/*  "Magic trap" for PROM emulation:  */
				ic->f = instr(promemul);
			} else {
				ic->f = instr(syscall);
			}
			break;

		case SPECIAL_BREAK:
			if (((iword >> 6) & 0xfffff) == 0x30378) {
				/*  "Magic trap" for REBOOT:  */
				ic->f = instr(reboot);
			} else {
				ic->f = instr(break);
			}
			break;

		case SPECIAL_SYNC:
			ic->f = instr(nop);
			break;

		default:goto bad;
		}
		break;

	case HI6_BEQ:
	case HI6_BNE:
	case HI6_BEQL:
	case HI6_BNEL:
	case HI6_BLEZ:
	case HI6_BLEZL:
	case HI6_BGTZ:
	case HI6_BGTZL:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		samepage_function = NULL;  /*  get rid of a compiler warning  */
		switch (main_opcode) {
		case HI6_BEQ:
			ic->f = instr(beq);
			samepage_function = instr(beq_samepage);
			/*  Special case: comparing a register with itself:  */
			if (rs == rt) {
				ic->f = instr(b);
				samepage_function = instr(b_samepage);
			}
			break;
		case HI6_BNE:
			ic->f = instr(bne);
			samepage_function = instr(bne_samepage);
			break;
		case HI6_BEQL:
			ic->f = instr(beql);
			samepage_function = instr(beql_samepage);
			/*  Special case: comparing a register with itself:  */
			if (rs == rt) {
				ic->f = instr(b);
				samepage_function = instr(b_samepage);
			}
			break;
		case HI6_BNEL:
			ic->f = instr(bnel);
			samepage_function = instr(bnel_samepage);
			break;
		case HI6_BLEZ:
			ic->f = instr(blez);
			samepage_function = instr(blez_samepage);
			break;
		case HI6_BLEZL:
			ic->f = instr(blezl);
			samepage_function = instr(blezl_samepage);
			break;
		case HI6_BGTZ:
			ic->f = instr(bgtz);
			samepage_function = instr(bgtz_samepage);
			break;
		case HI6_BGTZL:
			ic->f = instr(bgtzl);
			samepage_function = instr(bgtzl_samepage);
			break;
		}
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
		ic->arg[2] = (int32_t) ( (imm << MIPS_INSTR_ALIGNMENT_SHIFT)
		    + (addr & 0xffc) + 4 );
		/*  Is the offset from the start of the current page still
		    within the same page? Then use the samepage_function:  */
		if ((uint32_t)ic->arg[2] < ((MIPS_IC_ENTRIES_PER_PAGE - 1)
		    << MIPS_INSTR_ALIGNMENT_SHIFT) && (addr & 0xffc) < 0xffc) {
			ic->arg[2] = (size_t) (cpu->cd.mips.cur_ic_page +
			    ((ic->arg[2] >> MIPS_INSTR_ALIGNMENT_SHIFT)
			    & (MIPS_IC_ENTRIES_PER_PAGE - 1)));
			ic->f = samepage_function;
		}
		if (cpu->delay_slot) {
			if (!cpu->translation_readahead)
				debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: branch in delay slot? (2)\n");
			goto bad;
		}
		break;

	case HI6_ADDI:
	case HI6_ADDIU:
	case HI6_SLTI:
	case HI6_SLTIU:
	case HI6_DADDI:
	case HI6_DADDIU:
	case HI6_ANDI:
	case HI6_ORI:
	case HI6_XORI:
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
		if (main_opcode == HI6_ADDI ||
		    main_opcode == HI6_ADDIU ||
		    main_opcode == HI6_SLTI ||
		    main_opcode == HI6_SLTIU ||
		    main_opcode == HI6_DADDI ||
		    main_opcode == HI6_DADDIU)
			ic->arg[2] = (int16_t)iword;
		else
			ic->arg[2] = (uint16_t)iword;

		switch (main_opcode) {
		case HI6_ADDI:    ic->f = instr(addi); break;
		case HI6_ADDIU:   ic->f = instr(addiu); break;
		case HI6_SLTI:    ic->f = instr(slti); break;
		case HI6_SLTIU:   ic->f = instr(sltiu); break;
		case HI6_DADDI:   ic->f = instr(daddi); x64 = 1; break;
		case HI6_DADDIU:  ic->f = instr(daddiu); x64 = 1; break;
		case HI6_ANDI:    ic->f = instr(andi); break;
		case HI6_ORI:     ic->f = instr(ori); break;
		case HI6_XORI:    ic->f = instr(xori); break;
		}

		if (ic->arg[2] == 0) {
			if ((cpu->is_32bit && ic->f == instr(addiu)) ||
			    (!cpu->is_32bit && ic->f == instr(daddiu))) {
				ic->f = instr(mov);
				ic->arg[2] = ic->arg[1];
			}
		}

		if (rt == MIPS_GPR_ZERO) {
			/*  addi and daddi can still cause an exception:  */
			if (main_opcode == HI6_ADDI ||
			    main_opcode == HI6_DADDI)
				ic->arg[1] = (size_t)&cpu->cd.mips.scratch;
			else
				ic->f = instr(nop);
		}

		if (ic->f == instr(ori))
			cpu->cd.mips.combination_check = COMBINE(ori);
		if (ic->f == instr(addiu))
			cpu->cd.mips.combination_check = COMBINE(addiu);
		if (ic->f == instr(daddiu))
			cpu->cd.mips.combination_check = COMBINE(b_daddiu);
		break;

	case HI6_LUI:
		ic->f = instr(set);
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
		ic->arg[1] = (int32_t) (imm << 16);
		/*  NOTE: Don't use arg[2] here. It can be used with
		    instruction combinations, to do lui + addiu, etc.  */
		if (rt == MIPS_GPR_ZERO)
			ic->f = instr(nop);
		break;

	case HI6_J:
	case HI6_JAL:
		switch (main_opcode) {
		case HI6_J:
			ic->f = instr(j);
			if (cpu->translation_readahead > 2)
				cpu->translation_readahead = 2;
			break;
		case HI6_JAL:
			if (cpu->machine->show_trace_tree)
				ic->f = instr(jal_trace);
			else
				ic->f = instr(jal);
			break;
		}
		ic->arg[0] = (iword & 0x03ffffff) << 2;
		ic->arg[1] = (addr & 0xffc) + 8;
		if (cpu->delay_slot) {
			if (!cpu->translation_readahead)
				debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: branch in delay slot (=%i)? (3);"
				    " addr=%016" PRIx64" iword=%08" PRIx32"",
				    cpu->delay_slot, (uint64_t)addr, iword);
			goto bad;
		}
		break;

	case HI6_COP0:
		/*  TODO: Is checking bit 25 enough, or perhaps all bits
		    25..21 must be checked?  */
		if ((iword >> 25) & 1) {
			ic->arg[2] = addr & 0xffc;
			/*  Bits 24..6 don't matter:  wait has a code there
			    (MIPS32, vol. II-A, rev 3.02, p. 282).  */
			switch (iword & 0x3f) {
			case COP0_TLBR:
				ic->f = instr(tlbr);
				break;
			case COP0_TLBWI:
			case COP0_TLBWR:
				ic->f = instr(tlbw);
				ic->arg[0] = (iword & 0x3f) == COP0_TLBWR;
				break;
			case COP0_TLBP:
				ic->f = instr(tlbp);
				break;
			case COP0_RFE:
				ic->f = instr(rfe);
				if (!mips_has_instruction(cpu, iword))
					ic->f = instr(cop0_reserved);
				break;
			case COP0_ERET:
				ic->f = instr(eret);
				if (!mips_has_instruction(cpu, iword))
					ic->f = instr(cop0_reserved);
				break;
			case COP0_DERET:
				/*  TODO  */
				ic->f = instr(cop0_unimplemented);
				ic->arg[0] = iword;
				if (!mips_has_instruction(cpu, iword))
					ic->f = instr(cop0_reserved);
				break;
			case COP0_WAIT:
				ic->f = instr(wait);
				if (!mips_has_instruction(cpu, iword)) {
					static int warned = 0;
					ic->f = instr(cop0_reserved);
					if (!warned &&
					    !cpu->translation_readahead) {
						debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_WARNING, "{ WARNING: Attempt to "
						    "execute the WAIT instruct"
					            "ion, but the emulated CPU "
						    "doesn't have it! }\n");
						warned = 1;
					}
				}
				/*  A nop on the SB-1 (SB-1 Core User Manual,
				    p. 13-178).  XXX guess: it needs
				    coprocessor 0 there, too.  */
				if (cpu->cd.mips.cpu_type.rev ==
				    0x400 + MIPS_SB1)
					ic->f = instr(cop0_nop);
				break;
			case COP0_STANDBY:
				/*  NOTE: Reusing the 'wait' instruction:  */
				ic->f = instr(wait);
				if (cpu->cd.mips.cpu_type.rev != MIPS_R4100) {
					static int warned = 0;
					ic->f = instr(cop0_reserved);
					if (!warned &&
					    !cpu->translation_readahead) {
						debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_WARNING, "{ WARNING: Attempt to "
						    "execute a R41xx instruct"
					            "ion, but the emulated CPU "
						    "doesn't support it! }\n");
						warned = 1;
					}
				}
				break;
			case COP0_HIBERNATE:
				/*  TODO  */
				ic->f = instr(cop0_unimplemented);
				ic->arg[0] = iword;
				if (cpu->cd.mips.cpu_type.rev != MIPS_R4100)
					ic->f = instr(cop0_reserved);
				break;
			case COP0_SUSPEND:
				/*  Used by NetBSD on HPCmips (VR41xx) to
				    halt the machine.  */
				ic->f = instr(reboot);
				if (cpu->cd.mips.cpu_type.rev != MIPS_R4100)
					ic->f = instr(cop0_reserved);
				break;
			case COP0_EI:
			case COP0_DI:
				/*  TODO: The TX79 has them, too (TX79 Core
				    Architecture User's Manual, p. C-42), but
				    its EIE bit isn't implemented.  */
				ic->f = instr(cop0_reserved);
				ic->arg[0] = iword;
				if (cpu->cd.mips.cpu_type.rev == MIPS_TX7900)
					ic->f = instr(cop0_unimplemented);
				if (cpu->cd.mips.cpu_type.rev == MIPS_R5900)
					ic->f = (iword & 0x3f) == COP0_EI ?
					    instr(ei_r5900) : instr(di_r5900);
				break;
			default:ic->f = instr(cop0_reserved);
			}
			break;
		}

		if (!mips_has_instruction(cpu, iword) || (cpu->is_32bit &&
		    (rs == COPz_DMFCz || rs == COPz_DMTCz))) {
			ic->f = instr(cop0_reserved);
			break;
		}

		/*  rs contains the coprocessor opcode!  */
		switch (rs) {
		case COPz_CFCz:		/*  (Allegrex)  */
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[1] = rd + ((iword & 7) << 5);
			ic->arg[2] = addr & 0xffc;
			ic->f = instr(cfc0);
			if (rt == MIPS_GPR_ZERO)
				ic->arg[0] = (size_t)&cpu->cd.mips.scratch;
			break;
		case COPz_MFCz:
		case COPz_DMFCz:
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[1] = rd + ((iword & 7) << 5);
			ic->arg[2] = addr & 0xffc;
			ic->f = rs == COPz_MFCz? instr(mfc0) : instr(dmfc0);
			/*  (An R2000/R3000's Random register counts when
			    it is read; see coproc_register_read().)  */
			if (rs == COPz_MFCz && (iword & 7) == 0 &&
			    rd != COP0_COUNT && !(rd == COP0_RANDOM &&
			    cpu->cd.mips.cpu_type.exc_model == EXC3K))
				ic->f = instr(mfc0_select0);
			if (rs == COPz_DMFCz && (iword & 7) == 0 &&
			    rd != COP0_COUNT)
				ic->f = instr(dmfc0_select0);
			if (rt == MIPS_GPR_ZERO) {
				ic->arg[0] = (size_t)&cpu->cd.mips.scratch;
				/*  Don't stop because of an unimplemented
				    register, when the value isn't used:  */
				if ((iword & 7) != 0)
					ic->f = instr(cop0_nop);
			}
			break;
		case COPz_MTCz:
		case COPz_DMTCz:
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[1] = rd + ((iword & 7) << 5);
			ic->arg[2] = addr & 0xffc;
			ic->f = rs == COPz_MTCz? instr(mtc0) : instr(dmtc0);

			if (cpu->cd.mips.cpu_type.exc_model == EXC3K &&
			    rs == COPz_MTCz && rd == COP0_STATUS)
				cpu->cd.mips.combination_check =
				    COMBINE(netbsd_r3k_cache_inv);

			break;
		case COPz_MFMCz:
			/*  MIPS32/64 rev 2 "ei" or "di":   */
			if ((iword & 0xffdf) != 0x6000)
				goto unimplemented_cop0;
			ic->f = instr(ei_or_di);
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			if (rt == MIPS_GPR_ZERO)
				ic->arg[0] = (size_t)&cpu->cd.mips.scratch;
			ic->arg[1] = iword & 0x20;
			break;
		case COPz_BCzc:
			if (iword == 0x4100ffff) {
				/*  R2020 DECstation write-loop thingy.  */
				ic->f = instr(cop0_nop);
			} else if (cpu->cd.mips.cpu_type.isa_level <= 1 &&
			    !cpu->delay_slot) {
				/*  BC0F, BC0T: the write buffer is empty.  */
				ic->f = instr(cop0_bc);
				ic->arg[1] = (iword >> 16) & 3;
				ic->arg[2] = (int32_t) ((imm <<
				    MIPS_INSTR_ALIGNMENT_SHIFT) +
				    (addr & 0xffc) + 4);
			} else
				goto unimplemented_cop0;
			break;

		default:
unimplemented_cop0:
			ic->f = instr(cop0_unimplemented);
			ic->arg[0] = iword;
		}
		break;

	case HI6_COP1:
		/*  Always cause a coprocessor unusable exception if
		    there is no floating point coprocessor:  */
		if (cpu->cd.mips.cpu_type.flags & NOFPU ||
		    cpu->cd.mips.coproc[1] == NULL) {
			ic->f = instr(cpu);
			ic->arg[0] = 1;
			break;
		}

		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(cop1_reserved);
			ic->arg[0] = iword;
			break;
		}

		/*  Bits 25..21 are floating point main opcode:  */
		switch (rs) {

		case COPz_BCzc:
			/*  Conditional branch:  */
			/*  TODO: Reimplement this in a faster way.  */
			ic->f = instr(cop1_bc);
			ic->arg[0] = (iword >> 18) & 7;	/*  cc  */
			ic->arg[1] = (iword >> 16) & 3;	/*  nd, tf bits  */
			ic->arg[2] = (int32_t) ((imm <<
			    MIPS_INSTR_ALIGNMENT_SHIFT) + (addr & 0xffc) + 4);
			if (cpu->delay_slot) {
				if (!cpu->translation_readahead)
					debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: branch in delay slot 4\n");
				goto bad;
			}
			break;

		case COPz_DMFCz:
		case COPz_DMTCz:
			x64 = 1;
			/*  FALL-THROUGH  */
		case COP1_FMT_S:
		case COP1_FMT_D:
		case COP1_FMT_W:
		case COP1_FMT_L:
		case COP1_FMT_PS:
		case COPz_CFCz:
		case COPz_CTCz:
		case COPz_MFCz:
		case COPz_MTCz:
			/*  Fallback to slow pre-dyntrans code, for now.  */
			/*  TODO: Fix/optimize/rewrite.  */
			ic->f = instr(cop1_slow);
			ic->arg[0] = (uint32_t)iword & ((1 << 26) - 1);
			break;

		default:if (!cpu->translation_readahead)
			    fatal_error(SUBSYS_CPU, "cpu", "COP1 floating point opcode = 0x%02x", rs);
			goto bad;
		}
		break;

	case HI6_COP2:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		/*  Always cause a coprocessor unusable exception if
		    there is no coprocessor 2:  */
		if (cpu->cd.mips.coproc[2] == NULL) {
			ic->f = instr(cpu);
			ic->arg[0] = 2;
			if (cpu->cd.mips.cpu_type.mmu_model == MMU10K)
				ic->f = instr(cop2_reserved);
			/*  XXX guess: the R4000 is like the R4400.  */
			if (cpu->cd.mips.cpu_type.rev == MIPS_R4000)
				ic->f = instr(cop2_nop);
			break;
		}
		if (!cpu->translation_readahead)
			fatal_error(SUBSYS_CPU, "cpu", "COP2 functionality not yet implemented\n");
		goto bad;
		break;

	case HI6_COP3:
		if (mips_has_cop1x(&cpu->cd.mips.cpu_type)) {
			if (cpu->cd.mips.cpu_type.flags & NOFPU ||
			    cpu->cd.mips.coproc[1] == NULL) {
				ic->f = instr(cpu);
				ic->arg[0] = 1;
			} else {
				ic->f = instr(cop1x);
				ic->arg[0] = iword;
			}
			break;
		}

		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		/*  Always cause a coprocessor unusable exception if
		    there is no coprocessor 3:  */
		if (cpu->cd.mips.coproc[3] == NULL) {
			ic->f = instr(cpu);
			ic->arg[0] = 3;
			break;
		}

		if (rs == COPz_BCzc && rt == 0) {
			/*  "bc3f ." waits for an R2020, used by e.g.
			    NetBSD/pmax on MIPSMATE.  */
			ic->f = instr(bc3f);
		} else if (rs == COPz_BCzc && rt == 1 && !cpu->delay_slot) {
			ic->f = instr(bc3t);
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[MIPS_GPR_ZERO];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[MIPS_GPR_ZERO];
			ic->arg[2] = (int32_t) ((imm <<
			    MIPS_INSTR_ALIGNMENT_SHIFT) + (addr & 0xffc) + 4);
		} else {
			ic->f = instr(cop3);
			ic->arg[0] = iword;
		}
		break;

	case HI6_SPECIAL2:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		if (cpu->cd.mips.cpu_type.rev == MIPS_R5900 ||
		    cpu->cd.mips.cpu_type.rev == MIPS_TX7900) {
			/*  R5900, TX79/C790, have MMI instead of SPECIAL2:  */
			int mmi_subopcode = (iword >> 6) & 0x1f;

			switch (s6) {

			case MMI_MADD:
				ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
				ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];
				if (rd == MIPS_GPR_ZERO)
					ic->f = instr(madd);
				else
					ic->f = instr(madd_rd);
				break;

			case MMI_MADDU:
				ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
				ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];
				if (rd == MIPS_GPR_ZERO)
					ic->f = instr(maddu);
				else
					ic->f = instr(maddu_rd);
				break;

			case MMI_MMI0:
				switch (mmi_subopcode) {

				case MMI0_PEXTLW:
					ic->arg[0] = rs;
					ic->arg[1] = rt;
					ic->arg[2] = rd;
					if (rd == MIPS_GPR_ZERO)
						ic->f = instr(nop);
					else
						ic->f = instr(pextlw);
					break;

				default:goto bad;
				}
				break;

			case MMI_MMI3:
				switch (mmi_subopcode) {

				case MMI3_POR:
					ic->arg[0] = rs;
					ic->arg[1] = rt;
					ic->arg[2] = rd;
					if (rd == MIPS_GPR_ZERO)
						ic->f = instr(nop);
					else
						ic->f = instr(por);
					break;

				default:goto bad;
				}
				break;

			default:goto bad;
			}
			break;
		}

		/*  The Allegrex's own ones aren't implemented:  */
		if (mips_is_allegrex(&cpu->cd.mips.cpu_type))
			goto bad;

		/*  SPECIAL2:  */
		switch (s6) {

		case SPECIAL2_MADD:
		case SPECIAL2_MADDU:
		case SPECIAL2_MSUB:
		case SPECIAL2_MSUBU:
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
			switch (s6) {
			case SPECIAL2_MADD: ic->f = instr(madd); break;
			case SPECIAL2_MADDU:ic->f = instr(maddu); break;
			case SPECIAL2_MSUB: ic->f = instr(msub); break;
			case SPECIAL2_MSUBU:ic->f = instr(msubu); break;
			}
			if (rd != MIPS_GPR_ZERO &&
			    mips_has_mult_rd(&cpu->cd.mips.cpu_type)) {
				ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];
				ic->f = s6 == SPECIAL2_MADD ?
				    instr(madd_rd) : instr(maddu_rd);
			}
			break;

		case SPECIAL2_MUL:
			ic->f = instr(mul);
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[2] = (size_t)&cpu->cd.mips.gpr[rd];
			if (rd == MIPS_GPR_ZERO)
				ic->f = instr(nop);
			break;

		case SPECIAL2_CLZ:
		case SPECIAL2_CLO:
		case SPECIAL2_DCLZ:
		case SPECIAL2_DCLO:
			switch (s6) {
			case SPECIAL2_CLZ:  ic->f = instr(clz); break;
			case SPECIAL2_CLO:  ic->f = instr(clo); break;
			case SPECIAL2_DCLZ: ic->f = instr(dclz); x64=1; break;
			case SPECIAL2_DCLO: ic->f = instr(dclo); x64=1; break;
			}
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rd];
			if (rd == MIPS_GPR_ZERO)
				ic->f = instr(nop);
			break;

		case VR5432_DBREAK:
			ic->f = instr(dbreak);
			ic->arg[0] = iword;
			break;

		default:goto bad;
		}
		break;

	case HI6_REGIMM:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		switch (rt) {
		case REGIMM_BGEZ:
		case REGIMM_BGEZL:
		case REGIMM_BLTZ:
		case REGIMM_BLTZL:
		case REGIMM_BGEZAL:
		case REGIMM_BGEZALL:
		case REGIMM_BLTZAL:
		case REGIMM_BLTZALL:
			samepage_function = NULL;
			switch (rt) {
			case REGIMM_BGEZ:
				ic->f = instr(bgez);
				samepage_function = instr(bgez_samepage);
				break;
			case REGIMM_BGEZL:
				ic->f = instr(bgezl);
				samepage_function = instr(bgezl_samepage);
				break;
			case REGIMM_BLTZ:
				ic->f = instr(bltz);
				samepage_function = instr(bltz_samepage);
				break;
			case REGIMM_BLTZL:
				ic->f = instr(bltzl);
				samepage_function = instr(bltzl_samepage);
				break;
			case REGIMM_BGEZAL:
				ic->f = instr(bgezal);
				samepage_function = instr(bgezal_samepage);
				break;
			case REGIMM_BGEZALL:
				ic->f = instr(bgezall);
				samepage_function = instr(bgezall_samepage);
				break;
			case REGIMM_BLTZAL:
				ic->f = instr(bltzal);
				samepage_function = instr(bltzal_samepage);
				break;
			case REGIMM_BLTZALL:
				ic->f = instr(bltzall);
				samepage_function = instr(bltzall_samepage);
				break;
			}
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[2] = (imm << MIPS_INSTR_ALIGNMENT_SHIFT)
			    + (addr & 0xffc) + 4;
			/*  Is the offset from the start of the current page
			    still within the same page? Then use the
			    samepage_function:  */
			if ((uint32_t)ic->arg[2] < ((MIPS_IC_ENTRIES_PER_PAGE-1)
			    << MIPS_INSTR_ALIGNMENT_SHIFT) && (addr & 0xffc)
			    < 0xffc) {
				ic->arg[2] = (size_t) (cpu->cd.mips.cur_ic_page+
				    ((ic->arg[2] >> MIPS_INSTR_ALIGNMENT_SHIFT)
				    & (MIPS_IC_ENTRIES_PER_PAGE - 1)));
				ic->f = samepage_function;
			}
			if (cpu->delay_slot) {
				if (!cpu->translation_readahead)
					debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: branch in delay slot:5\n");
				goto bad;
			}
			break;

		case REGIMM_TGEI:
		case REGIMM_TGEIU:
		case REGIMM_TLTI:
		case REGIMM_TLTIU:
		case REGIMM_TEQI:
		case REGIMM_TNEI:
			switch (rt) {
			case REGIMM_TGEI:	ic->f = instr(tgei); break;
			case REGIMM_TGEIU:	ic->f = instr(tgeiu); break;
			case REGIMM_TLTI:	ic->f = instr(tlti); break;
			case REGIMM_TLTIU:	ic->f = instr(tltiu); break;
			case REGIMM_TEQI:	ic->f = instr(teqi); break;
			case REGIMM_TNEI:	ic->f = instr(tnei); break;
			}
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[2] = (int64_t)(int16_t)imm;
			break;

		case REGIMM_SYNCI:
			ic->f = instr(synci);
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
			ic->arg[2] = (int32_t)imm;
			break;

		default:if (!cpu->translation_readahead)
				fatal_error(SUBSYS_CPU, "cpu", "UNIMPLEMENTED regimm rt=%i", rt);
			goto bad;
		}
		break;

	case HI6_LB:
	case HI6_LBU:
	case HI6_SB:
	case HI6_LH:
	case HI6_LHU:
	case HI6_SH:
	case HI6_LW:
	case HI6_LWU:
	case HI6_SW:
	case HI6_LD:
	case HI6_SD:
		/*  LDC3 and SDC3 in MIPS II:  */
		if (mips_loadstore_coproc(&cpu->cd.mips.cpu_type,
		    main_opcode) == 3) {
			ic->f = instr(cpu);
			ic->arg[0] = 3;
			break;
		}

		size = 2; signedness = 0; store = 0;
		switch (main_opcode) {
		case HI6_LB:  size = 0; signedness = 1; break;
		case HI6_LBU: size = 0; break;
		case HI6_LH:  size = 1; signedness = 1; break;
		case HI6_LHU: size = 1; break;
		case HI6_LW:  signedness = 1; break;
		case HI6_LWU: x64 = 1; break;
		case HI6_LD:  size = 3; x64 = 1; break;
		case HI6_SB:  store = 1; size = 0; break;
		case HI6_SH:  store = 1; size = 1; break;
		case HI6_SW:  store = 1; break;
		case HI6_SD:  store = 1; size = 3; x64 = 1; break;
		}

		ic->f =
#ifdef MODE32
		    mips32_loadstore
#else
		    mips_loadstore
#endif
		    [ (cpu->byte_order == EMUL_LITTLE_ENDIAN? 0 : 16)
		    + store * 8 + size * 2 + signedness];
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
		ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[2] = (int32_t)imm;

		/*  Load into the dummy scratch register, if rt = zero  */
		if (!store && rt == MIPS_GPR_ZERO)
			ic->arg[0] = (size_t)&cpu->cd.mips.scratch;

		if (main_opcode == HI6_LW)
			cpu->cd.mips.combination_check = COMBINE(lw);
		if (main_opcode == HI6_SW)
			cpu->cd.mips.combination_check = COMBINE(sw);
		break;

	case HI6_LL:
	case HI6_LLD:
	case HI6_SC:
	case HI6_SCD:
		/*  32-bit load-linked/store-condition for ISA II and up:  */
		/*  (64-bit load-linked/store-condition for ISA III...)  */
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		store = 0;
		switch (main_opcode) {
		case HI6_LL:  ic->f = instr(ll); break;
		case HI6_LLD: ic->f = instr(lld); x64 = 1; break;
		case HI6_SC:  ic->f = instr(sc); store = 1; break;
		case HI6_SCD: ic->f = instr(scd); store = 1; x64 = 1; break;
		}
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
		ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[2] = (int32_t)imm;

		/*  Load into the dummy scratch register, if rt = zero  */
		if (!store && rt == MIPS_GPR_ZERO)
			ic->arg[0] = (size_t)&cpu->cd.mips.scratch;
		break;

	case HI6_LWL:
	case HI6_LWR:
	case HI6_LDL:
	case HI6_LDR:
	case HI6_SWL:
	case HI6_SWR:
	case HI6_SDL:
	case HI6_SDR:
		/*  TODO: replace these with faster versions...  */
		store = 0;
		switch (main_opcode) {
		case HI6_LWL: ic->f = instr(lwl); break;
		case HI6_LWR: ic->f = instr(lwr); break;
		case HI6_LDL: ic->f = instr(ldl); x64 = 1; break;
		case HI6_LDR: ic->f = instr(ldr); x64 = 1; break;
		case HI6_SWL: ic->f = instr(swl); store = 1; break;
		case HI6_SWR: ic->f = instr(swr); store = 1; break;
		case HI6_SDL: ic->f = instr(sdl); store = 1; x64 = 1; break;
		case HI6_SDR: ic->f = instr(sdr); store = 1; x64 = 1; break;
		}
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
		ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[2] = (int32_t)imm;

		/*  Load into the dummy scratch register, if rt = zero  */
		if (!store && rt == MIPS_GPR_ZERO)
			ic->arg[0] = (size_t)&cpu->cd.mips.scratch;
		break;

	case HI6_LWC1:
	case HI6_SWC1:
	case HI6_LDC1:
	case HI6_SDC1:
		/*  64-bit floating-point load/store for ISA II and up...  */
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		ic->arg[0] = (size_t)&cpu->cd.mips.coproc[1]->reg[rt];
		ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[2] = (int32_t)imm;
		switch (main_opcode) {
		case HI6_LWC1: ic->f = instr(lwc1); break;
		case HI6_LDC1: ic->f = instr(ldc1); break;
		case HI6_SWC1: ic->f = instr(swc1); break;
		case HI6_SDC1: ic->f = instr(sdc1); break;
		}

		/*  Cause a coprocessor unusable exception if
		    there is no floating point coprocessor:  */
		if (cpu->cd.mips.cpu_type.flags & NOFPU ||
		    cpu->cd.mips.coproc[1] == NULL) {
			ic->f = instr(cpu);
			ic->arg[0] = 1;
		}
		break;

	case HI6_LWC2:
	case HI6_LWC3:
	case HI6_LDC2:
	case HI6_SWC2:
	case HI6_SWC3:
	case HI6_SDC2:
		/*  PREF (prefetch) on ISA IV and MIPS32/64, and some others:  */
		if (main_opcode == HI6_LWC3 &&
		    mips_has_pref(&cpu->cd.mips.cpu_type)) {
			/*  Treat as nop for now:  */
			ic->f = instr(nop);
			break;
		}

		/*  Nothing here has a coprocessor 2 or 3 to load or store:  */
		ic->f = instr(cpu);
		ic->arg[0] = mips_loadstore_coproc(&cpu->cd.mips.cpu_type,
		    main_opcode);
		if (ic->arg[0] == 0)
			ic->f = instr(reserved);
		if (ic->arg[0] == 2 &&
		    cpu->cd.mips.cpu_type.mmu_model == MMU10K)
			ic->f = instr(cop2_reserved);
		break;

	case HI6_LQ_MDMX:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		if (!cpu->translation_readahead)
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: R5900 128-bit loads\n");
		goto bad;

	case HI6_SQ_SPECIAL3:
		if (cpu->cd.mips.cpu_type.rev == MIPS_R5900 ||
		    cpu->cd.mips.cpu_type.rev == MIPS_TX7900) {
			if (!cpu->translation_readahead)
				debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "TODO: R5900 128-bit stores\n");
			goto bad;
		}

		if (!mips_has_instruction(cpu, iword)) {
			static int warning = 0;
			if (!warning && !cpu->translation_readahead) {
				debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_WARNING, "[ WARNING! SPECIAL3 opcode used, but"
				    " the %s processor does not implement "
				    "such instructions. Only printing this "
				    "warning once. ]",
				    cpu->cd.mips.cpu_type.name);
				warning = 1;
			}
			ic->f = instr(reserved);
			break;
		}

		switch (s6) {

		case SPECIAL3_EXT:
			{
				int msbd = rd, lsb = (iword >> 6) & 0x1f;
				ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
				ic->arg[2] = (msbd << 5) + lsb;
				ic->f = instr(ext);
				if (rt == MIPS_GPR_ZERO)
					ic->f = instr(nop);
			}
			break;

		case SPECIAL3_DEXT:
		case SPECIAL3_DEXTM:
		case SPECIAL3_DEXTU:
			{
				int msbd = rd, lsb = (iword >> 6) & 0x1f;
				if (s6 == SPECIAL3_DEXTM)
					msbd += 32;
				if (s6 == SPECIAL3_DEXTU)
					lsb += 32;
				ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
				ic->arg[2] = (msbd << 6) + lsb;
				ic->f = instr(dext);
				x64 = 1;
				if (rt == MIPS_GPR_ZERO)
					ic->f = instr(nop);
			}
			break;

		case SPECIAL3_INS:
			{
				int msb = rd, lsb = (iword >> 6) & 0x1f;
				ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
				ic->arg[2] = (msb << 5) + lsb;
				ic->f = instr(ins);
				if (rt == MIPS_GPR_ZERO)
					ic->f = instr(nop);
			}
			break;

		case SPECIAL3_DINS:
		case SPECIAL3_DINSM:
		case SPECIAL3_DINSU:
			{
				int msb = rd, lsb = (iword >> 6) & 0x1f;
				if (s6 != SPECIAL3_DINS)
					msb += 32;
				if (s6 == SPECIAL3_DINSU)
					lsb += 32;
				ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
				ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rs];
				ic->arg[2] = (msb << 6) + lsb;
				ic->f = instr(dins);
				x64 = 1;
				if (rt == MIPS_GPR_ZERO)
					ic->f = instr(nop);
			}
			break;

		/*  XXX guess: rs doesn't matter in these.  It "must" be 0, and
		    the function is in sa only (MIPS64, vol. II, rev 2.50,
		    table A-13).  */
		case SPECIAL3_BSHFL:
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rd];
			switch (sa) {
			case BSHFL_WSBH:
				ic->f = instr(wsbh);
				break;
			case BSHFL_SEB:
				ic->f = instr(seb);
				break;
			case BSHFL_SEH:
				ic->f = instr(seh);
				break;
			case BSHFL_WSBW:
			case BSHFL_BITREV:
				if (!mips_is_allegrex(&cpu->cd.mips.cpu_type))
					goto bad;
				ic->f = sa == BSHFL_WSBW ? instr(wsbw)
				    : instr(bitrev);
				break;
			default:goto bad;
			}
			if (rd == MIPS_GPR_ZERO)
				ic->f = instr(nop);
			break;

		case SPECIAL3_DBSHFL:
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[1] = (size_t)&cpu->cd.mips.gpr[rd];
			switch (sa) {
			case BSHFL_DSBH:
				ic->f = instr(dsbh);
				break;
			case BSHFL_DSHD:
				ic->f = instr(dshd);
				break;
			default:goto bad;
			}
			x64 = 1;
			if (rd == MIPS_GPR_ZERO)
				ic->f = instr(nop);
			break;

		case SPECIAL3_RDHWR:
			/*  (rd is 0..3, see mips_has_instruction().)  */
			ic->f = instr(rdhwr);
			ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rt];
			ic->arg[1] = rd;
			if (rt == MIPS_GPR_ZERO)
				ic->arg[0] = (size_t)&cpu->cd.mips.scratch;
			break;

		default:goto bad;
		}
		break;

	case HI6_CACHE:
		if (!mips_has_instruction(cpu, iword)) {
			ic->f = instr(reserved);
			break;
		}

		ic->f = instr(cache);
		ic->arg[0] = (size_t)&cpu->cd.mips.gpr[rs];
		ic->arg[1] = mips_cache_translates(&cpu->cd.mips.cpu_type, rt);
		ic->arg[2] = (int32_t)imm;
		break;

	default:/*  0x1d is jalx on CPUs with MIPS16, which is disabled here (see
		    m16 in cpu_mips_coproc.c).  Then it is reserved, as it is
		    on the others (VR4100 Series Architecture User's Manual, p.
		    57, 383, and 385; MIPS32, vol. II-A, rev 3.02, table A.2).  */
		ic->f = instr(reserved);
	}


#ifdef MODE32
	if (x64) {
		static int has_warned = 0;
		if (!has_warned && !cpu->translation_readahead) {
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_WARNING, "[ WARNING/NOTE: attempt to execute a 64-bit"
			    " instruction on an emulated 32-bit processor; "
			    "pc=0x%08" PRIx32" ]", (uint32_t)cpu->pc);
			has_warned = 1;
		}
		if (cpu->translation_readahead)
			goto bad;
		else
			ic->f = instr(reserved);
	}
#else
	(void)x64; // avoid compiler warning
#endif


#define	DYNTRANS_TO_BE_TRANSLATED_TAIL
#include "cpu_dyntrans.c" 
#undef	DYNTRANS_TO_BE_TRANSLATED_TAIL
}

