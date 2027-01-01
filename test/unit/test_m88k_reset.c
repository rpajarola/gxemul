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
 *
 *
 *  Unit test of the M88K control registers after a hardware reset, and when a machine
 *  starts (src/cpus/cpu_m88k.c and src/core/emul.c).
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

/*  The PSR after a reset: on the MC88100, MODE and bits 9 to 0 (table 6-8), and on the
    MC88110, MODE, SER, SRM, and bits 9 to 0 (pages 2-9 to 2-11).  */
#define	RESET_PSR_88100	0x800003ff
#define	RESET_PSR_88110	(M88K_PSR_MODE | M88K_PSR_SER | M88K_PSR_SRM | 0x3ff)

/*  ... and of a program which has been loaded without firmware:  */
#define	LOADED_PSR	(M88K_PSR_MODE | M88K_PSR_IND)
#define	DISABLED	(M88K_PSR_SFD1 | M88K_PSR_MXM | M88K_PSR_SFRZ)

extern struct settings *global_settings;


static struct machine *make_machine(const char *type, const char *subtype,
	const char *cpu_name, int ncpus, bool prom_emulation, char *file)
{
	struct machine *m = emul_add_machine(emul_new(NULL), NULL);
	char type_buf[20], subtype_buf[20];

	snprintf(type_buf, sizeof(type_buf), "%s", type);
	snprintf(subtype_buf, sizeof(subtype_buf), "%s", subtype);
	if (!machine_name_to_type(type_buf, subtype[0] ? subtype_buf : NULL,
	    &m->machine_type, &m->machine_subtype)) {
		CHECK(!"machine type not found");
		exit(unit_result());
	}
	if (cpu_name != NULL)
		m->cpu_name = strdup(cpu_name);
	m->ncpus = ncpus;
	m->prom_emulation = prom_emulation;
	if (!emul_machine_setup(m, 1, &file, 0, NULL)) {
		CHECK(!"machine setup failed");
		exit(unit_result());
	}
	return m;
}


/*  A ROM starts in all CPUs with the state after a reset.  */
static void test_rom(const char *type, const char *subtype, int ncpus)
{
	static unsigned char rom[4096];
	char name[] = "/tmp/gxemul-m88k-rom-XXXXXX";
	struct machine *m;
	int i, fd = mkstemp(name);

	CHECK(fd >= 0 && write(fd, rom, sizeof(rom)) == (ssize_t) sizeof(rom));
	close(fd);
	m = make_machine(type, subtype, NULL, ncpus, false, name);
	remove(name);

	CHECK_EQ(m->ncpus, ncpus);
	for (i = 0; i < m->ncpus; i++) {
		CHECK_EQ(m->cpus[i]->cd.m88k.cr[M88K_CR_PSR], RESET_PSR_88100);
		CHECK_EQ(m->cpus[i]->pc, 0);
	}

	/*  The board's own reset state of the CMMUs is kept:  */
	if (strcmp(type, "xd88") == 0)
		CHECK_EQ(m->cpus[0]->cd.m88k.cmmu[0]->reg[CMMU_SAPR], 0x40);
}


/*  A loaded program starts with the FPU and exceptions enabled.  */
static void test_program(const char *type, const char *subtype, int ncpus,
	bool prom_emulation)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	struct machine *m = make_machine(type, subtype, NULL, ncpus,
	    prom_emulation, program);
	int i;

	CHECK(m->cpus[0]->pc != 0);
	for (i = 0; i < m->ncpus; i++)
		CHECK_EQ(m->cpus[i]->cd.m88k.cr[M88K_CR_PSR] &
		    (LOADED_PSR | DISABLED), LOADED_PSR);
}


/*  m88k_cpu_reset(), which boards use:  */
static void test_reset(const char *cpu_name)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	struct cpu *cpu = make_machine("barem88k", "", cpu_name, 1, true,
	    program)->cpus[0];
	uint32_t *cr = cpu->cd.m88k.cr, *fcr = cpu->cd.m88k.fcr;
	bool is_88110 = cpu->cd.m88k.cpu_type.type == 88110;

	fcr[0] = 0xff;
	fcr[62] = 0x1f;
	fcr[63] = 0xc01f;
	cr[M88K_CR_VBR] = 0x12345000;
	cr[M88K_CR_DMT0] = DMT_VALID | DMT_WRITE;
	cr[M88K_CR_DMT1] = DMT_VALID;
	cr[M88K_CR_DMT2] = DMT_VALID;
	m88k_cpu_reset(cpu);

	CHECK_EQ(cr[M88K_CR_PSR], is_88110 ? RESET_PSR_88110 : RESET_PSR_88100);
	CHECK_EQ(cr[M88K_CR_VBR], 0);
	CHECK_EQ(cpu->pc, 0);

	/*  FPECR, FPSR, and FPCR (table 6-8, and pages 4-12 to 4-17):  */
	CHECK_EQ(fcr[0], 0);
	CHECK_EQ(fcr[62], 0);
	CHECK_EQ(fcr[63], 0);

	/*  Bit 0 of the data memory transaction registers (table 6-8). On the
	    MC88110, cr16 is a storage register.  */
	if (!is_88110) {
		CHECK_EQ(cr[M88K_CR_DMT0] & DMT_VALID, 0);
		CHECK_EQ(cr[M88K_CR_DMT1] & DMT_VALID, 0);
		CHECK_EQ(cr[M88K_CR_DMT2] & DMT_VALID, 0);
	}
}


static const struct {
	const char	*type;
	const char	*subtype;
	int		ncpus;
} rom_machines[] = {
	{ "mvme88k", "mvme181", 1 },
	{ "mvme88k", "mvme187", 1 },
	{ "mvme88k", "mvme188", 4 },
	{ "tp881v", "tp881v", 4 },
	{ "luna88k", "luna-88k", 4 },
	{ "luna88k", "luna-88k2", 1 },
	{ "ncd88k", "ncd19c", 1 },
	{ "aviion", "av4600", 2 },
	{ "xd88", "xd88_01", 1 },
};
#define	N_ROM_MACHINES	((int) (sizeof(rom_machines) / sizeof(rom_machines[0])))

static void run_test(int n)
{
	if (n < N_ROM_MACHINES) {
		test_rom(rom_machines[n].type, rom_machines[n].subtype,
		    rom_machines[n].ncpus);
		return;
	}

	switch (n - N_ROM_MACHINES) {
	case 0:	test_program("mvme88k", "mvme187", 1, true); break;
	case 1:	test_program("mvme88k", "mvme188", 4, true); break;
	case 2:	test_program("barem88k", "", 1, false); break;
	case 3:	test_program("barem88k", "", 1, true); break;
	case 4:	test_reset("88100"); break;
	case 5:	test_reset("88110"); break;
	}
}


/*
 *  Only one machine can be set up in a process (without a configuration file),
 *  so each test has a process of its own.
 */
int main(void)
{
	int n, status;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	for (n = 0; n < N_ROM_MACHINES + 6; n++) {
		pid_t pid;

		fflush(stdout);
		pid = fork();
		if (pid == 0) {
			run_test(n);
			exit(unit_result());
		}
		status = 0;
		CHECK(pid > 0 && waitpid(pid, &status, 0) == pid);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}

	return unit_result();
}
