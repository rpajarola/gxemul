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
 *  COMMENT: Network Computing Devices NCD 19c / MCX (MC88100 X Terminal)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_ncd88k.h"
#include "machine.h"
#include "misc.h"


MACHINE_SETUP(ncd88k)
{
	(void) cpu;

	if (machine->machine_subtype == MACHINE_NCD88K_MCX)
		machine->machine_name = strdup("NCD MCX");
	else
		machine->machine_name = strdup("NCD 19c");

	machine->prom_emulation = 0;
	machine->md.ncd88k = dev_ncd88k_init(machine);
}


/*
 *  ncd88k_load_rom():
 *
 *  Loads a 256 KB NCD88k / MCX Boot Monitor EPROM image at 0x00000000.
 */
int ncd88k_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	if (machine->md.ncd88k == NULL)
		return 0;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000 || size > 0x400000) {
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

	dev_ncd88k_set_rom(machine->md.ncd88k, buf, (size_t) size);
	free(buf);

	*entrypointp = 0;
	return 1;
}


MACHINE_DEFAULT_CPU(ncd88k)
{
	machine->cpu_name = strdup("88100");
}


MACHINE_DEFAULT_RAM(ncd88k)
{
	/*  Code/Data SIMMs are managed dynamically by dev_ncd88k at
	    0x04000000 and 0x08000000; keep base RAM minimal.  */
	machine->physical_ram_in_mb = 4;
}


MACHINE_REGISTER(ncd88k)
{
	MR_DEFAULT(ncd88k, "NCD88K", MACHINE_NCD88K);

	machine_entry_add_alias(me, "ncd88k");
	machine_entry_add_alias(me, "ncd");

	machine_entry_add_subtype(me, "NCD 19c", MACHINE_NCD88K_19C,
	    "ncd19c", "19c", NULL);
	machine_entry_add_subtype(me, "NCD MCX", MACHINE_NCD88K_MCX,
	    "ncdmcx", "mcx", NULL);

	me->set_default_ram = machine_default_ram_ncd88k;
}
