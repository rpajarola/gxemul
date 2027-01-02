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
 *  Unit test of the SH4's store queues (src/cpus/cpu_sh_instr.c): with the SQMD
 *  bit of MMUCR set, only privileged code may use them.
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

#include "thirdparty/sh4_exception.h"
#include "thirdparty/sh4_mmu.h"

#include "unit.h"

#define	CODE		0x10000
#define	TARGET		0x20020
#define	P1		0x80000000U	/*  not translated by the MMU  */
#define	STORE_QUEUE	(0xe0000000 | TARGET)	/*  SQ1  */

#define	PREF_R1		0x0183
#define	NOP		0x0009
#define	BRA_SELF	0xaffe

#define	NO_EXCEPTION	0xfff

extern struct settings *global_settings;
extern bool emul_executing;

static struct cpu *cpu;


static void put(uint32_t addr, uint32_t x, int len)
{
	unsigned char buf[4];

	/*  (With NO_EXCEPTIONS, it wouldn't be written to the store queues.)  */
	memory_writemax64(cpu, buf, len, x);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, len, MEM_WRITE,
	    CACHE_NONE | PHYSICAL);
}

static uint32_t get(uint32_t addr)
{
	unsigned char buf[4] = { 0, 0, 0, 0 };

	cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
	return memory_readmax64(cpu, buf, 4);
}


/*  Executes a pref, which writes the store queue to memory.  */
static void run_pref(bool privileged, uint32_t mmucr)
{
	int i;

	cpu->invalidate_code_translation(cpu, 0, INVALIDATE_ALL);
	put(CODE, PREF_R1, 2);
	put(CODE + 2, BRA_SELF, 2);
	put(CODE + 4, NOP, 2);
	for (i = 0; i < 32; i += 4) {
		put(0xe0000020 + i, 0x12340000 + i, 4);
		put(TARGET + i, 0, 4);
	}

	cpu->cd.sh.sr = privileged? SH_SR_MD : 0;
	cpu->cd.sh.mmucr = mmucr;
	cpu->cd.sh.qacr0 = cpu->cd.sh.qacr1 = 0;
	cpu->cd.sh.expevt = NO_EXCEPTION;
	cpu->cd.sh.r[1] = STORE_QUEUE;
	cpu->pc = privileged? P1 | CODE : CODE;
	cpu->running = true;
	cpu->run_instr(cpu);
}

static void check_written(bool written)
{
	int i;

	for (i = 0; i < 32; i += 4)
		CHECK_EQ(get(TARGET + i), written? 0x12340000 + i : 0);
}


int main(void)
{
	static char program[] = "0x10000:0:0x10000:test/FileLoader_NonsenseFile";
	static char type[] = "baresh";
	char *files[1] = { program };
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

	/*  The loaded program isn't used, but there must be one.  */
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype) ||
	    !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	/*  A fatal error stops the CPU then, instead of the program:  */
	emul_executing = true;

	run_pref(true, 0);
	CHECK_EQ(cpu->cd.sh.expevt, NO_EXCEPTION);
	check_written(true);

	run_pref(false, 0);
	CHECK_EQ(cpu->cd.sh.expevt, NO_EXCEPTION);
	check_written(true);

	run_pref(true, SH4_MMUCR_SQMD);
	CHECK_EQ(cpu->cd.sh.expevt, NO_EXCEPTION);
	check_written(true);

	/*  (With the MMU on, the transfer isn't implemented, but it is allowed.)  */
	run_pref(true, SH4_MMUCR_SQMD | SH4_MMUCR_AT);
	CHECK_EQ(cpu->cd.sh.expevt, NO_EXCEPTION);

	/*  (The exception itself isn't implemented: the CPU stops.)  */
	run_pref(false, SH4_MMUCR_SQMD);
	CHECK_EQ(cpu->cd.sh.expevt, EXPEVT_ADDR_ERR_LD);
	check_written(false);

	return unit_result();
}
