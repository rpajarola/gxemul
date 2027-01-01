/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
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
 */

/*
 *  Unit test of the segments of the MIPS address space on the R4000 and later
 *  (mips_segment() in src/cpus/memory_mips.c): which addresses are mapped by the TLB,
 *  which are physical addresses, and which cause an Address Error, in all modes.
 */

#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cop0.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;

static struct cpu *cpu;

/*  Status: modes, and 64-bit addresses  */
#define	K	0
#define	S	(KSU_SUPERVISOR << STATUS_KSU_SHIFT)
#define	U	(KSU_USER << STATUS_KSU_SHIFT)
#define	EXL	STATUS_EXL
#define	ERL	STATUS_ERL
#define	KX	STATUS_KX
#define	SX	STATUS_SX
#define	UX	STATUS_UX
#define	X	(KX | SX | UX)

/*  Results, other than a physical address:  */
#define	MAPPED	0xfffffffffffffffeULL
#define	ADE	0xffffffffffffffffULL

struct test {
	uint32_t	status;
	uint64_t	vaddr;
	uint64_t	result;
};

/*  The same on all CPUs:  */
static const struct test tests_all[] = {
	/*  32-bit kernel, supervisor, and user mode:  */
	{ K, 0, MAPPED }, { K, 0x7fffffff, MAPPED },
	{ K, 0xffffffff80000000ULL, 0 },
	{ K, 0xffffffff9fffffffULL, 0x1fffffff },
	{ K, 0xffffffffa0000000ULL, 0 },
	{ K, 0xffffffffbfffffffULL, 0x1fffffff },
	{ K, 0xffffffffc0000000ULL, MAPPED },
	{ K, 0xffffffffffffffffULL, MAPPED },
	{ U, 0, MAPPED }, { U, 0x7fffffff, MAPPED },
	{ U, 0xffffffff80000000ULL, ADE }, { U, 0xffffffffc0000000ULL, ADE },
	{ U, 0xffffffffffffffffULL, ADE },
	{ S, 0, MAPPED }, { S, 0x7fffffff, MAPPED },
	{ S, 0xffffffff80000000ULL, ADE }, { S, 0xffffffffbfffffffULL, ADE },
	{ S, 0xffffffffc0000000ULL, MAPPED },
	{ S, 0xffffffffdfffffffULL, MAPPED },
	{ S, 0xffffffffe0000000ULL, ADE }, { S, 0xffffffffffffffffULL, ADE },

	/*  Kernel mode, because of EXL or ERL:  */
	{ U | EXL, 0xffffffff80000000ULL, 0 },
	{ S | EXL, 0xffffffff80000000ULL, 0 },
	{ S | ERL, 0xffffffffe0000000ULL, MAPPED },
	{ U | EXL, 0x1234, MAPPED }, { U | ERL, 0x1234, 0x1234 },
	{ K | ERL | X, 0x7fffffff, 0x7fffffff },

	/*  64-bit mode:  */
	{ K | X, 0, MAPPED }, { K | X, 0xffffffffffULL, MAPPED },
	{ K | X, 0x100000000000ULL, ADE },
	{ K | X, 0x3fffffffffffffffULL, ADE },
	{ K | X, 0x4000000000000000ULL, MAPPED },
	{ K | X, 0x400000ffffffffffULL, MAPPED },
	{ K | X, 0x4000100000000000ULL, ADE },
	{ K | X, 0x7fffffffffffffffULL, ADE },
	{ K | X, 0x8000000000000000ULL, 0 },
	{ K | X, 0x98000000ffffffffULL, 0xffffffff },
	{ K | X, 0x9000010000000000ULL, ADE },
	{ K | X, 0x9a00000000000000ULL, ADE },
	{ K | X, 0xa7ffffffffffffffULL, ADE },
	{ K | X, 0xc000000000000000ULL, MAPPED },
	{ K | X, 0xc00000ff7fffffffULL, MAPPED },
	{ K | X, 0xc0000fff80000000ULL, ADE },
	{ K | X, 0xffffffff7fffffffULL, ADE },
	{ K | X, 0xffffffff80000000ULL, 0 },
	{ K | X, 0xffffffffbfffffffULL, 0x1fffffff },
	{ K | X, 0xffffffffc0000000ULL, MAPPED },
	{ K | X, 0xffffffffffffffffULL, MAPPED },
	{ U | X, 0xffffffffffULL, MAPPED },
	{ U | X, 0x100000000000ULL, ADE },
	{ U | X, 0x4000000000000000ULL, ADE },
	{ U | X, 0x9800000000000000ULL, ADE },
	{ U | X, 0xc000000000000000ULL, ADE },
	{ U | X, 0xffffffffc0000000ULL, ADE },
	{ S | X, 0xffffffffffULL, MAPPED },
	{ S | X, 0x100000000000ULL, ADE },
	{ S | X, 0x4000000000000000ULL, MAPPED },
	{ S | X, 0x400000ffffffffffULL, MAPPED },
	{ S | X, 0x4000100000000000ULL, ADE },
	{ S | X, 0x9800000000000000ULL, ADE },
	{ S | X, 0xc000000000000000ULL, ADE },
	{ S | X, 0xffffffffbfffffffULL, ADE },
	{ S | X, 0xffffffffc0000000ULL, MAPPED },
	{ S | X, 0xffffffffdfffffffULL, MAPPED },
	{ S | X, 0xffffffffe0000000ULL, ADE },
}, tests_r4000[] = {
	{ K | X, 0x10000000000ULL, ADE },
	{ U | X, 0x10000000000ULL, ADE },
	{ S | X, 0x10000000000ULL, ADE },
	{ K | X, 0x4000010000000000ULL, ADE },
	{ S | X, 0x4000010000000000ULL, ADE },
	{ K | X, 0xc00000ff80000000ULL, ADE },
	{ K | X, 0x9200000000000000ULL, ADE },
	{ K | KX, 0xffffffffffULL, MAPPED },
	{ K | KX, 0x4000000000000000ULL, MAPPED },
}, tests_36bit[] = {
	{ K | X, 0x9800000fffffffffULL, 0xfffffffffULL },
	{ K | X, 0x9800001000000000ULL, ADE },
}, tests_32bit[] = {
	{ K | X, 0x9800000100000000ULL, ADE },
}, tests_r10000[] = {
	{ K | X, 0xfffffffffffULL, MAPPED },
	{ U | X, 0xfffffffffffULL, MAPPED },
	{ S | X, 0x40000fffffffffffULL, MAPPED },
	{ K | X, 0xc0000ffeffffffffULL, MAPPED },
	{ K | X, 0xc0000fff00000000ULL, ADE },
	{ K | X, 0x980000ffffffffffULL, 0xffffffffffULL },

	/*  Uncached attributes:  */
	{ K | X, 0x920000ffffffffffULL, 0xffffffffffULL },
	{ K | X, 0x9600000000001000ULL, 0x1000 },
	{ K | X, 0xbe00000000001000ULL, 0x1000 },
	{ K | X, 0x9100000000000000ULL, ADE },

	/*  UX and SX:  */
	{ K | KX, 0x7fffffff, MAPPED }, { K | KX, 0x80000000, ADE },
	{ S | SX, 0x80000000, ADE }, { K | KX | UX, 0x80000000, MAPPED },
	{ K | KX | UX | ERL, 0x80000000, ADE },
	{ K | KX | UX, 0x4000000000000000ULL, ADE },
	{ K | KX | SX, 0x4000000000000000ULL, MAPPED },
};


/*  Does one access, and returns what happened:  */
static uint64_t access_at(uint32_t status, uint64_t vaddr, int flags)
{
	uint64_t *reg = cpu->cd.mips.coproc[0]->reg, paddr = 0x42;
	uint64_t pc = 0xffffffff80001000ULL;
	int code, ok;

	reg[COP0_STATUS] = status;
	reg[COP0_CAUSE] = 0;
	reg[COP0_BADVADDR] = 0x42;
	cpu->pc = pc;

	/*  Nothing happens without exceptions, but the result is the same:  */
	ok = cpu->translate_v2p(cpu, vaddr, &paddr, flags | FLAG_NOEXCEPTIONS);
	CHECK_EQ(reg[COP0_STATUS], status);
	CHECK_EQ(cpu->pc, pc);

	CHECK_EQ(cpu->translate_v2p(cpu, vaddr, &paddr, flags), ok);
	if (ok) {
		CHECK_EQ(ok, 2);
		CHECK_EQ(cpu->pc, pc);
		return paddr;
	}
	CHECK(reg[COP0_STATUS] & STATUS_EXL);
	CHECK_EQ(reg[COP0_BADVADDR], vaddr);
	code = (reg[COP0_CAUSE] & CAUSE_EXCCODE_MASK) >> CAUSE_EXCCODE_SHIFT;
	if (code == (flags & FLAG_WRITEFLAG ? EXCEPTION_ADES : EXCEPTION_ADEL))
		return ADE;
	CHECK_EQ(code, flags & FLAG_WRITEFLAG ? EXCEPTION_TLBS :
	    EXCEPTION_TLBL);
	return MAPPED;
}

static void run_tests(const struct test *t, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) {
		int failed = unit_n_failed;

		CHECK_EQ(access_at(t[i].status, t[i].vaddr, 0), t[i].result);
		CHECK_EQ(access_at(t[i].status, t[i].vaddr, FLAG_WRITEFLAG),
		    t[i].result);
		if (unit_n_failed != failed)
			printf("    ^ %s: status 0x%x, address 0x%llx\n",
			    cpu->cd.mips.cpu_type.name, (int) t[i].status,
			    (unsigned long long) t[i].vaddr);
	}
}
#define	RUN(t)	run_tests(t, sizeof(t) / sizeof(t[0]))


/*  The supervisor's segments use the TLB, and the coprocessor 0 isn't usable:  */
static void test_supervisor(void)
{
	uint64_t *reg = cpu->cd.mips.coproc[0]->reg;
	static const uint32_t code[] = {
		0x8c850004,	/*  lw a1,4(a0)  */
		0x40066000,	/*  mfc0 a2,status  */
		0x1000ffff, 0
	};
	uint64_t base = 0xffffffffc0000000ULL;
	unsigned char buf[4];
	size_t i;

	mips_coproc_tlb_set_entry(cpu, 0, 4096, base, 0x20000, 0x21000,
	    1, 1, 1, 1, 1, 0, 2, 2);
	for (i = 0; i < sizeof(code) / sizeof(code[0]); i++) {
		memory_writemax64(cpu, buf, 4, code[i]);
		cpu->memory_rw(cpu, cpu->mem, 0x20000 + 4 * i, buf, 4,
		    MEM_WRITE, CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	}
	memory_writemax64(cpu, buf, 4, 0x12345678);
	cpu->memory_rw(cpu, cpu->mem, 0x21004, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);

	reg[COP0_STATUS] = S;
	reg[COP0_CAUSE] = 0;
	cpu->cd.mips.gpr[MIPS_GPR_A0] = base + 0x1000;
	cpu->cd.mips.gpr[MIPS_GPR_A1] = 0;
	cpu->pc = base;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
	CHECK_EQ(cpu->cd.mips.gpr[MIPS_GPR_A1], 0x12345678);
	CHECK_EQ((reg[COP0_CAUSE] & CAUSE_EXCCODE_MASK) >>
	    CAUSE_EXCCODE_SHIFT, EXCEPTION_CPU);
	CHECK_EQ(reg[COP0_EPC], base + 4);
}


static int new_cpu(struct emul *emul, const char *cpu_name)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	static char type[] = "baremips";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return 0;
	}
	m->cpu_name = strdup(cpu_name);

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return 0;
	}
	cpu = m->cpus[0];
	return 1;
}


int main(void)
{
	static const struct { const char *name; int bits; } cpus[] = {
		{ "R4400", 36 }, { "R5000", 36 }, { "VR4131", 32 },
		{ "R10000", 40 },
	};
	struct emul *emul;
	size_t i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);

	for (i = 0; i < sizeof(cpus) / sizeof(cpus[0]); i++) {
		if (!new_cpu(emul, cpus[i].name))
			continue;
		RUN(tests_all);
		if (cpus[i].bits == 40)
			RUN(tests_r10000);
		else
			RUN(tests_r4000);
		if (cpus[i].bits == 36)
			RUN(tests_36bit);
		if (cpus[i].bits == 32)
			RUN(tests_32bit);
		/*  (mips_coproc_tlb_set_entry() can't do the 1 KB pages of
		    the VR4100 series.)  */
		if (strcmp(cpus[i].name, "VR4131") != 0)
			test_supervisor();
	}

	return unit_result();
}
