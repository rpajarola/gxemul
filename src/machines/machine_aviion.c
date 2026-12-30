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
 *  ANY EXPRESS OR IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
 *  PARTICULAR PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR
 *  CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 *  EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 *  PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 *  OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 *  WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *  OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 *  ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 *
 *  COMMENT: Data General AViiON 4600 machine
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_aviion.h"
#include "device.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


MACHINE_SETUP(aviion)
{
	int i;

	(void) cpu;

	switch (machine->machine_subtype) {
	case MACHINE_AVIION_4600:
		machine->machine_name = strdup("Data General AViiON 4600");
		break;
	default:
		fatal_error(SUBSYS_MACHINE, "machine",
		    "Unimplemented AViiON machine subtype %i",
		    machine->machine_subtype);
	}

	if (machine->ncpus < 1 || machine->ncpus > 4)
		fatal_error(SUBSYS_MACHINE, "machine",
		    "AViiON supports 1 to 4 CPUs (got %i)", machine->ncpus);

	machine->prom_emulation = false;
	machine->md.aviion = dev_aviion_init(machine);

	for (i = 0; i < machine->ncpus; i++)
		machine->cpus[i]->running = true;
}


/*
 *  aviion_load_rom():
 *
 *  Loads a 512 KB Data General AViiON SCM EPROM image at 0xffc00000
 *  (aliased at 0x00000000 after reset until the board maps DRAM at 0).
 */
int aviion_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	if (machine->md.aviion == NULL)
		return 0;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000 || size > 0x00080000L) {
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

	/*  Do not treat ELF or M88K a.out executables as raw SCM ROM images.  */
	if ((buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' &&
	    buf[3] == 'F') ||
	    (buf[0] == 0x00 && buf[1] == 0x99 && buf[2] == 0x01 &&
	    (buf[3] == 0x07 || buf[3] == 0x08 || buf[3] == 0x0b))) {
		free(buf);
		return 0;
	}

	dev_aviion_set_rom(machine->md.aviion, buf, (size_t) size);
	free(buf);

	*entrypointp = 0;
	return 1;
}


MACHINE_DEFAULT_CPU(aviion)
{
	machine->cpu_name = strdup("88100");
}


MACHINE_DEFAULT_RAM(aviion)
{
	machine->physical_ram_in_mb = 32;
}


MACHINE_REGISTER(aviion)
{
	MR_DEFAULT(aviion, "AViiON", MACHINE_AVIION);

	machine_entry_add_alias(me, "aviion");

	machine_entry_add_subtype(me, "AViiON 4600", MACHINE_AVIION_4600,
	    "av4600", "aviion4600", "av530", NULL);

	me->set_default_ram = machine_default_ram_aviion;
}
