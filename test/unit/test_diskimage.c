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

/*  Replaces a file by one which can't be read ("wb") or written ("rb"):  */
static FILE *broken(FILE **fp, const char *mode)
{
	static const char *name = NULL;
	FILE *old = *fp;

	if (name == NULL)
		name = new_file(8192);
	*fp = fopen(name, mode);
	CHECK(*fp != NULL);
	return old;
}

static void repaired(FILE **fp, FILE *old)
{
	fclose(*fp);
	*fp = old;
}

static int disk_rw(struct diskimage *d, int writeflag, off_t ofs,
	unsigned char *buf, size_t len)
{
	int res;

	fatal_error_dropped = false;
	res = diskimage_access(machine, d->id, d->type, writeflag, ofs, buf,
	    len);
	CHECK(!fatal_error_dropped);
	return res;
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
	struct diskimage *d = add("ds0:", new_file(4096));
	unsigned char buf[2048];
	size_t len;
	FILE *f;

	CHECK_EQ(disk_rw(d, 0, 512, buf, 1024), 1);
	CHECK_EQ(buf[0], 2);
	CHECK_EQ(buf[1023], 3);
	CHECK_EQ(scsi_rw(d, 0, 2, buf, 2, &len), 0);
	CHECK_EQ(len, 1024);
	CHECK_EQ(buf[1023], 4);

	/*  Errors:  */
	f = broken(&d->f, "wb");
	memset(buf, 0xee, sizeof(buf));
	CHECK_EQ(disk_rw(d, 0, 0, buf, 512), 0);
	CHECK_EQ(buf[0], 0);
	CHECK_EQ(scsi_rw(d, 0, 0, buf, 1, &len), 2);
	CHECK_EQ(len, 0);
	CHECK_EQ(sense(d), 0x0311);
	repaired(&d->f, f);

	f = broken(&d->f, "rb");
	CHECK_EQ(disk_rw(d, 1, 0, buf, 512), 0);
	CHECK_EQ(scsi_rw(d, 1, 0, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x030c);
	repaired(&d->f, f);

	/*  ... and afterwards, all is well again:  */
	memset(buf, 0x55, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 1, 1, buf, 1, NULL), 0);
	memset(buf, 0, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 0, 0, buf, 2, &len), 0);
	CHECK_EQ(buf[511], 1);
	CHECK_EQ(buf[512], 0x55);
	CHECK_EQ(sense(d), 0);

	/*  The disk is a whole cylinder, which the image doesn't fill:  */
	memset(buf, 0xee, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 0, 7, buf, 2, &len), 0);
	CHECK_EQ(len, 1024);
	CHECK_EQ(buf[511], 8);
	CHECK_EQ(buf[512], 0);
	CHECK_EQ(buf[1023], 0);

	/*  A disk which isn't there:  */
	fatal_error_dropped = false;
	CHECK_EQ(diskimage_access(machine, 55, DISKIMAGE_SCSI, 0, 0, buf,
	    512), 0);
	CHECK(!fatal_error_dropped);

	/*  A read-only one:  */
	d = add("dsr1:", new_file(4096));
	CHECK_EQ(scsi_rw(d, 1, 0, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0727);
	CHECK_EQ(scsi_rw(d, 0, 0, buf, 1, NULL), 0);
	CHECK_EQ(buf[0], 1);
}


/*  Writes don't make a disk larger. It has whole cylinders, of 16 * 63 blocks,
    which the image file may fill later.  */
static void test_end(const char *prefix)
{
	struct diskimage *d = add(prefix, new_file(4096));
	FILE *f = d->nr_of_overlays > 0? d->overlays[0].f_data : d->f;
	unsigned char buf[1024];
	const int n = 16 * 63;
	size_t len;

	memset(buf, 0x55, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 1, n - 1, buf, 1, NULL), 0);
	memset(buf, 0, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 0, n - 1, buf, 1, &len), 0);
	CHECK_EQ(buf[511], 0x55);

	memset(buf, 0x66, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 1, n, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0521);
	CHECK_EQ(scsi_rw(d, 1, n - 1, buf, 2, NULL), 2);
	CHECK_EQ(sense(d), 0x0521);
	CHECK_EQ(scsi_rw(d, 0, n, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0521);

	/*  Nothing was written:  */
	fseek(f, 0, SEEK_END);
	CHECK_EQ(ftell(f), n * 512);
	CHECK_EQ(scsi_rw(d, 0, n - 1, buf, 1, NULL), 0);
	CHECK_EQ(buf[0], 0x55);
}


static void test_overlay(void)
{
	struct diskimage *d = add("dsR2:", new_file(4000));
	unsigned char buf[2048];
	FILE *f;
	int i;

	/*  Block 2 is in the overlay:  */
	memset(buf, 0x77, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 1, 2, buf, 1, NULL), 0);
	CHECK_EQ(scsi_rw(d, 0, 1, buf, 3, NULL), 0);
	for (i = 0; i < 3 * 512; i++)
		CHECK_EQ(buf[i], i < 512? 2 : i < 1024? 0x77 : 4);

	/*  ... also for a read which doesn't begin with a block:  */
	memset(buf, 0xee, sizeof(buf));
	CHECK_EQ(disk_rw(d, 0, 700, buf, 1000), 1);
	for (i = 0; i < 1000; i++)
		CHECK_EQ(buf[i], i + 700 < 1024? 2 : i + 700 < 1536? 0x77 : 4);
	CHECK_EQ(buf[1000], 0xee);

	/*  Blocks after the end of the image are zeros, but not those in the
	    overlay:  */
	memset(buf, 0x66, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 1, 9, buf, 1, NULL), 0);
	memset(buf, 0xee, sizeof(buf));
	CHECK_EQ(scsi_rw(d, 0, 7, buf, 4, NULL), 0);
	for (i = 0; i < 2048; i++)
		CHECK_EQ(buf[i], i < 4000 - 7 * 512? 8 : i < 1024? 0 :
		    i < 1536? 0x66 : 0);

	/*  Errors of the overlay, its bitmap, and the image:  */
	f = broken(&d->overlays[0].f_data, "rb");
	CHECK_EQ(scsi_rw(d, 1, 3, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x030c);
	repaired(&d->overlays[0].f_data, f);

	f = broken(&d->overlays[0].f_bitmap, "rb");
	CHECK_EQ(scsi_rw(d, 1, 3, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x030c);
	repaired(&d->overlays[0].f_bitmap, f);

	f = broken(&d->overlays[0].f_bitmap, "wb");
	CHECK_EQ(scsi_rw(d, 0, 2, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0311);
	repaired(&d->overlays[0].f_bitmap, f);

	f = broken(&d->f, "wb");
	CHECK_EQ(scsi_rw(d, 0, 2, buf, 1, NULL), 0);
	CHECK_EQ(buf[0], 0x77);
	CHECK_EQ(scsi_rw(d, 0, 2, buf, 2, NULL), 2);
	CHECK_EQ(sense(d), 0x0311);
	repaired(&d->f, f);

	/*  An overlay without its files:  */
	fatal_error_dropped = false;
	CHECK(!diskimage_add_overlay(d, names[0], false));
	CHECK(!fatal_error_dropped);
	CHECK_EQ(d->nr_of_overlays, 1);
}


static void write_part(struct diskimage *d, unsigned char *expected,
	int value, int ofs, int len)
{
	unsigned char buf[4096];

	memset(buf, value, len);
	memset(expected + ofs, value, len);
	CHECK_EQ(disk_rw(d, 1, ofs, buf, len), 1);
	memset(buf, 0xee, sizeof(buf));
	CHECK_EQ(disk_rw(d, 0, 0, buf, sizeof(buf)), 1);
	CHECK_EQ(memcmp(buf, expected, sizeof(buf)), 0);
}

/*  Writes of parts of blocks to overlays. The image isn't changed.  */
static void test_overlay_parts(void)
{
	const int size = 3000;		/*  (not whole blocks)  */
	const char *name = new_file(size);
	struct diskimage *d = add("ds7:", name);
	unsigned char image[4096], expected[4096], buf[4096];
	char overlay[2][510], map[2][520];
	FILE *f;
	int i;

	for (i = 0; i < 2; i++) {
		snprintf(overlay[i], sizeof(overlay[i]), "%s.ov%i", name, i);
		snprintf(map[i], sizeof(map[i]), "%s.map", overlay[i]);
		f = fopen(overlay[i], "wb");
		CHECK(f != NULL);
		fclose(f);
		f = fopen(map[i], "wb");
		CHECK(f != NULL);
		fclose(f);
	}
	memset(image, 0, sizeof(image));
	CHECK_EQ(disk_rw(d, 0, 0, image, sizeof(image)), 1);
	memcpy(expected, image, sizeof(image));

	CHECK(diskimage_add_overlay(d, overlay[0], false));
	write_part(d, expected, 0x71, 100, 50);
	write_part(d, expected, 0x72, 500, 600);	/*  blocks 0 to 2  */
	write_part(d, expected, 0x73, 1024, 512);
	write_part(d, expected, 0x74, 2950, 100);	/*  the image's end  */

	/*  Another one on top of it. Block 0 is in the first:  */
	CHECK(diskimage_add_overlay(d, overlay[1], false));
	write_part(d, expected, 0x75, 511, 1);
	write_part(d, expected, 0x76, 1600, 10);
	write_part(d, expected, 0x77, 4000, 96);

	/*  The rest of the block can't be read:  */
	f = broken(&d->f, "wb");
	memset(buf, 0x78, sizeof(buf));
	CHECK_EQ(disk_rw(d, 1, 2100, buf, 10), 0);
	CHECK_EQ(disk_rw(d, 1, 0, buf, 10), 1);
	memset(expected, 0x78, 10);
	repaired(&d->f, f);
	CHECK_EQ(disk_rw(d, 0, 0, buf, sizeof(buf)), 1);
	CHECK_EQ(memcmp(buf, expected, sizeof(buf)), 0);

	/*  The image is still the same:  */
	f = fopen(name, "rb");
	CHECK(f != NULL);
	CHECK_EQ(fread(buf, 1, sizeof(buf), f), size);
	CHECK_EQ(memcmp(buf, image, size), 0);
	fclose(f);

	while (d->nr_of_overlays > 0) {
		i = -- d->nr_of_overlays;
		fclose(d->overlays[i].f_data);
		fclose(d->overlays[i].f_bitmap);
		remove(overlay[i]);
		remove(map[i]);
	}
}


/*  The last sector of a CD-ROM image can be short:  */
static void test_cdrom(void)
{
	struct diskimage *d = add("cs3:", new_file(2048 + 1024));
	unsigned char buf[3072];
	int i;
	FILE *f;

	CHECK_EQ(scsi_rw(d, 0, 0, buf, 6, NULL), 0);
	for (i = 0; i < 6; i++)
		CHECK_EQ(buf[i * 512 + 511], i + 1);
	memset(buf, 0xee, sizeof(buf));
	CHECK_EQ(disk_rw(d, 0, 2560, buf, 1024), 1);
	CHECK_EQ(buf[511], 6);
	CHECK_EQ(buf[512], 0);

	f = broken(&d->f, "wb");
	CHECK_EQ(scsi_rw(d, 0, 0, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0311);
	repaired(&d->f, f);

	/*  An earlier error (here, a write to a file that is just read):  */
	fputc(0, d->f);
	CHECK(ferror(d->f));
	CHECK_EQ(scsi_rw(d, 0, 0, buf, 1, NULL), 0);
	CHECK_EQ(buf[0], 1);

	CHECK_EQ(scsi_rw(d, 1, 0, buf, 1, NULL), 2);
	CHECK_EQ(sense(d), 0x0727);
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
	test_end("ds5:");
	test_end("dsR6:");
	test_overlay();
	test_overlay_parts();
	test_cdrom();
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
