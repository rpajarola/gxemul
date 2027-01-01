/*
 *  Copyright (C) 2003-2021  Anders Gavare.  All rights reserved.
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
 *  MIPS core CPU emulation.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <ctype.h>
#include <unistd.h>

#include "../../config.h"

#include "arcbios.h"
#include "cop0.h"
#include "cpu.h"
#include "control.h"
#include "cpu_mips.h"
#include "debugger.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "mips_cpu_types.h"
#include "opcodes_mips.h"
#include "settings.h"
#include "symbol.h"


static const char *exception_names[] = EXCEPTION_NAMES;

static const char *hi6_names[] = HI6_NAMES;
static const char *regimm_names[] = REGIMM_NAMES;
static const char *special_names[] = SPECIAL_NAMES;
static const char *special_rot_names[] = SPECIAL_ROT_NAMES;
static const char *special2_names[] = SPECIAL2_NAMES;
static const char *mmi_names[] = MMI_NAMES;
static const char *mmi0_names[] = MMI0_NAMES;
static const char *mmi1_names[] = MMI1_NAMES;
static const char *mmi2_names[] = MMI2_NAMES;
static const char *mmi3_names[] = MMI3_NAMES;
static const char *special3_names[] = SPECIAL3_NAMES;

static const char *regnames[] = MIPS_REGISTER_NAMES;
static const char *cop0_names[] = COP0_NAMES;


#define DYNTRANS_DUALMODE_32
#define DYNTRANS_DELAYSLOT
#include "tmp_mips_head.c"

void mips_pc_to_pointers(struct cpu *);
void mips32_pc_to_pointers(struct cpu *);


/*
 *  mips_cpu_new():
 *
 *  Create a new MIPS cpu object.
 *
 *  Returns 1 on success, 0 if there was no valid MIPS processor with
 *  a matching name.
 */
int mips_cpu_new(struct cpu *cpu, struct memory *mem, struct machine *machine,
	int cpu_id, char *cpu_type_name)
{
	int i, found, j, tags_size, n_cache_lines, size_per_cache_line;
	struct mips_cpu_type_def cpu_type_defs[] = MIPS_CPU_TYPE_DEFS;
	int x, linesize;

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

	cpu->memory_rw                = mips_memory_rw;
	cpu->cd.mips.cpu_type         = cpu_type_defs[found];
	cpu->name                     = strdup(cpu->cd.mips.cpu_type.name);
	cpu->byte_order               = EMUL_LITTLE_ENDIAN;
	cpu->cd.mips.gpr[MIPS_GPR_SP] = INITIAL_STACK_POINTER;

	if (cpu->cd.mips.cpu_type.isa_level <= 2 ||
	    cpu->cd.mips.cpu_type.isa_level == 32)
		cpu->is_32bit = 1;

	if (cpu->is_32bit) {
		cpu->run_instr = mips32_run_instr;
		cpu->update_translation_table = mips32_update_translation_table;
		cpu->invalidate_translation_caches =
		    mips32_invalidate_translation_caches;
		cpu->invalidate_code_translation =
		    mips32_invalidate_code_translation;
	} else {
		cpu->run_instr = mips_run_instr;
		cpu->update_translation_table = mips_update_translation_table;
		cpu->invalidate_translation_caches =
		    mips_invalidate_translation_caches;
		cpu->invalidate_code_translation =
		    mips_invalidate_code_translation;
	}

	cpu->instruction_has_delayslot = mips_cpu_instruction_has_delayslot;

	/*
	 *  CACHES:
	 *
	 *  1) Use DEFAULT_PCACHE_SIZE and DEFAULT_PCACHE_LINESIZE etc.
	 *  2) If there are specific values defined for this type of cpu,
	 *     in its cpu_type substruct, then let's use those.
	 *  3) Values in the emul struct override both of the above.
	 *
	 *  Once we've decided which values to use, they are stored in
	 *  the emul struct so they can be used from src/machine.c etc.
	 */

	x = DEFAULT_PCACHE_SIZE;
	if (cpu->cd.mips.cpu_type.pdcache)
		x = cpu->cd.mips.cpu_type.pdcache;
	if (cpu->cd.mips.cache_pdcache == 0)
		cpu->cd.mips.cache_pdcache = x;

	x = DEFAULT_PCACHE_SIZE;
	if (cpu->cd.mips.cpu_type.picache)
		x = cpu->cd.mips.cpu_type.picache;
	if (cpu->cd.mips.cache_picache == 0)
		cpu->cd.mips.cache_picache = x;

	if (cpu->cd.mips.cache_secondary == 0)
		cpu->cd.mips.cache_secondary = cpu->cd.mips.cpu_type.scache;

	linesize = DEFAULT_PCACHE_LINESIZE;
	if (cpu->cd.mips.cpu_type.pdlinesize)
		linesize = cpu->cd.mips.cpu_type.pdlinesize;
	if (cpu->cd.mips.cache_pdcache_linesize == 0)
		cpu->cd.mips.cache_pdcache_linesize = linesize;

	linesize = DEFAULT_PCACHE_LINESIZE;
	if (cpu->cd.mips.cpu_type.pilinesize)
		linesize = cpu->cd.mips.cpu_type.pilinesize;
	if (cpu->cd.mips.cache_picache_linesize == 0)
		cpu->cd.mips.cache_picache_linesize = linesize;

	linesize = 0;
	if (cpu->cd.mips.cpu_type.slinesize)
		linesize = cpu->cd.mips.cpu_type.slinesize;
	if (cpu->cd.mips.cache_secondary_linesize == 0)
		cpu->cd.mips.cache_secondary_linesize = linesize;


	/*
	 *  Primary Data and Instruction caches:
	 */
	for (i=CACHE_DATA; i<=CACHE_INSTRUCTION; i++) {
		switch (i) {
		case CACHE_DATA:
			x = 1 << cpu->cd.mips.cache_pdcache;
			linesize = 1 << cpu->cd.mips.cache_pdcache_linesize;
			break;
		case CACHE_INSTRUCTION:
			x = 1 << cpu->cd.mips.cache_picache;
			linesize = 1 << cpu->cd.mips.cache_picache_linesize;
			break;
		}

		/*  Primary cache size and linesize:  */
		cpu->cd.mips.cache_size[i] = x;
		cpu->cd.mips.cache_linesize[i] = linesize;

		switch (cpu->cd.mips.cpu_type.rev) {
		case MIPS_R2000:
		case MIPS_R3000:
			size_per_cache_line = sizeof(struct r3000_cache_line);
			break;
		default:
			size_per_cache_line = 32;	/*  TODO  */
		}

		cpu->cd.mips.cache_mask[i] = cpu->cd.mips.cache_size[i] - 1;

		CHECK_ALLOCATION(cpu->cd.mips.cache[i] = (unsigned char *)
		    malloc(cpu->cd.mips.cache_size[i]));

		n_cache_lines = cpu->cd.mips.cache_size[i] /
		    cpu->cd.mips.cache_linesize[i];
		tags_size = n_cache_lines * size_per_cache_line;

		CHECK_ALLOCATION(cpu->cd.mips.cache_tags[i] =
		    malloc(tags_size));

		/*  Initialize the cache tags:  */
		switch (cpu->cd.mips.cpu_type.rev) {
		case MIPS_R2000:
		case MIPS_R3000:
			for (j=0; j<n_cache_lines; j++) {
				struct r3000_cache_line *rp;
				rp = (struct r3000_cache_line *)
				    cpu->cd.mips.cache_tags[i];
				rp[j].tag_paddr = 0;
				rp[j].tag_valid = 0;
			}
			break;
		default:
			;
		}

		/*  Set cache_last_paddr to something "impossible":  */
		cpu->cd.mips.cache_last_paddr[i] = IMPOSSIBLE_PADDR;
	}

	/*  Register the CPU's interrupts:  */
	for (i=2; i<8; i++) {
		struct interrupt templ;
		char name[50];
		snprintf(name, sizeof(name), "%s.%i", cpu->path, i);
		memset(&templ, 0, sizeof(templ));
		templ.line = 1 << (STATUS_IM_SHIFT + i);
		templ.name = name;
		templ.extra = cpu;
		templ.interrupt_assert = mips_cpu_interrupt_assert;
		templ.interrupt_deassert = mips_cpu_interrupt_deassert;
		interrupt_handler_register(&templ);

		if (i == 7) {
			INTERRUPT_CONNECT(name, cpu->cd.mips.irq_compare);
			INTERRUPT_CONNECT(name, cpu->cd.mips.irq_fpu);
		}
	}

	/*  System coprocessor (0), and FPU (1):  */
	cpu->cd.mips.coproc[0] = mips_coproc_new(cpu, 0);
	cpu->cd.mips.coproc[1] = mips_coproc_new(cpu, 1);

	switch (cpu->cd.mips.cpu_type.mmu_model) {
	case MMU3K:
		cpu->vaddr_mask = 0x00000000ffffffffULL;
		cpu->translate_v2p = translate_v2p_mmu3k;
		break;
	case MMU8K:
		cpu->translate_v2p = translate_v2p_mmu8k;
		break;
	case MMU10K:
		cpu->vaddr_mask = ENTRYHI_R_MASK | ENTRYHI_VPN2_MASK_R10K | 0x1fff;
		cpu->translate_v2p = translate_v2p_mmu10k;
		break;
	default:
		if (cpu->is_32bit)
			cpu->vaddr_mask = 0x00000000ffffffffULL;
		else
			cpu->vaddr_mask = ENTRYHI_R_MASK | ENTRYHI_VPN2_MASK | 0x1fff;

		if (cpu->cd.mips.cpu_type.rev == MIPS_R4100)
			cpu->translate_v2p = translate_v2p_mmu4100;
		else
			cpu->translate_v2p = translate_v2p_generic;
	}

	// TODO: Consider moving to src/machine/machine_test.c?
	// This is only here to make the floating point tests work out-of-the-box.
	if (!cpu->is_32bit)
		cpu->cd.mips.coproc[0]->reg[COP0_STATUS] |= STATUS_FR;

	if (cpu->machine->prom_emulation) {
		/*
		 *  Default behaviour of jumping to 0xbfc00000 should be
		 *  a reboot, unless machine-specific initialization code
		 *  overrides this.
		 *
		 *  Note: Specifically big-endian machines should override
		 *  this, since the default MIPS CPU is little-endian!
		 */
		store_32bit_word(cpu, 0xffffffff9fc00000ULL, 0x00c0de0d);
	}

	/*  Add all register names to the settings:  */
	CPU_SETTINGS_ADD_REGISTER64("pc", cpu->pc);
	CPU_SETTINGS_ADD_REGISTER64("hi", cpu->cd.mips.hi);
	CPU_SETTINGS_ADD_REGISTER64("lo", cpu->cd.mips.lo);
	for (i=0; i<N_MIPS_GPRS; i++)
		CPU_SETTINGS_ADD_REGISTER64(regnames[i], cpu->cd.mips.gpr[i]);
	/*  TODO: Write via special handler function!  */
	for (i=0; i<N_MIPS_COPROC_REGS; i++) {
		/*  R2000/R3000 have only these coprocessor 0 registers:  */
		if (cpu->cd.mips.cpu_type.exc_model == EXC3K &&
		    i != COP0_INDEX && i != COP0_RANDOM &&
		    i != COP0_ENTRYLO0 && i != COP0_CONTEXT &&
		    i != COP0_BADVADDR && i != COP0_ENTRYHI &&
		    i != COP0_STATUS && i != COP0_CAUSE && i != COP0_EPC &&
		    i != COP0_PRID)
			continue;
		CPU_SETTINGS_ADD_REGISTER64(cop0_names[i],
		    cpu->cd.mips.coproc[0]->reg[i]);
	}

	return 1;
}


/*
 *  mips_cpu_dumpinfo():
 *
 *  Debug dump of MIPS-specific CPU data for specific CPU.
 */
void mips_cpu_dumpinfo(struct cpu *cpu, bool verbose)
{
	struct mips_cpu_type_def *ct = &cpu->cd.mips.cpu_type;
	int secondary_cache_size = 0;
	if (cpu->cd.mips.cache_secondary)
		secondary_cache_size = 1 << cpu->cd.mips.cache_secondary;

	if (!verbose) {
		debugmsg(SUBSYS_MACHINE, "cpu", VERBOSITY_INFO,
		    "%s (%i-bit, I+D = %i+%i KB, L2 = %i KB)",
		    cpu->name,
		    cpu->is_32bit? 32 : 64,
		    (int)(cpu->cd.mips.cache_size[CACHE_INSTRUCTION] / 1024),
		    (int)(cpu->cd.mips.cache_size[CACHE_DATA] / 1024),
		    (int)(secondary_cache_size / 1024));

		return;
	}

	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "%s-endian (MIPS",
	    cpu->byte_order == EMUL_BIG_ENDIAN? "Big" : "Little");

	switch (ct->isa_level) {
	case 1:	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " ISA I"); break;
	case 2:	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " ISA II"); break;
	case 3:	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " ISA III"); break;
	case 4:	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " ISA IV"); break;
	case 5:	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " ISA V"); break;
	case 32:
	case 64:debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "%i, revision %i", ct->isa_level, ct->isa_revision);
		break;
	default:debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " ISA level %i", ct->isa_level);
	}

	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "), ");
	if (ct->nr_of_tlb_entries)
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "%i TLB entries", ct->nr_of_tlb_entries);
	else
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "no TLB");
	debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "\n");

	if (ct->picache) {
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "L1 I-cache: %i KB", (1 << ct->picache) / 1024);
		if (ct->pilinesize)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", %i bytes per line", 1 << ct->pilinesize);
		if (ct->piways > 1)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", %i-way", ct->piways);
		else
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", direct-mapped");
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "\n");
	}

	if (ct->pdcache) {
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "L1 D-cache: %i KB", (1 << ct->pdcache) / 1024);
		if (ct->pdlinesize)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", %i bytes per line", 1 << ct->pdlinesize);
		if (ct->pdways > 1)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", %i-way", ct->pdways);
		else
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", direct-mapped");
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "\n");
	}

	if (ct->scache) {
		int kb = (1 << ct->scache) / 1024;
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "L2 cache: %i %s",
		    kb >= 1024? kb / 1024 : kb, kb >= 1024? "MB":"KB");
		if (ct->slinesize)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", %i bytes per line", 1 << ct->slinesize);
		if (ct->sways > 1)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", %i-way", ct->sways);
		else
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, ", direct-mapped");
		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "\n");
	}
}


/*
 *  mips_cpu_list_available_types():
 *
 *  Print a list of available MIPS CPU types.
 */
void mips_cpu_list_available_types(void)
{
	int i, j;
	struct mips_cpu_type_def cpu_type_defs[] = MIPS_CPU_TYPE_DEFS;

	i = 0;
	while (cpu_type_defs[i].name != NULL) {
		printf("%s", cpu_type_defs[i].name);
		for (j=10 - strlen(cpu_type_defs[i].name); j>0; j--)
			printf(" ");
		i++;
		if ((i % 6) == 0 || cpu_type_defs[i].name == NULL)
			printf("\n");
	}
}


/*
 *  mips_cpu_instruction_has_delayslot():
 *
 *  Return 1 if an opcode is a branch, 0 otherwise.
 */
int mips_cpu_instruction_has_delayslot(struct cpu *cpu, unsigned char *ib)
{
	uint32_t iword = *((uint32_t *)&ib[0]);

	if (cpu->byte_order == EMUL_LITTLE_ENDIAN)
		iword = LE32_TO_HOST(iword);
	else
		iword = BE32_TO_HOST(iword);

	switch (iword >> 26) {
	case HI6_SPECIAL:
		switch (iword & 0x3f) {
		case SPECIAL_JR:
		case SPECIAL_JALR:
			return 1;
		}
		break;
	case HI6_REGIMM:
		switch ((iword >> 16) & 0x1f) {
		case REGIMM_BLTZ:
		case REGIMM_BGEZ:
		case REGIMM_BLTZL:
		case REGIMM_BGEZL:
		case REGIMM_BLTZAL:
		case REGIMM_BLTZALL:
		case REGIMM_BGEZAL:
		case REGIMM_BGEZALL:
			return 1;
		}
		break;
	case HI6_BEQ:
	case HI6_BEQL:
	case HI6_BNE:
	case HI6_BNEL:
	case HI6_BGTZ:
	case HI6_BGTZL:
	case HI6_BLEZ:
	case HI6_BLEZL:
	case HI6_J:
	case HI6_JAL:
		return 1;
	}

	return 0;
}


/*
 *  mips_cpu_tlbdump():
 *
 *  Called from the debugger to dump the TLB in a readable format.
 *
 *  If rawflag is nonzero, then the TLB contents isn't formated nicely,
 *  just dumped.
 */
void mips_cpu_tlbdump(struct cpu *cpu, int rawflag)
{
	int i, j;
	struct machine* m = cpu->machine;

	/*  Raw output:  */
	if (rawflag) {
		for (i=0; i<m->ncpus; i++) {
			if (cpu != m->cpus[i])
				continue;

			struct mips_coproc *cop0 =
			    m->cpus[i]->cd.mips.coproc[0];

			/*  Print index, random, and wired:  */
			printf("cpu%i: (", i);

			if (m->cpus[i]->is_32bit)
				printf("index=0x%08x random=0x%08x",
				    (int) cop0->reg[COP0_INDEX],
				    (int) cop0->reg[COP0_RANDOM]);
			else
				printf("index=0x%016" PRIx64
				    " random=0x%016" PRIx64,
				    (uint64_t) cop0->reg[COP0_INDEX],
				    (uint64_t) cop0->reg[COP0_RANDOM]);

			if (m->cpus[i]->cd.mips.cpu_type.isa_level >= 3)
				printf(" wired=0x%" PRIx64,
				    (uint64_t) cop0->reg[COP0_WIRED]);

			printf(")\n");

			for (j=0; j<m->cpus[i]->cd.mips.cpu_type.
			    nr_of_tlb_entries; j++) {
				if (m->cpus[i]->cd.mips.cpu_type.mmu_model ==
				    MMU3K)
					printf(" %02x: hi=0x%08" PRIx32" lo=0x%08"
					    PRIx32"\n", j,
					    (uint32_t) cop0->tlbs[j].hi,
					    (uint32_t) cop0->tlbs[j].lo0);
				else if (m->cpus[i]->is_32bit)
					printf(" %02x: hi=0x%08" PRIx32" mask=0x"
					    "%08" PRIx32" lo0=0x%08" PRIx32
					    " lo1=0x%08" PRIx32"\n", j,
					    (uint32_t) cop0->tlbs[j].hi,
					    (uint32_t) cop0->tlbs[j].mask,
					    (uint32_t) cop0->tlbs[j].lo0,
					    (uint32_t) cop0->tlbs[j].lo1);
				else
					printf(" %02x: hi=0x%016" PRIx64" mask="
					    "0x%016" PRIx64" lo0=0x%016" PRIx64
					    " lo1=0x%016" PRIx64"\n", j,
					    (uint64_t) cop0->tlbs[j].hi,
					    (uint64_t) cop0->tlbs[j].mask,
					    (uint64_t) cop0->tlbs[j].lo0,
					    (uint64_t) cop0->tlbs[j].lo1);
			}
		}

		return;
	}

	/*  Nicely formatted output:  */
	for (i=0; i<m->ncpus; i++) {
		if (cpu != m->cpus[i])
			continue;

		int pageshift = 12;
		struct mips_coproc *cop0 = m->cpus[i]->cd.mips.coproc[0];


		if (m->cpus[i]->cd.mips.cpu_type.rev == MIPS_R4100)
			pageshift = 10;

		/*  Print index, random, and wired:  */
		printf("cpu%i: (", i);
		switch (m->cpus[i]->cd.mips.cpu_type.isa_level) {
		case 1:
		case 2:	printf("index=0x%x random=0x%x",
			    (int) ((cop0->reg[COP0_INDEX] & R2K3K_INDEX_MASK)
			    >> R2K3K_INDEX_SHIFT),
			    (int) ((cop0->reg[COP0_RANDOM] & R2K3K_RANDOM_MASK)
			    >> R2K3K_RANDOM_SHIFT));
			break;
		default:printf("index=0x%x random=0x%x",
			    (int) (cop0->reg[COP0_INDEX] & INDEX_MASK),
			    (int) (cop0->reg[COP0_RANDOM] & RANDOM_MASK));
			printf(" wired=0x%" PRIx64,
			    (uint64_t) cop0->reg[COP0_WIRED]);
		}

		printf(")\n");

		for (j=0; j<m->cpus[i]->cd.mips.cpu_type.
		    nr_of_tlb_entries; j++) {
			uint64_t hi = cop0->tlbs[j].hi;
			uint64_t lo0 = cop0->tlbs[j].lo0;
			uint64_t lo1 = cop0->tlbs[j].lo1;
			uint64_t mask = cop0->tlbs[j].mask;
			uint64_t psize;

			mask |= (1 << (pageshift+1)) - 1;
			/*  here mask = e.g. 0x1fff for 4KB pages  */

			printf(" %02x: ", j);

			switch (m->cpus[i]->cd.mips.cpu_type.mmu_model) {
			case MMU3K:
				if (!(lo0 & R2K3K_ENTRYLO_V)) {
					printf("(invalid)\n");
					continue;
				}
				printf("vaddr=0x%08x ",
				    (int) (hi&R2K3K_ENTRYHI_VPN_MASK));
				if (lo0 & R2K3K_ENTRYLO_G)
					printf("(global), ");
				else
					printf("(asid %02x),", (int) ((hi &
					    R2K3K_ENTRYHI_ASID_MASK)
					    >> R2K3K_ENTRYHI_ASID_SHIFT));
				printf(" paddr=0x%08x ",
				    (int) (lo0&R2K3K_ENTRYLO_PFN_MASK));
				if (lo0 & R2K3K_ENTRYLO_N)
					printf("N");
				if (lo0 & R2K3K_ENTRYLO_D)
					printf("D");
				printf("\n");
				break;
			default:switch (m->cpus[i]->cd.mips.cpu_type.mmu_model){
				case MMU32:
					printf("vaddr=0x%08" PRIx32" ",
					    (uint32_t) (hi & ~mask));
					break;
				default:/*  R4x00, R1x000, MIPS64, etc.  */
					printf("vaddr=%016" PRIx64" ",
					    (uint64_t) (hi & ~mask));
				}
				if (hi & TLB_G)
					printf("(global): ");
				else
					printf("(asid %02x):",
					    (int) (hi & ENTRYHI_ASID));

				/*  TODO: Coherency bits  */

				if (!(lo0 & ENTRYLO_V))
					printf(" p0=(invalid)   ");
				else {
					uint64_t paddr = lo0 & ENTRYLO_PFN_MASK;
					paddr >>= ENTRYLO_PFN_SHIFT;
					paddr <<= pageshift;
					paddr &= ~(mask >> 1);
					printf(" p0=0x%09" PRIx64" ",
					    (uint64_t) paddr);
				}
				printf(lo0 & ENTRYLO_D? "D" : " ");

				if (!(lo1 & ENTRYLO_V))
					printf(" p1=(invalid)   ");
				else {
					uint64_t paddr = lo1 & ENTRYLO_PFN_MASK;
					paddr >>= ENTRYLO_PFN_SHIFT;
					paddr <<= pageshift;
					paddr &= ~(mask >> 1);
					printf(" p1=0x%09" PRIx64" ",
					    (uint64_t) paddr);
				}
				printf(lo1 & ENTRYLO_D? "D" : " ");

				/*  convert e.g. 0x1fff to 4096  */
				psize = (mask + 1) >> 1;

				if (psize >= 1024 && psize <= 256*1024)
					printf(" (%iKB)", (int) (psize >> 10));
				else if (psize >= 1024*1024 && psize <=
				    64*1024*1024)
					printf(" (%iMB)", (int) (psize >> 20));
				else
					printf(" (?)");

				printf("\n");
			}
		}
	}
}


/*
 *  mips_cpu_disassemble_instr():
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
int mips_cpu_disassemble_instr(struct cpu *cpu, unsigned char *originstr,
	int running, uint64_t dumpaddr)
{
	int hi6, special6, regimm5, sub;
	int rt, rd, rs, sa, imm, copz, cache_op, which_cache, showtag;
	uint64_t addr, offset;
	uint32_t instrword;
	unsigned char instr[4];
	const char *name;
	char *symbol;

	if (running)
		dumpaddr = cpu->pc;

	if ((dumpaddr & 3) != 0)
		printf("WARNING: Unaligned address!\n");

	symbol = get_symbol_name(&cpu->machine->symbol_context,
	    dumpaddr, &offset);
	if (symbol != NULL && offset==0)
		printf("<%s>\n", symbol);

	if (cpu->machine->ncpus > 1 && running)
		printf("cpu%i: ", cpu->cpu_id);

	if (cpu->is_32bit)
		printf("%08" PRIx32, (uint32_t)dumpaddr);
	else
		printf("%016" PRIx64, (uint64_t)dumpaddr);

	memcpy(instr, originstr, sizeof(uint32_t));

	/*
	 *  The rest of the code is written for little endian,
	 *  so swap if necessary:
	 */
	if (cpu->byte_order == EMUL_BIG_ENDIAN) {
		int tmp = instr[0]; instr[0] = instr[3];
		    instr[3] = tmp;
		tmp = instr[1]; instr[1] = instr[2];
		    instr[2] = tmp;
	}

	printf(": %02x%02x%02x%02x",
	    instr[3], instr[2], instr[1], instr[0]);

	if (running && cpu->delay_slot)
		printf(" (d)");
	else
		printf("    ");

	cpu_print_pc_indicator_in_disassembly(cpu, running, dumpaddr);

	/*
	 *  Decode the instruction:
	 */

	hi6 = (instr[3] >> 2) & 0x3f;

	switch (hi6) {
	case HI6_SPECIAL:
		special6 = instr[0] & 0x3f;

		if (mips_is_allegrex(&cpu->cd.mips.cpu_type)) {
			static const char *names[0x40] = {
				[ALLEGREX_CLZ] = "clz",
				[ALLEGREX_CLO] = "clo",
				[ALLEGREX_MADD] = "madd",
				[ALLEGREX_MADDU] = "maddu",
				[ALLEGREX_MAX] = "max",
				[ALLEGREX_MIN] = "min",
				[ALLEGREX_MSUB] = "msub",
				[ALLEGREX_MSUBU] = "msubu",
			};
			if (names[special6] != NULL) {
				rs = ((instr[3] & 3) << 3) +
				    ((instr[2] >> 5) & 7);
				rt = instr[2] & 31;
				rd = (instr[1] >> 3) & 31;
				printf("%s\t", names[special6]);
				if (special6 == ALLEGREX_CLZ ||
				    special6 == ALLEGREX_CLO)
					printf("%s,%s", regnames[rd],
					    regnames[rs]);
				else if (special6 == ALLEGREX_MAX ||
				    special6 == ALLEGREX_MIN)
					printf("%s,%s,%s", regnames[rd],
					    regnames[rs], regnames[rt]);
				else
					printf("%s,%s", regnames[rs],
					    regnames[rt]);
				break;
			}
		}

		switch (special6) {
		case SPECIAL_SLL:
		case SPECIAL_SRL:
		case SPECIAL_SRA:
		case SPECIAL_DSLL:
		case SPECIAL_DSRL:
		case SPECIAL_DSRA:
		case SPECIAL_DSLL32:
		case SPECIAL_DSRL32:
		case SPECIAL_DSRA32:
			sub = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rt = instr[2] & 31;
			rd = (instr[1] >> 3) & 31;
			sa = ((instr[1] & 7) << 2) + ((instr[0] >> 6) & 3);

			if (rd == 0 && special6 == SPECIAL_SLL) {
				if (sa == 0)
					printf("nop");
				else if (sa == 1)
					printf("ssnop");
				else if (sa == 3)
					printf("ehb");
				else
					printf("nop (weird, sa=%i)", sa);
				break;
			}

			switch (sub) {
			case 0x00:
				printf("%s\t%s,", special_names[special6],
				    regnames[rd]);
				printf("%s,%i", regnames[rt], sa);
				break;
			case 0x01:
				printf("%s\t%s,",
				    special_rot_names[special6],
				    regnames[rd]);
				printf("%s,%i", regnames[rt], sa);
				break;
			default:printf("UNIMPLEMENTED special, sub=0x%02x\n",
				    sub);
			}
			break;
		case SPECIAL_DSRLV:
		case SPECIAL_DSRAV:
		case SPECIAL_DSLLV:
		case SPECIAL_SLLV:
		case SPECIAL_SRAV:
		case SPECIAL_SRLV:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rt = instr[2] & 31;
			rd = (instr[1] >> 3) & 31;
			sub = ((instr[1] & 7) << 2) + ((instr[0] >> 6) & 3);

			switch (sub) {
			case 0x00:
				printf("%s\t%s", special_names[special6],
				    regnames[rd]);
				printf(",%s", regnames[rt]);
				printf(",%s", regnames[rs]);
				break;
			case 0x01:
				printf("%s\t%s", special_rot_names[special6],
				    regnames[rd]);
				printf(",%s", regnames[rt]);
				printf(",%s", regnames[rs]);
				break;
			default:printf("UNIMPLEMENTED special, sub=0x%02x\n",
				    sub);
			}
			break;
		case SPECIAL_JR:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			symbol = get_symbol_name(&cpu->machine->symbol_context,
			    cpu->cd.mips.gpr[rs], &offset);
			/*  .hb = hazard barrier hint on MIPS32/64 rev 2  */
			printf("jr%s\t%s",
			    (instr[1] & 0x04) ? ".hb" : "",
			    regnames[rs]);
			if (running && symbol != NULL)
				printf("\t<%s>", symbol);
			break;
		case SPECIAL_JALR:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rd = (instr[1] >> 3) & 31;
			symbol = get_symbol_name(&cpu->machine->symbol_context,
			    cpu->cd.mips.gpr[rs], &offset);
			/*  .hb = hazard barrier hint on MIPS32/64 rev 2  */
			printf("jalr%s\t%s",
			    (instr[1] & 0x04) ? ".hb" : "",
			    regnames[rd]);
			printf(",%s", regnames[rs]);
			if (running && symbol != NULL)
				printf("\t<%s>", symbol);
			break;
		case SPECIAL_MFHI:
		case SPECIAL_MFLO:
			rd = (instr[1] >> 3) & 31;
			printf("%s\t%s", special_names[special6], regnames[rd]);
			break;
		case SPECIAL_MTLO:
		case SPECIAL_MTHI:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			printf("%s\t%s", special_names[special6], regnames[rs]);
			break;
		case SPECIAL_ADD:
		case SPECIAL_ADDU:
		case SPECIAL_SUB:
		case SPECIAL_SUBU:
		case SPECIAL_AND:
		case SPECIAL_OR:
		case SPECIAL_XOR:
		case SPECIAL_NOR:
		case SPECIAL_SLT:
		case SPECIAL_SLTU: 
		case SPECIAL_DADD:
		case SPECIAL_DADDU:
		case SPECIAL_DSUB:
		case SPECIAL_DSUBU:
		case SPECIAL_MOVZ:
		case SPECIAL_MOVN:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rt = instr[2] & 31;
			rd = (instr[1] >> 3) & 31;
			if (cpu->is_32bit && (special6 == SPECIAL_ADDU ||
			    special6 == SPECIAL_SUBU) && rt == 0) {
				/*  Special case 1: addu/subu with
				    rt = the zero register ==> move  */
				printf("move\t%s", regnames[rd]);
				printf(",%s", regnames[rs]);
			} else if (special6 == SPECIAL_ADDU && cpu->is_32bit
			    && rs == 0) {
				/*  Special case 2: addu with
				    rs = the zero register ==> move  */
				printf("move\t%s", regnames[rd]);
				printf(",%s", regnames[rt]);
			} else {
				printf("%s\t%s", special_names[special6],
				    regnames[rd]);
				printf(",%s", regnames[rs]);
				printf(",%s", regnames[rt]);
			}
			break;
		case SPECIAL_MULT:
		case SPECIAL_MULTU:
		case SPECIAL_DMULT:
		case SPECIAL_DMULTU:
		case SPECIAL_DIV:
		case SPECIAL_DIVU:
		case SPECIAL_DDIV:
		case SPECIAL_DDIVU:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rt = instr[2] & 31;
			rd = (instr[1] >> 3) & 31;
			instrword = ((uint32_t) instr[3] << 24) +
			    (instr[2] << 16) + (instr[1] << 8) + instr[0];
			name = mips_vr5432_mult_name(&cpu->cd.mips.cpu_type,
			    instrword);
			if (name != NULL) {
				printf("%s\t%s,%s,%s", name, regnames[rd],
				    regnames[rs], regnames[rt]);
				break;
			}
			printf("%s\t", special_names[special6]);
			if (rd != 0) {
				if (mips_has_mult_rd(&cpu->cd.mips.cpu_type)) {
					if (special6 == SPECIAL_MULT ||
					    special6 == SPECIAL_MULTU)
						printf("%s,", regnames[rd]);
					else
						printf("WEIRD_R5900_RD,");
				} else {
					printf("WEIRD_RD_NONZERO,");
				}
			}
			printf("%s", regnames[rs]);
			printf(",%s", regnames[rt]);
			break;
		case SPECIAL_TGE:
		case SPECIAL_TGEU:
		case SPECIAL_TLT:
		case SPECIAL_TLTU:
		case SPECIAL_TEQ:
		case SPECIAL_TNE:
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rt = instr[2] & 31;
			rd = ((instr[1] << 8) + instr[0]) >> 6;	// code, not rd
			printf("%s\t", special_names[special6]);
			printf("%s", regnames[rs]);
			printf(",%s", regnames[rt]);
			if (rd != 0)
				printf(",0x%x", rd);
			break;
		case SPECIAL_SYNC:
			imm = ((instr[1] & 7) << 2) + (instr[0] >> 6);
			printf("sync\t0x%02x", imm);
			break;
		case SPECIAL_SYSCALL:
			imm = (((instr[3] << 24) + (instr[2] << 16) +
			    (instr[1] << 8) + instr[0]) >> 6) & 0xfffff;
			if (imm != 0)
				printf("syscall\t0x%05x", imm);
			else
				printf("syscall");
			break;
		case SPECIAL_BREAK:
			imm = (((instr[3] << 24) + (instr[2] << 16) +
			    (instr[1] << 8) + instr[0]) >> 6) & 0xfffff;
			if (imm != 0)
				printf("break\t0x%05x", imm);
			else
				printf("break");
			break;
		case SPECIAL_MFSA:
			if (cpu->cd.mips.cpu_type.rev == MIPS_R5900) {
				rd = (instr[1] >> 3) & 31;
				printf("mfsa\t%s", regnames[rd]);
			} else {
				printf("unimplemented special 0x28");
			}
			break;
		case SPECIAL_MTSA:
			if (cpu->cd.mips.cpu_type.rev == MIPS_R5900) {
				rs = ((instr[3] & 3) << 3) +
				    ((instr[2] >> 5) & 7);
				printf("mtsa\t%s", regnames[rs]);
			} else {
				printf("unimplemented special 0x29");
			}
			break;
		default:
			printf("%s\t= UNIMPLEMENTED", special_names[special6]);
		}
		break;
	case HI6_BEQ:
	case HI6_BEQL:
	case HI6_BNE:
	case HI6_BNEL:
	case HI6_BGTZ:
	case HI6_BGTZL:
	case HI6_BLEZ:
	case HI6_BLEZL:
		rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
		rt = instr[2] & 31;
		imm = (instr[1] << 8) + instr[0];
		if (imm >= 32768)
			imm -= 65536;
		addr = (dumpaddr + 4) + (imm * 4);

		if (hi6 == HI6_BEQ && rt == MIPS_GPR_ZERO &&
		    rs == MIPS_GPR_ZERO)
			printf("b\t");
		else {
			printf("%s\t", hi6_names[hi6]);
			switch (hi6) {
			case HI6_BEQ:
			case HI6_BEQL:
			case HI6_BNE:
			case HI6_BNEL:
				printf("%s,", regnames[rt]);
			}
			printf("%s,", regnames[rs]);
		}

		if (cpu->is_32bit)
			printf("0x%08" PRIx32, (uint32_t)addr);
		else
			printf("0x%016" PRIx64, (uint64_t)addr);

		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    addr, &offset);
		if (symbol != NULL && offset != addr)
			printf("\t<%s>", symbol);
		break;
	case HI6_ADDI:
	case HI6_ADDIU:
	case HI6_DADDI:
	case HI6_DADDIU:
	case HI6_SLTI:
	case HI6_SLTIU:
	case HI6_ANDI:
	case HI6_ORI:
	case HI6_XORI:
		rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
		rt = instr[2] & 31;
		imm = (instr[1] << 8) + instr[0];
		if (imm >= 32768)
			imm -= 65536;
		printf("%s\t%s,", hi6_names[hi6], regnames[rt]);
		printf("%s,", regnames[rs]);
		if (hi6 == HI6_ANDI || hi6 == HI6_ORI || hi6 == HI6_XORI)
			printf("0x%04x", imm & 0xffff);
		else
			printf("%i", imm);
		break;
	case HI6_LUI:
		rt = instr[2] & 31;
		imm = (instr[1] << 8) + instr[0];
		printf("lui\t%s,0x%x", regnames[rt], imm);
		break;
	case HI6_LB:
	case HI6_LBU:
	case HI6_LH:
	case HI6_LHU:
	case HI6_LW:
	case HI6_LWU:
	case HI6_LD:
	case HI6_LQ_MDMX:
	case HI6_LWC1:
	case HI6_LWC2:
	case HI6_LWC3:
	case HI6_LDC1:
	case HI6_LDC2:
	case HI6_LL:
	case HI6_LLD:
	case HI6_SB:
	case HI6_SH:
	case HI6_SW:
	case HI6_SD:
	case HI6_SQ_SPECIAL3:
	case HI6_SC:
	case HI6_SCD:
	case HI6_SWC1:
	case HI6_SWC2:
	case HI6_SWC3:
	case HI6_SDC1:
	case HI6_SDC2:
	case HI6_LWL:   
	case HI6_LWR:
	case HI6_LDL:
	case HI6_LDR:
	case HI6_SWL:
	case HI6_SWR:
	case HI6_SDL:
	case HI6_SDR:
		if (hi6 == HI6_LQ_MDMX &&
		    cpu->cd.mips.cpu_type.rev != MIPS_R5900 &&
		    cpu->cd.mips.cpu_type.rev != MIPS_TX7900) {
			printf("mdmx\t(UNIMPLEMENTED)");
			break;
		}
		if (hi6 == HI6_SQ_SPECIAL3 &&
		    cpu->cd.mips.cpu_type.rev != MIPS_R5900 &&
		    cpu->cd.mips.cpu_type.rev != MIPS_TX7900) {
			int msbd, lsb, sub10;
			special6 = instr[0] & 0x3f;
			rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
			rt = instr[2] & 31;
			rd = msbd = (instr[1] >> 3) & 31;
			lsb = ((instr[1] & 7) << 2) | (instr[0] >> 6);
			sub10 = (rs << 5) | lsb;

			switch (special6) {

			case SPECIAL3_EXT:
			case SPECIAL3_DEXT:
			case SPECIAL3_DEXTM:
			case SPECIAL3_DEXTU:
				printf("%s", special3_names[special6]);
				if (special6 == SPECIAL3_DEXTM)
					msbd += 32;
				if (special6 == SPECIAL3_DEXTU)
					lsb += 32;
				printf("\t%s", regnames[rt]);
				printf(",%s", regnames[rs]);
				printf(",%i,%i", lsb, msbd + 1);
				break;

			case SPECIAL3_INS:
			case SPECIAL3_DINS:
			case SPECIAL3_DINSM:
			case SPECIAL3_DINSU:
				printf("%s", special3_names[special6]);
				if (special6 == SPECIAL3_DINSM)
					msbd += 32;
				if (special6 == SPECIAL3_DINSU) {
					lsb += 32;
					msbd += 32;
				}
				msbd -= lsb;
				printf("\t%s", regnames[rt]);
				printf(",%s", regnames[rs]);
				printf(",%i,%i", lsb, msbd + 1);
				break;

			case SPECIAL3_BSHFL:
				switch (sub10) {
				case BSHFL_WSBH:
				case BSHFL_SEB:
				case BSHFL_SEH:
				case BSHFL_WSBW:	/*  (Allegrex)  */
				case BSHFL_BITREV:	/*  (Allegrex)  */
					switch (sub10) {
					case BSHFL_WSBW: printf("wsbw"); break;
					case BSHFL_BITREV:
						printf("bitrev");
						break;
					case BSHFL_WSBH: printf("wsbh"); break;
					case BSHFL_SEB:  printf("seb"); break;
					case BSHFL_SEH:  printf("seh"); break;
					}
					printf("\t%s", regnames[rd]);
					printf(",%s", regnames[rt]);
					break;
				default:printf("%s", special3_names[special6]);
					printf("\t(UNIMPLEMENTED)");
				}
				break;

			case SPECIAL3_DBSHFL:
				switch (sub10) {
				case BSHFL_DSBH:
				case BSHFL_DSHD:
					switch (sub10) {
					case BSHFL_DSBH: printf("dsbh"); break;
					case BSHFL_DSHD: printf("dshd"); break;
					}
					printf("\t%s", regnames[rd]);
					printf(",%s", regnames[rt]);
					break;
				default:printf("%s", special3_names[special6]);
					printf("\t(UNIMPLEMENTED)");
				}
				break;

			case SPECIAL3_RDHWR:
				printf("%s", special3_names[special6]);
				printf("\t%s", regnames[rt]);
				printf(",hwr%i", rd);
				break;

			default:printf("%s", special3_names[special6]);
				printf("\t(UNIMPLEMENTED)");
			}
			break;
		}

		rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
		rt = instr[2] & 31;
		imm = (instr[1] << 8) + instr[0];
		if (imm >= 32768)
			imm -= 65536;
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    cpu->cd.mips.gpr[rs] + imm, &offset);

		if (hi6 == HI6_LWC3 && mips_has_pref(&cpu->cd.mips.cpu_type)) {
			printf("pref\t0x%x,%i(%s)",
			    rt, imm, regnames[rs]);

			if (running) {
				printf("\t[0x%016" PRIx64,
				    (uint64_t)(cpu->cd.mips.gpr[rs] + imm));
				if (symbol != NULL)
					printf(" = %s", symbol);
				printf("]");
			}
			goto disasm_ret;
		}

		printf("%s\t", hi6_names[hi6]);

		if (hi6 == HI6_SWC1 || hi6 == HI6_SWC2 || hi6 == HI6_SWC3 ||
		    hi6 == HI6_SDC1 || hi6 == HI6_SDC2 ||
		    hi6 == HI6_LWC1 || hi6 == HI6_LWC2 || hi6 == HI6_LWC3 ||
		    hi6 == HI6_LDC1 || hi6 == HI6_LDC2)
			printf("r%i", rt);
		else
			printf("%s", regnames[rt]);

		printf(",%i(%s)", imm, regnames[rs]);

		if (running) {
			printf("\t[");

			if (cpu->is_32bit)
				printf("0x%08" PRIx32,
				    (uint32_t) (cpu->cd.mips.gpr[rs] + imm));
			else
				printf("0x%016" PRIx64,
				    (uint64_t) (cpu->cd.mips.gpr[rs] + imm));

			if (symbol != NULL)
				printf(" = %s", symbol);

			/*  TODO: In some cases, it is possible to peek into
			    memory, and display that data here, like for the
			    other emulation modes.  */

			printf("]");
		}
		break;

	case HI6_J:
	case HI6_JAL:
		imm = (((instr[3] & 3) << 24) + (instr[2] << 16) +
		    (instr[1] << 8) + instr[0]) << 2;
		addr = (dumpaddr + 4) & ~((1 << 28) - 1);
		addr |= imm;
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    addr, &offset);
		printf("%s\t0x", hi6_names[hi6]);
		if (cpu->is_32bit)
			printf("%08" PRIx32, (uint32_t) addr);
		else
			printf("%016" PRIx64, (uint64_t) addr);
		if (symbol != NULL)
			printf("\t<%s>", symbol);
		break;

	case HI6_COP0:
	case HI6_COP1:
	case HI6_COP2:
	case HI6_COP3:
		instrword = ((uint32_t) instr[3] << 24) + (instr[2] << 16) +
		     (instr[1] << 8) + instr[0];
		coproc_disassemble(cpu, hi6 - HI6_COP0, instrword, running,
		    dumpaddr);
		break;

	case HI6_CACHE:
		rt   = ((instr[3] & 3) << 3) + (instr[2] >> 5); /*  base  */
		copz = instr[2] & 31;
		imm  = (instr[1] << 8) + instr[0];
		cache_op    = copz >> 2;
		which_cache = copz & 3;
		showtag = 0;
		printf("cache\t0x%02x,0x%04x(%s)", copz, imm, regnames[rt]);
		if (which_cache==0)	printf("  [ primary I-cache");
		if (which_cache==1)	printf("  [ primary D-cache");
		if (which_cache==2)	printf("  [ secondary I-cache");
		if (which_cache==3)	printf("  [ secondary D-cache");
		printf(", ");
		if (cache_op==0)	printf("index invalidate");
		if (cache_op==1)	printf("index load tag");
		if (cache_op==2)	{ printf("index store tag"); showtag=1; }
		if (cache_op==3)	printf("create dirty exclusive");
		if (cache_op==4)	printf("hit invalidate");
		if (cache_op==5)     printf("fill OR hit writeback invalidate");
		if (cache_op==6)	printf("hit writeback");
		if (cache_op==7)	printf("hit set virtual");
		if (running)
			printf(", addr 0x%016" PRIx64,
			    (uint64_t)(cpu->cd.mips.gpr[rt] + imm));
		if (showtag)
		printf(", taghi=%08lx lo=%08lx",
		    (long)cpu->cd.mips.coproc[0]->reg[COP0_TAGDATA_HI],
		    (long)cpu->cd.mips.coproc[0]->reg[COP0_TAGDATA_LO]);
		printf(" ]");
		break;

	case HI6_SPECIAL2:
		special6 = instr[0] & 0x3f;
		instrword = (instr[3] << 24) + (instr[2] << 16) +
		    (instr[1] << 8) + instr[0];
		rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
		rt = instr[2] & 31;
		rd = (instr[1] >> 3) & 31;

		if (cpu->cd.mips.cpu_type.rev == MIPS_R5900 ||
		    cpu->cd.mips.cpu_type.rev == MIPS_TX7900) {
			int c790mmifunc = (instrword >> 6) & 0x1f;
			if (special6 != MMI_MMI0 && special6 != MMI_MMI1 &&
			    special6 != MMI_MMI2 && special6 != MMI_MMI3)
				printf("%s\t", mmi_names[special6]);

			switch (special6) {

			case MMI_MADD:
			case MMI_MADDU:
				if (rd != MIPS_GPR_ZERO) {
					printf("%s,", regnames[rd]);
				}
				printf("%s,%s", regnames[rs], regnames[rt]);
				break;

			case MMI_MMI0:
				printf("%s\t", mmi0_names[c790mmifunc]);
				switch (c790mmifunc) {

				case MMI0_PEXTLB:
				case MMI0_PEXTLH:
				case MMI0_PEXTLW:
				case MMI0_PMAXH:
				case MMI0_PMAXW:
				case MMI0_PPACB:
				case MMI0_PPACH:
				case MMI0_PPACW:
					printf("%s,%s,%s", regnames[rd],
					    regnames[rs], regnames[rt]);
					break;

				default:printf("(UNIMPLEMENTED)");
				}
				break;

			case MMI_MMI1:
				printf("%s\t", mmi1_names[c790mmifunc]);
				switch (c790mmifunc) {

				case MMI1_PEXTUB:
				case MMI1_PEXTUH:
				case MMI1_PEXTUW:
				case MMI1_PMINH:
				case MMI1_PMINW:
					printf("%s,%s,%s", regnames[rd],
					    regnames[rs], regnames[rt]);
					break;

				default:printf("(UNIMPLEMENTED)");
				}
				break;

			case MMI_MMI2:
				printf("%s\t", mmi2_names[c790mmifunc]);
				switch (c790mmifunc) {

				case MMI2_PMFHI:
				case MMI2_PMFLO:
					printf("%s", regnames[rd]);
					break;

				case MMI2_PHMADH:
				case MMI2_PHMSBH:
				case MMI2_PINTH:
				case MMI2_PMADDH:
				case MMI2_PMADDW:
				case MMI2_PMSUBH:
				case MMI2_PMSUBW:
				case MMI2_PMULTH:
				case MMI2_PMULTW:
				case MMI2_PSLLVW:
					printf("%s,%s,%s", regnames[rd],
					    regnames[rs], regnames[rt]);
					break;

				default:printf("(UNIMPLEMENTED)");
				}
				break;

			case MMI_MMI3:
				printf("%s\t", mmi3_names[c790mmifunc]);
				switch (c790mmifunc) {

				case MMI3_PMTHI:
				case MMI3_PMTLO:
					printf("%s", regnames[rs]);
					break;

				case MMI3_PINTEH:
				case MMI3_PMADDUW:
				case MMI3_PMULTUW:
				case MMI3_PNOR:
				case MMI3_POR:
				case MMI3_PSRAVW:
					printf("%s,%s,%s", regnames[rd],
					    regnames[rs], regnames[rt]);
					break;

				default:printf("(UNIMPLEMENTED)");
				}
				break;

			default:printf("(UNIMPLEMENTED)");
			}
			break;
		}

		/*  SPECIAL2:  */
		printf("%s\t", special2_names[special6]);

		switch (special6) {

		case SPECIAL2_MADD:
		case SPECIAL2_MADDU:
		case SPECIAL2_MSUB:
		case SPECIAL2_MSUBU:
			if (rd != MIPS_GPR_ZERO)
				printf(mips_has_mult_rd(
				    &cpu->cd.mips.cpu_type) ? "%s," :
				    "WEIRD_NONZERO_RD(%s),", regnames[rd]);
			printf("%s,%s", regnames[rs], regnames[rt]);
			break;

		case SPECIAL2_MUL:
			/*  Apparently used both on R5900 and MIPS32:  */
			printf("%s,%s,%s", regnames[rd],
			    regnames[rs], regnames[rt]);
			break;

		case SPECIAL2_CLZ:
		case SPECIAL2_CLO:
		case SPECIAL2_DCLZ:
		case SPECIAL2_DCLO:
			printf("%s,%s", regnames[rd], regnames[rs]);
			break;

		default:
			printf("(UNIMPLEMENTED)");
		}
		break;

	case HI6_REGIMM:
		regimm5 = instr[2] & 0x1f;
		rs = ((instr[3] & 3) << 3) + ((instr[2] >> 5) & 7);
		imm = (instr[1] << 8) + instr[0];
		if (imm >= 32768)               
			imm -= 65536;

		switch (regimm5) {

		case REGIMM_BLTZ:
		case REGIMM_BGEZ:
		case REGIMM_BLTZL:
		case REGIMM_BGEZL:
		case REGIMM_BLTZAL:
		case REGIMM_BLTZALL:
		case REGIMM_BGEZAL:
		case REGIMM_BGEZALL:
			printf("%s\t%s,", regimm_names[regimm5], regnames[rs]);

			addr = (dumpaddr + 4) + (imm * 4);

			if (cpu->is_32bit)
				printf("0x%08" PRIx32, (uint32_t) addr);
			else
				printf("0x%016" PRIx64, (uint64_t) addr);
			break;

		case REGIMM_TGEI:
		case REGIMM_TGEIU:
		case REGIMM_TLTI:
		case REGIMM_TLTIU:
		case REGIMM_TEQI:
		case REGIMM_TNEI:
			printf("%s\t%s,", regimm_names[regimm5], regnames[rs]);

			if (cpu->is_32bit)
				printf("0x%" PRIx32, (uint32_t) imm);
			else
				printf("0x%" PRIx64, (uint64_t) imm);
			break;

		case REGIMM_SYNCI:
			printf("%s\t%i(%s)", regimm_names[regimm5],
			    imm, regnames[rs]);
			break;

		default:
			printf("unimplemented regimm5 = 0x%02x", regimm5);
		}
		break;
	default:
		printf("unimplemented hi6 = 0x%02x", hi6);
	}

disasm_ret:
	printf("\n");
	return sizeof(instrword);
}


/*
 *  mips_cpu_register_dump():
 *
 *  Dump cpu registers in a relatively readable format.
 *
 *  gprs: set to non-zero to dump GPRs and hi/lo/pc
 *  coprocs: set bit 0..3 to dump registers in coproc 0..3.
 */
void mips_cpu_register_dump(struct cpu *cpu, int gprs, int coprocs)
{
	int coprocnr, i, bits32;
	uint64_t offset;
	char *symbol;
	int bits128 = cpu->cd.mips.cpu_type.rev == MIPS_R5900;

	bits32 = cpu->is_32bit;

	if (gprs) {
		/*  Special registers (pc, hi/lo) first:  */
		symbol = get_symbol_name(&cpu->machine->symbol_context,
		    cpu->pc, &offset);

		if (bits32)
			printf("cpu%i:  pc = %08" PRIx32,
			    cpu->cpu_id, (uint32_t) cpu->pc);
		else if (bits128)
			printf("cpu%i:  pc=%016" PRIx64,
			    cpu->cpu_id, (uint64_t) cpu->pc);
		else
			printf("cpu%i:    pc = 0x%016" PRIx64,
			    cpu->cpu_id, (uint64_t) cpu->pc);

		printf("    <%s>\n", symbol != NULL? symbol :
		    " no symbol ");

		if (bits32)
			printf("cpu%i:  hi = %08" PRIx32"  lo = %08" PRIx32"\n",
			    cpu->cpu_id, (uint32_t) cpu->cd.mips.hi,
			    (uint32_t) cpu->cd.mips.lo);
		else if (bits128) {
			printf("cpu%i:  hi=%016" PRIx64"%016" PRIx64"  lo="
			    "%016" PRIx64"%016" PRIx64"\n", cpu->cpu_id,
			    cpu->cd.mips.hi1, cpu->cd.mips.hi,
			    cpu->cd.mips.lo1, cpu->cd.mips.lo);
		} else {
			printf("cpu%i:    hi = 0x%016" PRIx64"    lo = 0x%016"
			    PRIx64"\n", cpu->cpu_id,
			    (uint64_t) cpu->cd.mips.hi,
			    (uint64_t) cpu->cd.mips.lo);
		}

		/*  General registers:  */
		if (bits128) {
			/*  128-bit:  */
			for (i=0; i<32; i++) {
				int r = (i >> 1) + ((i & 1) << 4);
				if ((i & 1) == 0)
					printf("cpu%i:", cpu->cpu_id);
				if (r == MIPS_GPR_ZERO)
					printf("                           "
					    "          ");
				else
					printf(" %3s=%016" PRIx64"%016" PRIx64,
					    regnames[r], (uint64_t)
					    cpu->cd.mips.gpr_quadhi[r],
					    (uint64_t)cpu->cd.mips.gpr[r]);
				if ((i & 1) == 1)
					printf("\n");
			}
		} else if (bits32) {
			/*  32-bit:  */
			for (i=0; i<32; i++) {
				if ((i & 3) == 0)
					printf("cpu%i:", cpu->cpu_id);
				if (i == MIPS_GPR_ZERO)
					printf("               ");
				else
					printf(" %3s = %08" PRIx32, regnames[i],
					    (uint32_t)cpu->cd.mips.gpr[i]);
				if ((i & 3) == 3)
					printf("\n");
			}
		} else {
			/*  64-bit:  */
			for (i=0; i<32; i++) {
				int r = (i >> 1) + ((i & 1) << 4);
				if ((i & 1) == 0)
					printf("cpu%i:", cpu->cpu_id);
				if (r == MIPS_GPR_ZERO)
					printf("                           ");
				else
					printf("   %3s = 0x%016" PRIx64,
					    regnames[r],
					    (uint64_t)cpu->cd.mips.gpr[r]);
				if ((i & 1) == 1)
					printf("\n");
			}
		}
	}

	for (coprocnr=0; coprocnr<4; coprocnr++) {
		int nm1 = 1;

		if (bits32)
			nm1 = 3;

		if (!(coprocs & (1<<coprocnr)))
			continue;
		if (cpu->cd.mips.coproc[coprocnr] == NULL) {
			printf("cpu%i: no coprocessor %i\n",
			    cpu->cpu_id, coprocnr);
			continue;
		}

		/*  Coprocessor registers:  */
		for (i=0; i<32; i++) {
			/*  32-bit:  */
			if ((i & nm1) == 0)
				printf("cpu%i:", cpu->cpu_id);

			if (coprocnr == 0)
				printf(" %8s", cop0_names[i]);
			else
				printf(" c%i,%02i", coprocnr, i);

			if (bits32)
				printf("=%08x", (int)cpu->cd.mips.
				    coproc[coprocnr]->reg[i]);
			else {
				if (coprocnr == 0 && (i == COP0_COUNT
				    || i == COP0_COMPARE || i == COP0_INDEX
				    || i == COP0_RANDOM || i == COP0_WIRED))
					printf(" =         0x%08x",
					    (int) cpu->cd.mips.coproc[
					    coprocnr]->reg[i]);
				else
					printf(" = 0x%016" PRIx64, (uint64_t)
					    cpu->cd.mips.coproc[
					    coprocnr]->reg[i]);
			}

			if ((i & nm1) == nm1)
				printf("\n");

			/*  Skip the last 16 cop0 registers on R3000 etc.  */
			if (coprocnr == 0 && cpu->cd.mips.cpu_type.isa_level < 3
			    && i == 15)
				i = 31;
		}

		if (coprocnr == 0 && cpu->cd.mips.cpu_type.isa_level >= 32) {
			printf("cpu%i: ", cpu->cpu_id);
			printf("config_select1 = 0x");
			if (cpu->is_32bit)
				printf("%08" PRIx32,
				    (uint32_t)cpu->cd.mips.cop0_config_select1);
			else
				printf("%016" PRIx64,
				    (uint64_t)cpu->cd.mips.cop0_config_select1);
			printf("\n");
		}

		/*  Floating point control registers:  */
		if (coprocnr == 1) {
			for (i=0; i<32; i++)
				switch (i) {
				case MIPS_FPU_FCIR:
					printf("cpu%i: fcr0  (fcir) = 0x%08x\n",
					    cpu->cpu_id, (int)cpu->cd.mips.
					    coproc[coprocnr]->fcr[i]);
					break;
				case MIPS_FPU_FCCR:
					printf("cpu%i: fcr25 (fccr) = 0x%08x\n",
					    cpu->cpu_id, (int)cpu->cd.mips.
					    coproc[coprocnr]->fcr[i]);
					break;
				case MIPS_FPU_FCSR:
					printf("cpu%i: fcr31 (fcsr) = 0x%08x\n",
					    cpu->cpu_id, (int)cpu->cd.mips.
					    coproc[coprocnr]->fcr[i]);
					break;
				}
		}
	}

	if (cpu->cd.mips.rmw) {
		printf("cpu%i: Read-Modify-Write in progress, address "
		    "0x%016" PRIx64"\n", cpu->cpu_id, cpu->cd.mips.rmw_addr);
	}
}


/*
 *  mips_cpu_interrupt_assert(), mips_cpu_interrupt_deassert():
 *
 *  Assert or deassert a MIPS CPU interrupt by masking in or out bits
 *  in the CAUSE register of coprocessor 0.
 */
void mips_cpu_interrupt_assert(struct interrupt *interrupt)
{
	struct cpu *cpu = (struct cpu *) interrupt->extra;
	cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] |= interrupt->line;
}
void mips_cpu_interrupt_deassert(struct interrupt *interrupt)
{
	struct cpu *cpu = (struct cpu *) interrupt->extra;
	cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] &= ~interrupt->line;
}


/*
 *  mips_cpu_set_r3000_cache_sizes():
 *
 *  Gives an R2000/R3000 the primary caches of its board (they are chips
 *  outside the CPU, so a CPU type has no fixed sizes).  The sizes are in
 *  bytes, and powers of two.
 */
void mips_cpu_set_r3000_cache_sizes(struct cpu *cpu, int icache_size,
	int dcache_size)
{
	int i, j;

	for (i=CACHE_DATA; i<=CACHE_INSTRUCTION; i++) {
		int size = i == CACHE_DATA? dcache_size : icache_size;
		int n_lines = size / cpu->cd.mips.cache_linesize[i];
		struct r3000_cache_line *rp;

		for (j = 0; (1 << j) < size; j++)
			;
		if (i == CACHE_DATA)
			cpu->cd.mips.cache_pdcache = j;
		else
			cpu->cd.mips.cache_picache = j;

		cpu->cd.mips.cache_size[i] = size;
		cpu->cd.mips.cache_mask[i] = size - 1;

		free(cpu->cd.mips.cache[i]);
		CHECK_ALLOCATION(cpu->cd.mips.cache[i] = (unsigned char *)
		    malloc(size));
		memset(cpu->cd.mips.cache[i], 0, size);

		free(cpu->cd.mips.cache_tags[i]);
		CHECK_ALLOCATION(cpu->cd.mips.cache_tags[i] =
		    malloc(n_lines * sizeof(struct r3000_cache_line)));
		rp = (struct r3000_cache_line *) cpu->cd.mips.cache_tags[i];
		for (j = 0; j < n_lines; j++) {
			rp[j].tag_paddr = 0;
			rp[j].tag_valid = 0;
		}
	}

	/*  A board with real cache sizes also gets the model of stale
	    words in the data cache (see memory_r3000_stale()):  */
	if (cpu->cd.mips.r3000_stale == NULL) {
		struct r3000_stale *st;
		int n = dcache_size / 4;

		CHECK_ALLOCATION(st = (struct r3000_stale *)
		    malloc(sizeof(*st)));
		memset(st, 0, sizeof(*st));
		st->n_lines = n;
		st->n_pages = cpu->machine->physical_ram_in_mb << 8;
		CHECK_ALLOCATION(st->valid = (uint8_t *) calloc(n, 1));
		CHECK_ALLOCATION(st->paddr = (uint32_t *)
		    calloc(n, sizeof(uint32_t)));
		CHECK_ALLOCATION(st->value = (uint32_t *)
		    calloc(n, sizeof(uint32_t)));
		CHECK_ALLOCATION(st->when = (int64_t *)
		    calloc(n, sizeof(int64_t)));
		CHECK_ALLOCATION(st->page_cached = (uint8_t *)
		    calloc(st->n_pages, 1));
		CHECK_ALLOCATION(st->page_stale = (uint16_t *)
		    calloc(st->n_pages, sizeof(uint16_t)));
		cpu->cd.mips.r3000_stale = st;
	}
}


/*
 *  mips_cpu_reset():
 *
 *  A hardware reset: the CPU starts at the reset vector in kernel mode,
 *  with interrupts disabled and the bootstrap exception vectors.  Call it
 *  between instructions (from a device's tick function), not from a
 *  device access.
 */
void mips_cpu_reset(struct cpu *cpu)
{
	uint64_t *reg = cpu->cd.mips.coproc[0]->reg;

	reg[COP0_STATUS] = (int32_t)
	    (((uint32_t)0x3 << STATUS_CU_SHIFT) | STATUS_BEV);
	reg[COP0_CAUSE] &= CAUSE_IP_MASK;
	reg[COP0_HWRENA] = 0;
	cpu->delay_slot = NOT_DELAYED;
	cpu->pc = (int32_t)0xbfc00000;

	/*  Forget every translation: the reset leaves kernel mode with
	    the cache not isolated.  */
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	cpu_create_or_reset_tc(cpu);

	if (cpu->is_32bit)
		mips32_pc_to_pointers(cpu);
	else
		mips_pc_to_pointers(cpu);
}


/*
 *  mips_is_allegrex():
 *
 *  Returns 1 for the CPU of the Playstation Portable.
 */
int mips_is_allegrex(const struct mips_cpu_type_def *type)
{
	return type->rev == 0 && type->isa_level == 2;
}


/*
 *  mips_has_cop1x():
 *
 *  Returns 1 if the opcode of COP3 is COP1X:  in MIPS IV, MIPS64, and release 2
 *  of MIPS32 (MIPS32 Architecture For Programmers, vol. II-A, rev 3.02, table
 *  A.2; it is COP3 in release 1: vol. I, rev 0.95, table A-2).
 */
int mips_has_cop1x(const struct mips_cpu_type_def *type)
{
	return type->isa_level >= 4 &&
	    (type->isa_level != 32 || type->isa_revision >= 2);
}


/*
 *  mips_is_tx39():
 *
 *  Returns 1 for a CPU of Toshiba's TX39 family.  (The R4650 has the same
 *  implementation number.)
 */
static int mips_is_tx39(const struct mips_cpu_type_def *type)
{
	return type->rev == MIPS_TX3900 && type->isa_level == 1;
}


/*
 *  mips_has_mult_rd():
 *
 *  Returns 1 if mult and multu also write the low half of the product to rd:
 *  on the R5900 and TX79 (TX79 Core Architecture User's Manual, p. B-23 and
 *  B-25), and the TX39 (TX39 Family Core Architecture User's Manual, p. 166 and
 *  167).
 */
int mips_has_mult_rd(const struct mips_cpu_type_def *type)
{
	return type->rev == MIPS_R5900 || type->rev == MIPS_TX7900 ||
	    mips_is_tx39(type);
}


/*
 *  mips_has_pref():
 *
 *  Returns 1 if the opcode of LWC3 is PREF:  in MIPS IV and later, and on the
 *  R5900 and TX79 (EE Core Instruction Set Manual, p. 96 and 396; TX79 Core
 *  Architecture User's Manual, p. A-91 and A-141).
 */
int mips_has_pref(const struct mips_cpu_type_def *type)
{
	return type->isa_level >= 4 || type->rev == MIPS_R5900 ||
	    type->rev == MIPS_TX7900;
}


/*
 *  mips_cache_translates():
 *
 *  Returns 1 if a cache operation (bits 20..16 of the instruction) can cause Address
 *  Error, TLB Refill, and TLB Invalid exceptions, 2 if only Address Errors, and 0 if
 *  none of them.
 *
 *  Usually, all can, also those which only use the address as an index (R4000
 *  Microprocessor User's Manual, 2nd ed., p. A-43; VR5000/VR10000 Instruction
 *  manual, p. 72; VR4181 User's Manual, p. 594; MIPS32 Architecture For Programmers,
 *  vol. II-A, rev 3.02, p. 92 and 96).
 *
 *  On the R5900, these can: the hit operations of the data cache, and Fill and Hit
 *  Invalidate of the instruction cache (EE Core Instruction Set Manual, p. 294 to
 *  313).  The TX79 has the same ones (TX79 Core Architecture User's Manual, p. C-7,
 *  lists the exceptions for all, but see erratum FLX03, p. 1-9).
 *
 *  On the SB-1, only the hit operations of the data cache cause TLB exceptions, but
 *  all can cause Address Errors (SB-1 Core User Manual, p. 6-101 to 6-106).
 *
 *  The TX39 only has Coprocessor Unusable (TX39 Family Core Architecture User's
 *  Manual, p. 133 and 134).  XXX guess: the R6000 and the Allegrex, too.
 */
int mips_cache_translates(const struct mips_cpu_type_def *type, int op)
{
	if (type->isa_level <= 2)
		return 0;

	switch (type->rev) {
	case MIPS_R5900:
	case MIPS_TX7900:
		return op == 0x0b || op == 0x0e || op == 0x12 || op == 0x18 ||
		    op == 0x1a || op == 0x1c;
	case 0x400 + MIPS_SB1:
		return (op & 3) == 1 && (op >> 2) >= 4 && (op >> 2) <= 6 ?
		    1 : 2;
	}

	return 1;
}


/*
 *  mips_is_address_error():
 *
 *  Returns 1 if a load from this address would cause an Address Error, as in
 *  translate_v2p_generic().  (Not for unaligned addresses, and not for the R2000 and
 *  R3000.)
 */
int mips_is_address_error(struct cpu *cpu, uint64_t vaddr)
{
	uint32_t status = cpu->cd.mips.coproc[0]->reg[COP0_STATUS];

	if (status & (STATUS_EXL | STATUS_ERL) ||
	    (status & STATUS_KSU_MASK) >> STATUS_KSU_SHIFT != KSU_USER)
		return 0;
	if (status & STATUS_UX)
		return vaddr > (ENTRYHI_VPN2_MASK | 0x1fff);
	return (int32_t) vaddr < 0;
}


/*
 *  mips_loadstore_coproc():
 *
 *  Tells which coprocessor (2 or 3) the opcode of LWC2, SWC2, LDC2, SDC2, LWC3,
 *  SWC3, LDC3, or SDC3 loads or stores.  It causes a Coprocessor Unusable exception
 *  if that isn't usable.  Returns 0 if the opcode is a Reserved Instruction, or
 *  another one, instead.
 *
 *  LDC2 and SDC2 are not in MIPS I, LWC3 and SWC3 only in MIPS I and II, and LDC3
 *  and SDC3 only in MIPS II: later, they are LD and SD (MIPS IV
 *  Instruction Set, rev 3.2, tables A-37 to A-40, and p. A-190; MIPS32
 *  Architecture For Programmers, vol. II-A, rev 3.02, table A.2; VR4100 Series
 *  Architecture User's Manual, p. 383).  A TX39 has none of them (TX39 Family
 *  Core Architecture User's Manual, p. 71 and 196), nor has a TX79 (TX79 Core
 *  Architecture User's Manual, p. A-141).  The R5900 only has LQC2 and SQC2, in
 *  the place of LDC2 and SDC2 (EE Core Instruction Set Manual, p. 396).
 *
 *  XXX guess: the Allegrex has those for coprocessor 2, but not the others.
 */
int mips_loadstore_coproc(const struct mips_cpu_type_def *type, int opcode)
{
	if (mips_is_tx39(type) || type->rev == MIPS_TX7900)
		return 0;

	switch (opcode) {
	case HI6_LWC2:
	case HI6_SWC2:
		return type->rev != MIPS_R5900 ? 2 : 0;
	case HI6_LDC2:
	case HI6_SDC2:
		return type->isa_level >= 2 ? 2 : 0;
	case HI6_LWC3:
	case HI6_SWC3:
		return type->isa_level <= 2 && !mips_is_allegrex(type) ? 3 : 0;
	case HI6_LD:			/*  (LDC3 and SDC3)  */
	case HI6_SD:
		return type->isa_level == 2 && !mips_is_allegrex(type) ? 3 : 0;
	}

	return 0;
}


/*
 *  mips_has_mad():
 *
 *  Returns 1 for the CPUs before MIPS32 that have mad, madu, and mul in SPECIAL2:
 *  the R4650 (IDT79R4640/R4650 Hardware User's Manual, p. A-89, A-90, A-99, and
 *  A-154), RM7000 (RM7000A data sheet, PMC-2002227, p. 17 to 19), and RM5200.
 *
 *  XXX guess: the data sheet has no opcodes; they are the R4650's.  Also, the
 *  RM5200 is the same as the RM7000 here.
 */
static int mips_has_mad(const struct mips_cpu_type_def *type)
{
	return (type->rev == MIPS_R4650 && type->isa_level == 3) ||
	    type->rev == MIPS_RM5200 || type->rev == MIPS_RM7000;
}


/*
 *  mips_vr5432_mult_name():
 *
 *  The VR5432 has other multiplications in the place of mult and multu, with a
 *  nonzero value in bits 10..6 (User's Manual, vol. 2, p. 459 to 462, 473 to
 *  476, 484 to 490, and 497).  Returns the name if iword is one of them, or
 *  NULL.
 */
const char *mips_vr5432_mult_name(const struct mips_cpu_type_def *type,
	uint32_t iword)
{
	static const char *names[8][2] = {
		{ "mul", "mulu" }, { "muls", "mulsu" },
		{ "macc", "maccu" }, { "msac", "msacu" },
		{ "mulhi", "mulhiu" }, { "mulshi", "mulshiu" },
		{ "macchi", "macchiu" }, { "msachi", "msachiu" } };
	int function = iword & 0x3f, sa = (iword >> 6) & 0x1f;

	if (type->rev != MIPS_R5400 || (iword >> 26) != HI6_SPECIAL ||
	    (function != SPECIAL_MULT && function != SPECIAL_MULTU))
		return NULL;

	/*  XXX guess: the other values are a plain mult or multu.  */
	if (!(sa & 1) || sa >= 16)
		return NULL;

	return names[sa >> 1][function == SPECIAL_MULTU];
}


/*
 *  mips_has_cop1_instruction():
 *
 *  Helper for mips_has_instruction(), which see.
 */
static int mips_has_cop1_instruction(const struct mips_cpu_type_def *type,
	uint32_t iword)
{
	int level = type->isa_level;
	int release2 = level >= 32 && type->isa_revision >= 2;
	int is_r5900 = type->rev == MIPS_R5900;
	int fmt = (iword >> 21) & 0x1f, function = iword & 0x3f;

	/*
	 *  The condition code of c.cond.  It must be 0 before MIPS IV (MIPS IV
	 *  Instruction Set, rev 3.2, p. B-40).  XXX guess: another one is
	 *  reserved, as for a branch.
	 */
	int cc = (iword >> 8) & 7;

	/*  64-bit fixed-point, and paired-single:  */
	int has_l = level == 3 || level == 4 || level == 64 || release2;
	int has_ps = level == 64 || release2;
	int has_mips3d = type->rev == 0x400 + MIPS_SB1 ||
	    type->rev == 0x500 + MIPS_SR7100;

	switch (fmt) {

	case COPz_MFCz:		case COPz_MTCz:
	case COPz_CFCz:		case COPz_CTCz:
		return 1;

	case COPz_DMFCz:	case COPz_DMTCz:	/*  (64-bit)  */
		return !is_r5900;

	case 0x03:		/*  mfhc1  */
	case 0x07:		/*  mthc1  */
		return release2;

	case COPz_BCzc:
		/*  bc1fl and bc1tl:  (XXX guess: a TX39 with an FPU has them,
		    like its other branches of this kind)  */
		if (iword & 0x20000 && level < 2 && type->rev != MIPS_TX3900)
			return 0;

		/*  Only MIPS IV has condition codes 1..7:  */
		return level >= 4 || ((iword >> 18) & 7) == 0;

	case 0x09:		/*  bc1any2  */
	case 0x0a:		/*  bc1any4  */
		return has_mips3d;

	case COP1_FMT_S:
	case COP1_FMT_D:
		/*
		 *  The R5900 has no double precision, and some functions of its
		 *  own.  The rest is "undefined", not reserved.
		 */
		if (is_r5900) {
			if (fmt == COP1_FMT_D)
				return 0;
			switch (function) {
			case 0x00: case 0x01: case 0x02: case 0x03: /* add... */
			case 0x04: case 0x05: case 0x06: case 0x07: /* sqrt... */
			case 0x16:				/*  rsqrt  */
			case 0x18: case 0x19: case 0x1a:	/*  adda, suba,
								    mula  */
			case 0x1c: case 0x1d:		/*  madd, msub  */
			case 0x1e: case 0x1f:		/*  madda, msuba  */
			case 0x24:			/*  cvt.w  */
			case 0x28: case 0x29:		/*  max, min  */
				return 1;
			case 0x30: case 0x32:		/*  c.f, c.eq  */
			case 0x34: case 0x36:		/*  c.lt, c.le  */
				return cc == 0;
			}
			return 0;
		}

		switch (function) {
		case 0x00: case 0x01: case 0x02: case 0x03:	/*  add...  */
		case 0x05: case 0x06: case 0x07:	/*  abs, mov, neg  */
		case 0x24:				/*  cvt.w  */
			return 1;
		case 0x04:				/*  sqrt  */
		case 0x0c: case 0x0d: case 0x0e: case 0x0f:	/*  round.w... */
			return level >= 2;
		case 0x08: case 0x09: case 0x0a: case 0x0b:	/*  round.l... */
		case 0x25:				/*  cvt.l  */
			return has_l;
		case 0x11: case 0x12: case 0x13:	/*  movcf, movz, movn  */
			return level >= 4;
		case 0x15: case 0x16:			/*  recip, rsqrt  */
			return level == 4 || level == 64 || release2;
		case 0x1c: case 0x1d: case 0x1e: case 0x1f:	/*  recip2...  */
			return has_mips3d;
		case 0x20:				/*  cvt.s  */
			return fmt == COP1_FMT_D;
		case 0x21:				/*  cvt.d  */
			return fmt == COP1_FMT_S;
		case 0x26:				/*  cvt.ps  */
			return fmt == COP1_FMT_S && has_ps;
		}
		return function >= 0x30 &&		/*  c.cond  */
		    (level >= 4 || cc == 0);

	case COP1_FMT_W:
	case COP1_FMT_L:
		if (fmt == COP1_FMT_L && !has_l)
			return 0;
		if (is_r5900)
			return fmt == COP1_FMT_W && function == 0x20;
		return function == 0x20 || function == 0x21 ||
		    (function == 0x26 && fmt == COP1_FMT_W && has_mips3d);

	case COP1_FMT_PS:
		if (!has_ps)
			return 0;
		switch (function) {
		case 0x00: case 0x01: case 0x02:	/*  add, sub, mul  */
		case 0x05: case 0x06: case 0x07:	/*  abs, mov, neg  */
		case 0x11: case 0x12: case 0x13:	/*  movcf, movz, movn  */
		case 0x20: case 0x28:			/*  cvt.s.pu, .pl  */
		case 0x2c: case 0x2d: case 0x2e: case 0x2f:	/*  pll...  */
			return 1;
		case 0x18: case 0x1a:			/*  addr, mulr  */
		case 0x1c: case 0x1d: case 0x1e: case 0x1f:	/*  recip2...  */
		case 0x24:				/*  cvt.pw  */
			return has_mips3d;
		}
		return function >= 0x30;		/*  c.cond  */
	}

	return 0;
}


/*
 *  mips_has_cop0_instruction():
 *
 *  Helper for mips_has_instruction(), which see.  (Of those with bit 25, only
 *  for rfe, eret, deret, and wait: the others are checked in to_be_translated.)
 */
static int mips_has_cop0_instruction(const struct mips_cpu_type_def *type,
	uint32_t iword)
{
	int level = type->isa_level;
	int release2 = level >= 32 && type->isa_revision >= 2;

	if (iword & (1 << 25)) {
		switch (iword & 0x3f) {
		case COP0_RFE:
			/*
			 *  Reserved since MIPS III (MIPS R4000 Microprocessor
			 *  User's Manual, 2nd ed., p. A-182; VR10000 Series
			 *  User's Manual, p. 327; MIPS32 Architecture For
			 *  Programmers, vol. II-A, rev 3.02, table A.12).
			 *  XXX guess: also on the R5900 and TX79, where it is
			 *  "undefined", and on the Allegrex.
			 */
			return level <= 2 && !mips_is_allegrex(type);
		case COP0_ERET:
			/*
			 *  Reserved on the TX39 (TX39 Family Core Architecture
			 *  User's Manual, p. 197).  XXX guess: also on the other
			 *  CPUs with rfe.
			 */
			return level >= 3 || mips_is_allegrex(type);
		case COP0_DERET:
			/*
			 *  On the TX39 (p. 138), and in MIPS32/64 with EJTAG
			 *  (table A.12), which the emulated CPUs don't have,
			 *  according to their Config1 register.  XXX guess: it
			 *  is reserved on those where it is "invalid".
			 */
			return mips_is_tx39(type);
		case COP0_WAIT:
			/*
			 *  In MIPS32/64, and on the R5000, but not on the
			 *  R10000 (VR5000/VR10000 Instruction manual, p. 207),
			 *  on the R4650 and the rest of the "Orion family", the
			 *  R4600 and R4700 (IDT79R4640/R4650 Hardware User's
			 *  Manual, p. 1-11 and A-151), and on the RM7000
			 *  (RM7000A data sheet, PMC-2002227, section 4.36).
			 *  XXX guess: also on the RM5200.
			 */
			return level >= 32 || type->rev == MIPS_R4600 ||
			    type->rev == MIPS_R4700 ||
			    type->rev == MIPS_R5000 ||
			    type->rev == MIPS_RM5200 ||
			    type->rev == MIPS_RM7000 ||
			    (type->rev == MIPS_R4650 && !mips_is_tx39(type));
		}
		return 1;
	}

	switch ((iword >> 21) & 0x1f) {

	case COPz_MFCz:		case COPz_MTCz:
		return 1;

	case COPz_DMFCz:	case COPz_DMTCz:
		return type->rev != MIPS_R5900 && type->rev != MIPS_TX7900;

	case COPz_CFCz:		case COPz_CTCz:
		/*
		 *  Reserved, or "not valid" for coprocessor 0 (MIPS R4000
		 *  Microprocessor User's Manual, 2nd ed., p. A-48 and A-50;
		 *  IDT R30xx Family Software Reference Manual, p. A-22 and
		 *  A-24).  XXX guess: the latter are reserved, too, and the
		 *  Allegrex has them.
		 */
		return mips_is_allegrex(type);

	case COPz_BCzc:
		/*
		 *  Not in MIPS32/64.  The R5000 and R10000 cause a Reserved
		 *  Instruction exception (VR5000/VR10000 Instruction manual,
		 *  p. 13).  XXX guess: so do the other MIPS IV CPUs, except
		 *  the VR5432, whose opcode table (vol. 2, p. 565) has them.
		 */
		if (level >= 4 && type->rev != MIPS_R5400)
			return 0;
		/*  bc0fl and bc0tl:  */
		if (iword & 0x20000 && level < 2 && !mips_is_tx39(type))
			return 0;
		return ((iword >> 18) & 7) == 0;

	case 0x0a:		/*  rdpgpr  */
	case COPz_MFMCz:	/*  ei, di  */
	case 0x0e:		/*  wrpgpr  */
		return release2;
	}

	return 0;
}


/*
 *  mips_has_mmi_instruction():
 *
 *  Helper for mips_has_instruction(), which see.  Only for the R5900 and TX79,
 *  which have MMI instead of SPECIAL2 (EE Core Instruction Set Manual, p. 399 to
 *  403; TX79 Core Architecture User's Manual, p. B-163 to B-165).
 *
 *  Undefined formats of pmfhl and pmthl are reserved, too, since the "minor opcode" is
 *  bits 10..0 (TX79, p. 5-22, B-102, and B-116).  XXX guess: also on the R5900, whose
 *  manual only lists the defined ones (p. 227 to 233, and 244).
 */
static int mips_has_mmi_instruction(uint32_t iword)
{
	/*  A bit for each value of the function field, bits 10..6:  */
	switch (iword & 0x3f) {
	case MMI_MMI0:	return (0xcfff07ffU >> ((iword >> 6) & 0x1f)) & 1;
	case MMI_MMI1:	return (0x0f7704feU >> ((iword >> 6) & 0x1f)) & 1;
	case MMI_MMI2:	return (0xfc3f771dU >> ((iword >> 6) & 0x1f)) & 1;
	case MMI_MMI3:	return (0x4c0c7709U >> ((iword >> 6) & 0x1f)) & 1;
	case MMI_PMFHL:	return ((iword >> 6) & 0x1f) <= 4;
	case MMI_PMTHL:	return ((iword >> 6) & 0x1f) == 0;
	}

	/*  The same for bits 5..0:  */
	return (0xd0d303030f0f0313ULL >> (iword & 0x3f)) & 1;
}


/*
 *  mips_has_special3_instruction():
 *
 *  Helper for mips_has_instruction(), which see.  Only for release 2 of MIPS32/64
 *  (MIPS64 Architecture For Programmers, vol. II, rev 2.50, tables A-6 and A-13,
 *  and MIPS32, vol. II-A, rev 3.02, p. 211, 212, and 291), with the DSP ASE on
 *  the 24KE (MIPS32 Architecture For Programmers, vol. IV-e, rev 1.00, tables 5-3
 *  and 5-5 to 5-11).
 */
static int mips_has_special3_instruction(const struct mips_cpu_type_def *type,
	uint32_t iword)
{
	int has_dsp = type->rev == 0x100 + MIPS_24KE;
	int sa = (iword >> 6) & 0x1f;
	uint32_t dsp_ops = 0;	/*  a bit for each op in the sa field  */

	switch (iword & 0x3f) {

	case SPECIAL3_EXT:
	case SPECIAL3_DEXT:	case SPECIAL3_DEXTM:	case SPECIAL3_DEXTU:
	case SPECIAL3_INS:
	case SPECIAL3_DINS:	case SPECIAL3_DINSM:	case SPECIAL3_DINSU:
		return 1;

	/*
	 *  XXX guess: undefined values of the sa field, here and in the DSP ASE,
	 *  are reserved.  (They "may or may not" cause this exception.)
	 */
	case SPECIAL3_BSHFL:
		return sa == BSHFL_WSBH || sa == BSHFL_SEB || sa == BSHFL_SEH;
	case SPECIAL3_DBSHFL:
		return sa == BSHFL_DSBH || sa == BSHFL_DSHD;

	case SPECIAL3_RDHWR:
		/*
		 *  Registers 0..3 are in all CPUs.  4..28 are reserved, and 29
		 *  (UserLocal), 30, and 31 are reserved if they don't exist,
		 *  as here.
		 */
		return ((iword >> 11) & 0x1f) <= 3;

	/*  DSP ASE:  */
	case 0x0a:	dsp_ops = 0x00000051; break;	/*  lx  */
	case 0x0c:	dsp_ops = 0xffffffff; break;	/*  insv  */
	case 0x10:	dsp_ops = 0xb0d7ccf3; break;	/*  addu.qb  */
	case 0x11:	dsp_ops = 0x0030df7f; break;	/*  cmpu.eq.qb  */
	case 0x12:	dsp_ops = 0xf8023efc; break;	/*  absq_s.ph  */
	case 0x13:	dsp_ops = 0x00f0ff0f; break;	/*  shll.qb  */
	case 0x30:	dsp_ops = 0x0055b8f8; break;	/*  dpaq.w.ph  */
	case 0x38:	dsp_ops = 0x8c0cccff; break;	/*  extr.w  */
	}

	return has_dsp && (dsp_ops >> sa) & 1;
}


/*
 *  mips_has_instruction():
 *
 *  Tells whether the emulated CPU has an instruction of the SPECIAL, SPECIAL2,
 *  SPECIAL3, REGIMM, COP0 (see above), COP1, COP2, or COP3/COP1X class, a branch
 *  likely, ll, sc, lld, scd, ldc1, sdc1, cache, lq, or sq.  If not, it
 *  causes an exception, as on a real CPU (Reserved Instruction, or for COP1, see
 *  coproc_cop1_reserved(), and for COP0, cop0_reserved in cpu_mips_instr.c).
 *  If it does, but it isn't implemented, the emulation stops, which shows it to
 *  the user.
 *
 *  64-bit instructions aren't checked here; see x64 in to_be_translated.
 *
 *  The sources are:
 *
 *	MIPS IV Instruction Set, rev 3.2: tables A-37 to A-41, and
 *	B-23 to B-27.
 *	MIPS32 Architecture For Programmers, vol. II-A, rev 3.02: tables A.3,
 *	A.4, A.5, A.11, and A.13 to A.17 (and vol. I, rev 0.95, for release 1).
 *	MIPS R4000 Microprocessor User's Manual, 2nd ed., p. A-181, A-182.
 *	VR4100 Series Architecture User's Manual, p. 33, 383, and 384; VR4100
 *	User's Manual, 3rd ed., p. 433 and 442; VR4102 User's Manual, 2nd ed.,
 *	p. 115 and 674.
 *	VR5432 User's Manual, vol. 2: p. 565, and table 16-7, p. 332 (MIPS IV
 *	instructions which are not in the figure on p. 565).
 *	TX39 Family Core Architecture User's Manual, p. 196, 197.
 *	TX79 Core Architecture User's Manual, p. A-141, A-142, C-41, D-40,
 *	D-41.
 *	EE Core Instruction Set Manual, p. 396 to 404, and 406 to 408
 *	(R5900).
 *	SB-1 User's Manual, table 4-9 (MIPS-3D).
 *	IDT79R4640/R4650 Hardware User's Manual, p. A-154, A-155, B-46.
 *	VR5432 User's Manual, vol. 2, p. 337, 406 to 408, 502, 503 (rotates).
 *
 *  XXX guess: there is no manual for the Allegrex.  Its instructions are those
 *  in the opcode table of the PSP homebrew toolchain's assembler (pspdev's
 *  binutils), and anything else in SPECIAL2 and SPECIAL3 is reserved.
 *
 *  XXX guess: the other CPUs without a manual here (RM5200, RM7000, ...) add
 *  nothing to these classes.  In doubt (MIPS-3D on the SR7100), this returns 1.
 */
int mips_has_instruction(struct cpu *cpu, uint32_t iword)
{
	const struct mips_cpu_type_def *type = &cpu->cd.mips.cpu_type;
	int level = type->isa_level;
	int release2 = level >= 32 && type->isa_revision >= 2;
	int is_r5900 = type->rev == MIPS_R5900 || type->rev == MIPS_TX7900;
	int is_tx39 = mips_is_tx39(type);
	int is_allegrex = mips_is_allegrex(type);
	int has_rotate = release2 || type->rev == MIPS_R5400 || is_allegrex;

	switch (iword >> 26) {

	case HI6_SPECIAL:
		if (is_allegrex) {
			switch (iword & 0x3f) {
			case ALLEGREX_CLZ:	case ALLEGREX_CLO:
			case ALLEGREX_MADD:	case ALLEGREX_MADDU:
			case ALLEGREX_MSUB:	case ALLEGREX_MSUBU:
			case ALLEGREX_MAX:	case ALLEGREX_MIN:
				return 1;
			}
		}

		switch (iword & 0x3f) {
		case SPECIAL_SRL:	case SPECIAL_DSRL:
		case SPECIAL_DSRL32:
			/*  With 1 in the rs field, a rotate:  */
			if (((iword >> 21) & 0x1f) == 1)
				return has_rotate;
			/*  Fall-through  */
		case SPECIAL_SLL:	case SPECIAL_SRA:
		case SPECIAL_DSLL:	case SPECIAL_DSRA:
		case SPECIAL_DSLL32:	case SPECIAL_DSRA32:
			/*  XXX guess: other values are reserved.  (In release
			    2, the result is "unpredictable".)  */
			return ((iword >> 21) & 0x1f) == 0 || release2;
		case SPECIAL_SRLV:	case SPECIAL_DSRLV:
			/*  XXX guess: reserved without rotates, like srl.  */
			return ((iword >> 6) & 0x1f) != 1 || has_rotate;
		case 0x01:		/*  movf, movt  */
			return level >= 4;
		case SPECIAL_MOVZ:
		case SPECIAL_MOVN:
			return level >= 4 || is_r5900 || is_allegrex;
		case 0x0e:		/*  sdbbp  */
			return is_tx39;
		case SPECIAL_MFSA:	/*  or madd16, macc  */
		case SPECIAL_MTSA:	/*  or dmadd16, dmacc  */
			return is_r5900 || type->rev == MIPS_R4100;
		case SPECIAL_DMULT:	case SPECIAL_DMULTU:
		case SPECIAL_DDIV:	case SPECIAL_DDIVU:
			return !is_r5900;
		case SPECIAL_SYNC:
			return level >= 2 || is_tx39;
		case SPECIAL_TGE:	case SPECIAL_TGEU:
		case SPECIAL_TLT:	case SPECIAL_TLTU:
		case SPECIAL_TEQ:	case SPECIAL_TNE:
			return level >= 2;
		case 0x05: case 0x15: case 0x35: case 0x37:
		case 0x39: case 0x3d:
			return 0;
		}
		return 1;

	case HI6_REGIMM:
		/*
		 *  XXX guess: On MIPS I, the undefined ones "may" cause the
		 *  exception (MIPS IV Instruction Set, p. A-190), and they do
		 *  not on a TX39.  What they do instead isn't documented.
		 */
		switch ((iword >> 16) & 0x1f) {
		case REGIMM_BLTZ:	case REGIMM_BGEZ:
		case REGIMM_BLTZAL:	case REGIMM_BGEZAL:
			return 1;
		case REGIMM_BLTZL:	case REGIMM_BGEZL:
		case REGIMM_BLTZALL:	case REGIMM_BGEZALL:
			return level >= 2 || is_tx39;
		case REGIMM_TGEI:	case REGIMM_TGEIU:
		case REGIMM_TLTI:	case REGIMM_TLTIU:
		case REGIMM_TEQI:	case REGIMM_TNEI:
			return level >= 2;
		case REGIMM_MTSAB:
		case REGIMM_MTSAH:
			return is_r5900;
		case 0x1c:		/*  bposge32 (DSP ASE)  */
			return type->rev == 0x100 + MIPS_24KE;
		case REGIMM_SYNCI:
			return release2;
		}
		return 0;

	case HI6_SPECIAL2:
		if (is_allegrex) {
			switch (iword & 0x3f) {
			case 0x00:		/*  halt  */
			case 0x24: case 0x26:	/*  mfic, mtic  */
			case 0x3d:		/*  mfdr, mtdr  */
			case 0x3e: case 0x3f:	/*  dret, dbreak  */
				return 1;
			}
			return 0;
		}

		if (is_r5900)
			return mips_has_mmi_instruction(iword);

		/*
		 *  XXX guess: the TX39's others are reserved.  (They are
		 *  "invalid", but don't cause this exception: User's Manual,
		 *  p. 197, 198.)
		 */
		switch (iword & 0x3f) {
		case SPECIAL2_MADD:
		case SPECIAL2_MADDU:
			if (is_tx39 || mips_has_mad(type))
				return 1;
			break;
		case SPECIAL2_MUL:
			if (mips_has_mad(type))
				return 1;
			break;
		case VR5432_DBREAK:
			/*  mfdr, mtdr, and dret are only for Debug mode
			    (vol. 2, p. 744), which isn't implemented.  */
			if (type->rev == MIPS_R5400)
				return 1;
			break;
		}
		if (level < 32)
			return 0;

		/*
		 *  MIPS32/64 (table A.5).  sdbbp is reserved without EJTAG,
		 *  which the emulated CPUs don't have, according to their
		 *  Config1 register.
		 */
		switch (iword & 0x3f) {
		case SPECIAL2_MADD:	case SPECIAL2_MADDU:
		case SPECIAL2_MSUB:	case SPECIAL2_MSUBU:
		case SPECIAL2_MUL:
		case SPECIAL2_CLZ:	case SPECIAL2_CLO:
		case SPECIAL2_DCLZ:	case SPECIAL2_DCLO:
			return 1;
		}
		return 0;

	case HI6_SQ_SPECIAL3:
		if (is_allegrex) {
			switch (iword & 0x3f) {
			case SPECIAL3_EXT:
			case SPECIAL3_INS:
				return 1;
			case SPECIAL3_BSHFL:
				switch ((iword >> 6) & 0x1f) {
				case BSHFL_WSBH:	case BSHFL_WSBW:
				case BSHFL_SEB:		case BSHFL_SEH:
				case BSHFL_BITREV:
					return 1;
				}
			}
			return 0;
		}
		if (is_r5900)		/*  sq  */
			return 1;
		return release2 && mips_has_special3_instruction(type, iword);

	case HI6_LQ_MDMX:
		/*  MDMX is reserved if it isn't implemented (table A.2), which
		    is what the Config1 register of the SB-1 says here.  */
		return is_r5900;

	case HI6_BEQL:
	case HI6_BNEL:
	case HI6_BLEZL:
	case HI6_BGTZL:
		return level >= 2 || is_tx39;

	case HI6_LL:
	case HI6_LLD:
	case HI6_SC:
	case HI6_SCD:
		return level >= 2 && !is_r5900 && type->rev != MIPS_R4100;

	case HI6_CACHE:
		return level >= 2 || is_tx39;

	case HI6_COP0:
		return mips_has_cop0_instruction(type, iword);

	case HI6_LDC1:
	case HI6_SDC1:			/*  (the TX79 has them)  */
		return level >= 2 && type->rev != MIPS_R5900;

	case HI6_COP1:
		return mips_has_cop1_instruction(type, iword);

	case HI6_COP2:
		/*  Reserved on the TX79 (p. A-141).  */
		return type->rev != MIPS_TX7900;

	case HI6_COP3:
		/*
		 *  Not in MIPS III (MIPS IV Instruction Set, p. A-176 and
		 *  table A-39; R4000, p. A-181), nor on the R5900 and TX79
		 *  (EE Core, p. 396; TX79, p. A-141).
		 */
		if (!mips_has_cop1x(type))
			return level != 3;
		switch (iword & 0x3f) {
		case 0x00: case 0x01:		/*  lwxc1, ldxc1  */
		case 0x08: case 0x09:		/*  swxc1, sdxc1  */
		case 0x0f:			/*  prefx  */
		case 0x20: case 0x21:		/*  madd.s, .d  */
		case 0x28: case 0x29:		/*  msub.s, .d  */
		case 0x30: case 0x31:		/*  nmadd.s, .d  */
		case 0x38: case 0x39:		/*  nmsub.s, .d  */
			return 1;
		case 0x05: case 0x0d:		/*  luxc1, suxc1  */
		case 0x1e:			/*  alnv.ps  */
		case 0x26: case 0x2e: case 0x36: case 0x3e:  /*  madd.ps...  */
			return level == 64 || release2;
		}
		return 0;
	}

	return 1;
}


/*
 *  mips_cpu_exception():
 *
 *  Cause an exception in a CPU.  This sets a couple of coprocessor 0
 *  registers, and the program counter.
 *
 *	exccode		the exception code
 *	tlb		set to non-zero if the exception handler at
 *			0x80000000 should be used. (normal = 0x80000180)
 *	vaddr		virtual address (for some exceptions)
 *	coproc_nr	coprocessor number (for some exceptions)
 *	vaddr_vpn2	vpn2 (for some exceptions)
 *	vaddr_asid	asid (for some exceptions)
 *	x_64		non-zero for 64-bit mode for R4000-style tlb misses
 */
void mips_cpu_exception(struct cpu *cpu, int exccode, int tlb, uint64_t vaddr,
	int coproc_nr, uint64_t vaddr_vpn2, int vaddr_asid, int x_64)
{
	uint64_t base;
	uint64_t *reg = &cpu->cd.mips.coproc[0]->reg[0];
	int exc_model = cpu->cd.mips.cpu_type.exc_model;
	uint64_t from_pc = cpu->pc;

	if (cpu->is_halted) {
		/*
		 *  If the exception occurred on a 'wait' instruction, then let
		 *  the instruction following the wait instruction be the one
		 *  we continue at when the interrupt service routine returns.
		 */
		cpu->is_halted = false;
		cpu->pc += sizeof(uint32_t);

		debugmsg_cpu(cpu, SUBSYS_CPU, "wakeup", VERBOSITY_DEBUG,
		    "waking up from halted state");
	}

	{
		uint64_t offset;
		int x;
		char *symbol = get_symbol_name(&cpu->machine->symbol_context,
		    cpu->pc, &offset);


		// TODO: build up full exception string...
		//debugmsg_cpu(cpu, SUBSYS_EXCEPTION, exception_names[exccode], VERBOSITY_INFO, "todo");


		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "[ ");
		if (cpu->machine->ncpus > 1)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "cpu%i: ", cpu->cpu_id);

		debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "exception %s%s",
		    exception_names[exccode], tlb? " <tlb>" : "");

		switch (exccode) {

		case EXCEPTION_INT:
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " cause_im=0x%02x", (int)
			    ((reg[COP0_CAUSE] & CAUSE_IP_MASK)
			    >> CAUSE_IP_SHIFT));
			break;

		case EXCEPTION_SYS:
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " v0=%i", (int)cpu->cd.mips.gpr[MIPS_GPR_V0]);
			for (x=0; x<4; x++) {
				int64_t d = cpu->cd.mips.gpr[MIPS_GPR_A0 + x];
				char strbuf[30];

				if (d > -256 && d < 256) {
					debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " a%i=%i", x, (int)d);
				} else if (memory_points_to_string(cpu,
				    cpu->mem, d, 1)) {
					debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " a%i=\"%s\"", x,
					    memory_conv_to_string(cpu, cpu->mem,
					    d, strbuf, sizeof(strbuf)));
				} else {
					if (cpu->is_32bit)
						debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " a%i=0x%" PRIx32, x,
						    (uint32_t)d);
					else
						debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " a%i=0x%" PRIx64, x,
						    (uint64_t)d);
				}
			}
			break;

		case EXCEPTION_CPU:
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " coproc_nr=%i", coproc_nr);
			break;

		default:
			if (cpu->is_32bit)
				debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " vaddr=0x%08x", (int)vaddr);
			else
				debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " vaddr=0x%016" PRIx64, (uint64_t)vaddr);
		}

		if (cpu->is_32bit)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " pc=0x%08" PRIx32" ", (uint32_t)cpu->pc);
		else
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, " pc=0x%016" PRIx64" ", (uint64_t)cpu->pc);

		if (symbol != NULL)
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "<%s> ]\n", symbol);
		else
			debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "]\n");
	}

	/*
	* Low virtual address references may be legitimate guest
	* exceptions, e.g. during kernel copyin() operations.
	* Report them without interrupting guest execution.
	*/
	if (tlb && vaddr < 0x1000) {
		uint64_t offset;
		char *symbol;

		symbol = get_symbol_name(
			&cpu->machine->symbol_context,
			cpu->pc, &offset);

		if (cpu->is_32bit) {
			debugmsg_cpu(cpu, SUBSYS_CPU, "cpu",
				VERBOSITY_WARNING,
				"LOW reference: vaddr=0x%08" PRIx32
				", exception %s, pc=0x%08" PRIx32
				" <%s>\n",
				(uint32_t)vaddr,
				exception_names[exccode],
				(uint32_t)cpu->pc,
				symbol ? symbol : "(no symbol)");
		} else {
			debugmsg_cpu(cpu, SUBSYS_CPU, "cpu",
				VERBOSITY_WARNING,
				"LOW reference: vaddr=0x%016" PRIx64
				", exception %s, pc=0x%016" PRIx64
				" <%s>\n",
				(uint64_t)vaddr,
				exception_names[exccode],
				(uint64_t)cpu->pc,
				symbol ? symbol : "(no symbol)");
		}
	}

	/*  Clear the exception code bits of the cause register...  */
	if (exc_model == EXC3K)
		reg[COP0_CAUSE] &= ~R2K3K_CAUSE_EXCCODE_MASK;
	else
		reg[COP0_CAUSE] &= ~CAUSE_EXCCODE_MASK;

	/*  ... and OR in the exception code:  */
	reg[COP0_CAUSE] |= (exccode << CAUSE_EXCCODE_SHIFT);

	/*  Always set CE (according to the R5000 manual):  */
	reg[COP0_CAUSE] &= ~CAUSE_CE_MASK;
	reg[COP0_CAUSE] |= (coproc_nr << CAUSE_CE_SHIFT);

	if (tlb || (exccode >= EXCEPTION_MOD && exccode <= EXCEPTION_ADES) ||
	    exccode == EXCEPTION_VCEI || exccode == EXCEPTION_VCED) {
		reg[COP0_BADVADDR] = vaddr;
		if (cpu->is_32bit)
			reg[COP0_BADVADDR] = (int32_t)reg[COP0_BADVADDR];

		if (exc_model == EXC3K) {
			reg[COP0_CONTEXT] &= ~R2K3K_CONTEXT_BADVPN_MASK;
			reg[COP0_CONTEXT] |= ((vaddr_vpn2 <<
			    R2K3K_CONTEXT_BADVPN_SHIFT) &
			    R2K3K_CONTEXT_BADVPN_MASK);

			reg[COP0_ENTRYHI] = (vaddr & R2K3K_ENTRYHI_VPN_MASK)
			    | (vaddr_asid << R2K3K_ENTRYHI_ASID_SHIFT);

			/*  Sign-extend:  */
			reg[COP0_CONTEXT] = (int64_t)(int32_t)reg[COP0_CONTEXT];
			reg[COP0_ENTRYHI] = (int64_t)(int32_t)reg[COP0_ENTRYHI];
		} else {
			if (cpu->cd.mips.cpu_type.rev == MIPS_R4100) {
				reg[COP0_CONTEXT] &=
				    ~CONTEXT_BADVPN2_MASK_R4100;
				reg[COP0_CONTEXT] |= ((vaddr_vpn2 <<
				    CONTEXT_BADVPN2_SHIFT) &
				    CONTEXT_BADVPN2_MASK_R4100);

				/*  TODO:  fix these  */
				reg[COP0_XCONTEXT] &= ~XCONTEXT_R_MASK;
				reg[COP0_XCONTEXT] &= ~XCONTEXT_BADVPN2_MASK;
				reg[COP0_XCONTEXT] |= (vaddr_vpn2 << XCONTEXT_BADVPN2_SHIFT) & XCONTEXT_BADVPN2_MASK;
				reg[COP0_XCONTEXT] |= ((vaddr >> 62) & 0x3) << XCONTEXT_R_SHIFT;

				/*  reg[COP0_PAGEMASK] = cpu->cd.mips.coproc[0]->tlbs[0].mask & PAGEMASK_MASK;  */

				reg[COP0_ENTRYHI] = (vaddr & (ENTRYHI_R_MASK | ENTRYHI_VPN2_MASK | 0x1800)) | vaddr_asid;
			} else {
				reg[COP0_CONTEXT] &= ~CONTEXT_BADVPN2_MASK;
				reg[COP0_CONTEXT] |= ((vaddr_vpn2 << CONTEXT_BADVPN2_SHIFT) & CONTEXT_BADVPN2_MASK);

				reg[COP0_XCONTEXT] &= ~XCONTEXT_R_MASK;
				reg[COP0_XCONTEXT] &= ~XCONTEXT_BADVPN2_MASK;
				reg[COP0_XCONTEXT] |= (vaddr_vpn2 << XCONTEXT_BADVPN2_SHIFT) & XCONTEXT_BADVPN2_MASK;
				reg[COP0_XCONTEXT] |= ((vaddr >> 62) & 0x3) << XCONTEXT_R_SHIFT;

				/*  reg[COP0_PAGEMASK] = cpu->cd.mips.coproc[0]->tlbs[0].mask & PAGEMASK_MASK;  */

				// Actually, the R10000 manual says:
				// "When either a TLB refill, TLB invalid, or TLB modified exception occurs, the
				//  EntryHi register is loaded with the virtual page number (VPN2) and the ASID of
				//  the virtual address that did not have a matching TLB entry."
				// Strange that it does not mention the 2 top bits (R).
				//
				// However, the MIPS64 manual says:
				// "A TLB exception (TLB Refill, XTLB Refill, TLB Invalid, or TLB Modified) causes
				//  the bits of the virtual address corresponding to the R and VPN2 fields to be
				//  written into the EntryHi register."

				if ((reg[COP0_ENTRYHI] & ENTRYHI_ASID) != (uint32_t)vaddr_asid)
					debugmsg(SUBSYS_CPU, "cpu", VERBOSITY_DEBUG, "[ huh? vaddr_asid 0x%02x not same as in ENTRYHI 0x%02" PRIx64 " ]",
						vaddr_asid, reg[COP0_ENTRYHI] & ENTRYHI_ASID);

				if (cpu->cd.mips.cpu_type.mmu_model == MMU10K)
					reg[COP0_ENTRYHI] = (vaddr & (ENTRYHI_R_MASK | ENTRYHI_VPN2_MASK_R10K)) | vaddr_asid;
				else
					reg[COP0_ENTRYHI] = (vaddr & (ENTRYHI_R_MASK | ENTRYHI_VPN2_MASK)) | vaddr_asid;
			}
		}
	}

	if (exc_model != EXC3K && reg[COP0_STATUS] & STATUS_EXL) {
		/*
		 *  Don't set EPC if STATUS_EXL is set, for R4000 and up.
		 *  This actually happens when running IRIX and Ultrix, when
		 *  they handle interrupts and/or tlb updates, I think, so
		 *  printing this with debug() looks better than with fatal().
		 */
		/*  debugmsg(SUBSYS_CPU, "cpu_mips", VERBOSITY_DEBUG, "[ warning: cpu%i exception while EXL is set,"
		    " not setting EPC ]\n", cpu->cpu_id);  */
	} else {
		if (cpu->delay_slot) {
			reg[COP0_EPC] = cpu->pc - 4;
			reg[COP0_CAUSE] |= CAUSE_BD;
		} else {
			reg[COP0_EPC] = cpu->pc;
			reg[COP0_CAUSE] &= ~CAUSE_BD;
		}
	}

	if (cpu->delay_slot)
		cpu->delay_slot = EXCEPTION_IN_DELAY_SLOT;
	else
		cpu->delay_slot = NOT_DELAYED;

	/*  TODO: This is true for MIPS64, but how about others?
	    (R2000/R3000 have theirs at 0xbfc00100 and 0xbfc00180.)  */
	if (reg[COP0_STATUS] & STATUS_BEV)
		base = exc_model == EXC3K ?
		    0xffffffffbfc00100ULL : 0xffffffffbfc00200ULL;
	else
		base = 0xffffffff80000000ULL;

	switch (exc_model) {
	case EXC3K:
		/*  Userspace tlb, vs others:  */
		if (tlb && !(vaddr & 0x80000000ULL) &&
		    (exccode == EXCEPTION_TLBL || exccode == EXCEPTION_TLBS) )
			cpu->pc = base + 0x000;
		else
			cpu->pc = base + 0x080;
		break;
	default:
		/*
		 *  These offsets are according to the MIPS64 manual, but
		 *  should work with R4000 and the rest too (I hope).
		 *
		 *  0x000  TLB refill, if EXL=0
		 *  0x080  64-bit XTLB refill, if EXL=0
		 *  0x100  cache error  (not implemented yet)
		 *  0x180  general exception
		 *  0x200  interrupt (if CAUSE_IV is set)
		 */
		if (tlb && (exccode == EXCEPTION_TLBL ||
		    exccode == EXCEPTION_TLBS) &&
		    !(reg[COP0_STATUS] & STATUS_EXL)) {
			if (x_64)
				cpu->pc = base + 0x080;
			else
				cpu->pc = base + 0x000;
		} else {
			if (exccode == EXCEPTION_INT &&
			    (reg[COP0_CAUSE] & CAUSE_IV))
				cpu->pc = base + 0x200;
			else
				cpu->pc = base + 0x180;
		}
	}

	if (exc_model == EXC3K) {
		/*  R{2,3}000:  Shift the lowest 6 bits to the left two steps:*/
		reg[COP0_STATUS] = (reg[COP0_STATUS] & ~0x3f) +
		    ((reg[COP0_STATUS] & 0xf) << 2);
	} else {
		/*  R4000:  */
		reg[COP0_STATUS] |= STATUS_EXL;
	}

	/*  Sign-extend:  */
	reg[COP0_CAUSE] = (int64_t)(int32_t)reg[COP0_CAUSE];
	reg[COP0_STATUS] = (int64_t)(int32_t)reg[COP0_STATUS];

	if (cpu->is_32bit) {
		reg[COP0_EPC] = (int64_t)(int32_t)reg[COP0_EPC];
		mips32_pc_to_pointers(cpu);
	} else {
		mips_pc_to_pointers(cpu);
	}

	/*  A watch on the control socket may stop here, at the handler's
	    first instruction:  */
	if (control_watch_exceptions && control_exception(cpu,
	    exception_names[exccode], exccode, from_pc, vaddr))
		cpu->cd.mips.next_ic = &nothing_call;
}


#include "memory_mips.c"


#include "tmp_mips_tail.c"

