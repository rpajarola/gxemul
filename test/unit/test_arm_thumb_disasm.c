/*
 *  Unit test of the disassembly of Thumb instructions (src/cpus/cpu_arm.c,
 *  arm_cpu_disassemble_instr_thumb()).
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

#define	ADDR		0x20000

extern struct settings *global_settings;

static struct cpu *cpu;


/*  The expected text is that after the address and the instruction word.  */
static void test(uint32_t iw, const char *expected)
{
	unsigned char ib[4] = { iw & 0xff, iw >> 8, 0, 0 };
	char line[200] = "", *text;
	FILE *f = tmpfile();
	int old_stdout, len;

	CHECK(f != NULL);
	if (f == NULL)
		return;
	fflush(stdout);
	old_stdout = dup(1);
	dup2(fileno(f), 1);
	len = cpu_disassemble_instr(cpu->machine, cpu, ib, 0, ADDR | 1);
	fflush(stdout);
	dup2(old_stdout, 1);
	close(old_stdout);

	rewind(f);
	if (fgets(line, sizeof(line), f) == NULL)
		line[0] = '\0';
	fclose(f);
	line[strcspn(line, "\n")] = '\0';
	text = strchr(line, '\t');

	CHECK_EQ(len, 2);
	CHECK(text != NULL && strcmp(text + 1, expected) == 0);
	if (text == NULL || strcmp(text + 1, expected) != 0)
		printf("    ^ 0x%04x is \"%s\"\n", iw, line);
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	char *files[1] = { prog };
	struct emul *emul;
	struct machine *m;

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

	/*  A shift by 0 means 32 for lsr and asr, but not for lsl (ARM DDI
	    0100I, A7.1.38, A7.1.40 and A7.1.11).  */
	test(0x000d, "lsls\tr5,r1,#0");
	test(0x004d, "lsls\tr5,r1,#1");
	test(0x07cd, "lsls\tr5,r1,#31");
	test(0x080d, "lsrs\tr5,r1,#32");
	test(0x084d, "lsrs\tr5,r1,#1");
	test(0x0fcd, "lsrs\tr5,r1,#31");
	test(0x100d, "asrs\tr5,r1,#32");
	test(0x104d, "asrs\tr5,r1,#1");
	test(0x17cd, "asrs\tr5,r1,#31");

	return unit_result();
}
