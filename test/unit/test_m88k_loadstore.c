/*
 *  Unit test of M88K loads and stores (src/cpus/cpu_m88k_instr.c): ld.d and st.d
 *  with odd-numbered register pairs, one of which is r31:r0, xmem, and .usr.
 *
 *  The pages are those of the MC88100 RISC Microprocessor User's Manual (2nd
 *  edition, 1990) and of the MC88110 Second Generation RISC Microprocessor User's
 *  Manual (1991).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/m8820x.h"
#include "thirdparty/m8820x_pte.h"

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000
#define	DATA		0x40000
#define	USER_DATA	0x50000
#define	PAGE_TABLES	0x60000

#define	BR_SELF		0xc0000000
#define	IMM(op,d,s1,imm)	(((uint32_t)(op)<<26) | ((uint32_t)(d)<<21) | \
				    ((s1)<<16) | ((imm) & 0xffff))
#define	REG(d,s1,func,s2)	(IMM(0x3d, d, s1, func) | (s2))
#define	LD_D		0x1000		/*  func  */
#define	ST_D		0x2000
#define	XMEM_BU		0x0000
#define	XMEM		0x0400
#define	SCALED		0x0200
#define	USR		0x0100

#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND)
#define	USER		M88K_PSR_IND

#define	MISALIGNED	M88K_EXCEPTION_MISALIGNED_ACCESS
#define	UNIMPLEMENTED	M88K_EXCEPTION_UNIMPLEMENTED_OPCODE
#define	PRIVILEGE	M88K_EXCEPTION_PRIVILEGE_VIOLATION

/*  Registers: the address, and an index of 8 or (scaled) 1:  */
#define	RA		2
#define	R8		3
#define	R1		4

#define	OLD(r)		(0x01020304 * (uint32_t) (r))

/*  Memory at DATA:  */
#define	WORD(i)		(0xc0d0e0f0 + (uint32_t) (i))

extern struct settings *global_settings;

static struct cpu *cpu;


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static uint32_t get(uint32_t addr)
{
	unsigned char buf[4];

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*
 *  Runs an instruction, twice: the first access to a page is slow. (In the second
 *  round, the instruction is on the next line.)
 *
 *  If it doesn't cause an exception (vector is 0), register d should then be rd,
 *  d+1 should be rd1, and the words at DATA + 8 and DATA + 12 should be w2 and w3.
 *  Otherwise, nothing should have changed.
 */
static void run(const char *name, uint32_t iword, uint32_t psr, int vector,
	uint32_t rd, uint32_t rd1, uint32_t w2, uint32_t w3)
{
	uint32_t *r = cpu->cd.m88k.r;
	uint32_t old[N_M88K_REGS + 1];
	int d = (iword >> 21) & 31, failed = unit_n_failed, round, i;

	for (round = 0; round < 2; round++) {
		uint32_t pc = CODE + 0x10 * round;

		for (i = 0; i < 6; i++)
			put(DATA + 4 * i, WORD(i));

		for (i = 0; i < N_M88K_REGS; i++)
			old[i] = OLD(i);
		old[N_M88K_REGS] = 0;		/*  see cpu_m88k.h  */
		old[RA] = DATA;
		old[R8] = 8;
		old[R1] = 1;
		memcpy(r, old, sizeof(old));
		cpu->cd.m88k.cr[M88K_CR_PSR] = psr;
		cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;

		put(pc, iword);
		put(pc + 4, BR_SELF);
		if (round == 0)
			cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
		cpu->pc = pc;
		cpu->delay_slot = 0;
		cpu->run_instr(cpu);

		if (vector != 0) {
			CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * vector);
			CHECK_EQ(cpu->cd.m88k.cr[M88K_CR_SXIP] & ~3, pc);
		} else {
			CHECK_EQ((uint32_t) cpu->pc, pc + 4);
			CHECK_EQ(cpu->cd.m88k.cr[M88K_CR_PSR], psr);
			old[d] = rd;
			old[d + 1] = rd1;
		}
		old[0] = 0;
		for (i = 0; i <= N_M88K_REGS; i++)
			CHECK_EQ(r[i], old[i]);
		for (i = 0; i < 6; i++) {
			uint32_t w = WORD(i);
			if (vector == 0 && i == 2)
				w = w2;
			if (vector == 0 && i == 3)
				w = w3;
			CHECK_EQ(get(DATA + 4 * i), w);
		}
	}

	if (unit_n_failed != failed)
		printf("    ^ %s, r%i, on the %s, PSR 0x%08x\n", name, d,
		    cpu->name, (unsigned) psr);
}


/*
 *  Double words in odd-numbered register pairs.
 *
 *  MC88100: any register can be the first one. With r31, the second one is r0: the
 *  second word is loaded, but ignored (page 3-65), and stored as zero (page 3-79).
 *
 *  MC88110: an unimplemented opcode exception (2.3.2). r0:r1 is an even pair.
 */
static void test_double(int d, uint32_t psr)
{
	int odd = cpu->cd.m88k.cpu_type.type == 88110 && (d & 1);
	int vector = odd ? UNIMPLEMENTED : 0;
	uint32_t rd = d == 0 ? 0 : WORD(2), rd1 = d == 31 ? 0 : WORD(3);
	uint32_t s = d == 0 ? 0 : OLD(d), s1 = d == 31 ? 0 : OLD(d + 1);

	run("ld.d", IMM(0x04, d, RA, 8), psr, vector, rd, rd1, WORD(2), WORD(3));
	run("ld.d reg", REG(d, RA, LD_D, R8), psr, vector, rd, rd1, WORD(2),
	    WORD(3));
	run("ld.d scaled", REG(d, RA, LD_D | SCALED, R1), psr, vector, rd, rd1,
	    WORD(2), WORD(3));
	run("st.d", IMM(0x08, d, RA, 8), psr, vector, OLD(d), s1, s, s1);
	run("st.d reg", REG(d, RA, ST_D, R8), psr, vector, OLD(d), s1, s, s1);
	run("st.d scaled", REG(d, RA, ST_D | SCALED, R1), psr, vector, OLD(d), s1,
	    s, s1);

	if (psr & M88K_PSR_MODE) {
		run("ld.d.usr", REG(d, RA, LD_D | USR, R8), psr, vector, rd, rd1,
		    WORD(2), WORD(3));
		run("st.d.usr", REG(d, RA, ST_D | USR, R8), psr, vector, OLD(d),
		    s1, s, s1);
	}

	vector = odd ? UNIMPLEMENTED : MISALIGNED;
	run("ld.d misaligned", IMM(0x04, d, RA, 4), psr, vector, 0, 0, 0, 0);
	run("st.d misaligned", REG(d, RA, ST_D, R1), psr, vector, 0, 0, 0, 0);
}


/*
 *  xmem with an immediate index is an instruction of the MC88100 only (page 3-92).
 *  On the MC88110 (page 10-90), the same opcodes are ld.d and ld into the extended
 *  registers (page 10-48), which aren't implemented.
 */
static void test_xmem(uint32_t psr)
{
	int vector = cpu->cd.m88k.cpu_type.type == 88110 ? UNIMPLEMENTED : 0;
	uint32_t w = WORD(2), byte = w >> 24;
	uint32_t w_bu = (w & 0xffffff) | (OLD(6) << 24);

	run("xmem", IMM(0x01, 6, RA, 8), psr, vector, w, OLD(7), OLD(6), WORD(3));
	run("xmem.bu", IMM(0x00, 6, RA, 8), psr, vector, byte, OLD(7), w_bu,
	    WORD(3));
	run("xmem r0", IMM(0x01, 0, RA, 8), psr, vector, 0, OLD(1), 0, WORD(3));

	run("xmem reg", REG(6, RA, XMEM, R8), psr, 0, w, OLD(7), OLD(6), WORD(3));
	run("xmem.bu reg", REG(6, RA, XMEM_BU, R8), psr, 0, byte, OLD(7), w_bu,
	    WORD(3));

	/*  .usr is privileged (bit 8: MC88100 manual, page 3-93, and MC88110
	    manual, page 10-91):  */
	vector = psr & M88K_PSR_MODE ? 0 : PRIVILEGE;
	run("xmem.usr", REG(6, RA, XMEM | USR, R8), psr, vector, w, OLD(7),
	    OLD(6), WORD(3));
	run("xmem.bu.usr", REG(6, RA, XMEM_BU | USR, R8), psr, vector, byte,
	    OLD(7), w_bu, WORD(3));
}


/*
 *  xmem.usr in supervisor mode, with the CMMUs of the MC88100: it accesses the
 *  user address space, both for the load and the store. (Page 3-93.)
 */
static void test_xmem_usr(void)
{
	static struct m8820x_cmmu cmmu[2];	/*  instruction, data  */
	uint32_t *r = cpu->cd.m88k.r;
	int user, usr, scaled, i;

	/*  In the user address space, DATA is at USER_DATA:  */
	for (user = 0; user <= 1; user++) {
		uint32_t segment_table = PAGE_TABLES + 0x2000 * user;
		uint32_t page_table = segment_table + 0x1000;

		put(segment_table, page_table | SG_V);
		for (i = 0; i < 0x100; i++)
			put(page_table + i * 4, (uint32_t) i << 12 | PG_V);
		if (user)
			put(page_table + (DATA >> 12) * 4, USER_DATA | PG_V);
		for (i = 0; i < 2; i++)
			cmmu[i].reg[user ? CMMU_UAPR : CMMU_SAPR] =
			    segment_table | APR_V;
	}
	cpu->cd.m88k.cmmu[0] = &cmmu[0];
	cpu->cd.m88k.cmmu[1] = &cmmu[1];

	for (usr = 0; usr <= 1; usr++)
		for (scaled = 0; scaled <= 1; scaled++) {
			put(DATA + 8, WORD(2));
			put(USER_DATA + 8, WORD(3));
			put(CODE, REG(6, RA, XMEM | (usr ? USR : 0) |
			    (scaled ? SCALED : 0), R8));
			put(CODE + 4, BR_SELF);
			cpu->cd.m88k.cr[M88K_CR_PSR] = SUPER;
			r[RA] = DATA;
			r[R8] = scaled ? 2 : 8;
			r[6] = OLD(6);
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
			cpu->invalidate_code_translation(cpu, 0,
			    INVALIDATE_ALL);
			cpu->pc = CODE;
			cpu->delay_slot = 0;
			cpu->run_instr(cpu);
			CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
			CHECK_EQ(r[6], WORD(usr ? 3 : 2));
			CHECK_EQ(get(DATA + 8), usr ? WORD(2) : OLD(6));
			CHECK_EQ(get(USER_DATA + 8), usr ? OLD(6) : WORD(3));
		}

	cpu->cd.m88k.cmmu[0] = cpu->cd.m88k.cmmu[1] = NULL;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


static void test_cpu(const char *cpu_name)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	static const int d[] = { 6, 7, 30, 31 };
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);
	size_t i;

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return;
	}
	m->cpu_name = strdup(cpu_name);

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return;
	}
	cpu = m->cpus[0];

	for (i = 0; i < 512; i++)
		put(VBR + 8 * i, BR_SELF);

	for (i = 0; i < sizeof(d) / sizeof(d[0]); i++) {
		test_double(d[i], SUPER);
		test_double(d[i], USER);
	}
	test_xmem(SUPER);
	test_xmem(USER);
	if (cpu->cd.m88k.cpu_type.type == 88100)
		test_xmem_usr();
}


/*
 *  Only one machine can be set up in a process (without a configuration file),
 *  so each CPU is tested in a process of its own.
 */
static void test_cpu_in_child(const char *cpu_name)
{
	pid_t pid;
	int status = 0;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		test_cpu(cpu_name);
		exit(unit_result());
	}

	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
	CHECK_EQ(WIFSIGNALED(status) ? WTERMSIG(status) : 0, 0);
	CHECK_EQ(WIFEXITED(status) ? WEXITSTATUS(status) : 0, 0);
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

	test_cpu_in_child("88100");
	test_cpu_in_child("88110");

	return unit_result();
}
