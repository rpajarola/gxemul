/*
 *  Unit test of the macppc machine (src/machines/machine_macppc.c): the boot
 *  arguments; and of the interrupts of its Grand Central controller
 *  (src/devices/dev_gc.c).
 */

#include <stdio.h>
#include <string.h>

#include "interrupt.h"

#include "test_ppc.h"

/*  The boot_args struct is below 8 MB, and the command line at offset 4 in it:  */
#define	BOOT_ARGS	(8 * 1048576 - 0x800)
#define	COMMAND_LINE	(BOOT_ARGS + 4)

static char argument[600];


static struct machine *new_macppc(void)
{
	static char program[] = "0x1000:0:0x1000:test/FileLoader_NonsenseFile";
	static char type[] = "macppc", subtype[] = "g4";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(emul, NULL);

	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype)) {
		CHECK(!"machine type not found");
		return NULL;
	}
	m->boot_string_argument = argument;
	m->prom_emulation = 1;
	if (!emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return NULL;
	}
	cpu = m->cpus[0];
	return m;
}


/*  len is the length of the string. What is after it in the emulator's memory
    must not be copied to the guest.  */
static void test_command_line(size_t len)
{
	unsigned char buf[260];
	size_t i;

	memset(argument, 0xaa, sizeof(argument));
	for (i = 0; i < len; i++)
		argument[i] = 'a' + i % 26;
	argument[len] = '\0';

	if (new_macppc() == NULL)
		return;

	CHECK_EQ(cpu->cd.ppc.gpr[3], BOOT_ARGS);
	cpu->memory_rw(cpu, cpu->mem, COMMAND_LINE, buf, sizeof(buf), MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	for (i = 0; i < 256; i++) {
		CHECK_EQ(buf[i], i < len && i < 255 ? 'a' + i % 26 : 0);
		if (buf[i] == 0xaa)
			break;
	}
	/*  The next field, the address of the first memory bank, is zero:  */
	for (i = 256; i < 260; i++)
		CHECK_EQ(buf[i], 0);
}


static void test_interrupt_lines(void)
{
	static const char *half[] = { "lo", "hi" };
	struct interrupt templ;
	char name[300];
	int i;

	for (i = 0; i < 64; i++) {
		snprintf(name, sizeof(name), "%s.gc.%s.%i", cpu->path,
		    half[i >> 5], i & 31);
		memset(&templ, 0, sizeof(templ));
		if (!interrupt_handler_lookup(name, &templ))
			CHECK(!"interrupt not found");
		CHECK_EQ(templ.line, (uint32_t) 1 << (i & 31));
	}
}


int main(void)
{
	ppc_init();

	test_command_line(0);
	test_command_line(5);
	test_command_line(255);
	test_command_line(256);
	test_command_line(500);

	test_interrupt_lines();

	return unit_result();
}
