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
 *  Motorola M881x0 CPU emulation.
 *
 *  M88100: Disassembly of (almost?) everything, and execution of most
 *          instructions. Exception handling and virtual memory has also
 *          been implemented. Exceptions while in delay slots may not work
 *          fully yet, though.
 *
 *  M88110: Not yet. 
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>
#include <fenv.h>
#include <math.h>

#include "control.h"
#include "cpu.h"
#include "float_emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "mt.h"
#include "settings.h"
#include "symbol.h"

#include "thirdparty/m8820x_pte.h"
#include "thirdparty/m8820x.h"
#include "thirdparty/m88k_dmt.h"
#include "thirdparty/mvmeprom.h"

#define DYNTRANS_32
#define DYNTRANS_DELAYSLOT
#include "tmp_m88k_head.c"


void m88k_pc_to_pointers(struct cpu *);
void m88k_cpu_functioncall_trace(struct cpu *cpu, int n_args, char *line,
	size_t linesize);

static const char *memop[4] = { ".d", "", ".h", ".b" };

void m88k_irq_interrupt_assert(struct interrupt *interrupt);
void m88k_irq_interrupt_deassert(struct interrupt *interrupt);


static const char *m88k_cr_names[] = M88K_CR_NAMES;
static const char *m88k_cr_197_names[] = M88K_CR_NAMES_197;

static const char *m88k_cr_name(struct cpu *cpu, int i)
{
	const char **cr_names = m88k_cr_names;

	/*  Hm. Is this really MVME197 specific? TODO  */
	if (cpu->machine->machine_subtype == MACHINE_MVME88K_197)
		cr_names = m88k_cr_197_names;

	return cr_names[i];
}

static char *m88k_fcr_name(struct cpu *cpu, int fi)
{
	/*  TODO  */
	static char fcr_name[10];
	snprintf(fcr_name, sizeof(fcr_name), "FCR%i", fi);
	return fcr_name;
}


/*  PSR bits which exist; the others are reserved, and read as zero. (Bit 23 is TRACE of
    the MC88110 in m88k_psl.h, but it is reserved in the User's Manual, page 2-10.)  */
#define	M88100_PSR_IMPLEMENTED	(M88K_PSR_MODE | M88K_PSR_BO | M88K_PSR_SER \
	| M88K_PSR_C | 0x3ff)
#define	M88110_PSR_IMPLEMENTED	(M88100_PSR_IMPLEMENTED | M88K_PSR_SGN \
	| M88K_PSR_SRM)


/*
 *  m88k_psr_value():
 *
 *  Returns what the PSR, or the EPSR, contains if a value is written to it.
 *
 *  The bits which disable special function units that the CPU doesn't have are always
 *  set: bits 9 to 5 on the MC88110 (User's Manual, page 2-10; the EPSR has the same
 *  format: page 7-8), and bits 9 to 4 on the MC88100 (User's Manual, 2nd ed., pages
 *  2-13 and 2-14, and 6-7 for the EPSR).
 */
static uint32_t m88k_psr_value(struct cpu *cpu, uint32_t value)
{
	if (cpu->cd.m88k.cpu_type.type == 88110)
		return (value & M88110_PSR_IMPLEMENTED) | M88K_PSR_SFD;

	return (value & M88100_PSR_IMPLEMENTED) | M88K_PSR_SFD | M88K_PSR_SFD2;
}


/*
 *  m88k_reset_control_registers():
 *
 *  Set those control registers which start with a certain value, also after a
 *  reset. The CPU is in supervisor mode, with interrupts disabled.
 *
 *  This is also the state in which a program starts that has been loaded without any
 *  firmware. Therefore, exceptions and the FPU are enabled. See m88k_cpu_reset() for
 *  the PSR after a reset.
 */
static void m88k_reset_control_registers(struct cpu *cpu)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	cr[M88K_CR_PSR] = m88k_psr_value(cpu, M88K_PSR_MODE | M88K_PSR_IND);
	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		cr[M88K_CR_PSR] |= M88K_PSR_BO;

	/*  (The rest of the EPSR is undefined.)  */
	cr[M88K_CR_EPSR] = m88k_psr_value(cpu, cr[M88K_CR_EPSR]);

	/*  (User's Manual, pages 8-57 to 8-59 and 8-65 to 8-68.)  */
	if (cpu->cd.m88k.cpu_type.type == 88110)
		cr[M88K_CR_ICTL] = cr[M88K_CR_DCTL] = M88110_CTL_HTEN;
}


/*
 *  m88k_first_run_instr():
 *
 *  This is cpu->run_instr until the CPU runs for the first time. The byte order may
 *  have been changed since m88k_cpu_new(), to that of the loaded program, and then
 *  BO in the PSR has to be set.
 */
static int m88k_first_run_instr(struct cpu *cpu)
{
	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		cpu->cd.m88k.cr[M88K_CR_PSR] |= M88K_PSR_BO;

	cpu->run_instr = m88k_run_instr;
	return cpu->run_instr(cpu);
}


/*
 *  m88k_cpu_new():
 *
 *  Create a new M88K cpu object by filling the CPU struct.
 *  Return 1 on success, 0 if cpu_type_name isn't a valid M88K processor.
 */
int m88k_cpu_new(struct cpu *cpu, struct memory *mem,
	struct machine *machine, int cpu_id, char *cpu_type_name)
{
	int i, found;
	struct m88k_cpu_type_def cpu_type_defs[] = M88K_CPU_TYPE_DEFS;

	/*  Scan the list for this cpu type:  */
	i = 0; found = -1;
	while (i >= 0 && cpu_type_defs[i].name != NULL) {
		if (strcasecmp(cpu_type_defs[i].name, cpu_type_name) == 0) {
			found = i;
			break;
		}
		i++;
	}
	if (found == -1)
		return 0;

	cpu->run_instr = m88k_first_run_instr;
	cpu->memory_rw = m88k_memory_rw;
	cpu->update_translation_table = m88k_update_translation_table;
	cpu->invalidate_translation_caches =
	    m88k_invalidate_translation_caches;
	cpu->invalidate_code_translation = m88k_invalidate_code_translation;
	cpu->translate_v2p = m88k_translate_v2p;

	cpu->cd.m88k.cpu_type = cpu_type_defs[found];
	cpu->name            = strdup(cpu->cd.m88k.cpu_type.name);
	cpu->is_32bit        = 1;
	cpu->byte_order      = EMUL_BIG_ENDIAN;

	cpu->instruction_has_delayslot = m88k_cpu_instruction_has_delayslot;

	cpu->vaddr_mask = 0x00000000ffffffffULL;


	/*
	 *  Add register names as settings:
	 */

	CPU_SETTINGS_ADD_REGISTER64("pc", cpu->pc);

	for (i=0; i<N_M88K_REGS; i++) {
		char name[10];
		snprintf(name, sizeof(name), "r%i", i);
		CPU_SETTINGS_ADD_REGISTER32(name, cpu->cd.m88k.r[i]);
	}

	for (i=0; i<N_M88K_CONTROL_REGS; i++) {
		char name[10];
		snprintf(name, sizeof(name), "%s", m88k_cr_name(cpu, i));
		CPU_SETTINGS_ADD_REGISTER32(name, cpu->cd.m88k.cr[i]);
	}

	for (i=0; i<N_M88K_FPU_CONTROL_REGS; i++) {
		char name[10];
		snprintf(name, sizeof(name), "%s", m88k_fcr_name(cpu, i));
		CPU_SETTINGS_ADD_REGISTER32(name, cpu->cd.m88k.fcr[i]);
	}


	/*  Register the CPU interrupt pin:  */
	{
		struct interrupt templ;
		char name[50];
		snprintf(name, sizeof(name), "%s", cpu->path);

		memset(&templ, 0, sizeof(templ));
		templ.line = 0;
		templ.name = name;
		templ.extra = cpu;
		templ.interrupt_assert = m88k_irq_interrupt_assert;
		templ.interrupt_deassert = m88k_irq_interrupt_deassert;
		interrupt_handler_register(&templ);
	}

	/*  Set the Processor ID:  */
	cpu->cd.m88k.cr[M88K_CR_PID] = cpu->cd.m88k.cpu_type.pid | M88K_PID_MC;

	m88k_reset_control_registers(cpu);

	/*  Initial stack pointer:  */
	cpu->cd.m88k.r[31] = 1048576 * cpu->machine->physical_ram_in_mb - 1024;

	return 1;
}


/*
 *  m88k_cpu_dumpinfo():
 */
void m88k_cpu_dumpinfo(struct cpu *cpu, bool verbose)
{
	debugmsg(SUBSYS_MACHINE, "cpu", VERBOSITY_INFO,
	    "%s (%s-endian)",
	    cpu->name,
	    cpu->byte_order == EMUL_BIG_ENDIAN? "Big" : "Little");
}


/*
 *  m88k_cpu_list_available_types():
 *
 *  Print a list of available M88K CPU types.
 */
void m88k_cpu_list_available_types(void)
{
	int i, j;
	struct m88k_cpu_type_def tdefs[] = M88K_CPU_TYPE_DEFS;

	i = 0;
	while (tdefs[i].name != NULL) {
		printf("%s", tdefs[i].name);
		for (j=13 - strlen(tdefs[i].name); j>0; j--)
			printf(" ");
		i++;
		if ((i % 5) == 0 || tdefs[i].name == NULL)
			printf("\n");
	}
}


/*
 *  m88k_cpu_instruction_has_delayslot():
 *
 *  Returns 1 if an opcode has a delay slot after it, 0 otherwise.
 */
int m88k_cpu_instruction_has_delayslot(struct cpu *cpu, unsigned char *ib)
{
	uint32_t iword = *((uint32_t *)&ib[0]);

	if (M88K_LITTLE_ENDIAN_INSTRS(cpu))
		iword = LE32_TO_HOST(iword);
	else
		iword = BE32_TO_HOST(iword);

	switch (iword >> 26) {
	case 0x31:	/*  br.n  */
	case 0x33:	/*  bsr.n  */
	case 0x35:	/*  bb0.n  */
	case 0x37:	/*  bb1.n  */
	case 0x3b:	/*  bcnd.n  */
		return 1;
	case 0x3d:
		switch ((iword >> 8) & 0xff) {
		case 0xc4:	/*  jmp.n  */
		case 0xcc:	/*  jsr.n  */
			return 1;
		}
	}

	return 0;
}


/*
 *  m88k_cpu_register_dump():
 *
 *  Dump cpu registers in a relatively readable format.
 *  
 *  gprs: set to non-zero to dump GPRs and some special-purpose registers.
 *  coprocs: set bit 0..3 to dump registers in coproc 0..3.
 */
void m88k_cpu_register_dump(struct cpu *cpu, int gprs, int coprocs)
{
	char *symbol;
	uint64_t offset;
	int i, x = cpu->cpu_id;

	if (gprs) {
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    cpu->pc, &offset);
		printf("cpu%i:  pc  = 0x%08" PRIx32, x, (uint32_t)cpu->pc);
		printf("  <%s>\n", symbol != NULL? symbol : " no symbol ");

		for (i=0; i<N_M88K_REGS; i++) {
			if ((i % 4) == 0)
				printf("cpu%i:", x);
			if (i == 0)
				printf("                  ");
			else
				printf("  r%-2i = 0x%08" PRIx32,
				    i, cpu->cd.m88k.r[i]);
			if ((i % 4) == 3)
				printf("\n");
		}
	}

	if (coprocs & 1) {
		int n_control_regs = 32;

		/*  Hm. Is this really MVME197 specific? TODO  */
		if (cpu->machine->machine_subtype == MACHINE_MVME88K_197)
			n_control_regs = 64;

		for (i=0; i<n_control_regs; i++) {
			if ((i % 4) == 0)
				printf("cpu%i:", x);
			printf("  %4s=0x%08" PRIx32,
			    m88k_cr_name(cpu, i), cpu->cd.m88k.cr[i]);
			if ((i % 4) == 3)
				printf("\n");
		}
	}

	if (coprocs & 2) {
		int n_fpu_control_regs = 64;

		for (i=0; i<n_fpu_control_regs; i++) {
			if ((i % 4) == 0)
				printf("cpu%i:", x);
			printf("  %5s=0x%08" PRIx32,
			    m88k_fcr_name(cpu, i), cpu->cd.m88k.fcr[i]);
			if ((i % 4) == 3)
				printf("\n");
		}
	}
}


/*
 *  m88k_cpu_tlbdump():
 *
 *  Called from the debugger to dump the TLB in a readable format.
 *
 *  If rawflag is nonzero, then the TLB contents isn't formated nicely,
 *  just dumped.
 */
void m88k_cpu_tlbdump(struct cpu* cpu, int rawflag)
{
	int cpu_nr = -1, cmmu_nr, i;

	for (i = 0; i < cpu->machine->ncpus; ++i)
		if (cpu == cpu->machine->cpus[i])
			cpu_nr = i;

	for (cmmu_nr = 0; cmmu_nr < MAX_M8820X_CMMUS; cmmu_nr++) {
		struct m8820x_cmmu *cmmu = cpu->cd.m88k.cmmu[cmmu_nr];
		if (cmmu == NULL)
			continue;

		printf("cpu%i: CMMU %i (%s)\n", cpu_nr, cmmu_nr,
		    cmmu_nr & 1? "data" : "instruction");

		/*  BATC:  */
		for (i = 0; i < N_M88200_BATC_REGS; i++) {
			uint32_t b = cmmu->batc[i];
			printf("cpu%i: BATC[%2i]: ", cpu_nr, i);
			printf("v=0x%08" PRIx32, b & 0xfff80000);
			printf(", p=0x%08" PRIx32,
			    (b << 13) & 0xfff80000);
			printf(", %s %s %s %s %s %s\n",
			    b & BATC_SO? "SP " : "!sp",
			    b & BATC_WT? "WT " : "!wt",
			    b & BATC_GLOBAL? "G  " : "!g ",
			    b & BATC_INH? "CI " : "!ci",
			    b & BATC_PROT? "WP " : "!wp",
			    b & BATC_SO? "V " : "!v");
		}

		/*  PATC:  */
		for (i = 0; i < N_M88200_PATC_ENTRIES; i++) {
			uint32_t v = cmmu->patc_v_and_control[i];
			uint32_t p = cmmu->patc_p_and_supervisorbit[i];

			printf("cpu%i: patc[%2i]: ", cpu_nr, i);
			if (p & M8820X_PATC_SUPERVISOR_BIT)
				printf("superv");
			else
				printf("user  ");
			printf(" v=0x%08" PRIx32, v & 0xfffff000);
			printf(", p=0x%08" PRIx32, p & 0xfffff000);

			printf("  %s %s %s %s %s %s %s",
			    v & PG_U1?   "U1 " : "!u1",
			    v & PG_U0?   "U0 " : "!u0",
			    v & PG_SO?   "SP " : "!sp",
			    v & PG_M?    "M "  : "!m",
			    v & PG_U?    "U "  : "!u",
			    v & PG_PROT? "WP " : "!wp",
			    v & PG_V?    "V "  : "!v");

			if (i == cmmu->patc_update_index)
				printf(" <--");
			printf("\n");
		}
	}
}


/*
 *  m88k_irq_interrupt_assert():
 *  m88k_irq_interrupt_deassert():
 */
void m88k_irq_interrupt_assert(struct interrupt *interrupt)
{
	struct cpu *cpu = (struct cpu *) interrupt->extra;
	__atomic_store_n(&cpu->cd.m88k.irq_asserted, 1, __ATOMIC_RELEASE);
	if (cpu->cd.m88k.immediate_irq)
		__atomic_store_n(&cpu->cd.m88k.irq_just_asserted, 1,
		    __ATOMIC_RELEASE);

	/*  Asserted by a device during a dyntrans run (and interrupts are
	    enabled): end the run soon, so that it is taken (at the start of
	    the next run) without waiting for the rest of the run.
	    Skip mutating remote CPU fields while multithreaded execution is
	    active; the target CPU observes irq_asserted at its loop checks.  */
	if ((cpu->machine == NULL ||
	    !__atomic_load_n(&cpu->machine->mt_active, __ATOMIC_RELAXED)) &&
	    !(cpu->cd.m88k.cr[M88K_CR_PSR] & M88K_PSR_IND) &&
	    cpu->dyntrans_chunk > cpu->n_translated_instrs + 1)
		cpu->dyntrans_chunk = cpu->n_translated_instrs + 1;
}
void m88k_irq_interrupt_deassert(struct interrupt *interrupt)
{
	struct cpu *cpu = (struct cpu *) interrupt->extra;
	__atomic_store_n(&cpu->cd.m88k.irq_asserted, 0, __ATOMIC_RELEASE);
	__atomic_store_n(&cpu->cd.m88k.irq_just_asserted, 0, __ATOMIC_RELEASE);
}


/*
 *  The MMU/cache control registers of the MC88110: cr25 to cr36 for instructions, and
 *  cr40 to cr51 for data. (User's Manual, 8.9.)
 *
 *  TODO: The MMUs are not implemented: addresses are never translated. What works:
 *
 *	The registers can be read and written, and so can the BATC and PATC
 *	entries, through IBP, IPPU, and IPPL (DBP, DPPU, and DPPL).
 *
 *	The commands to probe the BATC and PATC, and to invalidate PATC entries.
 *
 *	The status registers ISR, ILAR, and IPAR (DSR, DLAR, and DPAR), after bus
 *	errors: see m88k_bus_error().
 *
 *  There are no caches here, so the other commands, and most bits of ICTL and DCTL,
 *  have no effect. Data breakpoints aren't implemented either.
 *
 *  XXX guess: xcr isn't meant to be used with these registers (page 8-56). Here, it
 *  is the same as ldcr and stcr.
 */
static bool m88110_is_mmu_register(struct cpu *cpu, int cr)
{
	return cpu->cd.m88k.cpu_type.type == 88110 &&
	    ((cr >= M88K_CR_ICMD && cr <= M88K_CR_IPAR) ||
	    (cr >= M88K_CR_DCMD && cr <= M88K_CR_DPAR));
}


/*  U1 and U0 in IIR and DIR (figures 8-27 and 8-39), and bits of the BATC and PATC
    entries (figures 8-7 and 8-10):  */
#define	M88110_IR_USER_BITS	0xc000
#define	M88110_BATC_SU		0x20
#define	M88110_BATC_V		0x01
#define	M88110_PATC_UPPER_SU	0x01
#define	M88110_PATC_LOWER_V	0x01


/*  The entries which are selected by IIR or DIR. For the PATC, it can be a number that
    doesn't exist, and then it is -1. (Pages 8-60 and 8-69.)  */
static int m88110_batc_index(uint32_t index_register)
{
	return index_register & 7;
}
static int m88110_patc_index(uint32_t index_register, bool data)
{
	int i = (index_register >> 5) & 0x3f;

	return i < N_M88110_PATC + (data ? N_M88110_BREAKPOINTS : 0) ? i : -1;
}


static uint32_t m88110_mmu_ldcr(struct cpu *cpu, int cr)
{
	bool data = cr >= M88K_CR_DCMD;
	uint32_t *r = &cpu->cd.m88k.cr[data ? M88K_CR_DCMD - M88K_CR_ICMD : 0];
	struct m88110_mmu *mmu = &cpu->cd.m88k.mmu110[data];
	int i;

	/*  From here on, cr and r[] are as for the instruction MMU.  */
	if (data)
		cr -= M88K_CR_DCMD - M88K_CR_ICMD;

	switch (cr) {

	case M88K_CR_ICMD:	/*  (Pages 8-56 and 8-64.)  */
		return 0xffffffff;

	case M88K_CR_IBP:	/*  This also reads the user attribute bits.  */
		i = m88110_batc_index(r[M88K_CR_IIR]);
		r[M88K_CR_IIR] &= ~M88110_IR_USER_BITS;
		r[M88K_CR_IIR] |= mmu->batc_user_bits[i];
		return mmu->batc[i];

	case M88K_CR_IPPU:	/*  These read the entry into both registers.  */
	case M88K_CR_IPPL:
		i = m88110_patc_index(r[M88K_CR_IIR], data);
		r[M88K_CR_IPPU] = i < 0 ? 0 : mmu->patc_upper[i];
		r[M88K_CR_IPPL] = i < 0 ? 0 : mmu->patc_lower[i];
		break;
	}

	return r[cr];
}


/*
 *  Look up the address in ISAR or DSAR in the BATC and the PATC. This doesn't search
 *  the page tables, and works also if the MMU is disabled. (8.8.)
 *
 *  XXX guess: While the exceptions are frozen, the status register is not updated
 *  (pages 8-62 and 8-70), but the index register is.
 */
static void m88110_mmu_probe(struct cpu *cpu, bool data, bool supervisor)
{
	uint32_t *r = &cpu->cd.m88k.cr[data ? M88K_CR_DCMD - M88K_CR_ICMD : 0];
	struct m88110_mmu *mmu = &cpu->cd.m88k.mmu110[data];
	uint32_t addr = r[M88K_CR_ISAR], status = 0;
	/*  (The bits of the block size mask are in the same place as the address
	    bits that they mask: table 8-6.)  */
	uint32_t block = 0xfff80000 & ~(r[M88K_CR_ICTL] & M88110_CTL_BLOCK_MASK);
	int i;

	for (i = 0; i < N_M88110_BATC; i++)
		if (mmu->batc[i] & M88110_BATC_V &&
		    ((mmu->batc[i] & M88110_BATC_SU) != 0) == supervisor &&
		    ((mmu->batc[i] ^ addr) & block) == 0) {
			r[M88K_CR_IIR] = (r[M88K_CR_IIR] & ~7) | i;
			status |= M88110_SR_BH;
			break;
		}

	for (i = 0; i < N_M88110_PATC; i++)
		if (mmu->patc_lower[i] & M88110_PATC_LOWER_V &&
		    mmu->patc_upper[i] == ((addr & 0xfffff000) |
		    (supervisor ? M88110_PATC_UPPER_SU : 0))) {
			r[M88K_CR_IIR] = (r[M88K_CR_IIR] & ~(0x3f << 5)) | i << 5;
			status |= M88110_SR_PH;
			break;
		}

	if (!(cpu->cd.m88k.cr[M88K_CR_PSR] & M88K_PSR_SFRZ)) {
		r[M88K_CR_ISR] &= ~(M88110_SR_BH | M88110_SR_PH);
		r[M88K_CR_ISR] |= status;
	}
}


static void m88110_mmu_stcr(struct cpu *cpu, uint32_t value, int cr)
{
	bool data = cr >= M88K_CR_DCMD;
	uint32_t *r = &cpu->cd.m88k.cr[data ? M88K_CR_DCMD - M88K_CR_ICMD : 0];
	struct m88110_mmu *mmu = &cpu->cd.m88k.mmu110[data];
	bool supervisor;
	int i;

	/*  From here on, cr and r[] are as for the instruction MMU.  */
	if (data)
		cr -= M88K_CR_DCMD - M88K_CR_ICMD;

	/*  Writes to reserved bits are ignored (2.2.4.1).  */
	switch (cr) {

	case M88K_CR_ICMD:	/*  (Tables 8-16 and 8-19.)  */
		supervisor = (value & 1) == 0;
		switch (value & 0xf) {
		case 0x8:	/*  probe supervisor  */
		case 0x9:	/*  probe user  */
			m88110_mmu_probe(cpu, data, supervisor);
			break;
		case 0xa:	/*  invalidate all supervisor PATC entries  */
		case 0xb:	/*  invalidate all user PATC entries  */
			for (i = 0; i < N_M88110_PATC; i++)
				if (((mmu->patc_upper[i] & M88110_PATC_UPPER_SU)
				    != 0) == supervisor)
					mmu->patc_lower[i] &= ~M88110_PATC_LOWER_V;
			break;
		}
		return;

	case M88K_CR_ICTL:	/*  (Figures 8-23 and 8-35.)  */
		value &= data ? 0x03f83fe3 : 0x03f8c1e5;
		if (value & ~r[cr] & M88110_CTL_MEN)
			debugmsg_cpu(cpu, SUBSYS_CPU, "m88k", VERBOSITY_WARNING,
			    "stcr: WARNING! the %s MMU of the 88110 is being "
			    "enabled, but address translation is not "
			    "implemented. Continuing anyway.",
			    data ? "data" : "instruction");
		break;

	case M88K_CR_ISAP:	/*  (Figure 8-13.)  */
	case M88K_CR_IUAP:
		value &= 0xfffffec1;
		break;

	case M88K_CR_IIR:	/*  (Figures 8-27 and 8-39.)  */
		value &= data ? 0xc7e7 : 0xc3e7;
		break;

	case M88K_CR_IBP:
		i = m88110_batc_index(r[M88K_CR_IIR]);
		mmu->batc[i] = value;
		mmu->batc_user_bits[i] = r[M88K_CR_IIR] & M88110_IR_USER_BITS;
		break;

	case M88K_CR_IPPL:
		/*  This also writes the upper word, which is in IPPU until then.
		    (Figure 8-10. For the breakpoints: figure 8-20.)  */
		i = m88110_patc_index(r[M88K_CR_IIR], data);
		if (i >= N_M88110_PATC) {
			mmu->patc_upper[i] = r[M88K_CR_IPPU];
			mmu->patc_lower[i] = value & 0x78001ffe;
		} else if (i >= 0) {
			mmu->patc_upper[i] = r[M88K_CR_IPPU] & 0xfffff001;
			mmu->patc_lower[i] = value & 0xfffffec5;
		}
		break;

	case M88K_CR_ISR:	/*  (Figures 8-31 and 8-43.)  */
		value &= data ? 0x003f0f07 : 0x003c0e01;
		break;
	}

	r[cr] = value;
}


/*
 *  m88k_ldcr():
 *
 *  Read from a control register. Store the resulting value in a register
 *  (pointed to by r32ptr).
 *
 *  cr14 and cr15 of the MC88110 are for "internal use only": reading them returns
 *  undefined data. (MC88110 User's Manual, 2.2.4.1.) See m88k_cr_exception() for
 *  those that it doesn't have.
 *
 *  XXX guess: on the MC88100, cr21 to cr63 are read as zero, like the unimplemented
 *  fcr9 to fcr61. (User's Manual, 2nd ed., page 3-56.) The manual only says that there
 *  are 21 registers (page 2-11), and that the only exception of ldcr, stcr, and xcr is
 *  a privilege violation (pages 3-69, 3-84, and 3-91).
 */
void m88k_ldcr(struct cpu *cpu, uint32_t *r32ptr, int cr)
{
	if (m88110_is_mmu_register(cpu, cr))
		*r32ptr = m88110_mmu_ldcr(cpu, cr);
	else
		*r32ptr = cr > M88K_CR_SR3 ? 0 : cpu->cd.m88k.cr[cr];
}


/*
 *  m88k_stcr():
 *
 *  Write to a control register.
 *  (Used by both the stcr and rte instructions.)
 */
void m88k_stcr(struct cpu *cpu, uint32_t value, int cr, int rte)
{
	uint32_t old = cpu->cd.m88k.cr[cr];

	if (m88110_is_mmu_register(cpu, cr)) {
		m88110_mmu_stcr(cpu, value, cr);
		return;
	}

	switch (cr) {

	case M88K_CR_PSR:	/*  Processor Status Register  */
		if (!rte && old & M88K_PSR_MODE && !(value & M88K_PSR_MODE))
			debugmsg_cpu(cpu, SUBSYS_CPU, "m88k", VERBOSITY_WARNING,
			    "stcr: WARNING! the PSR_MODE bit is being"
			    " cleared; this should be done using the RTE "
			    "instruction only, according to the M88100 "
			    "manual! Continuing anyway.");

		/*  (MXM: misaligned accesses are truncated.)  */

		/*  (For BO, see M88K_OTHER_BYTE_ORDER in cpu_m88k.h.)  */
		if ((old ^ value) & (M88K_PSR_MODE | M88K_PSR_BO))
			cpu->invalidate_translation_caches(
			    cpu, 0, INVALIDATE_ALL);

		/*  Reserved bits read as zero. (UNIX SYSTEM V/88 keeps
		    the interrupt level in bits 12-10 of a saved PSR, and
		    relies on this.)  */
		cpu->cd.m88k.cr[cr] = m88k_psr_value(cpu, value);
		break;

	case M88K_CR_EPSR:
		cpu->cd.m88k.cr[cr] = m88k_psr_value(cpu, value);
		break;

	case M88K_CR_SXIP:
		/*  Read-only on the MC88100. (User's Manual, 2nd ed., page 6-13.)
		    XXX guess: writing it does nothing, like writing fcr1 to fcr8
		    (page 3-59).  */
		if (cpu->cd.m88k.cpu_type.type == 88100)
			return;
		/*  FALLTHROUGH  */
	case M88K_CR_SNIP:
		/*  On the MC88110, these are EXIP and ENIP. Their reserved bits
		    are ignored. (User's Manual, figures 7-5 and 7-6.)  */
		if (cpu->cd.m88k.cpu_type.type == 88110)
			value &= ~(cr == M88K_CR_EXIP ? 2 : 3);
		cpu->cd.m88k.cr[cr] = value;
		break;

	case M88K_CR_SFIP:
		cpu->cd.m88k.cr[cr] = value;
		break;

	case M88K_CR_SSBR:	/*  Shadow ScoreBoard Register  */
		if (value & 1)
			debugmsg_cpu(cpu, SUBSYS_CPU, "m88k", VERBOSITY_WARNING,
			    "stcr: WARNING! bit 0 non-zero when"
			    " writing to SSBR (?)");

		cpu->cd.m88k.cr[cr] = value;
		break;

	case M88K_CR_VBR:
		if (value & 0x00000fff)
			debugmsg_cpu(cpu, SUBSYS_CPU, "m88k", VERBOSITY_WARNING,
			    "stcr: WARNING! bits 0..11 non-zero when"
			    " writing to VBR (?)");

		/*  The vectors are on one page: bits 11 to 0 are always zero.
		    (MC88100 User's Manual, 2nd ed., pages 6-4 and 6-5, and
		    MC88110 User's Manual, 7.2.2 and page 2-6.)  */
		cpu->cd.m88k.cr[cr] = value & 0xfffff000;
		break;

	/*
	 *  Data unit registers of the MC88100. The reserved bits are read as
	 *  zero. (User's Manual, 2nd ed., pages 2-11, 6-22, and 6-25.)
	 *
	 *  XXX guess: they are writable, as the manual doesn't say that they are
	 *  read-only, but it does for PID and SXIP.
	 *
	 *  On the MC88110, cr14 and cr15 are for internal use only (writing them
	 *  causes no exception), and cr16 is a storage register.
	 */
	case M88K_CR_DMT0:
	case M88K_CR_DMT1:
	case M88K_CR_DMT2:
		if (cpu->cd.m88k.cpu_type.type == 88100)
			value &= 0xffff;
		cpu->cd.m88k.cr[cr] = value;
		break;

	case M88K_CR_DMA0:
	case M88K_CR_DMA1:
	case M88K_CR_DMA2:
		if (cpu->cd.m88k.cpu_type.type == 88100)
			value &= ~3;
		cpu->cd.m88k.cr[cr] = value;
		break;

	case M88K_CR_DMD0:
	case M88K_CR_DMD1:
	case M88K_CR_DMD2:
		cpu->cd.m88k.cr[cr] = value;
		break;

	case M88K_CR_SR0:	/*  Supervisor Storage Registers 0..3  */
	case M88K_CR_SR1:
	case M88K_CR_SR2:
	case M88K_CR_SR3:
		cpu->cd.m88k.cr[cr] = value;
		break;

	default:
		/*  PID is read-only. (MC88100 manual, page 2-11, and MC88110
		    manual, page 2-8.) The MC88100 doesn't have cr21 to cr63.
		    XXX guess: writing any of these does nothing, like writing
		    fcr1 to fcr61 (page 3-59).  */
		break;
	}
}


/*
 *  m88k_fstcr():
 *
 *  Write to a floating-point control register.
 */
void m88k_fstcr(struct cpu *cpu, uint32_t value, int fcr)
{
	switch (fcr) {
	case 62:	/*  FPSR: the accrued exception flags  */
		value &= 0x1f;
		break;
	case 63:	/*  FPCR: rounding mode and exception enables  */
		value &= 0xc01f;
		break;
	default:
		/*  On the MC88100, fcr1 to fcr8 are read-only, and fcr9 to
		    fcr61, which are read as zero, are not implemented: writing
		    any of them does nothing. (User's Manual, 2nd ed., pages
		    3-59 and 3-61.)  */
		if (fcr != M88K_FPCR_FPECR)
			return;
	}

	cpu->cd.m88k.fcr[fcr] = value;
}


/*
 *  m88k_memory_transaction_debug_dump():
 *
 *  Debug dump of the memory transaction registers of a cpu.
 */
static void m88k_memory_transaction_debug_dump(struct cpu *cpu, int n)
{
	uint32_t dmt = cpu->cd.m88k.dmt[n];

	debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "[ DMT%i: ", n);
	if (dmt & DMT_VALID) {
		if (dmt & DMT_BO)
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "Little-Endian, ");
		else
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "Big-Endian, ");
		if (dmt & DMT_DAS)
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "Supervisor, ");
		else
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "User, ");
		if (dmt & DMT_DOUB1)
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "DOUB1, ");
		if (dmt & DMT_LOCKBAR)
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "LOCKBAR, ");
		if (dmt & DMT_WRITE)
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "store, ");
		else {
			debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "load.%c(r%i), ",
			    dmt & DMT_SIGNED? 's' : 'u',
			    DMT_DREGBITS(dmt));
		}
		debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "bytebits=0x%x ]\n", DMT_ENBITS(dmt));

		debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "[ DMD%i: 0x%08" PRIx32"; ", n, cpu->cd.m88k.dmd[n]);
		debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "DMA%i: 0x%08" PRIx32" ]\n", n, cpu->cd.m88k.dma[n]);
	} else
		debugmsg(SUBSYS_CPU, "cpu_m88k", VERBOSITY_DEBUG, "not valid ]\n");
}


/*  Exception names, for watches on the control socket:  */
static const char *m88k_exception_name(int vector)
{
	static const char *names[] = { "reset", "interrupt",
	    "instruction_access", "data_access", "misaligned_access",
	    "unimplemented_opcode", "privilege_violation", "bounds_check",
	    "illegal_integer_divide", "integer_overflow", "error" };

	if (vector >= 0 && vector < (int) (sizeof(names) / sizeof(names[0])))
		return names[vector];
	if (vector == M88K_EXCEPTION_SFU1_PRECISE)
		return "sfu1_precise";
	if (vector == M88K_EXCEPTION_SFU1_IMPRECISE)
		return "sfu1_imprecise";
	return "trap";
}


/*
 *  Return true if MC88100 instruction word `iw` reads general register `reg`
 *  (causing a scoreboard stall when `reg` is pending from a preceding load).
 */
static bool m88100_instr_reads_reg(uint32_t iw, int reg)
{
	uint32_t op26 = iw >> 26;
	int s1 = (iw >> 16) & 31;
	int s2 = iw & 31;
	int d = (iw >> 21) & 31;

	if (reg <= 0 || reg >= 32)
		return false;

	if (op26 < 0x20) {
		/*  Immediate ALU, loads, stores, xmem.  */
		if (s1 == reg)
			return true;
		/*  st.d/st/st.h/st.b (0x08..0x0b) and xmem (0x00..0x01) read d:  */
		if (op26 == 0x00 || op26 == 0x01 ||
		    (op26 >= 0x08 && op26 <= 0x0b)) {
			if (d == reg)
				return true;
			if (op26 == 0x08 && ((d + 1) & 31) == reg)
				return true;
		}
		return false;
	}
	if (op26 == 0x20) {
		/*  stcr / xcr read s1 (bit 15 set).  */
		return ((iw & 0x8000) != 0) && s1 == reg;
	}
	if (op26 == 0x21) {
		/*  SFU1 floating-point instructions.  */
		return s1 == reg || s2 == reg;
	}
	if (op26 >= 0x34 && op26 <= 0x3c) {
		/*  bb0/bb1/bcnd/bit-field imm/tb0/tb1/tcnd read s1.  */
		return s1 == reg;
	}
	if (op26 == 0x3d) {
		/*  Triadic register ops, indexed load/store/xmem, jmp/jsr/rte.  */
		uint32_t op10 = (iw >> 10) & 0x3f;
		if (op10 == 0x3f)	/*  rte  */
			return false;
		if (op10 == 0x30 || op10 == 0x31 || op10 == 0x32 ||
		    op10 == 0x33 || op10 == 0x3a || op10 == 0x3b)
			return s2 == reg;	/*  jmp/jsr/ff1/ff0  */
		if (s1 == reg || s2 == reg)
			return true;
		if ((op10 & 0x3c) == 0x08 || (op10 & 0x3c) == 0x00) {
			/*  Indexed store / xmem reads d (and d+1 for st.d):  */
			if ((op10 & 0x3c) == 0x08 || (op10 & 0x3e) == 0x00) {
				if (d == reg)
					return true;
				if ((op10 & 0x3f) == 0x08 && ((d + 1) & 31) == reg)
					return true;
			}
		}
		return false;
	}
	return false;
}

static bool m88100_data_fault_stalls_nip(struct cpu *cpu, uint32_t nip)
{
	uint32_t dmt0 = cpu->cd.m88k.dmt[0];
	unsigned char buf[4];
	uint32_t iw;
	int dreg;

	if (!(dmt0 & DMT_VALID) || (dmt0 & DMT_WRITE))
		return false;

	dreg = DMT_DREGBITS(dmt0);
	if (dreg == 0)
		return false;

	if (!cpu->memory_rw(cpu, cpu->mem, nip, buf, 4, MEM_READ,
	    CACHE_INSTRUCTION | NO_EXCEPTIONS))
		return false;

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		iw = buf[0] | ((uint32_t)buf[1] << 8) |
		    ((uint32_t)buf[2] << 16) | ((uint32_t)buf[3] << 24);
	else
		iw = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
		    ((uint32_t)buf[2] << 8) | buf[3];

	if (m88100_instr_reads_reg(iw, dreg))
		return true;
	if ((dmt0 & DMT_DOUB1) && m88100_instr_reads_reg(iw, (dreg + 1) & 31))
		return true;
	return false;
}


/*
 *  MC88100: save the instruction pointers in SXIP, SNIP, and SFIP, when an
 *  exception is taken.
 */
static void m88100_save_pointers(struct cpu *cpu, int vector, int is_trap)
{
	cpu->cd.m88k.cr[M88K_CR_SSBR] = 0;

	/*
	 *  SNIP and SFIP are the next two instructions, which rte
	 *  returns to. For a precise exception, SXIP is the instruction
	 *  which caused it, so if that is in a delay slot, they are the
	 *  branch target and the instruction after it. (MC88100 User's
	 *  Manual, 2nd ed., 6.4.3.1.2 to 6.4.3.1.4.) A handler which
	 *  wants to run the instruction again backs up from SXIP.
	 *
	 *  The same goes for instruction access exceptions, where SXIP
	 *  is the instruction which couldn't be fetched. (6.7.1.)
	 */
	uint32_t xip = cpu->pc, nip = cpu->pc + 4, fip;
	uint32_t xip_v = M88K_XIP_V;

	if (cpu->delay_slot)
		nip = cpu->cd.m88k.delay_target;
	fip = nip + 4;

	if (vector == M88K_EXCEPTION_INTERRUPT && !is_trap) {
		/*  The instruction at cpu->pc has not been executed
		    yet, so it is the next one:  */
		fip = nip;
		nip = xip;

		/*  SXIP is the last instruction which was executed, on
		    the MC88100. (6.4.3.1.4.) That is also the previous
		    one if it is a branch with a delay slot.
		    XXX guess: if cpu->pc is the target of a branch, the
		    address of the last instruction isn't known here, and
		    this is the one before the target.  */
		xip -= 4;
	} else if (vector == M88K_EXCEPTION_DATA_ACCESS && !is_trap &&
	    (cpu->cd.m88k.dmt[0] & DMT_VALID)) {
		/*
		 *  Data access exceptions are imprecise (6.7.3, 6.8.2):
		 *  the faulting memory instruction has already left the
		 *  execute stage for the data unit. If the following
		 *  instruction does not stall on the load's destination
		 *  register, it enters XIP (SXIP = nip | V); if it stalls
		 *  on the scoreboard, XIP holds the prior instruction's
		 *  address with V = 0 (SXIP = pc). Both OMRON LUNA-88K
		 *  (v1.x: SFIP = SXIP) and LUNA-88K2 (v1.37: SFIP =
		 *  (SXIP + 4) | V) ROM exception stubs rely on this.
		 */
		if (m88100_data_fault_stalls_nip(cpu, nip))
			xip_v = 0;
		else
			xip = nip;
	}

	cpu->cd.m88k.cr[M88K_CR_SXIP] = xip | xip_v;
	cpu->cd.m88k.cr[M88K_CR_SNIP] = nip | M88K_NIP_V;
	cpu->cd.m88k.cr[M88K_CR_SFIP] = fip | M88K_FIP_V;

	if (vector == M88K_EXCEPTION_INSTRUCTION_ACCESS && !is_trap)
		cpu->cd.m88k.cr[M88K_CR_SXIP] |= M88K_XIP_E;

	/*
	 *  The instruction which rte returned to caused this exception, and the
	 *  E bit was set for the one after it. That is now the next one, so the
	 *  bit moves to SNIP. (6.4.3.1.3.) But a trap instruction clears the V
	 *  bit, and then the E bit is ignored. (6.7.2.)
	 *
	 *  If the V bit was clear for that instruction, it still is. (6.4.3.1.3.)
	 */
	if (cpu->cd.m88k.sfip_state == M88K_SFIP_INVALID) {
		if (vector == M88K_EXCEPTION_INTERRUPT && !is_trap)
			cpu->cd.m88k.cr[M88K_CR_SFIP] &= ~M88K_FIP_V;
		else
			cpu->cd.m88k.cr[M88K_CR_SNIP] &= ~M88K_NIP_V;
	}
	if (cpu->cd.m88k.sfip_state == M88K_SFIP_E) {
		if (vector == M88K_EXCEPTION_INTERRUPT && !is_trap)
			cpu->cd.m88k.cr[M88K_CR_SFIP] |= M88K_FIP_E;
		else if (!is_trap &&
		    vector != M88K_EXCEPTION_BOUNDS_CHECK_VIOLATION)
			cpu->cd.m88k.cr[M88K_CR_SNIP] |= M88K_NIP_E;
	}
}


/*
 *  MC88110: save the instruction pointers in EXIP and ENIP, when an exception is
 *  taken.
 *
 *  EXIP is the address of the instruction, for all exceptions: also for traps, for
 *  one which couldn't be fetched, and for an interrupt, where it is the first one
 *  which has not been executed. If it is in the delay slot of a branch, bit 0 (D) is
 *  set, and ENIP is the address of the next instruction. Otherwise, ENIP isn't
 *  written. (User's Manual, 7.3.1.2, 7.3.2, 7.5.2, and 7.5.3.)
 *
 *  XXX guess: a branch which isn't taken also has a delay slot, with .n.
 */
static void m88110_save_pointers(struct cpu *cpu)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	cr[M88K_CR_EXIP] = cpu->pc;
	if (cpu->delay_slot) {
		cr[M88K_CR_EXIP] |= M88K_EXIP_D;
		cr[M88K_CR_ENIP] = cpu->cd.m88k.delay_target;
	}
}


/*
 *  m88k_exception():
 *
 *  Cause an exception.
 */
void m88k_exception(struct cpu *cpu, int vector, int is_trap)
{
	bool is_88110 = cpu->cd.m88k.cpu_type.type == 88110;
	bool update_shadow_regs = true;
	uint32_t from_pc = cpu->pc;

	// TODO: Use a const char * instead or something like that, inside the switch...

	switch (vector) {
	case M88K_EXCEPTION_RESET:
	case M88K_EXCEPTION_INTERRUPT:
	case M88K_EXCEPTION_INSTRUCTION_ACCESS:
	case M88K_EXCEPTION_DATA_ACCESS:
	case M88K_EXCEPTION_MISALIGNED_ACCESS:
	case M88K_EXCEPTION_UNIMPLEMENTED_OPCODE:
	case M88K_EXCEPTION_PRIVILEGE_VIOLATION:
	case M88K_EXCEPTION_BOUNDS_CHECK_VIOLATION:
	case M88K_EXCEPTION_ILLEGAL_INTEGER_DIVIDE:
	case M88K_EXCEPTION_INTEGER_OVERFLOW:
	case M88K_EXCEPTION_ERROR:
	case M88K_EXCEPTION_SFU1_PRECISE:
	case M88K_EXCEPTION_SFU1_IMPRECISE:
		debugmsg_cpu(cpu, SUBSYS_EXCEPTION, "exception",
		    VERBOSITY_DEBUG, "vector %i, pc=0x%08x", vector,
		    (int) cpu->pc);
		break;
	default:
		debugmsg_cpu(cpu, SUBSYS_EXCEPTION, "exception",
		    VERBOSITY_DEBUG, "vector 0x%03x, pc=0x%08x", vector,
		    (int) cpu->pc);
	}

	/*  Stuff common for all exceptions:  */
	if (cpu->cd.m88k.cr[M88K_CR_PSR] & M88K_PSR_SFRZ) {
		/*
		 *  Non-trap exceptions when the shadow freeze bit is already
		 *  set result in an Error exception. On the MC88110, so do
		 *  traps. (User's Manual, 7.3 and 7.5.6.)
		 */
		if (!is_trap || is_88110) {
			vector = M88K_EXCEPTION_ERROR;
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ SFRZ already set in PSR => ERROR ]\n");
		}

		update_shadow_regs = false;
	} else {
		/*  Freeze shadow registers, and save the PSR:  */
		cpu->cd.m88k.cr[M88K_CR_EPSR] = cpu->cd.m88k.cr[M88K_CR_PSR];
	}

	m88k_stcr(cpu, cpu->cd.m88k.cr[M88K_CR_PSR]
	    | M88K_PSR_SFRZ	/*  Freeze shadow registers,          */
	    | M88K_PSR_IND	/*  disable interrupts,               */
	    | M88K_PSR_SFD1	/*  disable the floating point unit,  */
	    | (is_88110 ? M88K_PSR_SFD2 : 0)	/*  and the graphics unit
				    (MC88110 User's Manual, page 2-10),  */
	    | M88K_PSR_MODE,	/*  and switch to supervisor mode.    */
	    M88K_CR_PSR, 0);

	if (update_shadow_regs) {
		if (is_88110)
			m88110_save_pointers(cpu);
		else
			m88100_save_pointers(cpu, vector, is_trap);
	}
	cpu->cd.m88k.sfip_state = M88K_SFIP_NORMAL;

	cpu->pc = cpu->cd.m88k.cr[M88K_CR_VBR] + 8 * vector;

	if (cpu->delay_slot)
		cpu->delay_slot = EXCEPTION_IN_DELAY_SLOT;
	else
		cpu->delay_slot = NOT_DELAYED;

	/*  Default to no memory transactions. (The MC88110 doesn't have these
	    registers: cr16 is a storage register.)  */
	if (!is_88110) {
		cpu->cd.m88k.cr[M88K_CR_DMT0] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMD0] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMA0] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMT1] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMD1] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMA1] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMT2] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMD2] = 0;
		cpu->cd.m88k.cr[M88K_CR_DMA2] = 0;
	}

	/*  Vector-specific handling:  */
	if (vector < M88K_EXCEPTION_USER_TRAPS_START) {
		switch (vector) {

		case M88K_EXCEPTION_RESET:
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ m88k_exception: reset ]\n");
			/*  A supervisor trap instruction (tb0/tb1/tcnd) with
			    vector 0 enters the vector 0 handler at VBR + 0
			    (used by OMRON LUNA-88K ROMs to enter the monitor);
			    it does not halt the machine.  */
			if (!is_trap) {
				for (int j = 0; j < cpu->machine->ncpus; ++j)
					cpu->machine->cpus[j]->running = false;
			}
			break;

		case M88K_EXCEPTION_DATA_ACCESS:
			/*  (For DSR, DLAR, and DPAR, see m88k_bus_error().)  */
			if (is_88110)
				break;

			/*  Update the memory transaction registers.  On real
			    MC88100 silicon, a memory op passes through data
			    unit stages 2 -> 1 -> 0, so DMA1/DMA2 still hold
			    the faulting address when no newer memory op entered
			    those stages (DMT1/DMT2 remain invalid).  Tektronix
			    XD88 PROM's DACC handler reads DMA2 after ld+tb1.  */
			cpu->cd.m88k.cr[M88K_CR_DMT0] = cpu->cd.m88k.dmt[0];
			cpu->cd.m88k.cr[M88K_CR_DMD0] = cpu->cd.m88k.dmd[0];
			cpu->cd.m88k.cr[M88K_CR_DMA0] = cpu->cd.m88k.dma[0];
			cpu->cd.m88k.cr[M88K_CR_DMT1] = cpu->cd.m88k.dmt[1];
			cpu->cd.m88k.cr[M88K_CR_DMD1] = cpu->cd.m88k.dmd[1];
			cpu->cd.m88k.cr[M88K_CR_DMA1] = cpu->cd.m88k.dmt[1] ?
			    cpu->cd.m88k.dma[1] : cpu->cd.m88k.dma[0];
			cpu->cd.m88k.cr[M88K_CR_DMT2] = 0;
			cpu->cd.m88k.cr[M88K_CR_DMD2] = 0;
			cpu->cd.m88k.cr[M88K_CR_DMA2] = cpu->cd.m88k.dma[0];
			m88k_memory_transaction_debug_dump(cpu, 0);
			m88k_memory_transaction_debug_dump(cpu, 1);
			break;

#if 0
		case M88K_EXCEPTION_ILLEGAL_INTEGER_DIVIDE:
			/*  TODO: Is it correct to continue on the instruction
			    _after_ the division by zero? Or should the PC
			    be backed up one step?  */
			break;
#endif

#if 0
		// TODO: Read up more about SFU1 exceptions and how the
		// control registers look when they happen.
		case M88K_EXCEPTION_SFU1_PRECISE:
			cpu->cd.m88k.cr[M88K_CR_SNIP] = 0; //?
			cpu->cd.m88k.cr[M88K_CR_SFIP] = 0;
			//cpu->cd.m88k.cr[M88K_CR_SNIP] -= 4;
			//cpu->cd.m88k.cr[M88K_CR_SFIP] -= 4;
			break;
#endif

		default:
			/*  The faulting instruction is not completed; rte
			    continues at SNIP (the handler emulates or skips
			    it).  */
			break;
		}
	}

	cpu->cd.m88k.dmt[0] = 0;
	cpu->cd.m88k.dmt[1] = 0;

	m88k_pc_to_pointers(cpu);

	/*  A watch on the control socket may stop here, at the handler's
	    first instruction:  */
	if (control_watch_exceptions && control_exception(cpu,
	    m88k_exception_name(vector), vector, from_pc,
	    vector == M88K_EXCEPTION_DATA_ACCESS ?
	    cpu->cd.m88k.dma[0] : 0))
		cpu->cd.m88k.next_ic = &nothing_call;
}


/*
 *  m88k_cpu_reset_registers():
 *
 *  Set the control registers to their state after a hardware reset: the CPU is in
 *  supervisor mode with interrupts, the FPU, and exceptions disabled.
 */
void m88k_cpu_reset_registers(struct cpu *cpu)
{
	m88k_reset_control_registers(cpu);

	/*  (MC88100 User's Manual, 2nd ed., table 6-8 on page 6-47, and MC88110
	    User's Manual, pages 2-9 to 2-11.)  */
	cpu->cd.m88k.cr[M88K_CR_PSR] |= M88K_PSR_SFD1 | M88K_PSR_MXM |
	    M88K_PSR_SFRZ;
	if (cpu->cd.m88k.cpu_type.type == 88110)
		cpu->cd.m88k.cr[M88K_CR_PSR] |= M88K_PSR_SER | M88K_PSR_SRM |
		    M88K_PSR_SFD2;

	cpu->cd.m88k.cr[M88K_CR_VBR] = 0;
	cpu->cd.m88k.cr[M88K_CR_SSBR] = 0;

	/*  No memory transaction is valid. (Same table. The MC88110 doesn't have
	    these registers.)  */
	if (cpu->cd.m88k.cpu_type.type == 88100) {
		cpu->cd.m88k.cr[M88K_CR_DMT0] &= ~DMT_VALID;
		cpu->cd.m88k.cr[M88K_CR_DMT1] &= ~DMT_VALID;
		cpu->cd.m88k.cr[M88K_CR_DMT2] &= ~DMT_VALID;
	}

	/*  FPECR, FPSR, and FPCR. (Same table, and MC88110 User's Manual, pages
	    4-12 to 4-17.)  */
	cpu->cd.m88k.fcr[M88K_FPCR_FPECR] = 0;
	cpu->cd.m88k.fcr[62] = 0;
	cpu->cd.m88k.fcr[63] = 0;

	cpu->cd.m88k.sfip_state = M88K_SFIP_NORMAL;
	cpu->delay_slot = NOT_DELAYED;
}


/*
 *  m88k_cpu_reset():
 *
 *  A hardware reset: the CPU starts at address 0 in supervisor mode with
 *  interrupts disabled, and the CMMUs are back to their reset state
 *  (translation off; the hardwired BATC entries remain).
 */
void m88k_cpu_reset(struct cpu *cpu)
{
	int i, j;

	m88k_cpu_reset_registers(cpu);

	for (i = 0; i < MAX_M8820X_CMMUS; i++) {
		struct m8820x_cmmu *cmmu = cpu->cd.m88k.cmmu[i];
		if (cmmu == NULL)
			continue;
		cmmu->reg[CMMU_SCTR] = 0;
		cmmu->reg[CMMU_PFSR] = 0;
		cmmu->reg[CMMU_SAPR] = 0;
		cmmu->reg[CMMU_UAPR] = 0;
		for (j = 0; j < 8; j++)
			cmmu->batc[j] = 0;
		for (j = 0; j < N_M88200_PATC_ENTRIES; j++)
			cmmu->patc_v_and_control[j] = 0;
	}

	/*  Forget every virtual page mapping, also untracked ones:  */
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	memset(cpu->cd.m88k.host_load, 0, sizeof(cpu->cd.m88k.host_load));
	memset(cpu->cd.m88k.host_store, 0, sizeof(cpu->cd.m88k.host_store));
	memset(cpu->cd.m88k.phys_addr, 0, sizeof(cpu->cd.m88k.phys_addr));
	memset(cpu->cd.m88k.phys_page, 0, sizeof(cpu->cd.m88k.phys_page));
	memset(cpu->cd.m88k.vaddr_to_tlbindex, 0,
	    sizeof(cpu->cd.m88k.vaddr_to_tlbindex));
	for (i = 0; i < M88K_MAX_VPH_TLB_ENTRIES; i++)
		cpu->cd.m88k.vph_tlb_entry[i].valid = 0;

	cpu->pc = 0;
	m88k_pc_to_pointers(cpu);
}


/*
 *  m88k_bus_error():
 *
 *  A local bus cycle ended with TEA (nothing answered, or a device refused
 *  it). The CMMU of the access reports a bus error, with the physical
 *  address, and the CPU takes an instruction or data access exception.
 */
void m88k_bus_error(struct cpu *cpu, int instr, uint32_t paddr)
{
	struct m8820x_cmmu *cmmu = cpu->cd.m88k.cmmu[instr? 0 : 1];
	struct m8820x_cmmu *other = cpu->cd.m88k.cmmu[instr? 1 : 0];

	if (cmmu != NULL) {
		cmmu->reg[CMMU_PFSR] = CMMU_PFSR_BERROR << 16;
		cmmu->reg[CMMU_PFAR] = paddr;
	}
	if (other != NULL)
		other->reg[CMMU_PFSR] = CMMU_PFSR_SUCCESS << 16;

	/*
	 *  The MC88110 has no CMMUs, but registers for this: ISR, ILAR, and IPAR, or
	 *  DSR, DLAR, and DPAR. They aren't updated while exceptions are frozen.
	 *  (User's Manual, 8.7.3, 8.9.1.10 to 8.9.1.12, and 8.9.2.10 to 8.9.2.12.)
	 *  Addresses are not translated, so the logical address is the physical one.
	 *
	 *  XXX guess: the other bits of ISR or DSR are cleared.
	 */
	if (cpu->cd.m88k.cpu_type.type == 88110 &&
	    !(cpu->cd.m88k.cr[M88K_CR_PSR] & M88K_PSR_SFRZ)) {
		uint32_t *cr = cpu->cd.m88k.cr, dmt = cpu->cd.m88k.dmt[0];

		if (instr) {
			cr[M88K_CR_ISR] = M88110_SR_BE |
			    (cr[M88K_CR_PSR] & M88K_PSR_MODE ? M88110_SR_SU : 0);
			cr[M88K_CR_ILAR] = cr[M88K_CR_IPAR] = paddr;
		} else {
			cr[M88K_CR_DSR] = M88110_SR_BE |
			    (dmt & DMT_DAS ? M88110_SR_SU : 0) |
			    (dmt & DMT_WRITE ? 0 : M88110_SR_RW);
			cr[M88K_CR_DLAR] = cr[M88K_CR_DPAR] = paddr;
		}
	}

	m88k_exception(cpu, instr ? M88K_EXCEPTION_INSTRUCTION_ACCESS
	    : M88K_EXCEPTION_DATA_ACCESS, 0);
}


/*
 *  m88k_cpu_disassemble_instr():
 *
 *  Convert an instruction word into human readable format, for instruction
 *  tracing.
 *              
 *  If running is 1, cpu->pc should be the address of the instruction.
 *
 *  If running is 0, things that depend on the runtime environment (eg.
 *  register contents) will not be shown, and dumpaddr will be used instead of
 *  cpu->pc for relative addresses.
 */                     
int m88k_cpu_disassemble_instr(struct cpu *cpu, unsigned char *ib,
        int running, uint64_t dumpaddr)
{
	int supervisor = cpu->cd.m88k.cr[M88K_CR_PSR] & M88K_PSR_MODE;
	uint32_t iw;
	const char *symbol, *mnem = NULL;
	uint64_t offset;
	uint32_t op26, op10, op11, op8, d, s1, s2, w5, cr6, imm16;
	int32_t d16, d26;

	if (running)
		dumpaddr = cpu->pc;

	symbol = get_symbol_name(&cpu->machine->symbol_context,
	    dumpaddr, &offset);
	if (symbol != NULL && offset == 0 && supervisor)
		printf("<%s>\n", symbol);

	if (cpu->machine->ncpus > 1 && running)
		printf("cpu%i:\t", cpu->cpu_id);

	printf("%c%08" PRIx32": ",
	    cpu->cd.m88k.cr[M88K_CR_PSR] & M88K_PSR_MODE? 's' : 'u',
	    (uint32_t) dumpaddr);

	if (M88K_LITTLE_ENDIAN_INSTRS(cpu))
		iw = ib[0] + (ib[1]<<8) + (ib[2]<<16) + ((uint32_t)ib[3]<<24);
	else
		iw = ib[3] + (ib[2]<<8) + (ib[1]<<16) + ((uint32_t)ib[0]<<24);

	printf("%08" PRIx32, (uint32_t) iw);

	if (running && cpu->delay_slot)
		printf(" (d)");
	else
		printf("    ");

	cpu_print_pc_indicator_in_disassembly(cpu, running, dumpaddr);

	op26   = (iw >> 26) & 0x3f;
	op11   = (iw >> 11) & 0x1f;
	op10   = (iw >> 10) & 0x3f;
	d      = (iw >> 21) & 0x1f;
	s1     = (iw >> 16) & 0x1f;
	s2     =  iw        & 0x1f;
	imm16  = iw & 0xffff;
	w5     = (iw >>  5) & 0x1f;
	cr6    = (iw >>  5) & 0x3f;
	d16    = ((int16_t) (iw & 0xffff)) * 4;
	d26    = ((int32_t)((iw & 0x03ffffff) << 6)) >> 4;

	switch (op26) {

	case 0x00:	/*  xmem.bu  */
	case 0x01:	/*  xmem     */
	case 0x02:	/*  ld.hu    */
	case 0x03:	/*  ld.bu    */
	case 0x04:	/*  ld.d     */
	case 0x05:	/*  ld       */
	case 0x06:	/*  ld.h     */
	case 0x07:	/*  ld.b     */
	case 0x08:	/*  st.d     */
	case 0x09:	/*  st       */
	case 0x0a:	/*  st.h     */
	case 0x0b:	/*  st.b     */
		if (iw == 0x00000000) {
			printf("-\n");
			break;
		}
		switch (op26) {
		case 0x00:  printf("xmem.bu"); break;
		case 0x01:  printf("xmem"); break;
		case 0x02:  printf("ld.hu"); break;
		case 0x03:  printf("ld.bu"); break;
		default:    printf("%s%s", op26 >= 0x08? "st" : "ld",
				memop[op26 & 3]);
		}
		printf("\tr%i,r%i,0x%x", d, s1, imm16);
		if (running) {
			uint32_t tmpaddr = cpu->cd.m88k.r[s1] + imm16;
			symbol = get_symbol_name(&cpu->machine->symbol_context,
			    tmpaddr, &offset);
			if (symbol != NULL && supervisor)
				printf("\t; [<%s>]", symbol);
			else
				printf("\t; [0x%08" PRIx32"]", tmpaddr);
			if (op26 >= 0x08) {
				/*  Store:  */
				printf(" = ");
				switch (op26 & 3) {
				case 0:	printf("0x%016" PRIx64, (uint64_t)
					    ((((uint64_t) cpu->cd.m88k.r[d])
					    << 32) + ((uint64_t)
					    cpu->cd.m88k.r[d+1])) );
					break;
				case 1:	printf("0x%08" PRIx32,
					    (uint32_t) cpu->cd.m88k.r[d]);
					break;
				case 2:	printf("0x%04" PRIx16,
					    (uint16_t) cpu->cd.m88k.r[d]);
					break;
				case 3:	printf("0x%02" PRIx8,
					    (uint8_t) cpu->cd.m88k.r[d]);
					break;
				}
			} else {
				/*  Load:  */
				/*  TODO  */
			}
		} else {
			/*
			 *  Not running, but the following instruction
			 *  sequence is quite common:
			 *
			 *  or.u      rX,r0,A
			 *  st_or_ld  rY,rX,B
			 */

			/*  Try loading the instruction before the
			    current one.  */
			uint32_t iw2 = 0;
			cpu->memory_rw(cpu, cpu->mem,
			    dumpaddr - sizeof(uint32_t), (unsigned char *)&iw2,
			    sizeof(iw2), MEM_READ, CACHE_INSTRUCTION
			    | NO_EXCEPTIONS);
			if (M88K_LITTLE_ENDIAN_INSTRS(cpu))
				 iw2 = LE32_TO_HOST(iw2);
			else
				 iw2 = BE32_TO_HOST(iw2);
			if ((iw2 >> 26) == 0x17 &&	/*  or.u  */
			    ((iw2 >> 21) & 0x1f) == s1) {
				uint32_t tmpaddr = (iw2 << 16) + imm16;
				symbol = get_symbol_name(
				    &cpu->machine->symbol_context,
				    tmpaddr, &offset);
				if (symbol != NULL && supervisor)
					printf("\t; [<%s>]", symbol);
				else
					printf("\t; [0x%08" PRIx32"]", tmpaddr);
			}
		}
		printf("\n");
		break;

	case 0x10:	/*  and     */
	case 0x11:	/*  and.u   */
	case 0x12:	/*  mask    */
	case 0x13:	/*  mask.u  */
	case 0x14:	/*  xor     */
	case 0x15:	/*  xor.u   */
	case 0x16:	/*  or      */
	case 0x17:	/*  or.u    */
		if (d == M88K_ZERO_REG)
			printf("nop");

		switch (op26) {
		case 0x10:
		case 0x11:	mnem = "and"; break;
		case 0x12:
		case 0x13:	mnem = "mask"; break;
		case 0x14:
		case 0x15:	mnem = "xor"; break;
		case 0x16:
		case 0x17:	mnem = "or"; break;
		}

		if (d != M88K_ZERO_REG || op26 != 0x16 || s1 != M88K_ZERO_REG) {
			if (d == M88K_ZERO_REG)
				printf("\t\t; weird nop encoding: ");
			printf("%s%s\t", mnem, op26 & 1? ".u" : "");
			printf("r%i,r%i,0x%x", d, s1, imm16);
		}

		if (op26 == 0x16 && d != M88K_ZERO_REG) {
			/*
			 *  The following instruction sequence is common:
			 *
			 *  or.u   rX,r0,A
			 *  or     rY,rX,B	; rY = AAAABBBB
			 */

			/*  Try loading the instruction before the
			    current one.  */
			uint32_t iw2 = 0;
			cpu->memory_rw(cpu, cpu->mem,
			    dumpaddr - sizeof(uint32_t), (unsigned char *)&iw2,
			    sizeof(iw2), MEM_READ, CACHE_INSTRUCTION
			    | NO_EXCEPTIONS);
			if (M88K_LITTLE_ENDIAN_INSTRS(cpu))
				 iw2 = LE32_TO_HOST(iw2);
			else
				 iw2 = BE32_TO_HOST(iw2);
			if ((iw2 >> 26) == 0x17 &&	/*  or.u  */
			    ((iw2 >> 21) & 0x1f) == s1) {
				uint32_t tmpaddr = (iw2 << 16) + imm16;
				symbol = get_symbol_name(
				    &cpu->machine->symbol_context,
				    tmpaddr, &offset);
				printf("\t; ");
				if (symbol != NULL && supervisor)
					printf("<%s>", symbol);
				else
					printf("0x%08" PRIx32, tmpaddr);
			}
		}

		printf("\n");
		break;

	case 0x18:	/*  addu    */
	case 0x19:	/*  subu    */
	case 0x1a:	/*  divu    */
	case 0x1b:	/*  mulu    */
	case 0x1c:	/*  add    */
	case 0x1d:	/*  sub    */
	case 0x1e:	/*  div    */
	case 0x1f:	/*  cmp    */
		switch (op26) {
		case 0x18:	mnem = "addu"; break;
		case 0x19:	mnem = "subu"; break;
		case 0x1a:	mnem = "divu"; break;
		case 0x1b:	mnem = "mulu"; break;
		case 0x1c:	mnem = "add"; break;
		case 0x1d:	mnem = "sub"; break;
		case 0x1e:	mnem = "div"; break;
		case 0x1f:	mnem = "cmp"; break;
		}
		printf("%s\tr%i,r%i,%i\n", mnem, d, s1, imm16);
		break;

	case 0x20:
		if ((iw & 0x001ff81f) == 0x00004000) {
			printf("ldcr\tr%i,%s", d, m88k_cr_name(cpu, cr6));
			if (running)
				printf("\t\t; %s = 0x%08x", m88k_cr_name(cpu, cr6), cpu->cd.m88k.cr[cr6]);
			printf("\n");
		} else if ((iw & 0x001ff81f) == 0x00004800) {
			printf("fldcr\tr%i,%s\n", d, m88k_fcr_name(cpu, cr6));
		} else if ((iw & 0x03e0f800) == 0x00008000) {
			printf("stcr\tr%i,%s", s1, m88k_cr_name(cpu, cr6));
			if (s1 != s2)
				printf("\t\t; NOTE: weird encoding: "
				    "low 5 bits = 0x%02x", s2);
			if (running)
				printf("\t\t; r%i = 0x%08x", s1, cpu->cd.m88k.r[s1]);
			printf("\n");
		} else if ((iw & 0x03e0f800) == 0x00008800) {
			printf("fstcr\tr%i,%s", s1,
			    m88k_fcr_name(cpu, cr6));
			if (s1 != s2)
				printf("\t\t; NOTE: weird encoding: "
				    "low 5 bits = 0x%02x", s2);
			printf("\n");
		} else if ((iw & 0x0000f800) == 0x0000c000) {
			printf("xcr\tr%i,r%i,%s", d, s1,
			    m88k_cr_name(cpu, cr6));
			if (s1 != s2)
				printf("\t\t; NOTE: weird encoding: "
				    "low 5 bits = 0x%02x", s2);
			printf("\n");
		} else if ((iw & 0x0000f800) == 0x0000c800) {
			printf("fxcr\tr%i,r%i,%s", d, s1,
			    m88k_fcr_name(cpu, cr6));
			if (s1 != s2)
				printf("\t\t; NOTE: weird encoding: "
				    "low 5 bits = 0x%02x", s2);
			printf("\n");
		} else {
			printf("UNIMPLEMENTED 0x20\n");
		}
		break;

	case 0x21:
		switch (op11) {
		case 0x00:	/*  fmul  */
		case 0x05:	/*  fadd  */
		case 0x06:	/*  fsub  */
		case 0x07:	/*  fcmp  */
		case 0x0e:	/*  fdiv  */
			switch (op11) {
			case 0x00: mnem = "fmul"; break;
			case 0x05: mnem = "fadd"; break;
			case 0x06: mnem = "fsub"; break;
			case 0x07: mnem = "fcmp"; break;
			case 0x0e: mnem = "fdiv"; break;
			}
			printf("%s.%c%c%c r%i,r%i,r%i\n",
			    mnem,
			    ((iw >> 5) & 1)? 'd' : 's',
			    ((iw >> 9) & 1)? 'd' : 's',
			    ((iw >> 7) & 1)? 'd' : 's',
			    d, s1, s2);
			break;
		case 0x04:	/*  flt  */
			switch (op11) {
			case 0x04: mnem = "flt"; break;
			}
			printf("%s.%cs\tr%i,r%i\n",
			    mnem,
			    ((iw >> 5) & 1)? 'd' : 's',
			    d, s2);
			break;
		case 0x09:	/*  int  */
		case 0x0a:	/*  nint  */
		case 0x0b:	/*  trnc  */
			switch (op11) {
			case 0x09: mnem = "int"; break;
			case 0x0a: mnem = "nint"; break;
			case 0x0b: mnem = "trnc"; break;
			}
			printf("%s.s%c r%i,r%i\n",
			    mnem,
			    ((iw >> 7) & 1)? 'd' : 's',
			    d, s2);
			break;
		default:printf("UNIMPLEMENTED 0x21, op11=0x%02x\n", op11);
		}
		break;

	case 0x30:
	case 0x31:
	case 0x32:
	case 0x33:
		printf("b%sr%s\t",
		    op26 >= 0x32? "s" : "",
		    op26 & 1? ".n" : "");
		printf("0x%08" PRIx32, (uint32_t) (dumpaddr + d26));
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    dumpaddr + d26, &offset);
		if (symbol != NULL && supervisor)
			printf("\t; <%s>", symbol);
		printf("\n");
		break;

	case 0x34:	/*  bb0    */
	case 0x35:	/*  bb0.n  */
	case 0x36:	/*  bb1    */
	case 0x37:	/*  bb1.n  */
	case 0x3a:	/*  bcnd    */
	case 0x3b:	/*  bcnd.n  */
		switch (op26) {
		case 0x34:
		case 0x35: mnem = "bb0"; break;
		case 0x36:
		case 0x37: mnem = "bb1"; break;
		case 0x3a:
		case 0x3b: mnem = "bcnd"; break;
		}
		printf("%s%s\t", mnem, op26 & 1? ".n" : "");
		if (op26 == 0x3a || op26 == 0x3b) {
			/*  Attempt to decode bcnd condition:  */
			switch (d) {
			case 0x1: printf("gt0"); break;
			case 0x2: printf("eq0"); break;
			case 0x3: printf("ge0"); break;
			case 0x5: printf("not_maxneg_nor_zero"); break;
			case 0x7: printf("not_maxneg"); break;
			case 0x8: printf("maxneg"); break;
			case 0xc: printf("lt0"); break;
			case 0xd: printf("ne0"); break;
			case 0xe: printf("le0"); break;
			default:  printf("unimplemented_%i", d);
			}
		} else {
			printf("%i", d);
		}
		printf(",r%i,0x%08" PRIx32, s1, (uint32_t) (dumpaddr + d16));
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    dumpaddr + d16, &offset);
		if (symbol != NULL && supervisor)
			printf("\t; <%s>", symbol);
		printf("\n");
		break;

	case 0x3c:
		if ((iw & 0x0000f000)==0x1000 || (iw & 0x0000f000)==0x2000) {
			int scale = 0;

			/*  Load/store:  */
			printf("%s", (iw & 0x0000f000) == 0x1000? "ld" : "st");
			switch (iw & 0x00000c00) {
			case 0x000: scale = 8; printf(".d"); break;
			case 0x400: scale = 4; break;
			case 0x800: printf(".x"); break;
			default: printf(".UNIMPLEMENTED");
			}
			if (iw & 0x100)
				printf(".usr");
			if (iw & 0x80)
				printf(".wt");
			printf("\tr%i,r%i", d, s1);
			if (iw & 0x200)
				printf("[r%i]", s2);
			else
				printf(",r%i", s2);

			if (running && scale >= 1) {
				uint32_t tmpaddr = cpu->cd.m88k.r[s1];
				if (iw & 0x200)
					tmpaddr += scale * cpu->cd.m88k.r[s2];
				else
					tmpaddr += cpu->cd.m88k.r[s2];
				symbol = get_symbol_name(&cpu->machine->
				    symbol_context, tmpaddr, &offset);
				if (symbol != NULL && supervisor)
					printf("\t; [<%s>]", symbol);
				else
					printf("\t; [0x%08" PRIx32"]", tmpaddr);
			}

			printf("\n");
		} else switch (op10) {
		case 0x20:	/*  clr  */
		case 0x22:	/*  set  */
		case 0x24:	/*  ext  */
		case 0x26:	/*  extu  */
		case 0x28:	/*  mak  */
		case 0x2a:	/*  rot  */
			switch (op10) {
			case 0x20: mnem = "clr"; break;
			case 0x22: mnem = "set"; break;
			case 0x24: mnem = "ext"; break;
			case 0x26: mnem = "extu"; break;
			case 0x28: mnem = "mak"; break;
			case 0x2a: mnem = "rot"; break;
			default:   mnem = "?"; break;
			}
			printf("%s\tr%i,r%i,", mnem, d, s1);
			/*  Don't include w5 for the rot instruction:  */
			if (op10 != 0x2a)
				printf("%i", w5);
			/*  Note: o5 = s2:  */
			printf("<%i>\n", s2);
			break;
		case 0x34:	/*  tb0  */
		case 0x36:	/*  tb1  */
			switch (op10) {
			case 0x34: mnem = "tb0"; break;
			case 0x36: mnem = "tb1"; break;
			}
			printf("%s\t%i,r%i,0x%x\n", mnem, d, s1, iw & 0x1ff);
			break;
		default:printf("UNIMPLEMENTED 0x3c, op10=0x%02x\n", op10);
		}
		break;

	case 0x3d:
		op8 = (iw >> 8) & 0xff;

		/*  The MC88100 doesn't decode bits 9 and 8 of these (see
		    cpu_m88k_instr.c):  */
		if (cpu->cd.m88k.cpu_type.type == 88100 && (op8 & 0xe8) == 0x68)
			op8 &= 0xfc;

		if ((iw & 0xf000) <= 0x3fff) {
			int scale = 0;

			/*  Load, Store, xmem, and lda:  */
			switch (iw & 0xf000) {
			case 0x2000: printf("st"); break;
			case 0x3000: printf("lda"); break;
			default:     if ((iw & 0xf800) >= 0x0800)
					  printf("ld");
				     else
					  printf("xmem");
			}
			if ((iw & 0xf000) >= 0x1000) {
				/*  ld, st, lda  */
				scale = 1 << (3 - ((iw >> 10) & 3));
				printf("%s", memop[(iw >> 10) & 3]);
			} else if ((iw & 0xf800) == 0x0000) {
				/*  xmem  */
				if (iw & 0x400)
					scale = 4;
				else
					{ printf(".bu"); scale = 1; }
			} else {
				/*  ld  */
				if ((iw & 0xf00) < 0xc00)
					{ printf(".hu"); scale = 2; }
				else
					{ printf(".bu"); scale = 1; }
			}
			if (iw & 0x100)
				printf(".usr");
			if (iw & 0x80)
				printf(".wt");
			printf("\tr%i,r%i", d, s1);
			if (iw & 0x200)
				printf("[r%i]", s2);
			else
				printf(",r%i", s2);

			if (running && scale >= 1) {
				uint32_t tmpaddr = cpu->cd.m88k.r[s1];
				if (iw & 0x200)
					tmpaddr += scale * cpu->cd.m88k.r[s2];
				else
					tmpaddr += cpu->cd.m88k.r[s2];
				symbol = get_symbol_name(&cpu->machine->
				    symbol_context, tmpaddr, &offset);
				if (symbol != NULL && supervisor)
					printf("\t; [<%s>]", symbol);
				else
					printf("\t; [0x%08" PRIx32"]", tmpaddr);
			}

			printf("\n");
		} else switch (op8) {
		case 0x40:	/*  and  */
		case 0x44:	/*  and.c  */
		case 0x50:	/*  xor  */
		case 0x54:	/*  xor.c  */
		case 0x58:	/*  or  */
		case 0x5c:	/*  or.c  */
		case 0x60:	/*  addu  */
		case 0x61:	/*  addu.co  */
		case 0x62:	/*  addu.ci  */
		case 0x63:	/*  addu.cio  */
		case 0x64:	/*  subu  */
		case 0x65:	/*  subu.co  */
		case 0x66:	/*  subu.ci  */
		case 0x67:	/*  subu.cio  */
		case 0x68:	/*  divu  */
		case 0x69:	/*  divu.d  */
		case 0x6c:	/*  mul  */
		case 0x6d:	/*  mulu.d  */
		case 0x6e:	/*  muls  */
		case 0x70:	/*  add  */
		case 0x71:	/*  add.co  */
		case 0x72:	/*  add.ci  */
		case 0x73:	/*  add.cio  */
		case 0x74:	/*  sub  */
		case 0x75:	/*  sub.co  */
		case 0x76:	/*  sub.ci  */
		case 0x77:	/*  sub.cio  */
		case 0x78:	/*  div  */
		case 0x7c:	/*  cmp  */
		case 0x80:	/*  clr  */
		case 0x88:	/*  set  */
		case 0x90:	/*  ext  */
		case 0x98:	/*  extu  */
		case 0xa0:	/*  mak  */
		case 0xa8:	/*  rot  */
			/*  Three-register opcodes:  */
			switch (op8) {
			case 0x40: mnem = "and"; break;
			case 0x44: mnem = "and.c"; break;
			case 0x50: mnem = "xor"; break;
			case 0x54: mnem = "xor.c"; break;
			case 0x58: mnem = "or"; break;
			case 0x5c: mnem = "or.c"; break;
			case 0x60: mnem = "addu"; break;
			case 0x61: mnem = "addu.co"; break;
			case 0x62: mnem = "addu.ci"; break;
			case 0x63: mnem = "addu.cio"; break;
			case 0x64: mnem = "subu"; break;
			case 0x65: mnem = "subu.co"; break;
			case 0x66: mnem = "subu.ci"; break;
			case 0x67: mnem = "subu.cio"; break;
			case 0x68: mnem = "divu"; break;
			case 0x69: mnem = "divu.d"; break;
			case 0x6c: mnem = "mul"; break;
			case 0x6d: mnem = "mulu.d"; break;
			case 0x6e: mnem = "muls"; break;
			case 0x70: mnem = "add"; break;
			case 0x71: mnem = "add.co"; break;
			case 0x72: mnem = "add.ci"; break;
			case 0x73: mnem = "add.cio"; break;
			case 0x74: mnem = "sub"; break;
			case 0x75: mnem = "sub.co"; break;
			case 0x76: mnem = "sub.ci"; break;
			case 0x77: mnem = "sub.cio"; break;
			case 0x78: mnem = "div"; break;
			case 0x7c: mnem = "cmp"; break;
			case 0x80: mnem = "clr"; break;
			case 0x88: mnem = "set"; break;
			case 0x90: mnem = "ext"; break;
			case 0x98: mnem = "extu"; break;
			case 0xa0: mnem = "mak"; break;
			case 0xa8: mnem = "rot"; break;
			}

			if (op8 == 0x58 && d == M88K_ZERO_REG)
				printf("nop");

			if (op8 != 0x58 || d != M88K_ZERO_REG) {
				/*  (Not divu.d and mulu.d, which write r1.)  */
				if (d == M88K_ZERO_REG && (op8 & 0xf9) != 0x69)
					printf("\t\t; weird nop encoding: ");
				printf("%s\tr%i,r%i,r%i", mnem, d, s1, s2);
			}

			printf("\n");
			break;
		case 0xc0:	/*  jmp  */
		case 0xc4:	/*  jmp.n  */
		case 0xc8:	/*  jsr  */
		case 0xcc:	/*  jsr.n  */
			printf("%s%s\t(r%i)",
			    op11 & 1? "jsr" : "jmp",
			    iw & 0x400? ".n" : "",
			    s2);
			if (running) {
				uint32_t tmpaddr = cpu->cd.m88k.r[s2];
				symbol = get_symbol_name(&cpu->machine->
				    symbol_context, tmpaddr, &offset);
				printf("\t\t; ");
				if (symbol != NULL && supervisor)
					printf("<%s>", symbol);
				else
					printf("0x%08" PRIx32, tmpaddr);
			}
			printf("\n");
			break;
		case 0xe8:	/*  ff1  */
		case 0xec:	/*  ff0  */
			printf("%s\tr%i,r%i\n",
			    ((iw >> 8) & 0xff) == 0xe8 ? "ff1" : "ff0", d, s2);
			break;
		case 0xf8:	/*  tbnd  */
			printf("tbnd\tr%i,r%i\n", s1, s2);
			break;
		case 0xfc:
			switch (iw & 0xff) {
			case 0x00:
				printf("rte\n");
				break;
			case 0x01:
			case 0x02:
			case 0x03:
				printf("illop%i\n", iw & 0xff);
				break;
			case (M88K_PROM_INSTR & 0xff):
				printf("gxemul_prom_call\n");
				break;
			default:printf("UNIMPLEMENTED 0x3d,0xfc: 0x%02x\n",
				    iw & 0xff);
			}
			break;
		default:printf("UNIMPLEMENTED 0x3d, opbyte = 0x%02x\n",
			    (iw >> 8) & 0xff);
		}
		break;

	case 0x3e:
		printf("tbnd\tr%i,0x%x\n", s1, imm16);
		break;

	default:printf("UNIMPLEMENTED op26=0x%02x\n", op26);
	}

	return sizeof(uint32_t);
}


#include "tmp_m88k_tail.c"


