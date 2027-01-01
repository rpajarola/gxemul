/*
 *  Unit test of instruction tracing (gxemul -i; src/cpus/cpu_dyntrans.c): it must not
 *  change what the guest sees.
 *
 *  The same guest code is executed with and without tracing, on some CPUs of four
 *  architectures. Of interest are instructions which can't be read, and delay slots
 *  at the end of a page whose successor isn't mapped, because tracing also shows the
 *  instruction in the delay slot.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "console.h"
#include "cop0.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "mips_cpu_types.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/m8820x.h"
#include "thirdparty/ppc_spr.h"

#include "unit.h"

/*  Physical addresses:  */
#define	TABLE		0x50000		/*  for address translation  */
#define	TABLE2		0x58000
#define	CODE		0x80000
#define	DEVICE		0x1c000000
#define	NO_MEMORY	0x1d000000

#define	KSEG0		0xffffffff80000000ULL
#define	KSEG1		0xffffffffa0000000ULL
#define	MAPPED		0x400000	/*  CODE. The next page isn't mapped.  */
#define	PAGE_END	0xffc

enum { M88K, MIPS, PPC, ARM };

/*  What the program does:  */
enum {
	LOOP,			/*  a loop, in one page  */
	UNMAPPED,		/*  jumps to a page which isn't mapped  */
	MISSING,		/*  ... to memory which doesn't exist  */
	BRANCH,			/*  the last instruction of the page is a branch  */
	BRANCH_NOT_TAKEN,
	DEVICE_CODE,		/*  runs code in a memory mapped device  */
	N_PROGRAMS
};

static const char *program_names[N_PROGRAMS] = { "loop", "unmapped page",
	"no memory", "branch at the end of a page",
	"branch which isn't taken at the end of a page", "code in a device" };

struct result {
	bool		finished;	/*  ... with an endless loop  */
	bool		fatal_error;
	uint64_t	pc;
	uint64_t	reg[64];
};

extern struct settings *global_settings;
extern bool emul_executing;

static struct cpu *cpu;
static int arch;
static uint32_t device_code[4];


static void put(uint64_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*  Like most ROMs which aren't emulated as RAM, this has no flags.  */
static int device_access(struct cpu *c, struct memory *mem, uint64_t addr,
	unsigned char *data, size_t len, int writeflag, void *extra)
{
	if (writeflag == MEM_READ)
		memory_writemax64(c, data, len, device_code[(addr >> 2) & 3]);
	return 1;
}


/*  Each of these returns the address where the program starts, and sets *end to the
    one where it should end.  */

static uint64_t setup_m88k(int program, uint64_t *end)
{
	static struct m8820x_cmmu cmmu;
	const uint32_t br_self = 0xc0000000;
	uint32_t code = CODE, page = MAPPED, next = MAPPED + 0x1000;
	uint32_t *r = cpu->cd.m88k.r;
	int i;

	for (i = 0; i < 128; i++)
		put(8 * i, br_self);

	if (cpu->cd.m88k.cpu_type.type == 88100) {
		/*  The same translations for instructions and data. The first
		    4 MB are mapped 1:1.  */
		put(TABLE, TABLE2 | 1);
		put(TABLE + 4, (TABLE2 + 0x1000) | 1);
		for (i = 0; i < 1024; i++)
			put(TABLE2 + 4 * i, (i << 12) | 1);
		put(TABLE2 + 0x1000, CODE | 1);
		put(TABLE2 + 0x1008, DEVICE | 1);
		put(TABLE2 + 0x100c, NO_MEMORY | 1);
		cmmu.reg[CMMU_SAPR] = TABLE | 1;
		cpu->cd.m88k.cmmu[0] = cpu->cd.m88k.cmmu[1] = &cmmu;
	} else {
		/*  The next page is after the end of the memory:  */
		page = code = cpu->mem->physical_max - 0x1000;
		next = page + 0x1000;
	}

	put(code, 0x60400005);		/*  addu  r2,r0,5  */
	put(code + 4, 0x64420001);	/*  subu  r2,r2,1  */
	put(code + 8, 0xeda2ffff);	/*  bcnd.n ne0,r2,-4  */
	put(code + 12, 0x60630007);	/*  addu  r3,r3,7  (delay slot)  */
	put(code + 16, 0xf400c00a);	/*  jmp  r10  */
	put(code + 0x100, br_self);
	put(code + PAGE_END, program == BRANCH ?
	    0xc4000000 | (((0x100 - PAGE_END) / 4) & 0x3ffffff) :  /*  br.n  */
	    0xeda00000 | (((0x100 - PAGE_END) / 4) & 0xffff)); /*  bcnd.n ne0,r0  */
	device_code[0] = 0x60840001;	/*  addu  r4,r4,1  */
	device_code[1] = 0xf400c40b;	/*  jmp.n r11  */
	device_code[2] = 0x60840002;	/*  addu  r4,r4,2  */

	r[10] = program == LOOP ? page + 0x100 :
	    program == UNMAPPED ? next :
	    program == MISSING ? NO_MEMORY :
	    program == DEVICE_CODE ? DEVICE : page + PAGE_END;
	if (page == MAPPED && program == MISSING)
		r[10] = MAPPED + 0x3000;
	if (page == MAPPED && program == DEVICE_CODE)
		r[10] = MAPPED + 0x2000;
	r[11] = page + 0x100;
	*end = program == LOOP || program == DEVICE_CODE ? page + 0x100 :
	    8 * M88K_EXCEPTION_INSTRUCTION_ACCESS;
	return page;
}


static uint64_t setup_mips(int program, uint64_t *end)
{
	const uint32_t b_self = 0x1000ffff;
	struct mips_coproc *cp0 = cpu->cd.mips.coproc[0];
	bool r3000 = cpu->cd.mips.cpu_type.mmu_model == MMU3K;
	uint64_t *gpr = cpu->cd.mips.gpr;
	int i;

	for (i = 0; i < 0x200; i += 0x80) {
		put(i, b_self);
		put(i + 4, 0);
	}

	if (r3000) {
		cp0->tlbs[0].hi = MAPPED;
		cp0->tlbs[0].lo0 = CODE | R2K3K_ENTRYLO_V | R2K3K_ENTRYLO_G;
	} else {
		/*  The second page of the pair isn't valid:  */
		cp0->tlbs[0].hi = MAPPED | TLB_G;
		cp0->tlbs[0].lo0 = (CODE >> 12 << ENTRYLO_PFN_SHIFT) | ENTRYLO_V;
		cp0->tlbs[0].lo1 = 0;
		cp0->tlbs[0].mask = 0;
	}
	cp0->reg[COP0_STATUS] = 0;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	put(CODE, 0x24020005);		/*  li    v0,5  */
	put(CODE + 4, 0x2442ffff);	/*  addiu v0,v0,-1  */
	put(CODE + 8, 0x1440fffe);	/*  bnez  v0,-4  */
	put(CODE + 12, 0x24630007);	/*  addiu v1,v1,7  (delay slot)  */
	put(CODE + 16, 0x01400008);	/*  jr    t2  */
	put(CODE + 20, 0);
	put(CODE + 0x100, b_self);
	put(CODE + 0x104, 0);
	put(CODE + PAGE_END, (program == BRANCH ? 0x10000000 :	/*  b  */
	    0x54000000) |		/*  bnel  zero,zero  */
	    (((0x100 - PAGE_END - 4) / 4) & 0xffff));
	device_code[0] = 0x24840001;	/*  addiu a0,a0,1  */
	device_code[1] = 0x01600008;	/*  jr    t3  */
	device_code[2] = 0x24840002;	/*  addiu a0,a0,2  */

	gpr[10] = program == LOOP ? MAPPED + 0x100 :
	    program == UNMAPPED ? MAPPED + 0x1000 :
	    program == DEVICE_CODE ? KSEG1 + DEVICE : MAPPED + PAGE_END;
	gpr[11] = MAPPED + 0x100;
	/*  The R3000 has a TLB miss. It doesn't have bnel.  */
	*end = program == LOOP || program == DEVICE_CODE ? MAPPED + 0x100 :
	    !r3000 ? KSEG0 + 0x180 :
	    program == BRANCH_NOT_TAKEN ? KSEG0 + 0x80 : KSEG0;
	return MAPPED;
}


static uint64_t setup_ppc(int program, uint64_t *end)
{
	const uint32_t b_self = 0x48000000;
	uint64_t *spr = cpu->cd.ppc.spr, *gpr = cpu->cd.ppc.gpr;
	uint32_t page = CODE;
	int i;

	for (i = 0x100; i < 0x2000; i += 0x100)
		put(i, b_self);

	/*  Block address translation, 1:1. (The blocks are larger than a page.)  */
	spr[SPR_IBAT0U] = CODE | 3;		/*  128 KB  */
	spr[SPR_IBAT0L] = CODE | 2;
	spr[SPR_IBAT0U + 2] = DEVICE | 3;
	spr[SPR_IBAT0L + 2] = DEVICE | 2;
	spr[SPR_IBAT0U + 4] = NO_MEMORY | 3;
	spr[SPR_IBAT0L + 4] = NO_MEMORY | 2;
	spr[SPR_SDR1] = TABLE & ~0xffff;	/*  an empty page table  */
	cpu->cd.ppc.msr = PPC_MSR_IR;
	spr[SPR_DEC] = 0x7fffffff;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	put(CODE, 0x38400005);		/*  li    r2,5  */
	put(CODE + 4, 0x3442ffff);	/*  addic. r2,r2,-1  */
	put(CODE + 8, 0x38630007);	/*  addi  r3,r3,7  */
	put(CODE + 12, 0x4082fff8);	/*  bne   -8  */
	put(CODE + 16, 0x4e800420);	/*  bctr  */
	put(CODE + 0x100, b_self);
	put(CODE + 0x1fffc, program == BRANCH ?
	    0x48000004 :		/*  b     +4  */
	    0x40828000);		/*  bne   -0x8000  */
	device_code[0] = 0x38840001;	/*  addi  r4,r4,1  */
	device_code[1] = 0x4e800020;	/*  blr  */

	gpr[1] = 0;
	spr[SPR_LR] = page + 0x100;
	spr[SPR_CTR] = program == LOOP ? page + 0x100 :
	    program == UNMAPPED ? MAPPED :
	    program == MISSING ? NO_MEMORY :
	    program == DEVICE_CODE ? DEVICE : page + 0x1fffc;
	/*  The word zero is an illegal instruction.  */
	*end = program == LOOP || program == DEVICE_CODE ? page + 0x100 :
	    program == MISSING ? 0x700 : 0x400;
	return page;
}


static uint64_t setup_arm(int program, uint64_t *end)
{
	const uint32_t b_self = 0xeafffffe;
	uint32_t *r = cpu->cd.arm.r;
	int i;

	for (i = 0; i < 0x20; i += 4)
		put(i, b_self);

	/*  The first MB has small pages, 1:1, other than the one after CODE.
	    The device is in a section.  */
	for (i = 0; i < 4096; i++)
		put(TABLE + 4 * i, 0);
	put(TABLE, TABLE2 | 0x11);
	put(TABLE + (DEVICE >> 20) * 4, DEVICE | 0xc12);
	for (i = 0; i < 256; i++)
		put(TABLE2 + 4 * i, (uint32_t) i << 12 == CODE + 0x1000 ? 0 :
		    (i << 12) | 0xff2);
	cpu->cd.arm.ttb = TABLE;
	cpu->cd.arm.dacr = 1;
	cpu->cd.arm.control |= ARM_CONTROL_MMU;
	cpu->translate_v2p = arm_translate_v2p_mmu;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);

	put(CODE, 0xe3a02005);		/*  mov   r2,#5  */
	put(CODE + 4, 0xe2522001);	/*  subs  r2,r2,#1  */
	put(CODE + 8, 0xe2833007);	/*  add   r3,r3,#7  */
	put(CODE + 12, 0x1afffffc);	/*  bne   -8  */
	put(CODE + 16, 0xe1a0f00a);	/*  mov   pc,r10  */
	put(CODE + 0x100, b_self);
	put(CODE + PAGE_END, program == BRANCH ?
	    0xeaffffff :		/*  b     +4  */
	    0x1affff00);		/*  bne  */
	device_code[0] = 0xe2844001;	/*  add   r4,r4,#1  */
	device_code[1] = 0xe1a0f00b;	/*  mov   pc,r11  */

	r[10] = program == LOOP ? CODE + 0x100 :
	    program == UNMAPPED ? CODE + 0x1000 :
	    program == DEVICE_CODE ? DEVICE : CODE + PAGE_END;
	r[11] = CODE + 0x100;
	*end = program == LOOP || program == DEVICE_CODE ? CODE + 0x100 : 0xc;
	return CODE;
}


static void get_registers(uint64_t *reg)
{
	int i;

	for (i = 0; i < 32; i++)
		switch (arch) {
		case M88K:
			reg[i] = cpu->cd.m88k.r[i];
			reg[32 + i] = cpu->cd.m88k.cr[i];
			break;
		case MIPS:
			reg[i] = cpu->cd.mips.gpr[i];
			/*  (Random and Count also change without tracing.)  */
			if (i != COP0_RANDOM && i != COP0_COUNT)
				reg[32 + i] = cpu->cd.mips.coproc[0]->reg[i];
			break;
		case PPC:
			reg[i] = cpu->cd.ppc.gpr[i];
			break;
		case ARM:
			if (i < 16)
				reg[i] = cpu->cd.arm.r[i];
			break;
		}

	if (arch == PPC) {
		reg[32] = cpu->cd.ppc.spr[SPR_SRR0];
		reg[33] = cpu->cd.ppc.spr[SPR_SRR1];
		reg[34] = cpu->cd.ppc.msr;
		reg[35] = cpu->cd.ppc.cr;
	}
	if (arch == ARM) {
		reg[32] = cpu->cd.arm.cpsr;
		reg[33] = cpu->cd.arm.fsr;
		reg[34] = cpu->cd.arm.far_reg;
		reg[35] = cpu->cd.arm.spsr_abt;
		reg[36] = cpu->cd.arm.default_r8_r14[6];
	}
}


/*  The rest runs in a child process, with a machine of its own.  */
static void run_program(const char *machine, const char *cpu_name, int program,
	bool trace, struct result *result)
{
	static char file[] = "0x1000:0:0x1000:test/FileLoader_NonsenseFile";
	char *files[1] = { file };
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);
	uint64_t end = 0;
	int i;

	if (!machine_name_to_type(strdup(machine), NULL, &m->machine_type,
	    &m->machine_subtype))
		return;
	if (cpu_name != NULL)
		m->cpu_name = strdup(cpu_name);

	/*  The loaded file isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL))
		return;
	cpu = m->cpus[0];
	memory_device_register(m->memory, "code", DEVICE, 0x1000, device_access,
	    NULL, 0, NULL);

	cpu->pc = arch == M88K ? setup_m88k(program, &end) :
	    arch == MIPS ? setup_mips(program, &end) :
	    arch == PPC ? setup_ppc(program, &end) : setup_arm(program, &end);
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->delay_slot = 0;
	m->instruction_trace = trace;

	/*  A fatal error stops the CPU then, instead of the program:  */
	emul_executing = true;

	/*  (With tracing, each call only runs one instruction.)  */
	for (i = 0; i < 100 && cpu->running && !result->finished; i++) {
		cpu->run_instr(cpu);
		result->finished = cpu->pc == end;
	}

	result->fatal_error = fatal_error_dropped || !cpu->running;
	result->pc = cpu->pc;
	get_registers(result->reg);
}


static void run_in_child(const char *machine, const char *cpu_name, int program,
	bool trace, struct result *result)
{
	pid_t pid;
	int status = 0;

	memset(result, 0, sizeof(*result));
	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		/*  The trace isn't checked here.  */
		int fd = open("/dev/null", O_WRONLY);
		dup2(fd, 1);
		dup2(fd, 2);
		alarm(20);
		run_program(machine, cpu_name, program, trace, result);
		_exit(0);
	}

	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	CHECK_EQ(status, 0);
}


static void test_cpu(int a, const char *machine, const char *cpu_name)
{
	static struct result *result;	/*  without and with tracing  */
	int program, i;

	if (result == NULL)
		result = mmap(NULL, 2 * sizeof(*result), PROT_READ | PROT_WRITE,
		    MAP_SHARED | MAP_ANON, -1, 0);
	if (result == MAP_FAILED) {
		CHECK(!"mmap failed");
		return;
	}
	arch = a;

	for (program = 0; program < N_PROGRAMS; program++) {
		int failed = unit_n_failed;

		/*  MIPS and ARM: this reads zeroes, which are nops.  */
		if (program == MISSING && (arch == MIPS || arch == ARM))
			continue;

		for (i = 0; i < 2; i++) {
			run_in_child(machine, cpu_name, program, i, &result[i]);
			CHECK(result[i].finished);
			CHECK(!result[i].fatal_error);
		}
		CHECK_EQ(result[1].pc, result[0].pc);
		for (i = 0; i < 64; i++)
			CHECK_EQ(result[1].reg[i], result[0].reg[i]);

		if (unit_n_failed != failed)
			printf("    ^ %s %s: %s\n", machine, cpu_name,
			    program_names[program]);
	}
}


int main(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	test_cpu(M88K, "barem88k", "88100");
	test_cpu(M88K, "barem88k", "88110");
	test_cpu(MIPS, "baremips", "R3000");
	test_cpu(MIPS, "baremips", "R4400");
	test_cpu(PPC, "bareppc", "PPC750");
	test_cpu(ARM, "barearm", "SA110");

	return unit_result();
}
