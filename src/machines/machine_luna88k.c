/*
 *  Copyright (C) 2008-2021  Anders Gavare.  All rights reserved.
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
 *  COMMENT: OMRON LUNA-88K / LUNA-88K2 workstation
 *
 *  Supports both real OMRON LUNA-88K / LUNA-88K2 ROM Monitor EPROMs
 *  (prom_emulation = false, 256 KB at 0x41000000 aliased at 0 on reset)
 *  and built-in PROM emulation for directly loading OpenBSD/luna88k boot
 *  or kernel images.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/luna88k_board.h"


MACHINE_SETUP(luna88k)
{
	int i;

	(void) cpu;

	if (machine->physical_ram_in_mb > (int)(MAXPHYSMEM / 1048576))
		debugmsg(SUBSYS_MACHINE, "memory", VERBOSITY_WARNING,
		    "WARNING: %i MB RAM is more than MAXPHYSMEM (%i MB)!",
		    machine->physical_ram_in_mb,
		    (int)(MAXPHYSMEM / 1048576));

	switch (machine->machine_subtype) {

	case MACHINE_LUNA_88K:
		machine->machine_name = strdup("LUNA 88K");
		if (machine->physical_ram_in_mb > 64)
			debugmsg(SUBSYS_MACHINE, "memory", VERBOSITY_WARNING,
			    "WARNING: %i MB RAM is more than 64 MB (max on a real LUNA 88K)!",
			    machine->physical_ram_in_mb);
		break;

	case MACHINE_LUNA_88K2:
		machine->machine_name = strdup("LUNA 88K2");
		if (machine->physical_ram_in_mb > 112)
			debugmsg(SUBSYS_MACHINE, "memory", VERBOSITY_WARNING,
			    "WARNING: %i MB RAM is more than 112 MB (max on a real LUNA 88K2)!",
			    machine->physical_ram_in_mb);
		break;

	default:
		fatal_error(SUBSYS_MACHINE, "machine",
		    "Unimplemented LUNA88K machine subtype %i",
		    machine->machine_subtype);
	}

	if (machine->ncpus > 4) {
		fatal_error(SUBSYS_MACHINE, "machine",
		    "More than 4 CPUs is not supported for LUNA 88K.\n");
	}

	machine->md.luna88k = dev_luna88k_init(machine);

	/*
	 *  On real LUNA-88K machines, all CPUs start simultaneously at reset
	 *  (in real ROM mode, they arbitrate via OBIO_TAS; in PROM emulation
	 *  mode, OpenBSD's locore0.S sorts out master vs. slaves).
	 */
	for (i = 0; i < machine->ncpus; ++i)
		machine->cpus[i]->running = true;

	if (!machine->prom_emulation)
		return;

	luna88kprom_init(machine);
}


/*
 *  luna88k_load_rom():
 *
 *  Loads a 256 KB OMRON LUNA-88K or LUNA-88K2 EPROM image at 0x41000000
 *  (aliased at 0x00000000 on reset until the ROM writes to PROM space).
 */
int luna88k_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	if (machine->md.luna88k == NULL || machine->prom_emulation)
		return 0;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000 ||
	    size > (long) PROM_SPACE) {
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

	/*  Don't treat ELF or M88K a.out executables as raw EPROM images.  */
	if ((buf[0] == 0x7f && buf[1] == 'E' && buf[2] == 'L' &&
	    buf[3] == 'F') ||
	    (buf[0] == 0x00 && buf[1] == 0x99 && buf[2] == 0x01 &&
	    (buf[3] == 0x07 || buf[3] == 0x08 || buf[3] == 0x0b))) {
		free(buf);
		return 0;
	}

	dev_luna88k_set_rom(machine->md.luna88k, buf, (size_t) size);
	free(buf);

	*entrypointp = 0;
	return 1;
}


MACHINE_DEFAULT_CPU(luna88k)
{
	machine->cpu_name = strdup("88100");
}


MACHINE_DEFAULT_RAM(luna88k)
{
	if (machine->machine_subtype == MACHINE_LUNA_88K2)
		machine->physical_ram_in_mb = 112;
	else
		machine->physical_ram_in_mb = 64;
}


MACHINE_REGISTER(luna88k)
{
	MR_DEFAULT(luna88k, "LUNA88K", MACHINE_LUNA88K);

	machine_entry_add_alias(me, "luna88k");

	machine_entry_add_subtype(me, "LUNA-88K", MACHINE_LUNA_88K,
	    "luna-88k", NULL);

	machine_entry_add_subtype(me, "LUNA-88K2", MACHINE_LUNA_88K2,
	    "luna-88k2", NULL);

	me->set_default_ram = machine_default_ram_luna88k;
}
