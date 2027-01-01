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
 *  Unit test of errors of the host when a disk image is read or written. The
 *  guest must get an error from its disk, and go on.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "diskimage.h"
#include "emul.h"
#include "machine.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;
extern bool emul_executing;

static struct machine *machine;
static char names[10][500];
static int n_names = 0;


/*  A temporary file with len bytes, which differ from block to block:  */
static const char *new_file(size_t len)
{
	char *name = names[n_names];
	FILE *f;
	size_t i;

	snprintf(name, sizeof(names[0]), "%s/gxemul.test_diskimage.%i.%i",
	    temp_dir(), (int) getpid(), n_names);
	n_names ++;
	f = fopen(name, "wb");
	CHECK(f != NULL);
	if (f == NULL)
		exit(unit_result());
	for (i = 0; i < len; i++)
		fputc(1 + (i / 512) % 250, f);
	fclose(f);
	return name;
}

static struct diskimage *add(const char *prefix, const char *name)
{
	char s[600];
	struct diskimage *d;
	int id;

	/*  (Mistakes here end the program:)  */
	emul_executing = false;
	snprintf(s, sizeof(s), "%s%s", prefix, name);
	id = diskimage_add(machine, s);
	emul_executing = true;
	CHECK(id >= 0);

	d = machine->first_diskimage;
	while (d != NULL && (d->type != DISKIMAGE_SCSI || d->id != id))
		d = d->next;
	CHECK(d != NULL);
	if (d == NULL)
		exit(unit_result());
	return d;
}

/*
 *  A SCSI command, which reads or writes len bytes of buf. Returns the status.
 *  *lenp is the length of the data that was read.
 */
static int scsi(struct diskimage *d, const unsigned char *cmd, size_t cmd_len,
	unsigned char *buf, size_t len, size_t *lenp)
{
	struct scsi_transfer *x = scsi_transfer_alloc();
	int status;

	scsi_transfer_allocbuf(&x->cmd_len, &x->cmd, cmd_len, 1);
	memcpy(x->cmd, cmd, cmd_len);

	fatal_error_dropped = false;
	if (diskimage_scsicommand(machine->cpus[0], d->id, d->type, x) == 2) {
		CHECK_EQ(x->data_out_len, len);
		scsi_transfer_allocbuf(&x->data_out_len, &x->data_out, len, 1);
		memcpy(x->data_out, buf, len);
		x->data_out_offset = len;
		CHECK_EQ(diskimage_scsicommand(machine->cpus[0], d->id,
		    d->type, x), 1);
	} else if (x->data_in != NULL)
		memcpy(buf, x->data_in, x->data_in_len < len? x->data_in_len :
		    len);
	CHECK(!fatal_error_dropped);

	if (lenp != NULL)
		*lenp = x->data_in_len;
	CHECK_EQ(x->status_len, 1);
	status = x->status != NULL? x->status[0] : -1;
	scsi_transfer_free(x);
	return status;
}

/*  READ(10) or WRITE(10):  */
static int scsi_rw(struct diskimage *d, int writeflag, int block,
	unsigned char *buf, int n_blocks, size_t *lenp)
{
	unsigned char cmd[10] = { writeflag? SCSICMD_WRITE_10 :
	    SCSICMD_READ_10, 0, 0, 0, block >> 8, block, 0, 0, n_blocks, 0 };

	return scsi(d, cmd, sizeof(cmd), buf, n_blocks * 512, lenp);
}

/*  The sense key and the additional sense code; they are there just once:  */
static int sense(struct diskimage *d)
{
	static const unsigned char cmd[6] = { SCSICMD_REQUEST_SENSE, 0, 0, 0,
	    18, 0 };
	unsigned char buf[18], again[18];

	CHECK_EQ(scsi(d, cmd, sizeof(cmd), buf, sizeof(buf), NULL), 0);
	CHECK_EQ(scsi(d, cmd, sizeof(cmd), again, sizeof(again), NULL), 0);
	CHECK_EQ(again[2], 0);
	CHECK_EQ(again[12], 0);
	return (buf[2] << 8) + buf[12];
}


static void test_disk(void)
{
	unsigned char buf[2048];
	/*  A read-only one:  */
	struct diskimage *d = add("dsr1:", new_file(4096));
	CHECK_EQ(scsi_rw(d, 1, 0, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0727);
	CHECK_EQ(scsi_rw(d, 0, 0, buf, 1, NULL), 0);
	CHECK_EQ(buf[0], 1);
}


/*  A raw tape, whose file ends with a filemark (see the TODO in
    diskimage_scsicmd.c about the blocks of zeros before it):  */
static void test_tape(void)
{
	static const unsigned char cmd[6] = { SCSICMD_READ, 1, 0, 0, 2, 0 };
	struct diskimage *d = add("ts4:", new_file(1024 + 512));
	unsigned char buf[1024];
	size_t len;

	CHECK_EQ(scsi(d, cmd, 6, buf, 1024, &len), 0);
	CHECK_EQ(len, 1024);
	CHECK_EQ(buf[1023], 2);
	CHECK_EQ(scsi(d, cmd, 6, buf, 1024, &len), 0);
	CHECK_EQ(len, 1024);
	CHECK_EQ(buf[511], 3);
	CHECK_EQ(buf[512], 0);
	CHECK_EQ(scsi(d, cmd, 6, buf, 1024, &len), 2);
	CHECK_EQ(d->filemark, 1);

	/*  There is no file for the next one:  */
	CHECK_EQ(scsi(d, cmd, 6, buf, 1024, &len), 2);
	CHECK_EQ(len, 0);
	CHECK_EQ(sense(d), 0x0800);
}


int main(void)
{
	char type[20] = "baremips", subtype[20] = "";
	char *files[1] = { strdup(
	    "0x80200000:0:0x80200000:test/FileLoader_NonsenseFile") };
	struct emul *emul;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	emul = emul_new(NULL);
	machine = emul_add_machine(emul, NULL);
	if (!machine_name_to_type(type, subtype, &machine->machine_type,
	    &machine->machine_subtype) ||
	    !emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}

	test_disk();
	test_tape();

	/*  (Windows can't remove open files:)  */
	for (struct diskimage *d = machine->first_diskimage; d != NULL;
	    d = d->next)
		if (d->f != NULL)
			fclose(d->f);
	while (n_names > 0)
		remove(names[-- n_names]);

	return unit_result();
}
