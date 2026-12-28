/*
 *  Unit test of the MMU/cache control registers of the MC88110 (src/cpus/cpu_m88k.c):
 *  cr25 to cr36, and cr40 to cr51.
 *
 *  The MMUs themselves are not implemented, but the registers can be read and
 *  written, the address translation caches (BATC and PATC) can be probed, and the
 *  access status registers are set after bus errors.
 *
 *  The sections and pages are those of the MC88110 Second Generation RISC
 *  Microprocessor User's Manual (1991).
 */

#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	VBR		0x10000
#define	CODE		0x20000
#define	BAD		0x70000000	/*  a device which refuses all accesses  */

#define	SUPER		(M88K_PSR_MODE | M88K_PSR_IND | M88K_PSR_SFD)
#define	USER		(M88K_PSR_IND | M88K_PSR_SFD)

/*  Instruction encodings:  */
#define	BR_SELF		0xc0000000
#define	IMM(op,d,s1,imm)	(((uint32_t)(op)<<26) | ((uint32_t)(d)<<21) | \
				    ((s1)<<16) | ((imm) & 0xffff))
#define	REG(d,s1,func,s2)	(IMM(0x3d, d, s1, func) | (s2))
#define	CR(d,s1,func,cr)	(IMM(0x20, d, s1, func) | ((cr)<<5) | (s1))
#define	LDCR(d,cr)	CR(d, 0, 0x4000, cr)
#define	STCR(s,cr)	CR(0, s, 0x8000, cr)

/*  The registers used by the programs:  */
#define	RA		2	/*  an address  */
#define	RD		6

/*  The registers of the instruction MMU. Those of the data MMU have the same order,
    and start with DATA (table 2-1).  */
#define	CMD		25
#define	CTL		26
#define	SAR		27
#define	SAP		28
#define	UAP		29
#define	IR		30
#define	BP		31
#define	PPU		32
#define	PPL		33
#define	SR		34
#define	LAR		35
#define	PAR		36
#define	DATA		15

/*  Commands (tables 8-16 and 8-19):  */
#define	PROBE_SUPER	8
#define	PROBE_USER	9
#define	INVAL_SUPER	10
#define	INVAL_USER	11

/*  Bits of ISR and DSR (figures 8-31 and 8-43):  */
#define	PH		0x800
#define	BH		0x400
#define	SU		0x200
#define	RW		0x100
#define	BE		1

extern struct settings *global_settings;

static struct cpu *cpu;


static void put(uint32_t addr, uint32_t iword)
{
	unsigned char buf[4];

	memory_writemax64(cpu, buf, 4, iword);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
}


static void run(uint32_t pc, uint32_t psr)
{
	cpu->cd.m88k.cr[M88K_CR_PSR] = psr;
	cpu->cd.m88k.cr[M88K_CR_VBR] = VBR;
	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	cpu->pc = pc;
	cpu->delay_slot = 0;
	cpu->run_instr(cpu);
	cpu->running = true;	/*  (or else the other tests fail, too)  */
}


static uint32_t get_cr(int cr)
{
	put(CODE, LDCR(RD, cr));
	put(CODE + 4, BR_SELF);
	run(CODE, SUPER);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
	return cpu->cd.m88k.r[RD];
}


static void set_cr_psr(int cr, uint32_t value, uint32_t psr)
{
	put(CODE, STCR(RD, cr));
	put(CODE + 4, BR_SELF);
	cpu->cd.m88k.r[RD] = value;
	run(CODE, psr);
	CHECK_EQ((uint32_t) cpu->pc, CODE + 4);
}


static void set_cr(int cr, uint32_t value)
{
	set_cr_psr(cr, value, SUPER);
}


/*
 *  The registers which contain what is written to them, except for the reserved bits,
 *  which are read as zero (2.2.4.1).
 */
static void test_registers(void)
{
	static const struct {
		int		cr;
		uint32_t	mask;
	} regs[] = {
		{ CTL,        0x03f8c1e5 },	/*  figure 8-23  */
		{ CTL + DATA, 0x03f83fe3 },	/*  figure 8-35  */
		{ IR,         0x0000c3e7 },	/*  figure 8-27  */
		{ IR + DATA,  0x0000c7e7 },	/*  figure 8-39  */
		{ SR,         0x003c0e01 },	/*  figure 8-31  */
		{ SR + DATA,  0x003f0f07 },	/*  figure 8-43  */
		{ SAP, 0xfffffec1 }, { SAP + DATA, 0xfffffec1 },  /*  8-13  */
		{ UAP, 0xfffffec1 }, { UAP + DATA, 0xfffffec1 },
		{ SAR, ~0u }, { SAR + DATA, ~0u },
		{ LAR, ~0u }, { LAR + DATA, ~0u },
		{ PAR, ~0u }, { PAR + DATA, ~0u },
	};
	size_t i;
	int data;

	/*  After a reset, only the HTEN bit is set, and M6 to M0 are undefined
	    (pages 8-57 to 8-59 and 8-65 to 8-68):  */
	for (data = 0; data <= DATA; data += DATA)
		CHECK_EQ(get_cr(CTL + data) & ~0x03f80000u, 0x40);

	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		set_cr(regs[i].cr, 0xffffffff);
		CHECK_EQ(get_cr(regs[i].cr), regs[i].mask);
		set_cr(regs[i].cr, 0x12345678);
		CHECK_EQ(get_cr(regs[i].cr), 0x12345678 & regs[i].mask);
	}
	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		CHECK_EQ(get_cr(regs[i].cr), 0x12345678 & regs[i].mask);
		set_cr(regs[i].cr, 0);
	}

	/*  The command registers are always read as ones (pages 8-56 and 8-64).
	    None of the commands causes an exception:  */
	for (data = 0; data <= DATA; data += DATA)
		for (i = 0; i < 16; i++) {
			set_cr(CMD + data, i);
			CHECK_EQ(get_cr(CMD + data), 0xffffffff);
		}

	m88k_cpu_reset(cpu);
	for (data = 0; data <= DATA; data += DATA)
		CHECK_EQ(get_cr(CTL + data) & ~0x03f80000u, 0x40);

	/*  They are privileged:  */
	put(CODE, LDCR(RD, SR));
	run(CODE, USER);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_PRIVILEGE_VIOLATION);
}


static void set_batc(int data, uint32_t i, uint32_t user_bits, uint32_t value)
{
	set_cr(IR + data, user_bits | i);
	set_cr(BP + data, value);
}


static void set_patc(int data, uint32_t i, uint32_t upper, uint32_t lower)
{
	set_cr(IR + data, i << 5);
	set_cr(PPU + data, upper);
	set_cr(PPL + data, lower);
}


/*
 *  The entries of the BATC and the PATC (8.3.5 and 8.4.4). Entries 32 and 33 of the
 *  data PATC are the breakpoint registers (8.6).
 */
static void test_entries(void)
{
	uint32_t i;
	int data;

	for (data = 0; data <= DATA; data += DATA) {
		uint32_t n = data ? 34 : 32;

		for (i = 0; i < 8; i++)
			set_batc(data, i, i << 14 & 0xc000, 0x11111111 * i + data);
		for (i = 0; i < n; i++)
			set_patc(data, i, i << 24 | 0xffffff, i << 24 | 0xffffff);
	}

	for (data = 0; data <= DATA; data += DATA) {
		uint32_t n = data ? 34 : 32;

		for (i = 0; i < 8; i++) {
			set_cr(IR + data, 0x3e0 | i);
			CHECK_EQ(get_cr(BP + data), 0x11111111 * i + data);
			/*  This also reads the user bits (8.3.5.3):  */
			CHECK_EQ(get_cr(IR + data), (i << 14 & 0xc000) | 0x3e0 | i);
		}
		for (i = 0; i < n; i++) {
			uint32_t upper = (i << 24 | 0xffffff) &
			    (i < 32 ? 0xfffff001 : 0xffffffff);
			uint32_t lower = (i << 24 | 0xffffff) &
			    (i < 32 ? 0xfffffec5 : 0x78001ffe);

			/*  In either order (8.4.4.3 and 8.9.1.9):  */
			set_cr(IR + data, i << 5 | 5);
			CHECK_EQ(get_cr(PPL + data), lower);
			CHECK_EQ(get_cr(PPU + data), upper);
			CHECK_EQ(get_cr(PPL + data), lower);
			CHECK_EQ(get_cr(IR + data), i << 5 | 5);
		}
	}

	/*  Figure 8-20:  */
	set_patc(DATA, 33, 0x12345678, 0xffffffff);
	CHECK_EQ(get_cr(PPU + DATA), 0x12345678);
	CHECK_EQ(get_cr(PPL + DATA), 0x78001ffe);

	/*  The upper word isn't written before the lower one is (8.4.4.2):  */
	set_patc(0, 3, 0xaaaaa001, 0xbbbbb001);
	set_cr(PPU, 0xccccc001);
	CHECK_EQ(get_cr(PPU), 0xaaaaa001);

	/*  Those which don't exist:  */
	set_patc(DATA, 34, 0xffffffff, 0xffffffff);
	set_patc(DATA, 63, 0xffffffff, 0xffffffff);
	CHECK_EQ(get_cr(PPU + DATA), 0);
}


/*  Returns PH and BH, and the index register in *ir.  */
static uint32_t probe(int data, int user, uint32_t addr, uint32_t *ir)
{
	uint32_t status;

	set_cr(IR + data, 0);
	set_cr(SAR + data, addr);
	set_cr(CMD + data, user ? PROBE_USER : PROBE_SUPER);
	*ir = get_cr(IR + data);
	status = get_cr(SR + data);

	/*  The other bits of the status register don't change:  */
	CHECK_EQ(status & ~(PH | BH), SU | BE);
	return status & (PH | BH);
}


/*  The probe commands and the invalidate commands (8.8 and 8.4.4.4).  */
static void test_probe(void)
{
	uint32_t ir, i;
	int data;

	for (data = 0; data <= DATA; data += DATA) {
		set_cr(CTL + data, 0);
		set_cr(SR + data, SU | BE);
		for (i = 0; i < 8; i++)
			set_batc(data, i, 0, 0);
		for (i = 0; i < 32; i++)
			set_patc(data, i, 0, 0);

		/*  A supervisor and a user block, and one which isn't valid:  */
		set_batc(data, 3, 0, 0x12300000 | 0x40 | 0x21);
		set_batc(data, 6, 0, 0x45680000 | 0x01);
		set_batc(data, 7, 0, 0x7ff80000 | 0x20);

		/*  The same for pages. One of them is also in a block:  */
		set_patc(data, 30, 0x12345001, 0x99999001);
		set_patc(data, 31, 0x45670000, 0x99999001);
		set_patc(data, 2, 0x99999000, 0x99999000);

		CHECK_EQ(probe(data, 0, 0x12300000, &ir), BH);
		CHECK_EQ(ir, 3);
		CHECK_EQ(probe(data, 0, 0x12345678, &ir), BH | PH);
		CHECK_EQ(ir, 30 << 5 | 3);
		CHECK_EQ(probe(data, 0, 0x1237ffff, &ir), BH);
		CHECK_EQ(probe(data, 0, 0x12380000, &ir), 0);
		CHECK_EQ(probe(data, 0, 0x122fffff, &ir), 0);
		CHECK_EQ(probe(data, 1, 0x12345678, &ir), 0);

		CHECK_EQ(probe(data, 1, 0x456fffff, &ir), BH);
		CHECK_EQ(ir, 6);
		CHECK_EQ(probe(data, 0, 0x456fffff, &ir), 0);
		CHECK_EQ(probe(data, 1, 0x45670fff, &ir), PH);
		CHECK_EQ(ir, 31 << 5);
		CHECK_EQ(probe(data, 1, 0x45671000, &ir), 0);
		CHECK_EQ(probe(data, 0, 0x45670fff, &ir), 0);

		CHECK_EQ(probe(data, 0, 0x7ff80000, &ir), 0);
		CHECK_EQ(probe(data, 1, 0x99999000, &ir), 0);

		/*  Blocks of 1 MB, and of 64 MB (tables 8-6 and 8-8):  */
		set_cr(CTL + data, 0x00080000);
		CHECK_EQ(probe(data, 0, 0x123fffff, &ir), BH);
		CHECK_EQ(probe(data, 0, 0x12400000, &ir), 0);
		set_cr(CTL + data, 0x03f80000);
		CHECK_EQ(probe(data, 0, 0x13ffffff, &ir), BH);
		CHECK_EQ(probe(data, 0, 0x10000000, &ir), BH);
		CHECK_EQ(probe(data, 0, 0x14000000, &ir), 0);
		set_cr(CTL + data, 0);

		/*  The status register is frozen (pages 8-62 and 8-70):  */
		set_cr(SAR + data, 0x12345000);
		set_cr_psr(CMD + data, PROBE_SUPER, SUPER | M88K_PSR_SFRZ);
		CHECK_EQ(get_cr(SR + data), SU | BE);

		/*  Invalidate all user, or all supervisor pages:  */
		set_cr(CMD + data, INVAL_USER);
		CHECK_EQ(probe(data, 1, 0x45670000, &ir), 0);
		CHECK_EQ(probe(data, 0, 0x12345000, &ir), BH | PH);
		set_patc(data, 31, 0x45670000, 0x99999001);
		set_cr(CMD + data, INVAL_SUPER);
		CHECK_EQ(probe(data, 1, 0x45670000, &ir), PH);
		CHECK_EQ(probe(data, 0, 0x12345000, &ir), BH);
	}
}


static int bad_device(struct cpu *c, struct memory *mem, uint64_t addr,
	unsigned char *data, size_t len, int writeflag, void *extra)
{
	(void) c; (void) mem; (void) addr; (void) data; (void) len;
	(void) writeflag; (void) extra;
	return 0;
}


/*
 *  Bus errors: ISR or DSR says what happened, and the logical and physical addresses
 *  are in ILAR and IPAR, or DLAR and DPAR. (8.7.3, table 8-14.) They aren't updated
 *  while exceptions are frozen (pages 8-62 and 8-70).
 *
 *  bad is the address of something which doesn't accept any access: a device, or
 *  nothing at all.
 */
static void test_bus_errors(uint32_t bad)
{
	static const struct {
		uint32_t	iword;
		uint32_t	psr;
		uint32_t	offset, dsr;
	} tests[] = {
		{ IMM(0x05, RD, RA, 4), SUPER, 4, SU | RW | BE },	/*  ld  */
		{ IMM(0x05, RD, RA, 4), USER,  4, RW | BE },
		{ IMM(0x07, RD, RA, 3), USER,  3, RW | BE },		/*  ld.b  */
		{ IMM(0x09, RD, RA, 8), SUPER, 8, SU | BE },		/*  st  */
		{ IMM(0x09, RD, RA, 8), USER,  8, BE },
		{ REG(RD, RA, 0x1500, 0), SUPER, 0, RW | BE },		/*  .usr  */
		{ REG(RD, RA, 0x2500, 0), SUPER, 0, BE },
		{ REG(RD, RA, 0x0400, 0), USER,  0, RW | BE },		/*  xmem  */
	};
	uint32_t *cr = cpu->cd.m88k.cr;
	size_t i;
	int cr_nr, frozen;

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
		for (frozen = 0; frozen <= 1; frozen++) {
			int failed = unit_n_failed;

			for (cr_nr = SR; cr_nr <= PAR; cr_nr++)
				cr[cr_nr] = cr[cr_nr + DATA] = 0x003c0000;
			put(CODE, tests[i].iword);
			put(CODE + 4, BR_SELF);
			cpu->cd.m88k.r[RA] = bad;
			cpu->cd.m88k.r[RD] = 0x01234567;
			run(CODE, tests[i].psr | (frozen ? M88K_PSR_SFRZ : 0));

			CHECK_EQ(cpu->cd.m88k.r[RD], 0x01234567);
			CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * (frozen ?
			    M88K_EXCEPTION_ERROR : M88K_EXCEPTION_DATA_ACCESS));
			CHECK_EQ(get_cr(SR + DATA), frozen ? 0x003c0000 :
			    tests[i].dsr);
			CHECK_EQ(get_cr(LAR + DATA), frozen ? 0x003c0000 :
			    bad + tests[i].offset);
			CHECK_EQ(get_cr(PAR + DATA), frozen ? 0x003c0000 :
			    bad + tests[i].offset);
			for (cr_nr = SR; cr_nr <= PAR; cr_nr++)
				CHECK_EQ(cr[cr_nr], 0x003c0000);

			if (unit_n_failed != failed)
				printf("    ^ instruction 0x%x, PSR 0x%x, address "
				    "0x%x\n", (int) tests[i].iword,
				    (int) tests[i].psr, (int) bad);
		}

	/*  Instructions:  */
	for (i = 0; i <= 1; i++) {
		for (cr_nr = SR; cr_nr <= PAR; cr_nr++)
			cr[cr_nr] = cr[cr_nr + DATA] = 0x003c0000;
		run(bad + 0x100, i ? SUPER : USER);
		CHECK_EQ((uint32_t) cpu->pc, VBR +
		    8 * M88K_EXCEPTION_INSTRUCTION_ACCESS);
		CHECK_EQ(cr[M88K_CR_EXIP], bad + 0x100);
		CHECK_EQ(get_cr(SR), (i ? SU : 0) | BE);
		/*  The lower 5 bits of ILAR are undefined (8.9.1.11):  */
		CHECK_EQ(get_cr(LAR) & ~31, bad + 0x100);
		CHECK_EQ(get_cr(PAR), bad + 0x100);
		for (cr_nr = SR; cr_nr <= PAR; cr_nr++)
			CHECK_EQ(cr[cr_nr + DATA], 0x003c0000);
	}
}


/*
 *  Reads which must not cause exceptions, such as those of the debugger, still don't. And
 *  the last word of the memory can be accessed.
 */
static void test_end_of_memory(uint32_t end)
{
	unsigned char buf[4];

	cpu->pc = CODE;
	CHECK_EQ(cpu->memory_rw(cpu, cpu->mem, end, buf, sizeof(buf), MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS), MEMORY_ACCESS_OK);
	CHECK_EQ((uint32_t) cpu->pc, CODE);

	put(end - 4, 0x12345678);
	put(CODE, IMM(0x05, RD, RA, 0));
	put(CODE + 4, IMM(0x05, RD, RA, 4));
	cpu->cd.m88k.r[RA] = end - 4;
	run(CODE, SUPER);
	CHECK_EQ((uint32_t) cpu->pc, VBR + 8 * M88K_EXCEPTION_DATA_ACCESS);
	CHECK_EQ(cpu->cd.m88k.cr[M88K_CR_EXIP], CODE + 4);
	CHECK_EQ(cpu->cd.m88k.r[RD], 0x12345678);
	CHECK_EQ(get_cr(PAR + DATA), end);
}


int main(void)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	static char type[] = "barem88k";
	char *files[1] = { program };
	struct machine *m;
	uint32_t end;
	int i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	m = emul_add_machine(emul_new(NULL), NULL);

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}
	m->cpu_name = strdup("88110");

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	for (i = 0; i < 512; i++)
		put(VBR + 8 * i, BR_SELF);

	test_registers();
	test_entries();
	test_probe();
	memory_device_register(cpu->mem, "bad", BAD, 0x1000, bad_device, NULL,
	    DM_DEFAULT, NULL);
	test_bus_errors(BAD);

	/*  Where there is no memory:  */
	end = m->physical_ram_in_mb * 1048576;
	test_bus_errors(end);
	test_bus_errors(end + 0x40000);
	test_bus_errors(BAD + 0x1000);
	test_bus_errors(0xfffff000);
	test_end_of_memory(end);

	return unit_result();
}
