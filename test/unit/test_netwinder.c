/*
 *  Unit test of the NetWinder's initial translation table
 *  (src/machines/machine_netwinder.c): a kernel that is loaded from address 0
 *  on must not overwrite it.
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

#define	MEMORY_IN_MB	16

/*  The end of NetBSD 9.3's GENERIC, and of the table:  */
#define	KERNEL_END	0x4c5068
#define	TABLE_SIZE	0x4000

extern struct settings *global_settings;


int main(void)
{
	static char program[] = "0:0:0xc000:test/FileLoader_NonsenseFile";
	static char type[] = "netwinder";
	char *files[1] = { program };
	struct machine *m;
	struct cpu *cpu;
	uint32_t ttb;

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
	m->prom_emulation = 1;
	m->physical_ram_in_mb = MEMORY_IN_MB;
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	ttb = cpu->cd.arm.ttb;
	CHECK_EQ(ttb & (TABLE_SIZE - 1), 0);
	CHECK(ttb >= KERNEL_END);
	CHECK(ttb + TABLE_SIZE <= MEMORY_IN_MB * 1048576);

	/*  0xf0000000 is a mirror of address 0, for kernels linked there:  */
	CHECK_EQ(load_32bit_word(cpu, ttb) >> 20, 0);
	CHECK_EQ(load_32bit_word(cpu, ttb + (0xf0000000 >> 18)) >> 20, 0);

	return unit_result();
}
