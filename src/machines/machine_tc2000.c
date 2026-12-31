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
 *  COMMENT: BBN Butterfly TC2000 (MC88100 / MC88200 NUMA multiprocessor)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_tc2000.h"
#include "machine.h"
#include "misc.h"


MACHINE_SETUP(tc2000)
{
	(void)cpu;

	machine->machine_name = strdup("BBN Butterfly TC2000");
	machine->prom_emulation = 1;
	machine->md.tc2000 = dev_tc2000_init(machine);
}


int tc2000_load_file(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	return dev_tc2000_load_file(machine, filename, entrypointp);
}


MACHINE_DEFAULT_CPU(tc2000)
{
	machine->cpu_name = strdup("88100");
}


MACHINE_DEFAULT_RAM(tc2000)
{
	machine->physical_ram_in_mb = 16;
}


MACHINE_REGISTER(tc2000)
{
	MR_DEFAULT(tc2000, "TC2000", MACHINE_TC2000);

	machine_entry_add_alias(me, "tc2000");
	machine_entry_add_alias(me, "butterfly");

	machine_entry_add_subtype(me, "BBN Butterfly TC2000",
	    MACHINE_TC2000_NODE, "tc2000", NULL);

	me->set_default_ram = machine_default_ram_tc2000;
}
