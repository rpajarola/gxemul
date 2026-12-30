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
 *  COMMENT: Tektronix XD88 Series workstation (MC88100 / MC88200)
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_xd88.h"
#include "device.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


MACHINE_SETUP(xd88)
{
	(void) cpu;

	switch (machine->machine_subtype) {
	case MACHINE_XD88_01:
		machine->machine_name = strdup("Tektronix XD88/01");
		break;
	default:
		fatal_error(SUBSYS_MACHINE, "machine",
		    "Unimplemented XD88 machine subtype %i",
		    machine->machine_subtype);
	}

	if (machine->ncpus != 1)
		fatal_error(SUBSYS_MACHINE, "machine",
		    "XD88 currently supports 1 CPU (got %i)", machine->ncpus);

	machine->prom_emulation = false;
	machine->md.xd88 = dev_xd88_init(machine);
	machine->cpus[0]->running = true;
}


/*
 *  xd88_load_rom():
 *
 *  Loads a 256 KB Tektronix XD88 boot EPROM image (4-way byte interleave
 *  of u3930, u4230, u4530, u4830) at 0xfe000000, aliased at 0x00000000 at
 *  reset until CE DRAM mapping is enabled.
 */
int xd88_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	if (machine->md.xd88 == NULL)
		return 0;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000 || size > 0x00040000L) {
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

	/*  Do not treat ELF or M88K a.out executables as raw EPROM images.  */
	if ((buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' &&
	    buf[3] == 'F') ||
	    (buf[0] == 0x00 && buf[1] == 0x99 && buf[2] == 0x01 &&
	    (buf[3] == 0x07 || buf[3] == 0x08 || buf[3] == 0x0b))) {
		free(buf);
		return 0;
	}

	dev_xd88_set_rom(machine->md.xd88, buf, (size_t) size);
	free(buf);

	*entrypointp = 0;
	return 1;
}


MACHINE_DEFAULT_CPU(xd88)
{
	machine->cpu_name = strdup("88100");
}


MACHINE_DEFAULT_RAM(xd88)
{
	machine->physical_ram_in_mb = 16;
}


MACHINE_REGISTER(xd88)
{
	MR_DEFAULT(xd88, "XD88", MACHINE_XD88);

	machine_entry_add_alias(me, "xd88");

	machine_entry_add_subtype(me, "XD88/01", MACHINE_XD88_01,
	    "xd88_01", "xd8801", "xd88-01", "xd88-10", "xd88", NULL);

	me->set_default_ram = machine_default_ram_xd88;
}
