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
 *
 *
 *  For unit tests of disk controllers: a machine, and disk images which can be
 *  made to fail. (Include this once per test program.)
 */

#ifndef	TEST_DISK_H
#define	TEST_DISK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "diskimage.h"
#include "emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;
extern bool emul_executing;

static struct machine *machine;
static struct cpu *cpu;
static char names[10][500];
static int n_names = 0;


/*  The byte in all of sector nr of a new image:  */
#define	SECTOR_BYTE(nr)		(1 + (nr) % 250)

/*  A temporary file with n_sectors sectors:  */
static inline const char *new_file(int n_sectors)
{
	char *name = names[n_names];
	FILE *f;
	int i;

	snprintf(name, sizeof(names[0]), "%s/gxemul.test_disk.%i.%i",
	    temp_dir(), (int) getpid(), n_names);
	n_names ++;
	f = fopen(name, "wb");
	CHECK(f != NULL);
	if (f == NULL)
		exit(unit_result());
	for (i = 0; i < n_sectors * 512; i++)
		fputc(SECTOR_BYTE(i / 512), f);
	fclose(f);
	return name;
}

/*  Adds an image with the given prefix, e.g. "i0:":  */
static inline struct diskimage *add_disk(const char *prefix, int type, int n_sectors)
{
	char s[600];
	struct diskimage *d;
	int id;

	/*  (Mistakes here end the program:)  */
	emul_executing = false;
	snprintf(s, sizeof(s), "%s%s", prefix, new_file(n_sectors));
	id = diskimage_add(machine, s);
	emul_executing = true;

	for (d = machine->first_diskimage; d != NULL; d = d->next)
		if (d->type == type && d->id == id)
			return d;
	CHECK(!"disk image not added");
	exit(unit_result());
}

/*  Replaces a file by one which can't be read ("wb") or written ("rb"):  */
static inline FILE *broken(FILE **fp, const char *mode)
{
	static const char *name = NULL;
	FILE *old = *fp;

	if (name == NULL)
		name = new_file(1);
	*fp = fopen(name, mode);
	CHECK(*fp != NULL);
	if (*fp == NULL)
		exit(unit_result());
	setvbuf(*fp, NULL, _IONBF, 0);
	return old;
}

static inline void repaired(FILE **fp, FILE *old)
{
	fclose(*fp);
	*fp = old;
}

/*  The byte at ofs in an image's file:  */
static inline int file_byte(FILE *f, long ofs)
{
	fseek(f, ofs, SEEK_SET);
	return fgetc(f);
}


/*  Makes an emul, without a machine:  */
static inline struct emul *disk_test_init(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	return emul_new(NULL);
}

static inline void disk_test_machine(struct emul *emul, const char *type_name)
{
	char type[20], subtype[20] = "";
	char *files[1] = { strdup(
	    "0x80200000:0:0x80200000:test/FileLoader_NonsenseFile") };

	strlcpy(type, type_name, sizeof(type));
	machine = emul_add_machine(emul, NULL);
	if (!machine_name_to_type(type, subtype, &machine->machine_type,
	    &machine->machine_subtype) ||
	    !emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		exit(unit_result());
	}
	cpu = machine->cpus[0];
}

static inline int disk_test_result(void)
{
	/*  (Windows can't remove open files:)  */
	for (struct diskimage *d = machine->first_diskimage; d != NULL;
	    d = d->next)
		if (d->f != NULL)
			fclose(d->f);
	while (n_names > 0)
		remove(names[-- n_names]);

	return unit_result();
}

/*  An access to a device, which must not stop the guest:  */
static inline uint32_t dev_rw(uint64_t addr, uint32_t value, size_t len,
	int writeflag)
{
	uint8_t b[4] = { 0 };

	memory_writemax64(cpu, b, len, value);
	fatal_error_dropped = false;
	CHECK(cpu->memory_rw(cpu, cpu->mem, addr, b, len, writeflag,
	    PHYSICAL) == MEMORY_ACCESS_OK);
	CHECK(!fatal_error_dropped);
	return memory_readmax64(cpu, b, len);
}

#endif	/*  TEST_DISK_H  */
