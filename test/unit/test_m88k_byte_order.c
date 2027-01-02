/*
 *  Unit test of the byte order of M88K data accesses, which BO in the PSR selects
 *  (src/cpus/cpu_m88k.c and cpu_m88k_instr_loadstore.c).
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
#include "thirdparty/m88k_dmt.h"

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000
#define	RTE_CODE	0x30000
#define	DATA		0x40000
#define	N_DATA		16
#define	NO_MEMORY	0x70000000

#define	BR_SELF		0xc0000000
#define	RTE		0xf400fc00
#define	IMM(op,d,s1,imm)	(((uint32_t)(op)<<26) | ((uint32_t)(d)<<21) | \
				    ((s1)<<16) | ((imm) & 0xffff))
#define	REG(d,s1,func,s2)	(IMM(0x3d, d, s1, func) | (s2))
#define	CR(d,s1,func,cr)	(IMM(0x20, d, s1, func) | ((cr)<<5) | (s1))
#define	TRAP(b5,s1,func,vec)	(IMM(0x3c, b5, s1, func) | (vec))
#define	LDCR		0x4000
#define	STCR		0x8000
#define	TB0		0xd000
#define	USR		0x0100

/*  Bits 9 to 5 of the PSR are always set, and on the MC88100, bit 4, too.  */
#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND | M88K_PSR_SFD)
#define	USER		(M88K_PSR_IND | M88K_PSR_SFD)
#define	BO		M88K_PSR_BO

/*  Registers:  */
#define	RA		2	/*  the address  */
#define	RO		3	/*  an offset  */
#define	RPSR		4	/*  the PSR with the other byte order, ...  */
#define	RPSR0		5	/*  ... and with the first one  */
#define	RD		6	/*  data, and also in the next register  */
#define	RD2		8
#define	RD3		10

extern struct settings *global_settings;

static struct cpu *cpu;
static bool is_88110;


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];
	int i;

	/*  The MC88110's instructions are always big-endian (2.3.4.2).  */
	if (is_88110)
		for (i = 0; i < 4; i++)
			buf[i] = iword >> (24 - 8 * i);
	else
		memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static void data_rw(unsigned char *data, int writeflag)
{
	cpu->memory_rw(cpu, cpu->mem, DATA, data, N_DATA, writeflag,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


/*
 *  The index in memory of a byte of an operand, where i = 0 is the most significant
 *  one.
 *
 *  The MC88100 only changes the addresses of the parts of a word (figures 2-2 and
 *  2-3), but the MC88110 reverses the bytes (2.3.4.2 and figure 2-11).
 */
static int byte_index(int addr, int size, int i, bool little)
{
	addr += little ? size - 1 - i : i;

	if (!is_88110 && little != (cpu->byte_order == EMUL_LITTLE_ENDIAN))
		addr ^= 3;

	return addr;
}


static uint64_t model_load(const unsigned char *data, int addr, int size,
	bool little)
{
	uint64_t x = 0;
	int i;

	for (i = 0; i < size; i++)
		x = x << 8 | data[byte_index(addr, size, i, little)];
	return x;
}


static void model_store(unsigned char *data, int addr, int size, bool little,
	uint64_t x)
{
	int i;

	for (i = size - 1; i >= 0; i--, x >>= 8)
		data[byte_index(addr, size, i, little)] = x;
}


static void init_data(unsigned char *data)
{
	int i;

	for (i = 0; i < N_DATA; i++)
		data[i] = 0x81 + 0x13 * i;
}


static void run(uint32_t pc)
{
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
	CHECK(cpu->running);
}


/*
 *  Runs a load or store with the first byte order, with the other one, and with the
 *  first one again. Each comes twice, as only the first access to a page is slow.
 *  In user mode, the byte order is changed by rte.
 */
static void test_access(const char *name, uint32_t op, int size, bool is_signed,
	bool store, int ofs, uint32_t psr)
{
	static const int reg[3] = { RD, RD2, RD3 };
	unsigned char data[N_DATA], expected[N_DATA];
	uint64_t loaded[3];
	uint32_t *r = cpu->cd.m88k.r, *cr = cpu->cd.m88k.cr;
	uint32_t pc = CODE, start[3];
	bool little = psr & BO;
	int i, failed = unit_n_failed;

	init_data(data);
	init_data(expected);
	data_rw(data, MEM_WRITE);

	for (i = 0; i < 3; i++) {
		uint32_t iword = op | (uint32_t) reg[i] << 21;

		r[reg[i]] = 0x01122334 * (i + 1);
		r[reg[i] + 1] = 0xa5b6c7d8 + 0x01010101 * i;
		if (store) {
			uint64_t x = r[reg[i]];

			if (size == 8)
				x = x << 32 | r[reg[i] + 1];
			model_store(expected, ofs, size, little ^ (i & 1), x);
		} else {
			loaded[i] = model_load(expected, ofs, size,
			    little ^ (i & 1));
			if (is_signed)
				loaded[i] = size == 1 ?
				    (uint32_t) (int8_t) loaded[i] :
				    (uint32_t) (int16_t) loaded[i];
		}

		start[i] = pc;
		if (i > 0 && psr & M88K_PSR_MODE) {
			put(pc, CR(0, i == 1 ? RPSR : RPSR0, STCR, M88K_CR_PSR));
			pc += 4;
		}
		put(pc, iword);
		put(pc + 4, iword);
		put(pc + 8, BR_SELF);
		pc += psr & M88K_PSR_MODE ? 8 : 12;
	}

	r[RA] = DATA;
	r[RO] = ofs;
	r[RPSR] = psr ^ BO;
	r[RPSR0] = psr;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
	if (psr & M88K_PSR_MODE) {
		cr[M88K_CR_PSR] = psr;
		run(CODE);
		CHECK_EQ((uint32_t) cpu->pc, pc);
	} else
		for (i = 0; i < 3; i++) {
			uint32_t new_psr = i == 1 ? psr ^ BO : psr;

			cr[M88K_CR_PSR] = psr | M88K_PSR_MODE;
			cr[M88K_CR_EPSR] = new_psr;
			if (is_88110)
				cr[M88K_CR_EXIP] = start[i];
			else {
				cr[M88K_CR_SNIP] = start[i] | 2;
				cr[M88K_CR_SFIP] = (start[i] + 4) | 2;
			}
			run(RTE_CODE);
			CHECK_EQ((uint32_t) cpu->pc, start[i] + 8);
			CHECK_EQ(cr[M88K_CR_PSR] | M88K_PSR_SFD2,
			    new_psr | M88K_PSR_SFD2);
		}

	if (!store)
		for (i = 0; i < 3; i++) {
			if (size == 8) {
				CHECK_EQ(r[reg[i]], loaded[i] >> 32);
				CHECK_EQ(r[reg[i] + 1], loaded[i] & 0xffffffff);
			} else
				CHECK_EQ(r[reg[i]], loaded[i]);
		}

	data_rw(data, MEM_READ);
	for (i = 0; i < N_DATA; i++)
		CHECK_EQ(data[i], expected[i]);

	if (unit_n_failed != failed)
		printf("    ^ %s, offset %i, on the %s (%s memory), PSR 0x%08x\n",
		    name, ofs, cpu->name, cpu->byte_order == EMUL_BIG_ENDIAN ?
		    "big-endian" : "little-endian", (unsigned) psr);
}


static void test_accesses(uint32_t psr)
{
	static const struct {
		const char	*name;
		int		op;	/*  with an immediate offset  */
		int		func;	/*  with a register  */
		int		size;
		bool		is_signed;
		bool		store;
	} t[] = {
		{ "ld.bu", 0x03, 0x0c00, 1, false, false },
		{ "ld.b",  0x07, 0x1c00, 1, true,  false },
		{ "ld.hu", 0x02, 0x0800, 2, false, false },
		{ "ld.h",  0x06, 0x1800, 2, true,  false },
		{ "ld",    0x05, 0x1400, 4, false, false },
		{ "ld.d",  0x04, 0x1000, 8, false, false },
		{ "st.b",  0x0b, 0x2c00, 1, false, true },
		{ "st.h",  0x0a, 0x2800, 2, false, true },
		{ "st",    0x09, 0x2400, 4, false, true },
		{ "st.d",  0x08, 0x2000, 8, false, true },
	};
	size_t i;
	int ofs;

	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
		for (ofs = 0; ofs < N_DATA; ofs += t[i].size) {
			test_access(t[i].name, IMM(t[i].op, 0, RA, ofs),
			    t[i].size, t[i].is_signed, t[i].store, ofs, psr);
			test_access(t[i].name, REG(0, RA, t[i].func, RO),
			    t[i].size, t[i].is_signed, t[i].store, ofs, psr);
			if (psr & M88K_PSR_MODE)
				test_access(t[i].name,
				    REG(0, RA, t[i].func | USR, RO), t[i].size,
				    t[i].is_signed, t[i].store, ofs, psr);
		}
}


/*  xmem: the load and the store have the same byte order.  */
static void test_xmem(uint32_t psr)
{
	uint32_t *r = cpu->cd.m88k.r;
	int size, ofs, i;

	for (size = 1; size <= 4; size += 3)
		for (ofs = 0; ofs < 8; ofs += size) {
			unsigned char data[N_DATA], expected[N_DATA];
			int failed = unit_n_failed;
			bool little = !(psr & BO);
			uint32_t old;

			init_data(data);
			init_data(expected);
			data_rw(data, MEM_WRITE);
			old = model_load(expected, ofs, size, little);
			model_store(expected, ofs, size, little, 0x01020304);

			put(CODE, CR(0, RPSR, STCR, M88K_CR_PSR));
			put(CODE + 4, REG(RD, RA, size == 4 ? 0x400 : 0, RO));
			put(CODE + 8, BR_SELF);
			cpu->cd.m88k.cr[M88K_CR_PSR] = psr;
			cpu->invalidate_translation_caches(cpu, 0,
			    INVALIDATE_ALL);
			r[RA] = DATA;
			r[RO] = ofs;
			r[RPSR] = psr ^ BO;
			r[RD] = 0x01020304;
			run(CODE);
			CHECK_EQ((uint32_t) cpu->pc, CODE + 8);
			CHECK_EQ(r[RD], old);
			data_rw(data, MEM_READ);
			for (i = 0; i < N_DATA; i++)
				CHECK_EQ(data[i], expected[i]);

			if (unit_n_failed != failed)
				printf("    ^ xmem, size %i, offset %i, on the "
				    "%s\n", size, ofs, cpu->name);
		}
}


/*
 *  An exception doesn't change the byte order (MC88100 manual, page 6-24). It is part
 *  of the EPSR, and rte restores it.
 */
static void test_exception(void)
{
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;
	uint32_t psr = SUPER | (is_88110 ? 0 : M88K_PSR_SFD2);

	put(CODE, CR(0, RPSR, STCR, M88K_CR_PSR));
	put(CODE + 4, CR(RD, 0, LDCR, M88K_CR_PSR));
	put(CODE + 8, TRAP(0, 0, TB0, 128));
	put(CODE + 12, BR_SELF);
	cr[M88K_CR_PSR] = psr;
	cr[M88K_CR_VBR] = VBR;
	r[RPSR] = psr | BO;
	run(CODE);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * 128);
	CHECK_EQ(r[RD], psr | BO);
	CHECK_EQ(cr[M88K_CR_EPSR], psr | BO);
	CHECK_EQ(cr[M88K_CR_PSR] & BO, BO);

	/*  The handler switches back:  */
	cr[M88K_CR_PSR] = psr;
	if (is_88110)
		cr[M88K_CR_EXIP] += 4;
	run(RTE_CODE);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 12);
	CHECK_EQ(cr[M88K_CR_PSR], psr | BO);

	/*  After a reset, it is big-endian:  */
	m88k_cpu_reset(cpu);
	CHECK_EQ(cr[M88K_CR_PSR] & BO, 0);
}


/*
 *  MC88100: the data memory transaction registers of an access to memory which
 *  doesn't exist. EN3 to EN0 are the bytes of the word, and EN3 is the most
 *  significant one (table 6-5).
 */
static void test_transaction(bool little)
{
	static struct m8820x_cmmu cmmu[2];	/*  instruction, data  */
	static const struct {
		int		op;
		int		ofs;
		uint32_t	en[2];		/*  big-endian, little-endian  */
	} t[] = {
		{ 0x03, 0, { 8, 1 } },		/*  ld.bu  */
		{ 0x03, 1, { 4, 2 } },
		{ 0x03, 2, { 2, 4 } },
		{ 0x0b, 3, { 1, 8 } },		/*  st.b  */
		{ 0x02, 0, { 0xc, 3 } },	/*  ld.hu  */
		{ 0x0a, 2, { 3, 0xc } },	/*  st.h  */
		{ 0x05, 4, { 0xf, 0xf } },	/*  ld  */
		{ 0x04, 8, { 0xf, 0xf } },	/*  ld.d  */
	};
	uint32_t *cr = cpu->cd.m88k.cr, *r = cpu->cd.m88k.r;
	size_t i;

	cpu->cd.m88k.cmmu[0] = &cmmu[0];
	cpu->cd.m88k.cmmu[1] = &cmmu[1];

	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		uint32_t addr = NO_MEMORY + (t[i].ofs & ~3);
		int failed = unit_n_failed;

		put(CODE, CR(0, RPSR, STCR, M88K_CR_PSR));
		put(CODE + 4, IMM(t[i].op, RD, RA, t[i].ofs));
		put(CODE + 8, BR_SELF);
		cr[M88K_CR_PSR] = SUPER;
		cr[M88K_CR_VBR] = VBR;
		cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
		r[RA] = NO_MEMORY;
		r[RPSR] = SUPER | (little ? BO : 0);
		run(CODE);

		CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_DATA_ACCESS);
		CHECK_EQ(DMT_ENBITS(cr[M88K_CR_DMT0]), t[i].en[little]);
		CHECK_EQ(cr[M88K_CR_DMT0] & DMT_BO, little ? DMT_BO : 0);
		if (t[i].op == 0x04) {
			/*  The first register of the pair is the word at the
			    higher address, if little-endian (figure 2-3).  */
			CHECK_EQ(cr[M88K_CR_DMA0], little ? addr + 4 : addr);
			CHECK_EQ(cr[M88K_CR_DMA1], little ? addr : addr + 4);
			CHECK_EQ(DMT_DREGBITS(cr[M88K_CR_DMT0]), RD);
			CHECK_EQ(DMT_DREGBITS(cr[M88K_CR_DMT1]), RD + 1);
			CHECK_EQ(cr[M88K_CR_DMT1] & DMT_BO, little ? DMT_BO : 0);
		} else
			CHECK_EQ(cr[M88K_CR_DMA0], addr);

		if (unit_n_failed != failed)
			printf("    ^ transaction %i, %s-endian\n", (int) i,
			    little ? "little" : "big");
	}

	cpu->cd.m88k.cmmu[0] = cpu->cd.m88k.cmmu[1] = NULL;
	cpu->invalidate_translation_caches(cpu, 0, INVALIDATE_ALL);
}


/*
 *  A little-endian program starts with BO set. (The loader sets the byte order after
 *  the CPU has been created, but before it runs.)
 */
static void test_first_run(void)
{
	uint32_t *cr = cpu->cd.m88k.cr;

	put(CODE, TRAP(0, 0, TB0, 128));
	cr[M88K_CR_VBR] = VBR;
	run(CODE);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * 128);
	CHECK_EQ(cr[M88K_CR_EPSR] & BO,
	    cpu->byte_order == EMUL_LITTLE_ENDIAN ? BO : 0);
}


static void test_cpu(const char *cpu_name, int byte_order)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);
	size_t i;

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return;
	}
	m->cpu_name = strdup(cpu_name);
	m->byte_order_override = byte_order;

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return;
	}
	cpu = m->cpus[0];
	is_88110 = cpu->cd.m88k.cpu_type.type == 88110;
	CHECK_EQ(cpu->byte_order, byte_order);

	for (i = 0; i < 512; i++)
		put(VBR + 8 * i, BR_SELF);
	put(RTE_CODE, RTE);

	test_first_run();
	for (i = 0; i < 2; i++) {
		uint32_t bo = i ? BO : 0;

		test_accesses(SUPER | bo);
		test_accesses(USER | bo);
		test_xmem(SUPER | bo);
		if (!is_88110)
			test_transaction(i);
	}
	if (byte_order == EMUL_BIG_ENDIAN)
		test_exception();
}


/*
 *  Only one machine can be set up in a process (without a configuration file),
 *  so each CPU is tested in a process of its own.
 */
static void test_cpu_in_child(const char *cpu_name, int byte_order)
{
	pid_t pid;
	int status = 0;

	fflush(stdout);
	pid = fork();
	if (pid == 0) {
		test_cpu(cpu_name, byte_order);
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

	test_cpu_in_child("88100", EMUL_BIG_ENDIAN);
	test_cpu_in_child("88100", EMUL_LITTLE_ENDIAN);
	test_cpu_in_child("88110", EMUL_BIG_ENDIAN);
	test_cpu_in_child("88110", EMUL_LITTLE_ENDIAN);

	return unit_result();
}
