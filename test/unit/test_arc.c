/*
 *  Unit test of ARC machines: the stop at an exception before the guest has its
 *  own handlers (src/promemul/arcbios.c), and the simple floppy controller
 *  (src/devices/dev_fdc.c).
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

#define	CODE		0xffffffff80200000ULL
#define	FDC		0x80003000ULL
#define	FDC_DOR		2

extern struct settings *global_settings;
extern bool emul_executing;

static struct emul *emul;
static struct cpu *cpu;
static char arc[] = "arc", pica[] = "pica";
static char sgi[] = "sgi", o2[] = "o2", octane[] = "octane";


static bool new_machine(char *type, char *subtype)
{
	static char program[] =
	    "0x80200000:0:0x80200000:test/FileLoader_NonsenseFile";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);

	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return false;
	}
	m->prom_emulation = 1;
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return false;
	}
	cpu = m->cpus[0];
	return true;
}


/*  A jump through a null pointer stops the CPU:  */
static void test_null_jump(char *type, char *subtype)
{
	int i;

	if (!new_machine(type, subtype))
		return;

	store_32bit_word(cpu, CODE, 0x00000008);	/*  jr zero  */
	store_32bit_word(cpu, CODE + 4, 0);
	cpu->pc = CODE;
	cpu->running = 1;
	fatal_error_dropped = false;
	for (i = 0; i < 10 && cpu->running; i++)
		cpu->run_instr(cpu);

	CHECK(!cpu->running);
	CHECK(fatal_error_dropped);
	CHECK_EQ(cpu->cd.mips.coproc[0]->reg[COP0_EPC], 0);
}


/*  Writing to the floppy controller, as NetBSD/arc does to look for it, doesn't
    stop anything:  */
static void test_fdc(void)
{
	uint8_t b = 4;

	if (!new_machine(arc, pica))
		return;

	fatal_error_dropped = false;
	memory_device_dispatch(cpu, cpu->mem, FDC + FDC_DOR, &b, 1, MEM_WRITE);
	CHECK(!fatal_error_dropped);
	b = 0;
	memory_device_dispatch(cpu, cpu->mem, FDC + FDC_DOR, &b, 1, MEM_READ);
	CHECK_EQ(b, 4);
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
	emul = emul_new(NULL);

	/*  A fatal error is then a stop, instead of an exit:  */
	emul_executing = true;

	test_fdc();
	test_null_jump(arc, pica);		/*  32 bits, little-endian  */
	test_null_jump(sgi, o2);		/*  32 bits, big-endian  */
	test_null_jump(sgi, octane);	/*  64 bits  */

	return unit_result();
}
