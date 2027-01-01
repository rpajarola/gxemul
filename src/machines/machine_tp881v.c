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
 *  COMMENT: Tadpole Technology TP881V (M88K VMEbus workstation/SBC)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_tp881v.h"
#include "machine.h"
#include "misc.h"


MACHINE_SETUP(tp881v)
{
	int i;

	(void) cpu;

	machine->machine_name = strdup("Tadpole TP881V");
	machine->prom_emulation = 0;
	machine->md.tp881v = dev_tp881v_init(machine);

	/*  All HyperMODULE CPUs start from reset simultaneously at 0x00000000
	    and arbitrate master/slave roles in TPROM via xmem at 0x41f00000.  */
	for (i = 0; i < machine->ncpus; i++)
		machine->cpus[i]->running = true;
}


/*
 *  tp881v_load_rom():
 *
 *  Loads a 256 KB TP881V EPROM image at physical address 0x00000000.
 */
int tp881v_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	if (machine->md.tp881v == NULL)
		return 0;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000 || size > 0x100000) {
		fclose(f);
		return 0;
	}

	CHECK_ALLOCATION(buf = (unsigned char *) malloc((size_t) size));
	if (fread(buf, 1, (size_t) size, f) != (size_t) size) {
		fclose(f);
		free(buf);
		return 0;
	}
	fclose(f);

	dev_tp881v_set_rom(machine->md.tp881v, buf, (size_t) size);
	free(buf);

	*entrypointp = 0;
	return 1;
}


MACHINE_DEFAULT_CPU(tp881v)
{
	machine->cpu_name = strdup("88100");
}


MACHINE_DEFAULT_RAM(tp881v)
{
	machine->physical_ram_in_mb = 32;
}


MACHINE_REGISTER(tp881v)
{
	MR_DEFAULT(tp881v, "TP881V", MACHINE_TP881V);

	machine_entry_add_alias(me, "tp881v");
	machine_entry_add_alias(me, "tp881");

	machine_entry_add_subtype(me, "TP881V", MACHINE_TP881V_V,
	    "tp881v", "tp881", NULL);

	me->set_default_ram = machine_default_ram_tp881v;
}
