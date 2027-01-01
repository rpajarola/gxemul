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
 *  PowerPC/POWER CPU emulation.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cpu.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "of.h"
#include "opcodes_ppc.h"
#include "ppc_spr_strings.h"
#include "settings.h"
#include "symbol.h"

#include "thirdparty/ppc_bat.h"
#include "thirdparty/ppc_pte.h"
#include "thirdparty/ppc_spr.h"

#define	DYNTRANS_DUALMODE_32
#include "tmp_ppc_head.c"


void ppc_pc_to_pointers(struct cpu *);
void ppc32_pc_to_pointers(struct cpu *);

void ppc_irq_interrupt_assert(struct interrupt *interrupt);
void ppc_irq_interrupt_deassert(struct interrupt *interrupt);
static int ppc_run_or_trace(struct cpu *cpu);
static int ppc32_run_or_trace(struct cpu *cpu);
static int ppc405_memory_rw(struct cpu *cpu, struct memory *mem,
	uint64_t vaddr, unsigned char *data, size_t len, int writeflag,
	int cache_flags);


/*
 *  ppc_cpu_new():
 *
 *  Create a new PPC cpu object.
 *
 *  Returns 1 on success, 0 if there was no matching PPC processor with
 *  this cpu_type_name.
 */
int ppc_cpu_new(struct cpu *cpu, struct memory *mem, struct machine *machine,
	int cpu_id, char *cpu_type_name)
{
	int i, found;
	struct ppc_cpu_type_def cpu_type_defs[] = PPC_CPU_TYPE_DEFS;

	/*  Scan the cpu_type_defs list for this cpu type:  */
	i = 0;
	found = -1;
	while (i >= 0 && cpu_type_defs[i].name != NULL) {
		if (strcasecmp(cpu_type_defs[i].name, cpu_type_name) == 0) {
			found = i;
			break;
		}
		i++;
	}
	if (found == -1)
		return 0;

	cpu->memory_rw = cpu_type_defs[found].flags & PPC_NOFP?
	    ppc405_memory_rw : ppc_memory_rw;

	cpu->cd.ppc.cpu_type = cpu_type_defs[found];
	cpu->name            = strdup(cpu->cd.ppc.cpu_type.name);
	cpu->byte_order      = EMUL_BIG_ENDIAN;
	cpu->cd.ppc.mode     = MODE_PPC;	/*  TODO  */

	/*  Current operating mode:  */
	cpu->cd.ppc.bits = cpu->cd.ppc.cpu_type.bits;
	cpu->cd.ppc.spr[SPR_PVR] = cpu->cd.ppc.cpu_type.pvr;

	/*  cpu->cd.ppc.msr = PPC_MSR_IR | PPC_MSR_DR |
	    PPC_MSR_SF | PPC_MSR_FP;  */

	/*  The BATs of the 601 have another format, and are cleared by a reset.
	    (PowerPC 601 User's Manual, table 2-36.)  */
	if (!(cpu->cd.ppc.cpu_type.flags & PPC_601)) {
		cpu->cd.ppc.spr[SPR_IBAT0U] = 0x00001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_IBAT0L] = 0x00000000 | BAT_PP_RW;
		cpu->cd.ppc.spr[SPR_IBAT1U] = 0xc0001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_IBAT1L] = 0x00000000 | BAT_PP_RW;
		cpu->cd.ppc.spr[SPR_IBAT3U] = 0xf0001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_IBAT3L] = 0xf0000000 | BAT_PP_RW;
		cpu->cd.ppc.spr[SPR_DBAT0U] = 0x00001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_DBAT0L] = 0x00000000 | BAT_PP_RW;
		cpu->cd.ppc.spr[SPR_DBAT1U] = 0xc0001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_DBAT1L] = 0x00000000 | BAT_PP_RW;
		cpu->cd.ppc.spr[SPR_DBAT2U] = 0xe0001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_DBAT2L] = 0xe0000000 | BAT_PP_RW;
		cpu->cd.ppc.spr[SPR_DBAT3U] = 0xf0001ffc | BAT_Vs;
		cpu->cd.ppc.spr[SPR_DBAT3L] = 0xf0000000 | BAT_PP_RW;
	}

	cpu->is_32bit = (cpu->cd.ppc.bits == 32)? 1 : 0;

	if (cpu->is_32bit) {
		cpu->run_instr = ppc32_run_or_trace;
		cpu->update_translation_table = ppc32_update_translation_table;
		cpu->invalidate_translation_caches =
		    ppc32_invalidate_translation_caches;
		cpu->invalidate_code_translation =
		    ppc32_invalidate_code_translation;
	} else {
		cpu->run_instr = ppc_run_or_trace;
		cpu->update_translation_table = ppc_update_translation_table;
		cpu->invalidate_translation_caches =
		    ppc_invalidate_translation_caches;
		cpu->invalidate_code_translation =
		    ppc_invalidate_code_translation;
	}

	cpu->translate_v2p = ppc_translate_v2p;

	cpu->cd.ppc.spr[SPR_PIR] = cpu_id;

	/*  Some default stack pointer value.  TODO: move this?  */
	cpu->cd.ppc.gpr[1] = machine->physical_ram_in_mb * 1048576 - 4096;

	/*
	 *  NOTE/TODO: Ugly hack for OpenFirmware emulation:
	 */
	if (cpu->machine->prom_emulation)
		cpu->cd.ppc.of_emul_addr = 0xfff00000;

	/*  Add all register names to the settings:  */
	CPU_SETTINGS_ADD_REGISTER64("pc", cpu->pc);
	CPU_SETTINGS_ADD_REGISTER64("msr", cpu->cd.ppc.msr);
	CPU_SETTINGS_ADD_REGISTER64("ctr", cpu->cd.ppc.spr[SPR_CTR]);
	CPU_SETTINGS_ADD_REGISTER64("xer", cpu->cd.ppc.spr[SPR_XER]);
	CPU_SETTINGS_ADD_REGISTER64("dec", cpu->cd.ppc.spr[SPR_DEC]);
	CPU_SETTINGS_ADD_REGISTER64("hdec", cpu->cd.ppc.spr[SPR_HDEC]);
	CPU_SETTINGS_ADD_REGISTER64("srr0", cpu->cd.ppc.spr[SPR_SRR0]);
	CPU_SETTINGS_ADD_REGISTER64("srr1", cpu->cd.ppc.spr[SPR_SRR1]);
	CPU_SETTINGS_ADD_REGISTER64("sdr1", cpu->cd.ppc.spr[SPR_SDR1]);
	CPU_SETTINGS_ADD_REGISTER64("ibat0u", cpu->cd.ppc.spr[SPR_IBAT0U]);
	CPU_SETTINGS_ADD_REGISTER64("ibat0l", cpu->cd.ppc.spr[SPR_IBAT0L]);
	CPU_SETTINGS_ADD_REGISTER64("ibat1u", cpu->cd.ppc.spr[SPR_IBAT1U]);
	CPU_SETTINGS_ADD_REGISTER64("ibat1l", cpu->cd.ppc.spr[SPR_IBAT1L]);
	CPU_SETTINGS_ADD_REGISTER64("ibat2u", cpu->cd.ppc.spr[SPR_IBAT2U]);
	CPU_SETTINGS_ADD_REGISTER64("ibat2l", cpu->cd.ppc.spr[SPR_IBAT2L]);
	CPU_SETTINGS_ADD_REGISTER64("ibat3u", cpu->cd.ppc.spr[SPR_IBAT3U]);
	CPU_SETTINGS_ADD_REGISTER64("ibat3l", cpu->cd.ppc.spr[SPR_IBAT3L]);
	CPU_SETTINGS_ADD_REGISTER64("dbat0u", cpu->cd.ppc.spr[SPR_DBAT0U]);
	CPU_SETTINGS_ADD_REGISTER64("dbat0l", cpu->cd.ppc.spr[SPR_DBAT0L]);
	CPU_SETTINGS_ADD_REGISTER64("dbat1u", cpu->cd.ppc.spr[SPR_DBAT1U]);
	CPU_SETTINGS_ADD_REGISTER64("dbat1l", cpu->cd.ppc.spr[SPR_DBAT1L]);
	CPU_SETTINGS_ADD_REGISTER64("dbat2u", cpu->cd.ppc.spr[SPR_DBAT2U]);
	CPU_SETTINGS_ADD_REGISTER64("dbat2l", cpu->cd.ppc.spr[SPR_DBAT2L]);
	CPU_SETTINGS_ADD_REGISTER64("dbat3u", cpu->cd.ppc.spr[SPR_DBAT3U]);
	CPU_SETTINGS_ADD_REGISTER64("dbat3l", cpu->cd.ppc.spr[SPR_DBAT3L]);
	CPU_SETTINGS_ADD_REGISTER64("lr", cpu->cd.ppc.spr[SPR_LR]);
	CPU_SETTINGS_ADD_REGISTER32("cr", cpu->cd.ppc.cr);
	CPU_SETTINGS_ADD_REGISTER32("fpscr", cpu->cd.ppc.fpscr);
	/*  Integer GPRs, floating point registers, and segment registers:  */
	for (i=0; i<PPC_NGPRS; i++) {
		char tmpstr[5];
		snprintf(tmpstr, sizeof(tmpstr), "r%i", i);
		CPU_SETTINGS_ADD_REGISTER64(tmpstr, cpu->cd.ppc.gpr[i]);
	}
	for (i=0; i<PPC_NFPRS; i++) {
		char tmpstr[5];
		snprintf(tmpstr, sizeof(tmpstr), "f%i", i);
		CPU_SETTINGS_ADD_REGISTER64(tmpstr, cpu->cd.ppc.fpr[i]);
	}
	for (i=0; i<16; i++) {
		char tmpstr[5];
		snprintf(tmpstr, sizeof(tmpstr), "sr%i", i);
		CPU_SETTINGS_ADD_REGISTER32(tmpstr, cpu->cd.ppc.sr[i]);
	}

	/*  Register the CPU as an interrupt handler:  */
	{
		struct interrupt templ;
		char name[150];
		snprintf(name, sizeof(name), "%s", cpu->path);
		memset(&templ, 0, sizeof(templ));
		templ.line = 0;
		templ.name = name;
		templ.extra = cpu;
		templ.interrupt_assert = ppc_irq_interrupt_assert;
		templ.interrupt_deassert = ppc_irq_interrupt_deassert;
		interrupt_handler_register(&templ);
	}

	if (cpu->is_32bit)
		cpu->vaddr_mask = 0x00000000ffffffffULL;

	return 1;
}


/*
 *  ppc_cpu_list_available_types():
 *
 *  Print a list of available PPC CPU types.
 */
void ppc_cpu_list_available_types(void)
{
	int i, j;
	struct ppc_cpu_type_def tdefs[] = PPC_CPU_TYPE_DEFS;

	i = 0;
	while (tdefs[i].name != NULL) {
		printf("%s", tdefs[i].name);
		for (j=10 - strlen(tdefs[i].name); j>0; j--)
			printf(" ");
		i++;
		if ((i % 6) == 0 || tdefs[i].name == NULL)
			printf("\n");
	}
}


/*
 *  ppc_cpu_dumpinfo():
 */
void ppc_cpu_dumpinfo(struct cpu *cpu, bool verbose)
{
	struct ppc_cpu_type_def *ct = &cpu->cd.ppc.cpu_type;
	int l2kb = 0;
	if (ct->l2cache_shift)
		l2kb = (1 << ct->l2cache_shift) / 1024;

	debugmsg(SUBSYS_MACHINE, "cpu", VERBOSITY_INFO,
	    "%s (%i-bit, %s, I+D = %i+%i KB, L2 = %i %cB)",
	    cpu->name,
	    cpu->cd.ppc.bits,
	    cpu->cd.ppc.mode == MODE_PPC ? "PPC" : "POWER",
	    (1 << ct->icache_shift) / 1024,
	    (1 << ct->dcache_shift) / 1024,
	    l2kb >= 1024? l2kb / 1024 : l2kb,
	    l2kb >= 1024? 'M' : 'K');
}


/*
 *  ppc_le_data_params() / ppc_le_instr_params():
 *
 *  Compute byte-swapping and PowerPC address munging for an access of 'size'
 *  bytes (1, 2, 4, or 8) or an instruction fetch (4 bytes).
 *
 *  PowerPC Programming Environments Manual (3.1.2): with MSR[LE]=1 and no
 *  external bridge swapper, addresses are XORed by (7 ^ (size - 1)) with no
 *  byte-swapping. When the PReP MPC105 byte-lane swapper (port 0x92 bit 1) is
 *  also active (bytelane_swap=1), the bridge's 64-bit lane reversal cancels
 *  the address munge and yields true little-endian in RAM/PCI space.
 *  Static cpu->byte_order != EMUL_BIG_ENDIAN (used by unit tests) gives
 *  true little-endian for data accesses while keeping instructions big-endian.
 */
static inline void ppc_le_data_params(const struct cpu *cpu, int size,
	int *byte_swap, int *addr_xor)
{
	int le, bridge;

	if (cpu->byte_order != EMUL_BIG_ENDIAN) {
		*byte_swap = 1;
		*addr_xor = 0;
		return;
	}
	le = (cpu->cd.ppc.msr & PPC_MSR_LE) != 0;
	bridge = cpu->cd.ppc.bytelane_swap != 0;
	*addr_xor = (le != bridge) ? (7 ^ (size - 1)) : 0;
	*byte_swap = bridge;
}

static inline void ppc_le_instr_params(const struct cpu *cpu,
	int *byte_swap, int *addr_xor)
{
	int le, bridge;

	if (cpu->byte_order != EMUL_BIG_ENDIAN) {
		*byte_swap = 0;
		*addr_xor = 0;
		return;
	}
	le = (cpu->cd.ppc.msr & PPC_MSR_LE) != 0;
	bridge = cpu->cd.ppc.bytelane_swap != 0;
	*addr_xor = (le != bridge) ? 4 : 0;
	*byte_swap = bridge;
}


/*
 *  ppc_prep_swap_ram_doublewords():
 *
 *  Reverse every 8-byte doubleword in all allocated physical RAM pages when
 *  switching the PReP MPC105 byte-lane swapper between big-endian and
 *  little-endian views of DRAM (preserving exact hardware equivalence with
 *  PowerPC munged LE while keeping post-switch PCI DMA in true little-endian).
 */
void ppc_prep_swap_ram_doublewords(struct cpu *cpu)
{
	struct memory *mem = cpu->mem;
	uint64_t ram_bytes = (uint64_t) cpu->machine->physical_ram_in_mb *
	    1048576ULL;
	uint64_t paddr;

	for (paddr = 0; paddr < ram_bytes; paddr += 4096) {
		unsigned char *page = memory_paddr_to_hostaddr(mem, paddr,
		    MEM_READ);
		size_t off;

		if (page == NULL)
			continue;
		for (off = 0; off < 4096; off += 8) {
			unsigned char *p = page + off;
			unsigned char t;

			t = p[0]; p[0] = p[7]; p[7] = t;
			t = p[1]; p[1] = p[6]; p[6] = t;
			t = p[2]; p[2] = p[5]; p[5] = t;
			t = p[3]; p[3] = p[4]; p[4] = t;
		}
	}
}


/*
 *  invalidate_if_relocation_changed():
 *
 *  The translation caches don't know whether an entry was made with address
 *  translation turned on or off, so they can't be used after a change of MSR[IR]
 *  or MSR[DR]. With translation, the access rights also depend on MSR[PR].
 *  A change of MSR[LE] also changes instruction decoding and data endianness.
 */
static void invalidate_if_relocation_changed(struct cpu *cpu, uint64_t old_msr)
{
	uint64_t changed = old_msr ^ cpu->cd.ppc.msr;

	if (changed & PPC_MSR_LE) {
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	} else if (changed & (PPC_MSR_IR | PPC_MSR_DR) ||
	    (changed & PPC_MSR_PR && old_msr & (PPC_MSR_IR | PPC_MSR_DR))) {
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	}
}


/*
 *  switch_tgpr():
 *
 *  603: gpr 0..3 are replaced by the temporary ones while MSR[TGPR] is set. (Other
 *  CPUs don't have them. The same bit is CE on the 405.)
 */
static void switch_tgpr(struct cpu *cpu, uint64_t old_msr)
{
	int i;

	if (!(cpu->cd.ppc.cpu_type.flags & PPC_603) ||
	    !((old_msr ^ cpu->cd.ppc.msr) & PPC_MSR_TGPR))
		return;

	for (i=0; i<PPC_N_TGPRS; i++) {
		uint64_t t = cpu->cd.ppc.gpr[i];
		cpu->cd.ppc.gpr[i] = cpu->cd.ppc.tgpr[i];
		cpu->cd.ppc.tgpr[i] = t;
	}
}


/*
 *  ppc405_debug_events():
 *
 *  Returns DBCR0 if debug events cause debug interrupts, or 0 otherwise.
 *
 *  TODO: Without "internal debug mode", debug events should still be recorded in
 *  DBSR; and there is an external debug mode, where the CPU is stopped. (PPC405
 *  Core User's Manual, 8.5.6.) If MSR[DE] is 0 in internal debug mode, then
 *  DBSR[IDE] should be set by some of them. DAC, DVC, and unconditional events
 *  aren't implemented.
 */
static uint32_t ppc405_debug_events(struct cpu *cpu)
{
	uint32_t dbcr0 = cpu->cd.ppc.spr[SPR_DBCR0];

	if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP) || !(dbcr0 & DBCR0_IDM) ||
	    !(cpu->cd.ppc.msr & PPC405_MSR_DE))
		return 0;
	return dbcr0;
}


/*
 *  ppc405_critical_interrupt():
 *
 *  Critical interrupts use SRR2 and SRR3, and clear CE and DE too. (PPC405 Core
 *  User's Manual, 5.18, 5.21, and tables 5-19 and 5-23.) SRR2 is the PC.
 */
static void ppc405_critical_interrupt(struct cpu *cpu, uint32_t vector)
{
	uint64_t old_msr = cpu->cd.ppc.msr;

	cpu->cd.ppc.exception_taken = 1;
	cpu->cd.ppc.spr[SPR_SRR2] = cpu->pc;
	cpu->cd.ppc.spr[SPR_SRR3] = old_msr;
	cpu->cd.ppc.msr &= ~(uint64_t)(PPC405_MSR_AP | PPC405_MSR_APE |
	    PPC405_MSR_WE | PPC405_MSR_CE | PPC405_MSR_DWE | PPC405_MSR_DE |
	    PPC_MSR_EE | PPC_MSR_PR | PPC_MSR_FP | PPC_MSR_FE0 | PPC_MSR_FE1 |
	    PPC_MSR_IR | PPC_MSR_DR);
	invalidate_if_relocation_changed(cpu, old_msr);

	cpu->pc = (cpu->cd.ppc.spr[SPR_EVPR] & 0xffff0000) + vector;
	ppc32_pc_to_pointers(cpu);
}


/*
 *  ppc405_debug_interrupt():
 *
 *  dbsr are the bits which tell the cause.
 */
static void ppc405_debug_interrupt(struct cpu *cpu, uint32_t dbsr)
{
	cpu->cd.ppc.spr[SPR_DBSR] |= dbsr;
	ppc405_critical_interrupt(cpu, PPC405_VECTOR_DEBUG);
}


/*
 *  ppc405_timer_interrupt():
 *
 *  Causes the interrupt of a timer, if one is pending and enabled. Returns 1 if there
 *  was one. The watchdog timer has the highest priority, and the external interrupt,
 *  which the caller handles, comes before FIT and PIT. The bits in TSR stay set until
 *  the guest clears them. (PPC405 Core User's Manual, 5.16 to 5.18, and table 5-1.)
 */
static int ppc405_timer_interrupt(struct cpu *cpu)
{
	uint32_t tsr = cpu->cd.ppc.spr[SPR_TSR], tcr = cpu->cd.ppc.spr[SPR_TCR];

	if (!(cpu->cd.ppc.cpu_type.flags & PPC_NOFP))
		return 0;

	if (tsr & TSR_WIS && tcr & TCR_WIE && cpu->cd.ppc.msr & PPC405_MSR_CE)
		ppc405_critical_interrupt(cpu, PPC405_VECTOR_WATCHDOG);
	else if (!(cpu->cd.ppc.msr & PPC_MSR_EE) || cpu->cd.ppc.irq_asserted)
		return 0;
	else if (tsr & TSR_FIS && tcr & TCR_FIE)
		ppc_exception(cpu, PPC_EXCEPTION_FIT_405);
	else if (tsr & TSR_PIS && tcr & TCR_PIE)
		ppc_exception(cpu, PPC_EXCEPTION_PIT_405);
	else
		return 0;
	return 1;
}


/*
 *  ppc405_reset():
 *
 *  What a reset by the watchdog timer, or by DBCR0[RST], does to the CPU. type is 1 for
 *  a core, 2 for a chip, and 3 for a system reset. TSR[WRS] is a copy of TCR[WRC] after
 *  all of them. All other registers are undefined, or unchanged.
 *  (PPC405 Core User's Manual, 3.1, 3.2, and tables 3-1 and 3-2.)
 *
 *  TODO: A chip or system reset should reset the devices too.
 */
static void ppc405_reset(struct cpu *cpu, int type)
{
	uint64_t *spr = cpu->cd.ppc.spr;

	debugmsg_cpu(cpu, SUBSYS_CPU, "reset", VERBOSITY_WARNING,
	    "%s reset", type == 1? "core" : type == 2? "chip" : "system");

	spr[SPR_CCR0] = 0x00700000;
	spr[SPR_DBCR0] &= ~(uint64_t)(DBCR0_EDM | DBCR0_RST_MASK);
	spr[SPR_DBCR1] = 0;
	spr[SPR_DBSR] = (spr[SPR_DBSR] & ~(uint64_t)DBSR_MRR) | (type << 8);
	spr[SPR_DCCR] = spr[SPR_DCWR] = spr[SPR_ICCR] = 0;
	spr[SPR_ESR] = 0;
	spr[SPR_SGR] = 0xffffffff;
	spr[SPR_SLER] = spr[SPR_SU0R] = 0;
	spr[SPR_TSR] = (spr[SPR_TSR] & ~(uint64_t)TSR_WRS_MASK) |
	    (spr[SPR_TCR] & TCR_WRC_MASK);
	spr[SPR_TCR] &= ~(uint64_t)(TCR_WRC_MASK | TCR_ARE);
	cpu->cd.ppc.msr = 0;
	cpu->cd.ppc.ll_bit = 0;
	cpu->cd.ppc.exception_taken = 1;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	cpu->pc = 0xfffffffc;
	ppc32_pc_to_pointers(cpu);
}


/*
 *  ppc405_time_base_events():
 *
 *  FIT and the watchdog timer, whose events are the changes of a bit in TBL from 0
 *  to 1. TCR selects the bits. n_fit and n_watchdog are the numbers of these changes.
 *  (PPC405 Core User's Manual, 6.2.1, 6.3, and figure 6-5.)
 */
static void ppc405_time_base_events(struct cpu *cpu, int n_fit, int n_watchdog)
{
	uint64_t *spr = cpu->cd.ppc.spr;

	if (n_fit > 0)
		spr[SPR_TSR] |= TSR_FIS;

	/*  After the third one, nothing new happens:  */
	if (n_watchdog > 3)
		n_watchdog = 3;
	while (n_watchdog-- > 0) {
		int type = (spr[SPR_TCR] & TCR_WRC_MASK) >> 28;

		if (!(spr[SPR_TSR] & TSR_ENW))
			spr[SPR_TSR] |= TSR_ENW;
		else if (!(spr[SPR_TSR] & TSR_WIS))
			spr[SPR_TSR] |= TSR_WIS;
		else if (type != 0) {
			ppc405_reset(cpu, type);
			break;
		}
	}
}

/*  The bits of TBL which are selected by TCR: (tables 6-2 and 6-3)  */
static int ppc405_fit_bit(struct cpu *cpu)
{
	return 8 + 4 * ((cpu->cd.ppc.spr[SPR_TCR] & TCR_FP_MASK) >> 24);
}
static int ppc405_watchdog_bit(struct cpu *cpu)
{
	return 16 + 4 * ((cpu->cd.ppc.spr[SPR_TCR] & TCR_WP_MASK) >> 30);
}


/*
 *  ppc405_time_base_changed():
 *
 *  Called when the time base has been incremented, or before the guest writes to it.
 */
static void ppc405_time_base_changed(struct cpu *cpu)
{
	uint64_t old = cpu->cd.ppc.timer_tbl, new;
	uint64_t fit = 1 << ppc405_fit_bit(cpu);
	uint64_t watchdog = 1 << ppc405_watchdog_bit(cpu);

	/*  (With the carry, if TBL has wrapped.)  */
	new = old + (uint32_t) (cpu->cd.ppc.spr[SPR_TBL] - old);
	cpu->cd.ppc.timer_tbl = new;

	ppc405_time_base_events(cpu,
	    (new + fit) / (2 * fit) - (old + fit) / (2 * fit),
	    (new + watchdog) / (2 * watchdog) -
	    (old + watchdog) / (2 * watchdog));
}


/*
 *  ppc405_write_tbl():
 *
 *  "Transitions caused by software alteration of TBL have the same effect as
 *  transitions caused by normal incrementing of the time base." (PPC405 Core User's
 *  Manual, 6.1.)
 */
void ppc405_write_tbl(struct cpu *cpu, uint32_t value)
{
	uint32_t rising;

	ppc405_time_base_changed(cpu);
	rising = value & ~cpu->cd.ppc.timer_tbl;
	cpu->cd.ppc.spr[SPR_TBL] = cpu->cd.ppc.timer_tbl = value;
	ppc405_time_base_events(cpu, (rising >> ppc405_fit_bit(cpu)) & 1,
	    (rising >> ppc405_watchdog_bit(cpu)) & 1);
}


/*
 *  ppc405_timers():
 *
 *  Called after n ticks of the time base. PIT counts down at the same rate, and an
 *  event occurs when it would become zero. Then it stops, or starts again at the last
 *  value that was written to it. (PPC405 Core User's Manual, 6.2.) If several events
 *  have occurred since the last call, then they are seen as one.
 *
 *  TODO: DBCR0[FT], which stops the timers after a debug event.
 */
static void ppc405_timers(struct cpu *cpu, uint32_t n)
{
	uint64_t *spr = cpu->cd.ppc.spr;
	uint32_t pit = spr[SPR_PIT];

	if (pit > n)
		spr[SPR_PIT] = pit - n;
	else if (pit != 0) {
		uint32_t reload = spr[SPR_TCR] & TCR_ARE?
		    cpu->cd.ppc.pit_reload : 0;

		spr[SPR_PIT] = reload == 0? 0 : reload - (n - pit) % reload;
		spr[SPR_TSR] |= TSR_PIS;
	}

	ppc405_time_base_changed(cpu);
}


/*
 *  ppc405_memory_rw():
 *
 *  Like ppc_memory_rw(), but it can also read instructions from 1 KB pages, see
 *  ppc405_translate().
 */
static int ppc405_memory_rw(struct cpu *cpu, struct memory *mem,
	uint64_t vaddr, unsigned char *data, size_t len, int writeflag,
	int cache_flags)
{
	uint64_t paddr;
	int ok;

	if ((cache_flags & CACHE_FLAGS_MASK) == CACHE_INSTRUCTION &&
	    !(cache_flags & PHYSICAL)) {
		ok = cpu->translate_v2p(cpu, vaddr, &paddr, FLAG_INSTR |
		    (cache_flags & NO_EXCEPTIONS? FLAG_NOEXCEPTIONS : 0));
		if (!ok)
			return MEMORY_ACCESS_FAILED;
		if (ok & MEMORY_NOT_FULL_PAGE) {
			vaddr = paddr >> 32;
			cache_flags |= PHYSICAL;
		}
	}
	return ppc_memory_rw(cpu, mem, vaddr, data, len, writeflag,
	    cache_flags);
}


/*
 *  ppc405_is_waiting():
 *
 *  While MSR[WE] is set, the CPU doesn't execute anything. An interrupt clears it, but
 *  it stays set in SRR1 or SRR3, so the handler has to clear it there if the CPU
 *  shouldn't wait again. (PPC405 Core User's Manual, p. 2-14.)
 */
static inline int ppc405_is_waiting(struct cpu *cpu)
{
	return cpu->cd.ppc.msr & PPC405_MSR_WE &&
	    cpu->cd.ppc.cpu_type.flags & PPC_NOFP;
}


/*
 *  ppc405_ticks_till_bit():
 *
 *  Returns the number of ticks until a bit of TBL changes from 0 to 1.
 */
static uint32_t ppc405_ticks_till_bit(struct cpu *cpu, int bit)
{
	uint32_t half = 1U << bit, period = 2 * half;	/*  (bit is at most 28)  */

	return period - ((uint32_t) cpu->cd.ppc.spr[SPR_TBL] + half) % period;
}


/*
 *  ppc405_wait():
 *
 *  Called instead of running instructions while the CPU is waiting, and no interrupt
 *  is pending. Returns the number of instructions which could have been executed,
 *  since time is counted in instructions.
 *
 *  This is up to half a millisecond (at emulated_hz), which is how long emul_run()
 *  then sleeps, but not past the next interrupt of a timer, or device event.
 */
static int ppc405_wait(struct cpu *cpu)
{
	uint32_t tcr = cpu->cd.ppc.spr[SPR_TCR], pit = cpu->cd.ppc.spr[SPR_PIT];
	int ee = cpu->cd.ppc.msr & PPC_MSR_EE, ce = cpu->cd.ppc.msr & PPC405_MSR_CE;
	int64_t max = cpu->machine->emulated_hz / 2000, n, left;

	if (max < N_SAFE_DYNTRANS_LIMIT)
		max = N_SAFE_DYNTRANS_LIMIT;
	if (max > 1 << 20)
		max = 1 << 20;
	n = max;

	if (ee && tcr & TCR_PIE && pit != 0 && pit < n)
		n = pit;
	if (ee && tcr & TCR_FIE) {
		left = ppc405_ticks_till_bit(cpu, ppc405_fit_bit(cpu));
		if (left < n)
			n = left;
	}
	if ((ce && tcr & TCR_WIE) || tcr & TCR_WRC_MASK) {
		left = ppc405_ticks_till_bit(cpu, ppc405_watchdog_bit(cpu));
		if (left < n)
			n = left;
	}
	if (cpu->machine->events.n > 0) {
		left = (int64_t) (cpu->machine->events.next - cpu->ninstrs);
		if (left < n)
			n = left < 1 ? 1 : left;
	}
	if (single_step)
		n = 1;

	cpu->wants_to_idle = n == max;
	cpu->has_been_idling = true;

	/*  (For the ticks in machine_run:)  */
	cpu->dyntrans_chunk = n;
	cpu->n_translated_instrs = 0;
	cpu->ninstrs += n;
	return n;
}


/*
 *  ppc405_iac_match():
 *
 *  Instruction address compare: returns the DBSR bits for one pair of registers.
 *  Range compares can be inverted after each match. (PPC405 Core User's Manual,
 *  8.5.12.)
 *
 *  XXX guess: the bit which selects range compares is IA12 or IA34, as in 8.5.12.2.
 *  8.5.12.1 names IA12X (and IA23X) instead.
 */
static uint32_t ppc405_iac_match(struct cpu *cpu, uint32_t enabled, int spr,
	uint32_t range, uint32_t exclusive, uint32_t toggle, uint32_t dbsr1,
	uint32_t dbsr2)
{
	uint32_t pc = cpu->pc, a = cpu->cd.ppc.spr[spr] & ~3U;
	uint32_t b = cpu->cd.ppc.spr[spr + 1] & ~3U;
	uint32_t dbcr0 = cpu->cd.ppc.spr[SPR_DBCR0];
	int inside = a <= pc && pc < b;

	if (!(dbcr0 & range))
		return enabled & ((pc == a? dbsr1 : 0) | (pc == b? dbsr2 : 0));
	if (enabled == 0 || inside == !!(dbcr0 & exclusive))
		return 0;
	if (dbcr0 & toggle)
		cpu->cd.ppc.spr[SPR_DBCR0] ^= exclusive;
	return enabled;
}


/*
 *  ppc405_debug_before():
 *
 *  Debug events which occur before the instruction at the PC, which is iword: a
 *  match of its address, and a branch which will be taken. Returns 1 if there was
 *  an interrupt. (PPC405 Core User's Manual, table 8-1.)
 */
static int ppc405_debug_before(struct cpu *cpu, uint32_t iword)
{
	uint32_t dbcr0 = ppc405_debug_events(cpu), dbsr;
	int main_opcode = iword >> 26, xo = (iword >> 1) & 1023;
	int bo = (iword >> 21) & 31, bi = (iword >> 16) & 31, taken = 0;

	if (dbcr0 == 0)
		return 0;

	dbsr = ppc405_iac_match(cpu, (dbcr0 & DBCR0_IA1? DBSR_IA1 : 0) |
	    (dbcr0 & DBCR0_IA2? DBSR_IA2 : 0), SPR_IAC1, DBCR0_IA12,
	    DBCR0_IA12X, DBCR0_IA12T, DBSR_IA1, DBSR_IA2) |
	    ppc405_iac_match(cpu, (dbcr0 & DBCR0_IA3? DBSR_IA3 : 0) |
	    (dbcr0 & DBCR0_IA4? DBSR_IA4 : 0), SPR_IAC3, DBCR0_IA34,
	    DBCR0_IA34X, DBCR0_IA34T, DBSR_IA3, DBSR_IA4);

	if (dbcr0 & DBCR0_BT) {
		if (main_opcode == PPC_HI6_B)
			taken = 1;
		else if (main_opcode == PPC_HI6_BC || (main_opcode == PPC_HI6_19
		    && (xo == PPC_19_BCLR || xo == PPC_19_BCCTR))) {
			uint32_t ctr = cpu->cd.ppc.spr[SPR_CTR] - 1;
			int cond = (cpu->cd.ppc.cr >> (31 - bi)) & 1;

			taken = (bo & 16 || cond == ((bo >> 3) & 1)) &&
			    (bo & 4 || (ctr != 0) == !(bo & 2));
		}
		if (taken)
			dbsr |= DBSR_BT;
	}

	if (dbsr == 0)
		return 0;
	ppc405_debug_interrupt(cpu, dbsr);
	return 1;
}


/*
 *  ppc_trace_bits():
 *
 *  Returns the bits of the MSR which are set and which turn on the Trace
 *  exception: SE for all instructions, and BE for branches. The 601 doesn't have
 *  BE. (PowerPC 601 User's Manual, 2.3.1.) The 405 has debug events instead, so
 *  these are bits of DBCR0 there.
 *
 *  The Trace exception is optional. XXX guess: all other CPUs have it.
 */
static uint64_t ppc_trace_bits(struct cpu *cpu)
{
	int flags = cpu->cd.ppc.cpu_type.flags;

	if (flags & PPC_NOFP)
		return ppc405_debug_events(cpu) & (DBCR0_IC | DBCR0_BT |
		    DBCR0_IA1 | DBCR0_IA2 | DBCR0_IA3 | DBCR0_IA4);
	return cpu->cd.ppc.msr & (flags & PPC_601 ? PPC_MSR_SE :
	    PPC_MSR_SE | PPC_MSR_BE);
}


/*
 *  ppc_trace_exception():
 *
 *  Called with the PC at the next instruction, after iword has been executed with
 *  these trace bits set, without causing an exception. This causes the Trace
 *  exception, if there should be one.
 *
 *  rfi isn't traced. If an mtmsr clears SE, then this ends immediately. (PowerPC
 *  Programming Environments Manual, 6.4.11 in the 32-bit and 6.4.13 in the 64-bit
 *  edition; 601 manual, 5.4.12. XXX guess: the latter is so on the others too.)
 *
 *  The 603e and the 750 don't trace isync either. (4.5.11 in the manuals of both.
 *  XXX guess: the 603 doesn't, and the others do, as the architecture says.)
 */
static void ppc_trace_exception(struct cpu *cpu, uint32_t iword,
	uint64_t trace_bits)
{
	int main_opcode = iword >> 26, xo = (iword >> 1) & 1023;
	int pvr = cpu->cd.ppc.cpu_type.pvr >> 16;
	int branch = main_opcode == PPC_HI6_B || main_opcode == PPC_HI6_BC ||
	    (main_opcode == PPC_HI6_19 && (xo == PPC_19_BCLR ||
	    xo == PPC_19_BCCTR));

	trace_bits &= ppc_trace_bits(cpu);

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		/*  "Instruction complete" (PPC405 manual, 8.5.7):  */
		if (trace_bits & DBCR0_IC)
			ppc405_debug_interrupt(cpu, DBSR_IC);
		return;
	}

	if (!(trace_bits & PPC_MSR_SE) && !(trace_bits & PPC_MSR_BE && branch))
		return;

	if (main_opcode == PPC_HI6_19 && (xo == PPC_19_RFI || xo == PPC_19_RFID
	    || (xo == PPC_19_ISYNC && (pvr == 8 ||
	    cpu->cd.ppc.cpu_type.flags & PPC_603))))
		return;

	ppc_exception(cpu, cpu->cd.ppc.cpu_type.flags & PPC_601 ?
	    PPC_EXCEPTION_TRACE_601 : PPC_EXCEPTION_TRACE);
}


/*  The instruction word at the PC, or 0 if it can't be read:  */
static uint32_t ppc_iword_at_pc(struct cpu *cpu)
{
	unsigned char buf[4];
	int byte_swap, addr_xor;

	ppc_le_instr_params(cpu, &byte_swap, &addr_xor);
	if (cpu->memory_rw(cpu, cpu->mem, cpu->pc ^ (uint64_t) addr_xor,
	    buf, sizeof(buf), MEM_READ,
	    CACHE_INSTRUCTION | NO_EXCEPTIONS) != MEMORY_ACCESS_OK)
		return 0;
	if (byte_swap)
		return (uint32_t) buf[0] | ((uint32_t) buf[1] << 8) |
		    ((uint32_t) buf[2] << 16) | ((uint32_t) buf[3] << 24);
	return ((uint32_t)buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) |
	    buf[3];
}


/*
 *  reg_access_msr():
 */
void reg_access_msr(struct cpu *cpu, uint64_t *valuep, int writeflag,
	int check_for_interrupts)
{
	uint64_t old = cpu->cd.ppc.msr;

	if (valuep == NULL) {
		fatal_error_cpu(cpu, SUBSYS_CPU, "cpu", "reg_access_msr(): NULL\n");
		return;
	}

	if (writeflag) {
		cpu->cd.ppc.msr = *valuep;
		invalidate_if_relocation_changed(cpu, old);

		switch_tgpr(cpu, old);

		if ((cpu->cd.ppc.msr & PPC_MSR_IP) &&
		    cpu->machine->prom_emulation) {
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "\n[ Reboot hack for NetBSD/prep. TODO: "
			    "fix this. ]\n");
			cpu->running = 0;
		}
	}

	if (cpu->byte_order != EMUL_BIG_ENDIAN)
		cpu->cd.ppc.msr |= PPC_MSR_LE;
	else if (cpu->cd.ppc.cpu_type.flags & (PPC_NOFP | PPC_601))
		cpu->cd.ppc.msr &= ~PPC_MSR_LE;

	if (!writeflag)
		*valuep = cpu->cd.ppc.msr;

	if (check_for_interrupts && ppc405_timer_interrupt(cpu))
		return;
	if (check_for_interrupts && cpu->cd.ppc.msr & PPC_MSR_EE) {
		if (cpu->cd.ppc.dec_intr_pending &&
		    !(cpu->cd.ppc.cpu_type.flags & PPC_NO_DEC)) {
			ppc_exception(cpu, PPC_EXCEPTION_DEC);
			cpu->cd.ppc.dec_intr_pending = 0;
		} else if (cpu->cd.ppc.irq_asserted)
			ppc_exception(cpu, PPC_EXCEPTION_EI);
	}
}


/*
 *  ppc_exception():
 *
 *  SRR1 is a copy of the MSR, except for bits 1-4 and 10-15 (33-36 and 42-47 of
 *  a 64-bit CPU), which tell the cause of some exceptions. They are cleared
 *  here; the caller can set them afterwards.
 *
 *  All exceptions change the MSR in the same way: address translation, the FPU,
 *  and everything else is turned off, except for ILE, ME, and IP, which aren't
 *  changed. A 64-bit CPU switches to 64-bit mode.
 *
 *  (PowerPC Programming Environments Manual, 6.2.2, and 6.4 with table 6-6, in
 *  both the 32-bit and the 64-bit edition. MPC750 RISC Microprocessor Family
 *  User's Manual, table 4-7, about the bits which the former leave open.)
 *
 *  The 405 has other MSR bits, SRR1 is a copy of all of them, and CE and DE
 *  aren't changed. Its vectors are at EVPR[0:15]. (PPC405 Core User's Manual,
 *  5.5.1, 5.5.4, and tables 5-7 to 5-15.)
 *
 *  A TLB miss of the 603 sets TGPR, and has CR0 and other information in SRR1.
 *  All other exceptions clear TGPR. (MPC603e & EC603e RISC Microprocessors
 *  User's Manual, tables 4-4 and 4-7, and 5.5.2.1.)
 *
 *  AltiVec: VEC is cleared. (PowerPC Microprocessor Family: AltiVec Technology
 *  Programming Environments Manual, table 5-1.)
 *
 *  XXX guess: no 64-bit CPU has the optional MSR[ISF] bit, which selects the
 *  mode for exceptions.
 *
 *  MSR[LE] is copied from MSR[ILE] on CPUs that implement it (PowerPC PEM,
 *  table 6-6; not PPC601 or PPC405).
 */
void ppc_exception(struct cpu *cpu, int exception_nr)
{
	uint64_t old_msr = cpu->cd.ppc.msr;
	uint64_t srr1_clear = 0x783f0000, srr1_set = 0;
	uint64_t msr_clear = PPC_MSR_POW | PPC_MSR_EE | PPC_MSR_PR | PPC_MSR_FP |
	    PPC_MSR_FE0 | PPC_MSR_SE | PPC_MSR_BE | PPC_MSR_FE1 | PPC_MSR_IR |
	    PPC_MSR_DR | PPC_MSR_PMM | PPC_MSR_RI;
	uint64_t msr_set = cpu->is_32bit ? 0 : PPC_MSR_SF;

	cpu->cd.ppc.exception_taken = 1;

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP) {
		/*  405:  */
		srr1_clear = 0;
		msr_clear |= PPC405_MSR_AP | PPC405_MSR_APE;
		msr_clear &= ~(uint64_t)PPC405_MSR_DE;
	}
	if (cpu->cd.ppc.cpu_type.altivec)
		msr_clear |= PPC_MSR_VEC;
	if (cpu->cd.ppc.cpu_type.flags & PPC_603) {
		msr_clear |= PPC_MSR_TGPR;
		if (exception_nr >= PPC_EXCEPTION_ITLBMISS &&
		    exception_nr <= PPC_EXCEPTION_DTLBMISS_S) {
			srr1_clear |= 0xf0000000;
			srr1_set = cpu->cd.ppc.cr & 0xf0000000;
			msr_set = PPC_MSR_TGPR;
		}
	}

	/*  Save PC and MSR:  */
	cpu->cd.ppc.spr[SPR_SRR0] = cpu->pc;

	cpu->cd.ppc.spr[SPR_SRR1] = (old_msr & ~srr1_clear) | srr1_set;

			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ PPC Exception 0x%x; pc=0x%" PRIx64" ]",
		    exception_nr, cpu->pc);

	if (cpu->byte_order == EMUL_BIG_ENDIAN &&
	    !(cpu->cd.ppc.cpu_type.flags & (PPC_NOFP | PPC_601))) {
		if (old_msr & PPC_MSR_ILE)
			msr_set |= PPC_MSR_LE;
		else
			msr_clear |= PPC_MSR_LE;
	}

	cpu->cd.ppc.msr &= ~msr_clear;
	cpu->cd.ppc.msr |= msr_set;
	switch_tgpr(cpu, old_msr);
	invalidate_if_relocation_changed(cpu, old_msr);

	cpu->pc = exception_nr;
	if (exception_nr != PPC_EXCEPTION_VEC &&
	    exception_nr != PPC_EXCEPTION_FIT_405)
		cpu->pc *= 0x100;
	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
		cpu->pc += cpu->cd.ppc.spr[SPR_EVPR] & 0xffff0000;
	else if (cpu->cd.ppc.msr & PPC_MSR_IP)
		cpu->pc += 0xfff00000ULL;

	/*  The debug event "exception taken", for the noncritical ones. SRR2 is
	    the address of the vector. (PPC405 manual, 8.5.9 and table 5-22.)  */
	if (ppc405_debug_events(cpu) & DBCR0_EDE) {
		ppc405_debug_interrupt(cpu, DBSR_EDE);
		return;
	}

	if (cpu->is_32bit)
		ppc32_pc_to_pointers(cpu);
	else
		ppc_pc_to_pointers(cpu);
}


/*
 *  ppc_cpu_register_dump():
 *
 *  Dump cpu registers in a relatively readable format.
 *
 *  gprs: set to non-zero to dump GPRs and some special-purpose registers.
 *  coprocs: if bit i is set, then we should dump registers from coproc i.
 */
void ppc_cpu_register_dump(struct cpu *cpu, int gprs, int coprocs)
{
	char *symbol;
	uint64_t offset, tmp;
	int i, x = cpu->cpu_id;
	int bits32 = cpu->cd.ppc.bits == 32;

	if (gprs) {
		/*  Special registers (pc, ...) first:  */
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    cpu->pc, &offset);

		printf("cpu%i: pc  = 0x", x);
		if (bits32)
			printf("%08" PRIx32, (uint32_t)cpu->pc);
		else
			printf("%016" PRIx64, (uint64_t)cpu->pc);
		printf("  <%s>\n", symbol != NULL? symbol : " no symbol ");

		printf("cpu%i: lr  = 0x", x);
		if (bits32)
			printf("%08" PRIx32, (uint32_t)cpu->cd.ppc.spr[SPR_LR]);
		else
			printf("%016" PRIx64, (uint64_t)cpu->cd.ppc.spr[SPR_LR]);
		printf("  cr  = 0x%08" PRIx32, (uint32_t)cpu->cd.ppc.cr);

		if (bits32)
			printf("  ");
		else
			printf("\ncpu%i: ", x);
		printf("ctr = 0x");
		if (bits32)
			printf("%08" PRIx32, (uint32_t)cpu->cd.ppc.spr[SPR_CTR]);
		else
			printf("%016" PRIx64, (uint64_t)cpu->cd.ppc.spr[SPR_CTR]);

		printf("  xer = 0x");
		if (bits32)
			printf("%08" PRIx32, (uint32_t)cpu->cd.ppc.spr[SPR_XER]);
		else
			printf("%016" PRIx64, (uint64_t)cpu->cd.ppc.spr[SPR_XER]);

		printf("\n");

		if (bits32) {
			/*  32-bit:  */
			for (i=0; i<PPC_NGPRS; i++) {
				if ((i % 4) == 0)
					printf("cpu%i:", x);
				printf(" r%02i = 0x%08" PRIx32" ", i,
				    (uint32_t) cpu->cd.ppc.gpr[i]);
				if ((i % 4) == 3)
					printf("\n");
			}
		} else {
			/*  64-bit:  */
			for (i=0; i<PPC_NGPRS; i++) {
				int r = (i >> 1) + ((i & 1) << 4);
				if ((i % 2) == 0)
					printf("cpu%i:", x);
				printf(" r%02i = 0x%016" PRIx64" ", r,
				    (uint64_t) cpu->cd.ppc.gpr[r]);
				if ((i % 2) == 1)
					printf("\n");
			}
		}

		/*  Other special registers:  */
		if (bits32) {
			printf("cpu%i: srr0 = 0x%08" PRIx32
			    " srr1 = 0x%08" PRIx32"\n", x,
			    (uint32_t) cpu->cd.ppc.spr[SPR_SRR0],
			    (uint32_t) cpu->cd.ppc.spr[SPR_SRR1]);
		} else {
			printf("cpu%i: srr0 = 0x%016" PRIx64
			    "  srr1 = 0x%016" PRIx64"\n", x,
			    (uint64_t) cpu->cd.ppc.spr[SPR_SRR0],
			    (uint64_t) cpu->cd.ppc.spr[SPR_SRR1]);
		}

		printf("cpu%i: msr = ", x);
		reg_access_msr(cpu, &tmp, 0, 0);
		if (bits32)
			printf("0x%08" PRIx32, (uint32_t) tmp);
		else
			printf("0x%016" PRIx64, (uint64_t) tmp);

		printf("  tb  = 0x%08" PRIx32"%08" PRIx32"\n",
		    (uint32_t) cpu->cd.ppc.spr[SPR_TBU],
		    (uint32_t) cpu->cd.ppc.spr[SPR_TBL]);

		printf("cpu%i: dec = 0x%08" PRIx32,
		    x, (uint32_t) cpu->cd.ppc.spr[SPR_DEC]);
		if (!bits32)
			printf("  hdec = 0x%08" PRIx32"\n",
			    (uint32_t) cpu->cd.ppc.spr[SPR_HDEC]);

		printf("\n");
	}

	if (coprocs & 1) {
		printf("cpu%i: fpscr = 0x%08" PRIx32"\n",
		    x, (uint32_t) cpu->cd.ppc.fpscr);

		/*  TODO: show floating-point values :-)  */

		/*  TODO: 32-bit fprs on 32-bit PPC cpus?  */

		for (i=0; i<PPC_NFPRS; i++) {
			if ((i % 2) == 0)
				printf("cpu%i:", x);
			printf(" f%02i = 0x%016" PRIx64" ", i,
			    (uint64_t) cpu->cd.ppc.fpr[i]);
			if ((i % 2) == 1)
				printf("\n");
		}
	}

	if (coprocs & 2) {
		printf("cpu%i:  sdr1 = 0x%" PRIx64"\n", x,
		    (uint64_t) cpu->cd.ppc.spr[SPR_SDR1]);
		if (cpu->cd.ppc.cpu_type.flags & PPC_601) {
			for (i=0; i<4; i++) {
				int spr = SPR_IBAT0U + i*2;
				uint32_t upper = cpu->cd.ppc.spr[spr];
				uint32_t lower = cpu->cd.ppc.spr[spr+1];

				printf("cpu%i:  bat%i: u=0x%08" PRIx32
				    " l=0x%08" PRIx32" ", x, i, upper, lower);
				if (lower & BAT601_V)
					printf(" (%i KB, Ks=%i, Ku=%i, PP=%i%s%s"
					    "%s)\n", 128 * (int)((lower &
					    BAT601_BSM) + 1),
					    upper & BAT601_Ks? 1 : 0,
					    upper & BAT601_Ku? 1 : 0,
					    (int)(upper & BAT_PP),
					    upper & BAT_W? ", W" : "",
					    upper & BAT_I? ", I" : "",
					    upper & BAT_M? ", M" : "");
				else
					printf(" (not valid)\n");
			}
		} else {
			for (i=0; i<8; i++) {
				int spr = SPR_IBAT0U + i*2;
				uint32_t upper = cpu->cd.ppc.spr[spr];
				uint32_t lower = cpu->cd.ppc.spr[spr+1];
				uint32_t len = (((upper & BAT_BL) << 15)
				    | 0x1ffff) + 1;
				printf("cpu%i:  %sbat%i: u=0x%08" PRIx32
				    " l=0x%08" PRIx32" ",
				    x, i<4? "i" : "d", i&3, upper, lower);
				if (!(upper & BAT_V)) {
					printf(" (not valid)\n");
					continue;
				}
				if (len < 1048576)
					printf(" (%i KB, ", len >> 10);
				else
					printf(" (%i MB, ", len >> 20);
				if (upper & BAT_Vu)
					printf("user, ");
				if (upper & BAT_Vs)
					printf("supervisor, ");
				if (lower & (BAT_W | BAT_I | BAT_M | BAT_G))
					printf("%s%s%s%s, ",
					    lower & BAT_W? "W" : "",
					    lower & BAT_I? "I" : "",
					    lower & BAT_M? "M" : "",
					    lower & BAT_G? "G" : "");
				switch (lower & BAT_PP) {
				case BAT_PP_NONE: printf("NO access"); break;
				case BAT_PP_RO_S: printf("read-only, soft");
					          break;
				case BAT_PP_RO:   printf("read-only"); break;
				case BAT_PP_RW:   printf("read/write"); break;
				}
				printf(")\n");
			}
		}
	}

	if (coprocs & 4) {
		for (i=0; i<16; i++) {
			uint32_t s = cpu->cd.ppc.sr[i];

			printf("cpu%i:", x);
			printf("  sr%-2i = 0x%08" PRIx32, i, s);

			s &= (SR_TYPE | SR_SUKEY | SR_PRKEY | SR_NOEXEC);
			if (s != 0) {
				printf("  (");
				if (s & SR_TYPE) {
					printf("NON-memory type");
					s &= ~SR_TYPE;
					if (s != 0)
						printf(", ");
				}
				if (s & SR_SUKEY) {
					printf("supervisor-key");
					s &= ~SR_SUKEY;
					if (s != 0)
						printf(", ");
				}
				if (s & SR_PRKEY) {
					printf("user-key");
					s &= ~SR_PRKEY;
					if (s != 0)
						printf(", ");
				}
				if (s & SR_NOEXEC)
					printf("NOEXEC");
				printf(")");
			}
			printf("\n");
		}
	}
}


/*
 *  ppc_cpu_tlbdump():
 *
 *  Not currently used for PPC.
 */
void ppc_cpu_tlbdump(struct cpu* cpu, int rawflag)
{
}


/*
 *  ppc_irq_interrupt_assert():
 */
void ppc_irq_interrupt_assert(struct interrupt *interrupt)
{
	struct cpu *cpu = (struct cpu *) interrupt->extra;
	cpu->cd.ppc.irq_asserted = 1;
}


/*
 *  ppc_irq_interrupt_deassert():
 */
void ppc_irq_interrupt_deassert(struct interrupt *interrupt)
{
	struct cpu *cpu = (struct cpu *) interrupt->extra;
	cpu->cd.ppc.irq_asserted = 0;
}


/*
 *  Instructions which the disassembler finds in a table.
 *
 *  mask selects the bits of the extended opcode (0 if there is none). The letters of
 *  the format are the operands, in the order of the assembly language:
 *
 *	t a b		r-register in bits 6-10 (also rS), 11-15, 16-20
 *	T A B C		f-register in bits 6-10, 11-15, 16-20, 21-25
 *	v		v-register in bits 6-10
 *	o		signed offset(ra)
 *	s		signed 16-bit immediate
 *	n		number in bits 6-10 (TO, or an FPSCR bit)
 *	N		number in bits 16-20 (NB, SH, or WS)
 *	S		6-bit shift count of the instructions for 64-bit CPUs
 *	M		6-bit mask begin (or end)
 *	m e		5-bit mask begin and end
 *	f F		CR or FPSCR fields in bits 6-8 and 11-13
 *	i		4-bit immediate in bits 16-19
 *	r		segment register number in bits 12-15
 *	d		device control register number
 *	D		data stream number in bits 9-10
 *
 *  A question mark at the end of the mnemonic means that the lowest bit of the
 *  instruction is Rc.
 */
static const struct ppc_disassembly {
	uint8_t		hi6;
	uint16_t	mask;
	uint16_t	xo;
	const char	*mnemonic;
	const char	*format;
} ppc_disassembly_table[] = {
	{ PPC_HI6_TDI,	0, 0, "tdi", "nas" },
	{ PPC_HI6_TWI,	0, 0, "twi", "nas" },
	{ PPC_HI6_DOZI,	0, 0, "dozi", "tas" },
	{ PPC_HI6_RLMI,	0, 0, "rlmi?", "atbme" },
	{ PPC_HI6_LFSU,	0, 0, "lfsu", "To" },
	{ PPC_HI6_LFDU,	0, 0, "lfdu", "To" },
	{ PPC_HI6_STFSU, 0, 0, "stfsu", "To" },
	{ PPC_HI6_STFDU, 0, 0, "stfdu", "To" },

	{ PPC_HI6_19,	1023, PPC_19_RFCI, "rfci", "" },

	{ PPC_HI6_30,	14, PPC_30_RLDIC << 1, "rldic?", "atSM" },
	{ PPC_HI6_30,	15, PPC_30_RLDCL_RLDCR << 1, "rldcl?", "atbM" },
	{ PPC_HI6_30,	15, (PPC_30_RLDCL_RLDCR << 1) + 1, "rldcr?", "atbM" },

#define	XO31(xo, mnemonic, format)	{ PPC_HI6_31, 1023, xo, mnemonic, format }
	XO31(PPC_31_LVSL,	"lvsl", "vab"),
	XO31(PPC_31_LVEBX,	"lvebx", "vab"),
	XO31(PPC_31_MULHDU,	"mulhdu?", "tab"),
	XO31(PPC_31_LDX,	"ldx", "tab"),
	XO31(PPC_31_MASKG,	"maskg?", "atb"),
	XO31(PPC_31_LVSR,	"lvsr", "vab"),
	XO31(PPC_31_LVEHX,	"lvehx", "vab"),
	XO31(PPC_31_LDUX,	"ldux", "tab"),
	XO31(PPC_31_CNTLZD,	"cntlzd?", "at"),
	XO31(PPC_31_LVEWX,	"lvewx", "vab"),
	XO31(PPC_31_MULHD,	"mulhd?", "tab"),
	XO31(PPC_31_MTSRD,	"mtsrd", "rt"),
	XO31(PPC_31_MUL,	"mul?", "tab"),
	XO31(PPC_31_MTSRDIN,	"mtsrdin", "tb"),
	XO31(PPC_31_WRTEE,	"wrtee", "t"),
	XO31(PPC_31_STVEBX,	"stvebx", "vab"),
	XO31(PPC_31_SLQ,	"slq?", "atb"),
	XO31(PPC_31_SLE,	"sle?", "atb"),
	XO31(PPC_31_STVEHX,	"stvehx", "vab"),
	XO31(PPC_31_SLIQ,	"sliq?", "atN"),
	XO31(PPC_31_STVEWX,	"stvewx", "vab"),
	XO31(PPC_31_SLLQ,	"sllq?", "atb"),
	XO31(PPC_31_SLEQ,	"sleq?", "atb"),
	XO31(PPC_31_MULLD,	"mulld?", "tab"),
	XO31(PPC_31_SLLIQ,	"slliq?", "atN"),
	XO31(PPC_31_ICBT,	"icbt", "ab"),
	XO31(PPC_31_DOZ,	"doz?", "tab"),
	XO31(PPC_31_TLBIEL,	"tlbiel", "b"),
	XO31(PPC_31_LSCBX,	"lscbx?", "tab"),
	XO31(PPC_31_ECIWX,	"eciwx", "tab"),
	XO31(PPC_31_MFDCR,	"mfdcr", "td"),
	XO31(PPC_31_DIV,	"div?", "tab"),
	XO31(PPC_31_LWAX,	"lwax", "tab"),
	XO31(PPC_31_DST,	"dst", "abD"),
	XO31(PPC_31_ABS,	"abs?", "ta"),
	XO31(PPC_31_DIVS,	"divs?", "tab"),
	XO31(PPC_31_LWAUX,	"lwaux", "tab"),
	XO31(PPC_31_DSTST,	"dstst", "abD"),
	XO31(PPC_31_SLBMTE,	"slbmte", "tb"),
	XO31(PPC_31_SLBIE,	"slbie", "b"),
	XO31(PPC_31_ECOWX,	"ecowx", "tab"),
	XO31(PPC_31_MTDCR,	"mtdcr", "dt"),
	XO31(PPC_31_DIVDU,	"divdu?", "tab"),
	XO31(PPC_31_DCREAD,	"dcread", "tab"),
	XO31(PPC_31_NABS,	"nabs?", "ta"),
	XO31(PPC_31_DIVD,	"divd?", "tab"),
	XO31(PPC_31_MCRXR,	"mcrxr", "f"),
	XO31(PPC_31_CLCS,	"clcs", "ta"),
	XO31(PPC_31_LSWX,	"lswx", "tab"),
	XO31(PPC_31_RRIB,	"rrib?", "atb"),
	XO31(PPC_31_SRD,	"srd?", "atb"),
	XO31(PPC_31_MASKIR,	"maskir?", "atb"),
	XO31(PPC_31_LFSUX,	"lfsux", "Tab"),
	XO31(PPC_31_MULO,	"mulo?", "tab"),
	XO31(PPC_31_LFDUX,	"lfdux", "Tab"),
	XO31(PPC_31_STSWX,	"stswx", "tab"),
	XO31(PPC_31_SRQ,	"srq?", "atb"),
	XO31(PPC_31_SRE,	"sre?", "atb"),
	XO31(PPC_31_STFSUX,	"stfsux", "Tab"),
	XO31(PPC_31_SRIQ,	"sriq?", "atN"),
	XO31(PPC_31_SRLQ,	"srlq?", "atb"),
	XO31(PPC_31_SREQ,	"sreq?", "atb"),
	XO31(PPC_31_MULLDO,	"mulldo?", "tab"),
	XO31(PPC_31_DCBA,	"dcba", "ab"),
	XO31(PPC_31_STFDUX,	"stfdux", "Tab"),
	XO31(PPC_31_SRLIQ,	"srliq?", "atN"),
	XO31(PPC_31_DOZO,	"dozo?", "tab"),
	XO31(PPC_31_SRAD,	"srad?", "atb"),
	{ PPC_HI6_31, 1022, PPC_31_SRADI, "sradi?", "atS" },
	XO31(PPC_31_DIVO,	"divo?", "tab"),
	XO31(PPC_31_SLBMFEV,	"slbmfev", "tb"),
	XO31(PPC_31_ABSO,	"abso?", "ta"),
	XO31(PPC_31_DIVSO,	"divso?", "tab"),
	XO31(PPC_31_SLBMFEE,	"slbmfee", "tb"),
	XO31(PPC_31_SRAQ,	"sraq?", "atb"),
	XO31(PPC_31_SREA,	"srea?", "atb"),
	XO31(PPC_31_TLBSX_DOT,	"tlbsx?", "tab"),
	XO31(PPC_31_TLBRE,	"tlbre", "taN"),
	XO31(PPC_31_SRAIQ,	"sraiq?", "atN"),
	XO31(PPC_31_DIVDUO,	"divduo?", "tab"),
	XO31(PPC_31_STFIWX,	"stfiwx", "Tab"),
	XO31(PPC_31_ICREAD,	"icread", "ab"),
	XO31(PPC_31_NABSO,	"nabso?", "ta"),
	XO31(PPC_31_DIVDO,	"divdo?", "tab"),
#undef	XO31

	{ PPC_HI6_59,	31, PPC_59_FSQRTS, "fsqrts?", "TB" },
	{ PPC_HI6_59,	31, PPC_59_FRES, "fres?", "TB" },
	{ PPC_HI6_59,	31, PPC_59_FMSUBS, "fmsubs?", "TACB" },
	{ PPC_HI6_59,	31, PPC_59_FNMSUBS, "fnmsubs?", "TACB" },
	{ PPC_HI6_59,	31, PPC_59_FNMADDS, "fnmadds?", "TACB" },

	{ PPC_HI6_63,	1023, PPC_63_FCTIW, "fctiw?", "TB" },
	{ PPC_HI6_63,	1023, PPC_63_FCMPO, "fcmpo", "fAB" },
	{ PPC_HI6_63,	1023, PPC_63_MTFSB1, "mtfsb1?", "n" },
	{ PPC_HI6_63,	1023, PPC_63_MCRFS, "mcrfs", "fF" },
	{ PPC_HI6_63,	1023, PPC_63_MTFSB0, "mtfsb0?", "n" },
	{ PPC_HI6_63,	1023, PPC_63_MTFSFI, "mtfsfi?", "fi" },
	{ PPC_HI6_63,	1023, PPC_63_FCTID, "fctid?", "TB" },
	{ PPC_HI6_63,	1023, PPC_63_FCTIDZ, "fctidz?", "TB" },
	{ PPC_HI6_63,	1023, PPC_63_FCFID, "fcfid?", "TB" },
	{ PPC_HI6_63,	31, PPC_63_FSQRT, "fsqrt?", "TB" },
	{ PPC_HI6_63,	31, PPC_63_FSEL, "fsel?", "TACB" },
	{ PPC_HI6_63,	31, PPC_63_FRSQRTE, "frsqrte?", "TB" },
	{ PPC_HI6_63,	31, PPC_63_FNMSUB, "fnmsub?", "TACB" },
	{ PPC_HI6_63,	31, PPC_63_FNMADD, "fnmadd?", "TACB" },
	{ 0, 0, 0, NULL, NULL }
};


/*
 *  ppc_disassemble_from_table():
 *
 *  Returns 1 if the instruction was found, and has been printed.
 */
static int ppc_disassemble_from_table(struct cpu *cpu, uint32_t iword)
{
	const struct ppc_disassembly *d = ppc_disassembly_table;
	const struct ppc_disassembly tlbwe = { PPC_HI6_31, 1023, PPC_31_TLBLD,
	    "tlbwe", "taN" };
	const int f6 = (iword >> 21) & 31, f11 = (iword >> 16) & 31;
	const int f16 = (iword >> 11) & 31, f21 = (iword >> 6) & 31;
	const char *c;
	int len;

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP && iword >> 26 == PPC_HI6_31 &&
	    ((iword >> 1) & 1023) == PPC_31_TLBLD)
		d = &tlbwe;
	else
		while (d->mnemonic != NULL && (d->hi6 != iword >> 26 ||
		    ((iword >> 1) & d->mask) != d->xo))
			d ++;
	if (d->mnemonic == NULL)
		return 0;

	len = strlen(d->mnemonic);
	if (d->mnemonic[len - 1] == '?')
		printf("%.*s%s", len - 1, d->mnemonic, iword & 1? "." : "");
	else
		printf("%s", d->mnemonic);

	for (c = d->format; *c != '\0'; c++) {
		printf("%s", c == d->format? "\t" : ",");
		switch (*c) {
		case 't': printf("r%i", f6); break;
		case 'a': printf("r%i", f11); break;
		case 'b': printf("r%i", f16); break;
		case 'T': printf("f%i", f6); break;
		case 'A': printf("f%i", f11); break;
		case 'B': printf("f%i", f16); break;
		case 'C': printf("f%i", f21); break;
		case 'v': printf("v%i", f6); break;
		case 'o': printf("%i(r%i)", (int16_t)iword, f11); break;
		case 's': printf("%i", (int16_t)iword); break;
		case 'n': printf("%i", f6); break;
		case 'N': printf("%i", f16); break;
		case 'S': printf("%i", f16 | (iword & 2) << 4); break;
		case 'M': printf("%i", f21 | (iword & 0x20)); break;
		case 'm': printf("%i", f21); break;
		case 'e': printf("%i", (iword >> 1) & 31); break;
		case 'f': printf("cr%i", f6 >> 2); break;
		case 'F': printf("cr%i", f11 >> 2); break;
		case 'i': printf("%i", f16 >> 1); break;
		case 'r': printf("%i", f11 & 15); break;
		case 'd': printf("dcr%i", f16 << 5 | f11); break;
		case 'D': printf("%i", f6 & 3); break;
		}
	}
	return 1;
}


/*
 *  ppc_cpu_disassemble_instr():
 *
 *  Convert an instruction word into human readable format, for instruction
 *  tracing.
 *
 *  If running is 1, cpu->pc should be the address of the instruction.
 *
 *  If running is 0, things that depend on the runtime environment (eg.
 *  register contents) will not be shown, and addr will be used instead of
 *  cpu->pc for relative addresses.
 */
int ppc_cpu_disassemble_instr(struct cpu *cpu, unsigned char *instr,
	int running, uint64_t dumpaddr)
{
	int hi6, xo, lev, rt, rs, ra, rb, imm, sh, me, rc, l_bit; //, oe_bit;
	int spr, aa_bit, lk_bit, bf, bh, bi, bo, mb, nb, bt, ba, bb, fpreg;
	int bfa, to, load, wlen, no_rb = 0;
	uint64_t offset, addr;
	uint32_t iword;
	const char *symbol, *mnem = "ERROR";
	int power = cpu->cd.ppc.mode == MODE_POWER;

	if (running)
		dumpaddr = cpu->pc;

	symbol = get_symbol_name(&cpu->machine->symbol_context,
	    dumpaddr, &offset);
	if (symbol != NULL && offset==0)
		printf("<%s>\n", symbol);

	if (cpu->machine->ncpus > 1 && running)
		printf("cpu%i: ", cpu->cpu_id);

	if (cpu->cd.ppc.bits == 32)
		printf("%08" PRIx32, (uint32_t) dumpaddr);
	else
		printf("%016" PRIx64, (uint64_t) dumpaddr);

	if (cpu->cd.ppc.bytelane_swap)
		iword = (uint32_t) instr[0] | ((uint32_t) instr[1] << 8) |
		    ((uint32_t) instr[2] << 16) | ((uint32_t) instr[3] << 24);
	else
		iword = ((uint32_t)instr[0] << 24) + (instr[1] << 16) +
		    (instr[2] << 8) + instr[3];

	printf(": %08" PRIx32, iword);

	cpu_print_pc_indicator_in_disassembly(cpu, running, dumpaddr);


	/*
	 *  Decode the instruction:
	 */

	hi6 = iword >> 26;

	if (ppc_disassemble_from_table(cpu, iword)) {
		printf("\n");
		return sizeof(iword);
	}

	switch (hi6) {
	case 0x4:
		printf("ALTIVEC TODO");
		/*  vxor etc  */
		break;
	case PPC_HI6_MULLI:
	case PPC_HI6_SUBFIC:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		switch (hi6) {
		case PPC_HI6_MULLI:
			mnem = power? "muli":"mulli";
			break;
		case PPC_HI6_SUBFIC:
			mnem = power? "sfi":"subfic";
			break;
		}
		printf("%s\tr%i,r%i,%i", mnem, rt, ra, imm);
		break;
	case PPC_HI6_CMPLI:
	case PPC_HI6_CMPI:
		bf = (iword >> 23) & 7;
		l_bit = (iword >> 21) & 1;
		ra = (iword >> 16) & 31;
		if (hi6 == PPC_HI6_CMPLI) {
			imm = iword & 0xffff;
			mnem = "cmpl";
		} else {
			imm = (int16_t)(iword & 0xffff);
			mnem = "cmp";
		}
		printf("%s%si\t", mnem, l_bit? "d" : "w");
		if (bf != 0)
			printf("cr%i,", bf);
		printf("r%i,%i", ra, imm);
		break;
	case PPC_HI6_ADDIC:
	case PPC_HI6_ADDIC_DOT:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		rc = hi6 == PPC_HI6_ADDIC_DOT;
		imm = (int16_t)(iword & 0xffff);
		mnem = power? "ai":"addic";
		if (imm < 0 && !power) {
			mnem = "subic";
			imm = -imm;
		}
		printf("%s%s\tr%i,r%i,%i", mnem, rc?".":"", rt, ra, imm);
		break;
	case PPC_HI6_ADDI:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		if (ra == 0)
			printf("li\tr%i,%i", rt, imm);
		else {
			mnem = power? "cal":"addi";
			if (imm < 0 && !power) {
				mnem = "subi";
				imm = -imm;
			}
			printf("%s\tr%i,r%i,%i", mnem, rt, ra, imm);
		}
		break;
	case PPC_HI6_ADDIS:
		rt = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		if (ra == 0)
			printf("lis\tr%i,%i", rt, imm);
		else
			printf("%s\tr%i,r%i,%i",
			    power? "cau":"addis", rt, ra, imm);
		break;
	case PPC_HI6_BC:
		aa_bit = (iword & 2) >> 1;
		lk_bit = iword & 1;
		bo = (iword >> 21) & 31;
		bi = (iword >> 16) & 31;
		/*  Sign-extend addr:  */
		addr = (int64_t)(int16_t)(iword & 0xfffc);
		printf("bc");
		if (lk_bit)
			printf("l");
		if (aa_bit)
			printf("a");
		else
			addr += dumpaddr;
		printf("\t%i,%i,", bo, bi);
		if (cpu->cd.ppc.bits == 32)
			addr &= 0xffffffff;
		if (cpu->cd.ppc.bits == 32)
			printf("0x%" PRIx32, (uint32_t) addr);
		else
			printf("0x%" PRIx64, (uint64_t) addr);
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    addr, &offset);
		if (symbol != NULL)
			printf("\t<%s>", symbol);
		break;
	case PPC_HI6_SC:
		lev = (iword >> 5) & 0x7f;
		printf("sc");
		if (lev != 0) {
			printf("\t%i", lev);
			if (lev > 1)
				printf(" (WARNING! reserved value)");
		}
		break;
	case PPC_HI6_B:
		aa_bit = (iword & 2) >> 1;
		lk_bit = iword & 1;
		/*  Sign-extend addr:  */
		addr = (int64_t)(int32_t)((iword & 0x03fffffc) << 6);
		addr = (int64_t)addr >> 6;
		printf("b");
		if (lk_bit)
			printf("l");
		if (aa_bit)
			printf("a");
		else
			addr += dumpaddr;
		if (cpu->cd.ppc.bits == 32)
			addr &= 0xffffffff;
		if (cpu->cd.ppc.bits == 32)
			printf("\t0x%" PRIx32, (uint32_t) addr);
		else
			printf("\t0x%" PRIx64, (uint64_t) addr);
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    addr, &offset);
		if (symbol != NULL)
			printf("\t<%s>", symbol);
		break;
	case PPC_HI6_19:
		xo = (iword >> 1) & 1023;
		switch (xo) {
		case PPC_19_MCRF:
			bf = (iword >> 23) & 7;
			bfa = (iword >> 18) & 7;
			printf("mcrf\tcr%i,cr%i", bf, bfa);
			break;
		case PPC_19_RFI:
			printf("rfi");
			break;
		case PPC_19_RFID:
			printf("rfid");
			break;
		case PPC_19_RFSVC:
			printf("rfsvc%s", power?"":"\t(INVALID for PowerPC)");
			break;
		case PPC_19_BCLR:
		case PPC_19_BCCTR:
			bo = (iword >> 21) & 31;
			bi = (iword >> 16) & 31;
			bh = (iword >> 11) & 3;
			lk_bit = iword & 1;
			switch (xo) {
			case PPC_19_BCLR:
				mnem = power? "bcr" : "bclr"; break;
			case PPC_19_BCCTR:
				mnem = power? "bcc" : "bcctr"; break;
			}
			printf("%s%s%s\t%i,%i,%i", mnem, lk_bit? "l" : "",
			    bh? (bh==3? "+" : (bh==2? "-" : "?")) : "",
			    bo, bi, bh);
			break;
		case PPC_19_ISYNC:
			printf("%s", power? "ics" : "isync");
			break;
		case PPC_19_CRAND:
		case PPC_19_CRXOR:
		case PPC_19_CROR:
		case PPC_19_CRNAND:
		case PPC_19_CRNOR:
		case PPC_19_CRANDC:
		case PPC_19_CREQV:
		case PPC_19_CRORC:
			bt = (iword >> 21) & 31;
			ba = (iword >> 16) & 31;
			bb = (iword >> 11) & 31;
			switch (xo) {
			case PPC_19_CRAND:	mnem = "crand"; break;
			case PPC_19_CRXOR:	mnem = "crxor"; break;
			case PPC_19_CROR:	mnem = "cror"; break;
			case PPC_19_CRNAND:	mnem = "crnand"; break;
			case PPC_19_CRNOR:	mnem = "crnor"; break;
			case PPC_19_CRANDC:	mnem = "crandc"; break;
			case PPC_19_CREQV:	mnem = "creqv"; break;
			case PPC_19_CRORC:	mnem = "crorc"; break;
			}
			printf("%s\t%i,%i,%i", mnem, bt, ba, bb);
			break;
		default:
			printf("unimplemented hi6_19, xo = 0x%x", xo);
		}
		break;
	case PPC_HI6_RLWNM:
	case PPC_HI6_RLWIMI:
	case PPC_HI6_RLWINM:
		rs = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		sh = (iword >> 11) & 31;	/*  actually rb for rlwnm  */
		mb = (iword >> 6) & 31;
		me = (iword >> 1) & 31;
		rc = iword & 1;
		switch (hi6) {
		case PPC_HI6_RLWNM:
			mnem = power? "rlnm" : "rlwnm"; break;
		case PPC_HI6_RLWIMI:
			mnem = power? "rlimi" : "rlwimi"; break;
		case PPC_HI6_RLWINM:
			mnem = power? "rlinm" : "rlwinm"; break;
		}
		printf("%s%s\tr%i,r%i,%s%i,%i,%i",
		    mnem, rc?".":"", ra, rs,
		    hi6 == PPC_HI6_RLWNM? "r" : "",
		    sh, mb, me);
		break;
	case PPC_HI6_ORI:
	case PPC_HI6_ORIS:
	case PPC_HI6_XORI:
	case PPC_HI6_XORIS:
	case PPC_HI6_ANDI_DOT:
	case PPC_HI6_ANDIS_DOT:
		rs = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = iword & 0xffff;
		switch (hi6) {
		case PPC_HI6_ORI:
			mnem = power? "oril":"ori";
			break;
		case PPC_HI6_ORIS:
			mnem = power? "oriu":"oris";
			break;
		case PPC_HI6_XORI:
			mnem = power? "xoril":"xori";
			break;
		case PPC_HI6_XORIS:
			mnem = power? "xoriu":"xoris";
			break;
		case PPC_HI6_ANDI_DOT:
			mnem = power? "andil.":"andi.";
			break;
		case PPC_HI6_ANDIS_DOT:
			mnem = power? "andiu.":"andis.";
			break;
		}
		if (hi6 == PPC_HI6_ORI && rs == 0 && ra == 0 && imm == 0)
			printf("nop");
		else
			printf("%s\tr%i,r%i,0x%04x", mnem, ra, rs, imm);
		break;
	case PPC_HI6_30:
		xo = (iword >> 2) & 7;
		switch (xo) {
		case PPC_30_RLDICL:
		case PPC_30_RLDICR:
		case PPC_30_RLDIMI:	/*  mb, not me  */
			mnem = NULL;
			switch (xo) {
			case PPC_30_RLDICL: mnem = "rldicl"; break;
			case PPC_30_RLDICR: mnem = "rldicr"; break;
			case PPC_30_RLDIMI: mnem = "rldimi"; break;
			}
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			sh = ((iword >> 11) & 31) | ((iword & 2) << 4);
			me = ((iword >> 6) & 31) | (iword & 0x20);
			rc = iword & 1;
			printf("%s%s\tr%i,r%i,%i,%i",
			    mnem, rc?".":"", ra, rs, sh, me);
			break;
		default:
			printf("unimplemented hi6_30, xo = 0x%x", xo);
		}
		break;
	case PPC_HI6_31:
		xo = (iword >> 1) & 1023;
		switch (xo) {

		case PPC_31_CMP:
		case PPC_31_CMPL:
			bf = (iword >> 23) & 7;
			l_bit = (iword >> 21) & 1;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			if (xo == PPC_31_CMPL)
				mnem = "cmpl";
			else
				mnem = "cmp";
			printf("%s%s\t", mnem, l_bit? "d" : "w");
			if (bf != 0)
				printf("cr%i,", bf);
			printf("r%i,r%i", ra, rb);
			break;
		case PPC_31_MFCR:
			rt = (iword >> 21) & 31;
			printf("mfcr\tr%i", rt);
			break;
		case PPC_31_MFMSR:
			rt = (iword >> 21) & 31;
			printf("mfmsr\tr%i", rt);
			break;
		case PPC_31_MTCRF:
			rs = (iword >> 21) & 31;
			mb = (iword >> 12) & 255;  /*  actually fxm, not mb  */
			printf("mtcrf\t%i,r%i", mb, rs);
			break;
		case PPC_31_MTMSR:
			rs = (iword >> 21) & 31;
			l_bit = (iword >> 16) & 1;
			printf("mtmsr\tr%i", rs);
			if (l_bit)
				printf(",%i", l_bit);
			break;
		case PPC_31_TW:
		case PPC_31_TD:
			to = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			switch (xo) {
			case PPC_31_TW: mnem = power? "t" : "tw"; break;
			case PPC_31_TD: mnem = "td"; break;
			}
			printf("%s\t%i,r%i,r%i", mnem, to, ra, rb);
			break;
		case PPC_31_LWARX:
		case PPC_31_LDARX:
		case PPC_31_LBZX:
		case PPC_31_LBZUX:
		case PPC_31_LHAX:
		case PPC_31_LHAUX:
		case PPC_31_LHZX:
		case PPC_31_LHZUX:
		case PPC_31_LWZX:
		case PPC_31_LWZUX:
		case PPC_31_LHBRX:
		case PPC_31_LWBRX:
		case PPC_31_LFDX:
		case PPC_31_LFSX:
		case PPC_31_STWCX_DOT:
		case PPC_31_STDCX_DOT:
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
		case PPC_31_STFSX:
			/*  rs for stores, rt for loads, actually  */
			load = 0; wlen = 0; fpreg = 0;
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			switch (xo) {
			case PPC_31_LWARX: wlen=4;load=1; mnem = "lwarx"; break;
			case PPC_31_LDARX: wlen=8;load=1; mnem = "ldarx"; break;
			case PPC_31_LBZX:  wlen=1;load=1; mnem = "lbzx"; break;
			case PPC_31_LBZUX: wlen=1;load=1; mnem = "lbzux"; break;
			case PPC_31_LHAX:  wlen=2;load=1; mnem = "lhax"; break;
			case PPC_31_LHAUX: wlen=2;load=1; mnem = "lhaux"; break;
			case PPC_31_LHZX:  wlen=2;load=1; mnem = "lhzx"; break;
			case PPC_31_LHZUX: wlen=2;load=1; mnem = "lhzux"; break;
			case PPC_31_LWZX:  wlen = 4; load = 1;
				mnem = power? "lx" : "lwzx";
				break;
			case PPC_31_LWZUX: wlen = 4; load = 1;
				mnem = power? "lux":"lwzux";
				break;
			case PPC_31_LFDX: fpreg = 1; wlen = 8; load = 1;
				mnem = "lfdx"; break;
			case PPC_31_LFSX: fpreg = 1; wlen = 4; load = 1;
				mnem = "lfsx"; break;
			case PPC_31_STWCX_DOT: wlen=4; mnem = "stwcx."; break;
			case PPC_31_STDCX_DOT: wlen=8; mnem = "stdcx."; break;
			case PPC_31_STBX:  wlen=1; mnem = "stbx"; break;
			case PPC_31_STBUX: wlen=1; mnem = "stbux"; break;
			case PPC_31_STHX:  wlen=2; mnem = "sthx"; break;
			case PPC_31_STHUX: wlen=2; mnem = "sthux"; break;
			case PPC_31_STWX:
				wlen = 4; mnem = power? "stx" : "stwx";
				break;
			case PPC_31_STWUX:
				wlen = 4; mnem = power? "stux" : "stwux";
				break;
			case PPC_31_STDX:  wlen = 8; mnem = "stdx"; break;
			case PPC_31_STDUX: wlen = 8; mnem = "stdux"; break;
			case PPC_31_LHBRX:  wlen = 2; mnem = "lhbrx"; break;
			case PPC_31_LWBRX:  wlen = 4; mnem = power?
					    "lbrx" : "lwbrx"; break;
			case PPC_31_STHBRX: wlen = 2; mnem = "sthbrx"; break;
			case PPC_31_STWBRX: wlen = 4; mnem = power?
					    "stbrx" : "stwbrx"; break;
			case PPC_31_STFDX: fpreg = 1; wlen = 8;
				mnem = "stfdx"; break;
			case PPC_31_STFSX: fpreg = 1; wlen = 4;
				mnem = "stfsx"; break;
			}
			printf("%s\t%s%i,r%i,r%i", mnem,
			    fpreg? "f" : "r", rs, ra, rb);
			if (!running)
				break;
			addr = (ra==0? 0 : cpu->cd.ppc.gpr[ra]) +
			    cpu->cd.ppc.gpr[rb];
			if (cpu->cd.ppc.bits == 32)
				addr &= 0xffffffff;
			symbol = get_symbol_name(&cpu->machine->symbol_context,
			    addr, &offset);
			if (symbol != NULL)
				printf(" \t<%s", symbol);
			else
				printf(" \t<0x%" PRIx64, (uint64_t) addr);
			if (wlen > 0 && !fpreg /* && !reverse */) {
				/*  TODO  */
			}
			printf(">");
			break;
		case PPC_31_NEG:
		case PPC_31_NEGO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			// oe_bit = (iword >> 10) & 1;
			rc = iword & 1;
			switch (xo) {
			case PPC_31_NEG:  mnem = "neg"; break;
			case PPC_31_NEGO: mnem = "nego"; break;
			}
			printf("%s%s\tr%i,r%i", mnem, rc? "." : "", rt, ra);
			break;
		case PPC_31_WRTEEI:
			printf("wrteei\t%i", iword & 0x8000? 1 : 0);
			break;
		case PPC_31_MTMSRD:
			/*  TODO: Just a guess based on MTMSR  */
			rs = (iword >> 21) & 31;
			l_bit = (iword >> 16) & 1;
			printf("mtmsrd\tr%i", rs);
			if (l_bit)
				printf(",%i", l_bit);
			break;
		case PPC_31_ADDZE:
		case PPC_31_ADDZEO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			// oe_bit = (iword >> 10) & 1;
			rc = iword & 1;
			switch (xo) {
			case PPC_31_ADDZE:
				mnem = power? "aze" : "addze";
				break;
			case PPC_31_ADDZEO:
				mnem = power? "azeo" : "addzeo";
				break;
			}
			printf("%s%s\tr%i,r%i", mnem, rc? "." : "", rt, ra);
			break;
		case PPC_31_MTSR:
		case PPC_31_MFSR:
			/*  Move to/from segment register  */
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 15;	/*  actually: sr  */
			switch (xo) {
			case PPC_31_MTSR:  mnem = "mtsr"; break;
			case PPC_31_MFSR:  mnem = "mfsr"; break;
			}
			printf("%s\tr%i,%i", mnem, rt, ra);
			break;
		case PPC_31_MTSRIN:
		case PPC_31_MFSRIN:
			/*  Move to/from segment register indirect  */
			rt = (iword >> 21) & 31;
			rb = (iword >> 11) & 31;
			switch (xo) {
			case PPC_31_MTSRIN:  mnem = "mtsrin"; break;
			case PPC_31_MFSRIN:  mnem = "mfsrin"; break;
			}
			printf("%s\tr%i,r%i", mnem, rt, rb);
			break;
		case PPC_31_ADDC:
		case PPC_31_ADDCO:
		case PPC_31_ADDE:
		case PPC_31_ADDEO:
		case PPC_31_ADDME:
		case PPC_31_ADDMEO:
		case PPC_31_ADD:
		case PPC_31_ADDO:
		case PPC_31_MULHW:
		case PPC_31_MULHWU:
		case PPC_31_MULLW:
		case PPC_31_MULLWO:
		case PPC_31_SUBF:
		case PPC_31_SUBFO:
		case PPC_31_SUBFC:
		case PPC_31_SUBFCO:
		case PPC_31_SUBFE:
		case PPC_31_SUBFEO:
		case PPC_31_SUBFME:
		case PPC_31_SUBFMEO:
		case PPC_31_SUBFZE:
		case PPC_31_SUBFZEO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			// oe_bit = (iword >> 10) & 1;
			rc = iword & 1;
			switch (xo) {
			case PPC_31_ADDC:
				mnem = power? "a" : "addc";
				break;
			case PPC_31_ADDCO:
				mnem = power? "ao" : "addco";
				break;
			case PPC_31_ADDE:
				mnem = power? "ae" : "adde";
				break;
			case PPC_31_ADDEO:
				mnem = power? "aeo" : "addeo";
				break;
			case PPC_31_ADDME:
				mnem = power? "ame" : "addme";
				no_rb = 1;
				break;
			case PPC_31_ADDMEO:
				mnem = power? "ameo" : "addmeo";
				no_rb = 1;
				break;
			case PPC_31_ADD:
				mnem = power? "cax" : "add";
				break;
			case PPC_31_ADDO:
				mnem = power? "caxo" : "addo";
				break;
			case PPC_31_MULHW:  mnem = "mulhw"; break;
			case PPC_31_MULHWU: mnem = "mulhwu"; break;
			case PPC_31_MULLW:
				mnem = power? "muls" : "mullw";
				break;
			case PPC_31_MULLWO:
				mnem = power? "mulso" : "mullwo";
				break;
			case PPC_31_SUBF:   mnem = "subf"; break;
			case PPC_31_SUBFO:  mnem = "subfo"; break;
			case PPC_31_SUBFC:
				mnem = power? "sf" : "subfc"; break;
			case PPC_31_SUBFCO:
				mnem = power? "sfo" : "subfco"; break;
			case PPC_31_SUBFE:
				mnem = power? "sfe" : "subfe"; break;
			case PPC_31_SUBFEO:
				mnem = power? "sfeo" : "subfeo"; break;
			case PPC_31_SUBFME:
				mnem = power? "sfme" : "subfme";
				no_rb = 1;
				break;
			case PPC_31_SUBFMEO:
				mnem = power? "sfmeo" : "subfmeo";
				no_rb = 1;
				break;
			case PPC_31_SUBFZE:
				mnem = power? "sfze" : "subfze";
				no_rb = 1;
				break;
			case PPC_31_SUBFZEO:
				mnem = power? "sfzeo" : "subfzeo";
				no_rb = 1;
				break;
			}
			printf("%s%s\tr%i,r%i", mnem, rc? "." : "", rt, ra);
			if (!no_rb)
				printf(",r%i", rb);
			break;
		case PPC_31_MFSPR:
			rt = (iword >> 21) & 31;
			spr = ((iword >> 6) & 0x3e0) + ((iword >> 16) & 31);
			switch (spr) {
			/*  Some very common ones:  */
			case 8:	   printf("mflr\tr%i", rt); break;
			case 9:	   printf("mfctr\tr%i", rt); break;
			default:printf("mfspr\tr%i,spr%i", rt, spr);
			}
			if (spr == 8 || spr == 9)
				printf("\t");
			printf("\t<%s%s", running? "read from " : "",
			    ppc_spr_names[spr]==NULL? "?" : ppc_spr_names[spr]);
			if (running) {
				if (cpu->cd.ppc.bits == 32)
					printf(": 0x%" PRIx32, (uint32_t)
					    cpu->cd.ppc.spr[spr]);
				else
					printf(": 0x%" PRIx64, (uint64_t)
					    cpu->cd.ppc.spr[spr]);
			}
			printf(">");
			break;
		case PPC_31_TLBIA:
			printf("tlbia");
			break;
		case PPC_31_SLBIA:
			printf("slbia");
			break;
		case PPC_31_TLBLD:
		case PPC_31_TLBLI:
			rb = (iword >> 11) & 31;
			printf("tlbl%s\tr%i", xo == PPC_31_TLBLD? "d" : "i", rb);
			break;
		case PPC_31_TLBIE:
			/*  TODO: what is ra? The IBM online docs didn't say  */
			ra = 0;
			rb = (iword >> 11) & 31;
			if (power)
				printf("tlbi\tr%i,r%i", ra, rb);
			else
				printf("tlbie\tr%i", rb);
			break;
		case PPC_31_TLBSYNC:
			printf("tlbsync");
			break;
		case PPC_31_MFTB:
			rt = (iword >> 21) & 31;
			spr = ((iword >> 6) & 0x3e0) + ((iword >> 16) & 31);
			printf("mftb%s\tr%i", spr==268? "" :
			    (spr==269? "u" : "?"), rt);
			break;
		case PPC_31_CNTLZW:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rc = iword & 1;
			mnem = power? "cntlz" : "cntlzw";
			printf("%s%s\tr%i,r%i", mnem, rc? "." : "", ra, rs);
			break;
		case PPC_31_CLF:	/*  POWER only  */
		case PPC_31_CLI:	/*  POWER only  */
		case PPC_31_DCLST:	/*  POWER only  */
		case PPC_31_DCBF:	/*  PowerPC only  */
		case PPC_31_DCBI:	/*  PowerPC only  */
		case PPC_31_DCBST:	/*  PowerPC only  */
		case PPC_31_DCBTST:	/*  PowerPC only  */
		case PPC_31_DCBT:	/*  PowerPC only  */
		case PPC_31_ICBI:	/*  PowerPC only  */
		case PPC_31_DCBZ:	/*  POWER/PowerPC  */
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			switch (xo) {
			case PPC_31_CLF:   mnem = "clf"; break;
			case PPC_31_CLI:   mnem = "cli"; break;
			case PPC_31_DCLST: mnem = "dclst"; break;
			case PPC_31_DCBF:  mnem = "dcbf"; break;
			case PPC_31_DCBI:  mnem = "dcbi"; break;
			case PPC_31_DCBST: mnem = "dcbst"; break;
			case PPC_31_DCBTST:mnem = "dcbtst"; break;
			case PPC_31_DCBT:  mnem = "dcbt"; break;
			case PPC_31_ICBI:  mnem = "icbi"; break;
			case PPC_31_DCBZ:  mnem = power ?
					   "dclz" : "dcbz"; break;
			}
			printf("%s\tr%i,r%i", mnem, ra, rb);
			break;
		case PPC_31_SLW:
		case PPC_31_SLD:
		case PPC_31_SRAW:
		case PPC_31_SRW:
		case PPC_31_AND:
		case PPC_31_ANDC:
		case PPC_31_NOR:
		case PPC_31_EQV:
		case PPC_31_OR:
		case PPC_31_ORC:
		case PPC_31_XOR:
		case PPC_31_NAND:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			if (rs == rb && xo == PPC_31_OR)
				printf("mr%s\tr%i,r%i", rc? "." : "", ra, rs);
			else {
				switch (xo) {
				case PPC_31_SLW:  mnem =
					power? "sl" : "slw"; break;
				case PPC_31_SLD:  mnem = "sld"; break;
				case PPC_31_SRAW:  mnem =
					power? "sra" : "sraw"; break;
				case PPC_31_SRW:  mnem =
					power? "sr" : "srw"; break;
				case PPC_31_AND:  mnem = "and"; break;
				case PPC_31_NAND: mnem = "nand"; break;
				case PPC_31_ANDC: mnem = "andc"; break;
				case PPC_31_NOR:  mnem = "nor"; break;
				case PPC_31_EQV:  mnem = "eqv"; break;
				case PPC_31_OR:   mnem = "or"; break;
				case PPC_31_ORC:  mnem = "orc"; break;
				case PPC_31_XOR:  mnem = "xor"; break;
				}
				printf("%s%s\tr%i,r%i,r%i", mnem,
				    rc? "." : "", ra, rs, rb);
			}
			break;
		case PPC_31_DCCCI:
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			printf("dccci\tr%i,r%i", ra, rb);
			break;
		case PPC_31_ICCCI:
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			printf("iccci\tr%i,r%i", ra, rb);
			break;
		case PPC_31_DIVW:
		case PPC_31_DIVWO:
		case PPC_31_DIVWU:
		case PPC_31_DIVWUO:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			// oe_bit = (iword >> 10) & 1;
			rc = iword & 1;
			switch (xo) {
			case PPC_31_DIVWU:  mnem = "divwu"; break;
			case PPC_31_DIVWUO: mnem = "divwuo"; break;
			case PPC_31_DIVW:   mnem = "divw"; break;
			case PPC_31_DIVWO:  mnem = "divwo"; break;
			}
			printf("%s%s\tr%i,r%i,r%i", mnem, rc? "." : "",
			    rt, ra, rb);
			break;
		case PPC_31_MTSPR:
			rs = (iword >> 21) & 31;
			spr = ((iword >> 6) & 0x3e0) + ((iword >> 16) & 31);
			switch (spr) {
			/*  Some very common ones:  */
			case 8:	   printf("mtlr\tr%i", rs); break;
			case 9:	   printf("mtctr\tr%i", rs); break;
			default:printf("mtspr\tspr%i,r%i", spr, rs);
			}
			if (spr == 8 || spr == 9)
				printf("\t");
			printf("\t<%s%s", running? "write to " : "",
			    ppc_spr_names[spr]==NULL? "?" : ppc_spr_names[spr]);
			if (running) {
				if (cpu->cd.ppc.bits == 32)
					printf(": 0x%" PRIx32, (uint32_t)
					    cpu->cd.ppc.gpr[rs]);
				else
					printf(": 0x%" PRIx64, (uint64_t)
					    cpu->cd.ppc.gpr[rs]);
			}
			printf(">");
			break;
		case PPC_31_SYNC:
			printf("%s", power? "dcs" : "sync");
			break;
		case PPC_31_LSWI:
		case PPC_31_STSWI:
			rs = (iword >> 21) & 31;	/*  lwsi uses rt  */
			ra = (iword >> 16) & 31;
			nb = (iword >> 11) & 31;
			switch (xo) {
			case PPC_31_LSWI:
				mnem = power? "lsi" : "lswi"; break;
			case PPC_31_STSWI:
				mnem = power? "stsi" : "stswi"; break;
			}
			printf("%s\tr%i,r%i,%i", mnem, rs, ra, nb);
			break;
		case PPC_31_SRAWI:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			sh = (iword >> 11) & 31;
			rc = iword & 1;
			mnem = power? "srai" : "srawi";
			printf("%s%s\tr%i,r%i,%i", mnem,
			    rc? "." : "", ra, rs, sh);
			break;
		case PPC_31_DSSALL:
			printf("dssall");
			break;
		case PPC_31_EIEIO:
			printf("%s", power? "eieio?" : "eieio");
			break;
		case PPC_31_EXTSB:
		case PPC_31_EXTSH:
		case PPC_31_EXTSW:
			rs = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rc = iword & 1;
			switch (xo) {
			case PPC_31_EXTSB:
				mnem = power? "exts" : "extsb";
				break;
			case PPC_31_EXTSH:
				mnem = "extsh";
				break;
			case PPC_31_EXTSW:
				mnem = "extsw";
				break;
			}
			printf("%s%s\tr%i,r%i", mnem, rc? "." : "", ra, rs);
			break;
		case PPC_31_LVX:
		case PPC_31_LVXL:
		case PPC_31_STVX:
		case PPC_31_STVXL:
			rs = (iword >> 21) & 31;	/*  vs for stores,  */
			ra = (iword >> 16) & 31;	/*  rs=vl for loads  */
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			switch (xo) {
			case PPC_31_LVX:   mnem = "lvx";  break;
			case PPC_31_LVXL:  mnem = "lvxl"; break;
			case PPC_31_STVX:  mnem = "stvx";  break;
			case PPC_31_STVXL: mnem = "stvxl"; break;
			}
			printf("%s%s\tv%i,r%i,r%i", mnem, rc? "." : "",
			    rs, ra, rb);
			break;
		default:
			printf("unimplemented hi6_31, xo = 0x%x", xo);
		}
		break;
	case PPC_HI6_LD:
	case PPC_HI6_LWZ:
	case PPC_HI6_LWZU:
	case PPC_HI6_LHZ:
	case PPC_HI6_LHZU:
	case PPC_HI6_LHA:
	case PPC_HI6_LHAU:
	case PPC_HI6_LBZ:
	case PPC_HI6_LBZU:
	case PPC_HI6_LFD:
	case PPC_HI6_LFS:
	case PPC_HI6_LMW:
	case PPC_HI6_STD:
	case PPC_HI6_STW:
	case PPC_HI6_STWU:
	case PPC_HI6_STH:
	case PPC_HI6_STHU:
	case PPC_HI6_STB:
	case PPC_HI6_STBU:
	case PPC_HI6_STMW:
	case PPC_HI6_STFD:
	case PPC_HI6_STFS:
		/*  NOTE: Loads use rt, not rs, but are otherwise similar
		    to stores  */
		load = 0; wlen = 0;
		rs = (iword >> 21) & 31;
		ra = (iword >> 16) & 31;
		imm = (int16_t)(iword & 0xffff);
		fpreg = 0;
		switch (hi6) {
		case PPC_HI6_LD:  load=1; wlen = 8; mnem = "ld";
			if ((iword & 3) == 1)
				mnem = "ldu";
			else if ((iword & 3) == 2) {
				mnem = "lwa"; wlen = 4;
			}
			imm &= ~3; break;
		case PPC_HI6_LWZ:  load=1; wlen = 4;
			mnem = power? "l" : "lwz"; break;
		case PPC_HI6_LWZU: load=1; wlen = 4;
			mnem = power? "lu" : "lwzu"; break;
		case PPC_HI6_LHZ:  load=1; wlen = 2;
			mnem = "lhz"; break;
		case PPC_HI6_LHZU: load=1; wlen = 2;
			mnem = "lhzu"; break;
		case PPC_HI6_LHA:  load=2; wlen = 2;
			mnem = "lha"; break;
		case PPC_HI6_LHAU: load=2; wlen = 2;
			mnem = "lhau"; break;
		case PPC_HI6_LBZ:  load=1; wlen = 1;
			mnem = "lbz"; break;
		case PPC_HI6_LBZU: load=1; wlen = 1;
			mnem = "lbzu"; break;
		case PPC_HI6_LFD:  load=1; fpreg=1; wlen=8; mnem = "lfd"; break;
		case PPC_HI6_LFS:  load=1; fpreg=1; wlen=4; mnem = "lfs"; break;
		case PPC_HI6_STD:  wlen=8;
			mnem = (iword & 3) == 1? "stdu" : "std";
			imm &= ~3; break;
		case PPC_HI6_STW:  wlen=4; mnem = power? "st" : "stw"; break;
		case PPC_HI6_STWU: wlen=4; mnem = power? "stu" : "stwu"; break;
		case PPC_HI6_STH:  wlen=2; mnem = "sth"; break;
		case PPC_HI6_STHU: wlen=2; mnem = "sthu"; break;
		case PPC_HI6_STB:  wlen=1; mnem = "stb"; break;
		case PPC_HI6_STBU: wlen=1; mnem = "stbu"; break;
		case PPC_HI6_LMW:  load=1; mnem = power? "lm" : "lmw"; break;
		case PPC_HI6_STMW: mnem = power? "stm" : "stmw"; break;
		case PPC_HI6_STFD: fpreg=1; wlen=8; mnem = "stfd"; break;
		case PPC_HI6_STFS: fpreg=1; wlen=4; mnem = "stfs"; break;
		}
		printf("%s\t", mnem);
		if (fpreg)
			printf("f");
		else
			printf("r");
		printf("%i,%i(r%i)", rs, imm, ra);
		if (!running)
			break;
		addr = (ra==0? 0 : cpu->cd.ppc.gpr[ra]) + imm;
		if (cpu->cd.ppc.bits == 32)
			addr &= 0xffffffff;
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    addr, &offset);
		if (symbol != NULL)
			printf(" \t<%s", symbol);
		else
			printf(" \t<0x%" PRIx64, (uint64_t) addr);
		if (wlen > 0 && load && wlen > 0) {
			unsigned char tw[8];
			uint64_t tdata = 0;
			int byte_swap, addr_xor;
			int i, res;
			ppc_le_data_params(cpu, wlen, &byte_swap, &addr_xor);
			res = cpu->memory_rw(cpu, cpu->mem,
			    addr ^ (uint64_t) addr_xor, tw,
			    wlen, MEM_READ, NO_EXCEPTIONS);
			if (res) {
				if (byte_swap)
					for (i=0; i<wlen; i++) {
						tdata <<= 8;
						tdata |= tw[wlen-1-i];
					}
				else
					for (i=0; i<wlen; i++) {
						tdata <<= 8;
						tdata |= tw[i];
					}
				printf(": ");
				if (wlen >= 4) {
					symbol = get_symbol_name(&cpu->machine->
					    symbol_context, tdata, &offset);
					if (symbol != NULL)
						printf("%s", symbol);
					else
						printf("0x%" PRIx64,
						    (uint64_t) tdata);
				} else {
					/*  TODO: if load==2, then this is
					    a _signed_ load.  */
					printf("0x%" PRIx64, (uint64_t) tdata);
				}
			} else
				printf(": unreadable");
		}
		if (wlen > 0 && !load && wlen > 0) {
			int64_t tdata = 0;
			int i;
			for (i=0; i<wlen; i++)
				tdata |= (cpu->cd.ppc.gpr[rs] &
				    ((uint64_t)0xff << (i*8)));
			printf(": ");
			if (wlen >= 4) {
				symbol = get_symbol_name(&cpu->machine->
				    symbol_context, tdata, &offset);
				if (symbol != NULL)
					printf("%s", symbol);
				else
					printf("0x%" PRIx64, (uint64_t) tdata);
			} else {
				if (tdata > -256 && tdata < 256)
					printf("%i", (int)tdata);
				else
					printf("0x%" PRIx64, (uint64_t) tdata);
			}
		}
		printf(">");
		break;
	case PPC_HI6_59:
		xo = (iword >> 1) & 1023;
		/*  NOTE: Some floating point instructions only use the
		    lowest 5 bits of xo, some use all 10 bits!  */
		switch (xo & 31) {
		case PPC_59_FDIVS:
		case PPC_59_FSUBS:
		case PPC_59_FADDS:
		case PPC_59_FMULS:
		case PPC_59_FMADDS:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rs = (iword >>  6) & 31;	/*  actually frc  */
			rc = iword & 1;
			switch (xo & 31) {
			case PPC_59_FDIVS:	mnem = "fdivs"; break;
			case PPC_59_FSUBS:	mnem = "fsubs"; break;
			case PPC_59_FADDS:	mnem = "fadds"; break;
			case PPC_59_FMULS:	mnem = "fmuls"; break;
			case PPC_59_FMADDS:	mnem = "fmadds"; break;
			}
			printf("%s%s\t", mnem, rc? "." : "");
			switch (xo & 31) {
			case PPC_59_FMULS:
				printf("f%i,f%i,f%i", rt, ra, rs);
				break;
			case PPC_59_FMADDS:
				printf("f%i,f%i,f%i,f%i", rt, ra, rs, rb);
				break;
			default:printf("f%i,f%i,f%i", rt, ra, rb);
			}
			break;
		default:/*  TODO: similar to hi6_63  */
			printf("unimplemented hi6_59, xo = 0x%x", xo);
		}
		break;
	case PPC_HI6_63:
		xo = (iword >> 1) & 1023;
		/*  NOTE: Some floating point instructions only use the
		    lowest 5 bits of xo, some use all 10 bits!  */
		switch (xo & 31) {
		case PPC_63_FDIV:
		case PPC_63_FSUB:
		case PPC_63_FADD:
		case PPC_63_FMUL:
		case PPC_63_FMSUB:
		case PPC_63_FMADD:
			rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rs = (iword >>  6) & 31;	/*  actually frc  */
			rc = iword & 1;
			switch (xo & 31) {
			case PPC_63_FDIV:
				mnem = power? "fd" : "fdiv"; break;
			case PPC_63_FSUB:
				mnem = power? "fs" : "fsub"; break;
			case PPC_63_FADD:
				mnem = power? "fa" : "fadd"; break;
			case PPC_63_FMUL:
				mnem = power? "fm" : "fmul"; break;
			case PPC_63_FMSUB:
				mnem = power? "fms" : "fmsub"; break;
			case PPC_63_FMADD:
				mnem = power? "fma" : "fmadd"; break;
			}
			printf("%s%s\t", mnem, rc? "." : "");
			switch (xo & 31) {
			case PPC_63_FMUL:
				printf("f%i,f%i,f%i", rt, ra, rs);
				break;
			case PPC_63_FMSUB:
			case PPC_63_FMADD:
				printf("f%i,f%i,f%i,f%i", rt, ra, rs, rb);
				break;
			default:printf("f%i,f%i,f%i", rt, ra, rb);
			}
			break;
		default:rt = (iword >> 21) & 31;
			ra = (iword >> 16) & 31;
			rb = (iword >> 11) & 31;
			rc = iword & 1;
			switch (xo) {
			case PPC_63_FCMPU:
			case PPC_63_FRSP:
			case PPC_63_FCTIWZ:
			case PPC_63_FNEG:
			case PPC_63_FMR:
			case PPC_63_FNABS:
			case PPC_63_FABS:
				switch (xo) {
				case PPC_63_FCMPU:	mnem = "fcmpu"; break;
				case PPC_63_FCTIWZ:
					mnem = power? "fcirz" : "fctiwz"; break;
				case PPC_63_FRSP:	mnem = "frsp"; break;
				case PPC_63_FNEG:	mnem = "fneg"; break;
				case PPC_63_FMR:	mnem = "fmr"; break;
				case PPC_63_FNABS:	mnem = "fnabs"; break;
				case PPC_63_FABS:	mnem = "fabs"; break;
				}
				printf("%s%s\t", mnem, rc? "." : "");
				switch (xo) {
				case PPC_63_FCMPU:
					printf("%i,f%i,f%i", rt >> 2, ra, rb);
					break;
				case PPC_63_FCTIWZ:
				case PPC_63_FRSP:
				case PPC_63_FNEG:
				case PPC_63_FMR:
				case PPC_63_FNABS:
				case PPC_63_FABS:
					printf("f%i,f%i", rt, rb);
					break;
				default:printf("f%i,f%i,f%i", rt, ra, rb);
				}
				break;
			case PPC_63_MFFS:
				printf("mffs%s\tf%i", rc?".":"", rt);
				break;
			case PPC_63_MTFSF:
				ra = (iword >> 17) & 255;	/*  flm  */
				printf("mtfsf%s\t0x%02x,f%i", rc?".":"", ra, rb);
				break;
			default:printf("unimplemented hi6_63, xo = 0x%x", xo);
			}
		}
		break;
	default:
		/*  TODO  */
		printf("unimplemented hi6 = 0x%02x", hi6);
	}

	printf("\n");
	return sizeof(iword);
}


/*
 *  debug_spr_usage():
 *
 *  Helper function. To speed up overall development speed of the emulator,
 *  all SPR accesses are allowed. This function causes unknown/unimplemented
 *  SPRs to give a warning.
 */
static void debug_spr_usage(uint64_t pc, int spr)
{
	static uint32_t spr_used[1024 / sizeof(uint32_t)];
	static int initialized = 0;

	if (!initialized) {
		memset(spr_used, 0, sizeof(spr_used));
		initialized = 1;
	}

	spr &= 1023;
	if (spr_used[spr >> 2] & (1 << (spr & 3)))
		return;

	switch (spr) {
	/*  Known/implemented SPRs:  */
	case SPR_XER:
	case SPR_LR:
	case SPR_CTR:
	case SPR_DSISR:
	case SPR_DAR:
	case SPR_DEC:
	case SPR_SDR1:
	case SPR_SRR0:
	case SPR_SRR1:
	case SPR_SPRG0:
	case SPR_SPRG1:
	case SPR_SPRG2:
	case SPR_SPRG3:
	case SPR_PVR:
	case SPR_DMISS:
	case SPR_DCMP:
	case SPR_HASH1:
	case SPR_HASH2:
	case SPR_IMISS:
	case SPR_ICMP:
	case SPR_DBSR:
	case SPR_PIR:
	case SPR_RTCU_R:
	case SPR_RTCL_R:
	case SPR_RTCU_W:
	case SPR_RTCL_W:
	case SPR_TSR:
	case SPR_TCR:
	case SPR_PIT:
		break;
	default:if (spr >= SPR_IBAT0U && spr <= SPR_DBAT3L) {
			break;
		} else
			debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ using UNIMPLEMENTED spr %i (%s), pc = "
			    "0x%" PRIx64" ]", spr, ppc_spr_names[spr] == NULL?
			    "UNKNOWN" : ppc_spr_names[spr], (uint64_t) pc);
	}

	spr_used[spr >> 2] |= (1 << (spr & 3));
}


/*
 *  update_cr0():
 *
 *  Sets the top 4 bits of the CR register.
 *
 *  A 64-bit CPU in 32-bit mode compares only the low 32 bits of the value with
 *  zero. (PowerPC Programming Environments Manual, 64-bit edition, 4.1.2 and
 *  4.2.1.1.)
 */
void update_cr0(struct cpu *cpu, uint64_t value)
{
	int c;

	if (cpu->cd.ppc.bits == 64 && cpu->cd.ppc.msr & PPC_MSR_SF) {
		if ((int64_t)value < 0)
			c = 8;
		else if ((int64_t)value > 0)
			c = 4;
		else
			c = 2;
	} else {
		if ((int32_t)value < 0)
			c = 8;
		else if ((int32_t)value > 0)
			c = 4;
		else
			c = 2;
	}

	/*  SO bit, copied from XER:  */
	c |= ((cpu->cd.ppc.spr[SPR_XER] >> 31) & 1);

	cpu->cd.ppc.cr &= ~((uint32_t)0xf << 28);
	cpu->cd.ppc.cr |= ((uint32_t)c << 28);
}


#include "memory_ppc.c"
#include "cpu_ppc_fp.c"


#include "tmp_ppc_tail.c"


/*
 *  ppc_request_dec_interrupt():
 *
 *  Called when the top bit of DEC has changed from 0 to 1. Interrupts are taken
 *  between runs, so end this one soon (after the 120 instructions which are run at a
 *  time).
 */
void ppc_request_dec_interrupt(struct cpu *cpu)
{
	if (cpu->cd.ppc.cpu_type.flags & PPC_NO_DEC)
		return;
	cpu->cd.ppc.dec_intr_pending = 1;
	if (cpu->dyntrans_chunk > cpu->n_translated_instrs + 120)
		cpu->dyntrans_chunk = cpu->n_translated_instrs + 120;
}


/*
 *  ppc_timer_hz():
 *
 *  The speed of DEC and the time base, or 0 if they count instructions. They count
 *  instructions if the machine's speed isn't known (emulated_hz), or if all of its time
 *  is counted in instructions (realtime_hz). Then the host's speed doesn't matter.
 *
 *  601: They always run at 1 GHz, see ppc_timers().
 *
 *  On real machines, the speed depends on the bus, not on the CPU, and the guest must
 *  get the one which it expects: with Open Firmware, that is "timebase-frequency", see
 *  promemul/of.c, and NetBSD/prep gets emulated_hz in its boot information. Otherwise,
 *  it is the speed of the bus divided by 4: 33 MHz in the board data of the MVME1600
 *  (devices/dev_nvram.c), and 66.66 MHz on the PM/PPC (devices/dev_pmppc.c), and in what
 *  the firmware of the RS/6000 model 860 tells AIX.
 *
 *  RS/6000 model 850: They count instructions. OS/2's video server has a race: it asks
 *  for its adapter, and then waits for the answer, which is lost if a timer interrupt
 *  comes in between. The emulator runs few instructions per interrupt, compared to the
 *  real machine. If these come at random times, then up to a third of all boots hang
 *  there; if they depend only on the number of instructions, then none does.
 *
 *  405: XXX They always count instructions, as do its other timers. No machine with a
 *  known speed has one.
 */
static uint32_t ppc_timer_hz(struct cpu *cpu)
{
	struct machine *machine = cpu->machine;
	uint32_t hz = machine->emulated_hz;

	if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP || machine->realtime_hz != 0)
		return 0;

	switch (machine->machine_type) {
	case MACHINE_MACPPC:
		hz /= 4;
		break;
	case MACHINE_MVMEPPC:
		if (machine->machine_subtype == MACHINE_MVMEPPC_1600)
			hz = 33000000 / 4;
		break;
	case MACHINE_PMPPC:
		hz = 66666666 / 4;
		break;
	case MACHINE_PREP:
		if (machine->machine_subtype == MACHINE_PREP_IBM850)
			hz = 0;
		if (machine->machine_subtype == MACHINE_PREP_IBM860)
			hz = 66666666 / 4;
		break;
	}

	return hz != 0 && cpu->cd.ppc.cpu_type.flags & PPC_601 ? 1000000000 : hz;
}


/*
 *  ppc_timers_advance():
 *
 *  DEC and the time base count n ticks. TBL and TBU are 32 bits each, with a carry from
 *  TBL to TBU. (PowerPC Programming Environments Manual, 32-bit edition, 2.2 and
 *  2.3.13.) Then there are the timers which only some CPUs have.
 *
 *  601: RTCU counts seconds, and RTCL nanoseconds. DEC runs at the same rate as RTCL.
 *  (PowerPC 601 User's Manual, 2.2.5.3 and 2.3.3.5.) So one tick, which is one unit of
 *  DEC in the emulator, is one nanosecond. RTCL is kept with its low bits, which the
 *  guest can't see.
 *
 *  XXX guess: if RTCL has been set to a billion or more, then the next second also
 *  starts at once.
 *
 *  405: See above.
 */
static void ppc_timers_advance(struct cpu *cpu, uint32_t n)
{
	uint64_t *spr = cpu->cd.ppc.spr;
	uint32_t old = spr[SPR_DEC];

	spr[SPR_DEC] = (uint32_t) (old - n);
	if ((old >> 31) == 0 && (spr[SPR_DEC] >> 31) == 1)
		ppc_request_dec_interrupt(cpu);

	old = spr[SPR_TBL];
	spr[SPR_TBL] = (uint32_t) (old + n);
	if (spr[SPR_TBL] < old)
		spr[SPR_TBU] = (uint32_t) (spr[SPR_TBU] + 1);

	if (cpu->cd.ppc.cpu_type.flags & PPC_601) {
		spr[SPR_RTCL_W] += n;
		while (spr[SPR_RTCL_W] >= 1000000000) {
			spr[SPR_RTCL_W] -= 1000000000;
			spr[SPR_RTCU_W] = (uint32_t) (spr[SPR_RTCU_W] + 1);
		}
	} else if (cpu->cd.ppc.cpu_type.flags & PPC_NOFP)
		ppc405_timers(cpu, n);
}


/*
 *  ppc_timers_update():
 *
 *  Where the speed of the timers is known, they follow the host's clock. This is the
 *  only place where they get the time from, so DEC, the time base, RTCU, and RTCL always
 *  agree. It is called after each run of the CPU, and when the guest reads or writes one
 *  of them. Returns false if the timers count instructions; then this does nothing.
 *
 *  The host may be busy, and not run the emulator for some time. The timers stop when DEC
 *  passes zero then, and catch up at twice their speed afterwards. So the guest doesn't
 *  see DEC far below zero in the interrupt's handler: if it adds its period to DEC, and
 *  DEC is still negative after that, then the next interrupt comes only when DEC has
 *  gone all the way around. And an interrupt doesn't follow the previous one at once. If
 *  the guest is more than 100 ms behind, then the host is too slow for it, and the
 *  timers get the rest at once.
 */
bool ppc_timers_update(struct cpu *cpu)
{
	uint32_t hz = ppc_timer_hz(cpu);
	uint32_t dec = cpu->cd.ppc.spr[SPR_DEC];
	int64_t *behind = &cpu->cd.ppc.timers_behind, now, us, n = 0;
	struct timeval tv;

	if (hz == 0)
		return false;

	/*  (Not clock_gettime(), which on Windows needs winpthread.)  */
	gettimeofday(&tv, NULL);
	now = (int64_t) tv.tv_sec * 1000000 + tv.tv_usec;
	us = now - cpu->cd.ppc.timers_updated;
	cpu->cd.ppc.timers_updated = now;

	/*  The CPU runs much more often than once per second. If it didn't, the
	    emulator was paused, or the host's clock was changed.  */
	if (us > 0 && us <= 1000000) {
		uint64_t t = (uint64_t) us * hz + cpu->cd.ppc.timers_remainder;
		n = t / 1000000;
		cpu->cd.ppc.timers_remainder = t % 1000000;
	}

	*behind += n;
	n *= 2;
	if (n > *behind || *behind > hz / 10)
		n = *behind;
	if ((dec >> 31) == 0 && n > (int64_t) dec + 1)
		n = (int64_t) dec + 1;
	if (n > 0x7fffffff)
		n = 0x7fffffff;
	*behind -= n;

	ppc_timers_advance(cpu, n);
	return true;
}


/*
 *  ppc_timers():
 *
 *  Called when n instructions have been executed.
 */
static void ppc_timers(struct cpu *cpu, int n)
{
	if (!ppc_timers_update(cpu))
		ppc_timers_advance(cpu, n);
}


/*
 *  run_or_trace():
 *
 *  This is cpu->run_instr. While a trace bit is set in the MSR, the instructions
 *  are executed one at a time, by instr(trace). ("run" ends before that, or
 *  starts it itself, if a trace bit is set while it runs.)
 */
static int run_or_trace(struct cpu *cpu, int (*run)(struct cpu *),
	void (*trace)(struct cpu *, struct ppc_instr_call *))
{
	uint64_t trace_bits;
	uint32_t iword;
	int n = 0;

	/*  ("run" does the same for the other interrupts.)  */
	if (!single_step)
		ppc405_timer_interrupt(cpu);

	cpu->wants_to_idle = false;
	if (ppc405_is_waiting(cpu)) {
		if (single_step || !cpu->cd.ppc.irq_asserted ||
		    !(cpu->cd.ppc.msr & PPC_MSR_EE)) {
			n = ppc405_wait(cpu);
			ppc_timers(cpu, n);
			return n;
		}
		ppc_exception(cpu, PPC_EXCEPTION_EI);
	}

	trace_bits = ppc_trace_bits(cpu);
	if (trace_bits == 0) {
		n = run(cpu);
		ppc_timers(cpu, n);
		return n;
	}

	if (single_step || cpu->machine->instruction_trace ||
	    cpu->machine->register_dump) {
		/*  "run" executes only one instruction now:  */
		iword = ppc_iword_at_pc(cpu);
		cpu->cd.ppc.exception_taken = 0;
		ppc405_debug_before(cpu, iword);
		n = run(cpu);
		if (!cpu->cd.ppc.exception_taken && cpu->running)
			ppc_trace_exception(cpu, iword, trace_bits);
		ppc_timers(cpu, n);
		return n;
	}

	/*  Interrupts have priority. "run" starts with them.  */
	if (cpu->cd.ppc.msr & PPC_MSR_EE && (cpu->cd.ppc.dec_intr_pending ||
	    cpu->cd.ppc.irq_asserted)) {
		n = run(cpu);
		ppc_timers(cpu, n);
		return n;
	}

	/*  SE causes an exception after the first instruction, but with BE, there
	    may be many until the next branch. Stop early for a device event, like
	    "run".  */
	cpu->n_translated_instrs = 0;
	cpu->dyntrans_chunk = 100;
	if (cpu->machine->events.n > 0) {
		int64_t left = (int64_t) (cpu->machine->events.next -
		    cpu->ninstrs);
		if (left < cpu->dyntrans_chunk)
			cpu->dyntrans_chunk = left < 1 ? 1 : left;
	}
	do {
		trace(cpu, NULL);
		n ++;
	} while (n < cpu->dyntrans_chunk && cpu->running &&
	    ppc_trace_bits(cpu) != 0 && !ppc405_is_waiting(cpu));

	ppc_timers(cpu, n);
	cpu->ninstrs += n;
	cpu->n_translated_instrs = 0;
	return n;
}
static int ppc_run_or_trace(struct cpu *cpu)
{
	return run_or_trace(cpu, ppc_run_instr, ppc_instr_trace);
}
static int ppc32_run_or_trace(struct cpu *cpu)
{
	return run_or_trace(cpu, ppc32_run_instr, ppc32_instr_trace);
}
