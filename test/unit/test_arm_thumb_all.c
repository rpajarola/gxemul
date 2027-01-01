/*
 *  Unit test which executes all 65536 Thumb instructions (src/cpus/cpu_arm.c).
 *  None may stop the emulator. swi, bkpt, and undefined instructions, which
 *  depend on the version of the architecture, cause their exceptions, and the
 *  others don't. (ARM DDI 0100I, A6.2, A6.8 and table A7-1.)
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

#include "thirdparty/arm_cputypes.h"

#include "unit.h"

#define	CODE		0x20002U	/*  not word-aligned  */
#define	DATA		0x80000U

#define	N_ELEM(x)	(sizeof(x) / sizeof((x)[0]))

#define	CPSR		(0x60000000 | ARM_FLAG_T | ARM_MODE_SYS32)

extern struct settings *global_settings;
extern bool emul_executing;
extern bool fatal_error_dropped;

static struct cpu *cpu;

/*  The exception vectors, or 0 for no exception:  */
enum { NONE = 0, UND = 0x4, SWI = 0x8, PREFETCH = 0xc };


/*  The expected exception in ARMv4T and ARMv5T:  */
static uint32_t expected(uint32_t iw, int arch)
{
	/*  blx rX  */
	if ((iw & 0xff80) == 0x4780)
		return arch >= 5 ? NONE : UND;

	/*  The second half of blx:  */
	if ((iw & 0xf800) == 0xe800)
		return arch >= 5 && !(iw & 1) ? NONE : UND;

	switch (iw >> 8) {
	case 0xb0:		/*  add or sub sp,#imm  */
	case 0xb4:		/*  push  */
	case 0xb5:
	case 0xbc:		/*  pop  */
	case 0xbd:
		return NONE;
	case 0xbe:		/*  bkpt  */
		return arch >= 5 ? PREFETCH : UND;
	case 0xde:
		return UND;
	case 0xdf:
		return SWI;
	}
	return iw >> 12 == 0xb ? UND : NONE;
}


/*
 *  arch is 4 or 5; otherwise, only check that the emulator doesn't stop. The sum
 *  of two registers is an address in RAM, and so is sp, unless wild is true.
 */
static void test_all(const char *name, uint32_t id, int arch, bool big,
	bool wild)
{
	static const uint32_t wild_values[] = { 0, 1, 0xffffffff, 0x80000003,
	    0x7ffffffe, 0xfffffff0, 0x12345679, 0xe0000002 };
	uint32_t *r = cpu->cd.arm.r, iw, n_wrong = 0;
	int i;

	cpu->cd.arm.cpu_type.cpu_id = id;
	cpu->byte_order = big ? EMUL_BIG_ENDIAN : EMUL_LITTLE_ENDIAN;

	for (iw = 0; iw < 0x10000 && n_wrong < 10; iw++) {
		unsigned char buf[2];
		uint32_t x = expected(iw, arch);
		int failed = unit_n_failed;

		buf[big] = iw;
		buf[!big] = iw >> 8;
		cpu->memory_rw(cpu, cpu->mem, CODE, buf, 2, MEM_WRITE,
		    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);

		cpu->cd.arm.cpsr = CPSR;
		cpu->cd.arm.flags = CPSR >> 28;
		for (i = 0; i < ARM_PC; i++)
			r[i] = wild ? wild_values[(i + iw / 8) % 8] :
			    DATA / 2 + 4 * i;
		if (!wild)
			r[ARM_SP] = DATA;
		r[ARM_PC] = 0x42;	/*  not the program counter  */
		fatal_error_dropped = false;
		cpu->running = true;
		cpu->pc = CODE | 1;
		cpu->run_instr(cpu);

		CHECK(!fatal_error_dropped);
		CHECK(cpu->running);
		if (arch > 5 || (wild && x == NONE)) {
			/*  (Any address is possible.)  */
		} else if (x == NONE) {
			CHECK(cpu->pc > 0x1c);
			CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_MODE,
			    ARM_MODE_SYS32);
		} else {
			/*  The address of the next instruction (A2.6.3 and
			    A2.6.4), or that of bkpt + 4 (A7.1.16)  */
			uint32_t lr = CODE + (x == PREFETCH ? 4 : 2);
			uint32_t mode = x == UND ? ARM_MODE_UND32 : (x == SWI ?
			    ARM_MODE_SVC32 : ARM_MODE_ABT32);
			uint32_t spsr = x == UND ? cpu->cd.arm.spsr_und :
			    (x == SWI ? cpu->cd.arm.spsr_svc :
			    cpu->cd.arm.spsr_abt);

			CHECK_EQ(cpu->pc, x);
			CHECK_EQ(cpu->cd.arm.cpsr, (CPSR & ~(ARM_FLAG_T |
			    ARM_FLAG_MODE)) | ARM_FLAG_I | mode);
			CHECK_EQ(spsr, CPSR);
			CHECK_EQ(r[ARM_LR], lr);
		}
		if (unit_n_failed != failed) {
			printf("    ^ 0x%04x, %s, %s-endian%s\n", (int) iw, name,
			    big ? "big" : "little", wild ? ", wild addresses" :
			    "");
			n_wrong ++;
		}
	}
}


/*  pop {pc} ignores the lowest bit before ARMv5 (A7.1.49):  */
static void test_pop_pc(uint32_t id, int arch, int bit)
{
	unsigned char code[2] = { 0x00, 0xbd };		/*  pop {pc}  */
	unsigned char data[4] = { 0x04 | bit, 0x10, 0x02, 0x00 };
	bool thumb = arch < 5 || bit;
	int failed = unit_n_failed;

	cpu->cd.arm.cpu_type.cpu_id = id;
	cpu->byte_order = EMUL_LITTLE_ENDIAN;
	cpu->memory_rw(cpu, cpu->mem, CODE, code, 2, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	cpu->memory_rw(cpu, cpu->mem, DATA, data, 4, MEM_WRITE,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	cpu->cd.arm.cpsr = CPSR;
	cpu->cd.arm.flags = CPSR >> 28;
	cpu->cd.arm.r[ARM_SP] = DATA;
	cpu->running = true;
	cpu->pc = CODE | 1;
	cpu->run_instr(cpu);
	CHECK_EQ(cpu->pc, 0x21004U | thumb);
	CHECK_EQ(cpu->cd.arm.cpsr & ARM_FLAG_T, thumb ? ARM_FLAG_T : 0);
	CHECK_EQ(cpu->cd.arm.r[ARM_SP], DATA + 4);
	if (unit_n_failed != failed)
		printf("    ^ pop {pc}, ARMv%i, lowest bit %i\n", arch, bit);
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	char *files[1] = { prog };
	struct emul *emul;
	struct machine *m;
	static const struct {
		const char	*name;
		uint32_t	id;
		int		arch;
	} types[] = {
		{ "ARM720T", CPU_ID_ARM720T, 4 },
		{ "ARM920T", CPU_ID_ARM920T, 4 },
		{ "ARM1020E", CPU_ID_ARM1020E, 5 },
		{ "PXA250", CPU_ID_PXA250, 5 },
		{ "ARM1136JS", CPU_ID_ARM1136JS, 6 },
		{ "Cortex-A5", CPU_ID_CORTEXA5R0, 7 }
	};
	size_t i;
	int j;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
	m = emul_add_machine(emul, NULL);

	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];
	cpu->byte_order = EMUL_LITTLE_ENDIAN;

	/*  A fatal error stops the CPU then, instead of the program:  */
	emul_executing = true;

	for (i = 0; i < N_ELEM(types); i++) {
		for (j = 0; j < 4; j++)
			test_all(types[i].name, types[i].id, types[i].arch,
			    j & 1, j & 2);
		if (types[i].arch <= 5) {
			test_pop_pc(types[i].id, types[i].arch, 0);
			test_pop_pc(types[i].id, types[i].arch, 1);
		}
	}

	return unit_result();
}
