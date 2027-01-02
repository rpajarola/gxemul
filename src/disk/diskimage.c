/*
 *  Copyright (C) 2003-2021  Anders Gavare.  All rights reserved.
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
 *  Disk image support.
 *
 *  TODO:  diskimage_remove()? This would be useful for floppies in PC-style
 *	   machines, where disks may need to be swapped during boot etc.
 *
 *  TODO:  expose do_fsync as a command line option?
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "cpu.h"
#include "diskimage.h"
#include "machine.h"
#include "misc.h"


int do_fsync = 0;

/*  #define debug fatal  */

static const char *diskimage_types[] = DISKIMAGE_TYPES;


/**************************************************************************/

/*
 *  my_fseek():
 *
 *  A helper function, like fseek() but takes off_t.  If the system has
 *  fseeko, then that is used. Otherwise I try to fake off_t offsets here.
 *
 *  The correct position is reached by seeking 2 billion bytes at a time
 *  (or less).  Note: This method is only used for SEEK_SET, for SEEK_CUR
 *  and SEEK_END, normal fseek() is used!
 *
 *  TODO: It seemed to work on Linux/i386, but not on Solaris/sparc (?).
 *  Anyway, most modern systems have fseeko(), so it shouldn't be a problem.
 */
static int my_fseek(FILE *f, off_t offset, int whence)
{
#ifdef HACK_FSEEKO
	if (whence == SEEK_SET) {
		int res = 0;
		off_t curoff = 0;
		off_t cur_step;

		fseek(f, 0, SEEK_SET);
		while (curoff < offset) {
			/*  How far to seek?  */
			cur_step = offset - curoff;
			if (cur_step > 2000000000)
				cur_step = 2000000000;
			res = fseek(f, cur_step, SEEK_CUR);
			if (res)
				return res;
			curoff += cur_step;
		}
		return 0;
	} else
		return fseek(f, offset, whence);
#else
	return fseeko(f, offset, whence);
#endif
}


/**************************************************************************/


/*
 *  open_image():
 *
 *  Opens a disk image or an overlay. It isn't buffered, so that an error is
 *  seen by the access which caused it. (Otherwise, data which can't be written,
 *  because the host's disk is full, would also make later accesses fail.)
 */
static FILE *open_image(const char *fname, const char *mode)
{
	FILE *f = fopen(fname, mode);

	if (f != NULL)
		setvbuf(f, NULL, _IONBF, 0);
	return f;
}


/*
 *  diskimage_exist():
 *
 *  Returns 1 if the specified disk id (for a specific type) exists, 0
 *  otherwise.
 */
int diskimage_exist(struct machine *machine, int id, int type)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id)
			return 1;
		d = d->next;
	}
	return 0;
}


/*
 *  diskimage_add_overlay():
 *
 *  Opens an overlay data file and its corresponding bitmap file, and adds
 *  the overlay to a disk image.
 */
bool diskimage_add_overlay(struct diskimage *d, char *overlay_basename, bool remove_after_open)
{
	struct diskimage_overlay overlay;
	size_t bitmap_name_len = strlen(overlay_basename) + 20;
	char *bitmap_name;
	const char *mode = d->writable? "r+b" : "rb";

#ifdef _WIN32
	/*  Open files can't be removed on Windows, so they are opened with
	    "D", which removes them when they are closed:  */
	if (remove_after_open)
		mode = d->writable? "r+bD" : "rbD";
#endif

	CHECK_ALLOCATION(bitmap_name = (char *) malloc(bitmap_name_len));
	snprintf(bitmap_name, bitmap_name_len, "%s.map", overlay_basename);

	CHECK_ALLOCATION(overlay.overlay_basename = strdup(overlay_basename));
	overlay.f_data = open_image(overlay_basename, mode);
	if (overlay.f_data == NULL) {
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_ERROR,
		    "%s: %s", overlay_basename, strerror(errno));

		if (remove_after_open) {
			unlink(overlay_basename);
			unlink(bitmap_name);
		}

		free(overlay.overlay_basename);
		free(bitmap_name);
		return false;
	}

	overlay.f_bitmap = open_image(bitmap_name, mode);
	if (overlay.f_bitmap == NULL) {
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_ERROR,
		    "%s: %s\nPlease create the map file first.",
		    bitmap_name, strerror(errno));
		fclose(overlay.f_data);

		if (remove_after_open) {
			unlink(overlay_basename);
			unlink(bitmap_name);
		}

		free(overlay.overlay_basename);
		free(bitmap_name);
		return false;
	}

	d->nr_of_overlays ++;

	CHECK_ALLOCATION(d->overlays = (struct diskimage_overlay *) realloc(d->overlays,
	    sizeof(struct diskimage_overlay) * d->nr_of_overlays));

	d->overlays[d->nr_of_overlays - 1] = overlay;

#ifndef _WIN32
	if (remove_after_open) {
		if (unlink(overlay_basename) != 0)
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_WARNING,
			    "can't remove %s: %s", overlay_basename, strerror(errno));

		if (unlink(bitmap_name) != 0)
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_WARNING,
			    "can't remove %s: %s", bitmap_name, strerror(errno));
	}
#endif

	free(bitmap_name);

	return true;
}


/*
 *  diskimage_recalc_size():
 *
 *  Recalculate a disk's size by stat()-ing it.
 *  d is assumed to be non-NULL.
 */
bool diskimage_recalc_size(struct diskimage *d)
{
	struct stat st;
	int res;
	int64_t size = 0;

	res = stat(d->fname, &st);
	if (res)
		return false;

	size = st.st_size;

	/*
	 *  TODO:  CD-ROM devices, such as /dev/cd0c, how can one
	 *  check how much data is on that cd-rom without reading it?
	 *  For now, assume some large number, hopefully it will be
	 *  enough to hold any cd-rom image.
	 */
	if (d->is_a_cdrom && size == 0)
		size = 762048000;

	d->total_size = size;

	if ((d->total_size == 720*1024 || d->total_size == 1474560
	    || d->total_size == 2949120 || d->total_size == 1228800)
	    && d->type == DISKIMAGE_UNKNOWN)
		d->type = DISKIMAGE_FLOPPY;

	switch (d->type) {
	case DISKIMAGE_FLOPPY:
		if (d->total_size < 737280) {
			debugmsg(SUBSYS_DISK, "", VERBOSITY_WARNING,
			    "TODO: small (non-80-cylinder) floppies?");
		}

		if (!d->chs_override) {
			d->cylinders = 80;
			d->heads = 2;
			d->sectors_per_track = d->total_size
				/ (d->cylinders * d->heads * 512);
		}
		break;

	default:/*  Non-floppies:  */
		if (!d->chs_override) {
			d->heads = 16;
			d->sectors_per_track = 63;

			int64_t bytespercyl = d->heads * d->sectors_per_track * 512;
			d->cylinders = size / bytespercyl;
			if (d->cylinders * bytespercyl < size)
				d->cylinders ++;
		}
	}

	// printf("c=%i h=%i s=%i\n", d->cylinders, d->heads, d->sectors_per_track);

	/*  Update size to full cylinders.  (Not CD-ROMs, whose size is the
	    image's:  a guest reading the whole medium would get the padding
	    too.)  */
	if (!d->is_a_cdrom && !d->is_a_tape)
		size = d->heads * d->sectors_per_track * d->cylinders * 512;

	d->nr_of_logical_blocks = size / d->logical_block_size;
	if (size & (d->logical_block_size - 1))
		d->nr_of_logical_blocks ++;

	return true;
}


/*
 *  diskimage_getsize():
 *
 *  Returns -1 if the specified disk id/type does not exists, otherwise
 *  the size of the disk image is returned.
 */
int64_t diskimage_getsize(struct machine *machine, int id, int type)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id)
			return d->nr_of_logical_blocks * d->logical_block_size;
		d = d->next;
	}
	return -1;
}


/*
 *  diskimage_get_baseoffset():
 *
 *  Returns -1 if the specified disk id/type does not exists, otherwise
 *  the base offset of the disk image is returned.
 */
int64_t diskimage_get_baseoffset(struct machine *machine, int id, int type)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id)
			return d->override_base_offset;

		d = d->next;
	}
	return -1;
}


/*
 *  diskimage_set_baseoffset():
 *
 *  Sets the base offset for a disk image. Useful e.g. when booting directly
 *  from NetBSD/dreamcast or Linux/dreamcast ISO images.
 */
void diskimage_set_baseoffset(struct machine *machine, int id, int type, int64_t offset)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id) {
			d->override_base_offset = offset;
			return;
		}
		
		d = d->next;
	}

	fatal_error(SUBSYS_DISK, "diskimage", "diskimage_set_baseoffset(): disk id %i (type %s) not found?",
	    id, diskimage_types[type]);
}


/*
 *  diskimage_getchs():
 *
 *  Returns the current CHS values of a disk image.
 */
void diskimage_getchs(struct machine *machine, int id, int type,
	int *c, int *h, int *s)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id) {
			*c = d->cylinders;
			*h = d->heads;
			*s = d->sectors_per_track;
			return;
		}
		d = d->next;
	}
	fatal_error(SUBSYS_DISK, "diskimage", "diskimage_getchs(): disk id %i (type %s) not found?",
	    id, diskimage_types[type]);
}


/*
 *  diskimage_access__cdrom():
 *
 *  This is a special-case function, called from diskimage__internal_access().
 *  On my FreeBSD 4.9 system, the cdrom device /dev/cd0c seems to not be able
 *  to handle something like "fseek(512); fread(512);" but it handles
 *  "fseek(2048); fread(512);" just fine.  So, if diskimage__internal_access()
 *  fails in reading a block of data, this function is called as an attempt to
 *  align reads at 2048-byte sectors instead.
 *
 *  (Ugly hack.  TODO: how to solve this cleanly?)
 *
 *  NOTE:  Returns the number of bytes read, 0 if nothing was successfully
 *  read, or -1 if there was an error. (These are not the same as
 *  diskimage_access()).
 */
#define	CDROM_SECTOR_SIZE	2048
static ssize_t diskimage_access__cdrom(struct diskimage *d, off_t offset,
	unsigned char *buf, size_t len)
{
	off_t aligned_offset;
	size_t bytes_read, total_copied = 0;
	unsigned char cdrom_buf[CDROM_SECTOR_SIZE];
	off_t buf_ofs, i = 0;

	/*  printf("diskimage_access__cdrom(): offset=0x%llx size=%lli\n",
	    (long long)offset, (long long)len);  */

	aligned_offset = (offset / CDROM_SECTOR_SIZE) * CDROM_SECTOR_SIZE;
	clearerr(d->f);
	if (my_fseek(d->f, aligned_offset, SEEK_SET) != 0)
		return -1;

	while (len != 0) {
		bytes_read = fread(cdrom_buf, 1, CDROM_SECTOR_SIZE, d->f);

		/*  Copy (part of) cdrom_buf into buf:  */
		buf_ofs = offset - aligned_offset;
		while (buf_ofs < (off_t) bytes_read && len != 0) {
			buf[i ++] = cdrom_buf[buf_ofs ++];
			total_copied ++;
			len --;
		}

		/*  The end of the image (which may have a shorter last
		    sector), or an error:  */
		if (bytes_read != CDROM_SECTOR_SIZE)
			break;

		aligned_offset += CDROM_SECTOR_SIZE;
		offset = aligned_offset;
	}

	return ferror(d->f)? -1 : (ssize_t) total_copied;
}


/*
 *  overlay_block_in_use():
 *
 *  Returns 1 if an overlay has a block, 0 if it doesn't, or -1 if there was an
 *  error.  With set, the block is marked as in use first.
 */
static int overlay_block_in_use(struct diskimage *d, int overlay_nr, off_t ofs,
	bool set)
{
	FILE *f = d->overlays[overlay_nr].f_bitmap;
	off_t bit_nr = ofs / OVERLAY_BLOCK_SIZE;
	off_t bitmap_file_offset = bit_nr / 8;
	unsigned char data, bit = 1 << (bit_nr & 7);

	clearerr(f);
	if (my_fseek(f, bitmap_file_offset, SEEK_SET) != 0)
		return -1;

	/*  (After the end of the bitmap, no blocks are in use.)  */
	if (fread(&data, 1, 1, f) != 1) {
		if (ferror(f))
			return -1;
		data = 0x00;
	}

	if (!set || data & bit)
		return data & bit? 1 : 0;

	data |= bit;
	if (my_fseek(f, bitmap_file_offset, SEEK_SET) != 0 ||
	    fwrite(&data, 1, 1, f) != 1)
		return -1;

	if (do_fsync)
		fsync(fileno(f));

	return 1;
}


static ssize_t fread_helper(off_t offset, unsigned char *buf,
	size_t len, struct diskimage *d);


/*
 *  fwrite_helper():
 *
 *  Internal helper function. Writes to a disk image file, or if the
 *  disk image has overlays, to the last overlay.
 *
 *  Returns the number of bytes written, or -1 if there was an error.
 */
static ssize_t fwrite_helper(off_t offset, unsigned char *buf,
	size_t len, struct diskimage *d)
{
	/*  Always write to the last overlay:  */
	int overlay_nr = d->nr_of_overlays - 1;
	size_t done = 0;
	off_t curofs;
	FILE *f;

	/*  Fast return-path for the case when no overlays are used:  */
	if (d->nr_of_overlays == 0) {
		clearerr(d->f);
		if (my_fseek(d->f, offset, SEEK_SET) != 0)
			return -1;

		size_t written = fwrite(buf, 1, len, d->f);

		if (do_fsync)
			fsync(fileno(d->f));

		return written;
	}

	/*  Split the write at the overlay's blocks:  */
	f = d->overlays[overlay_nr].f_data;
	while (done < len) {
		unsigned char block[OVERLAY_BLOCK_SIZE], *p = buf + done;
		size_t blockofs = (offset + done) & (OVERLAY_BLOCK_SIZE-1);
		size_t n = OVERLAY_BLOCK_SIZE - blockofs;

		if (n > len - done)
			n = len - done;
		curofs = offset + done - blockofs;

		/*  A part of a block: the overlay also needs the rest of it,
		    which may be in the image, or in another overlay.  */
		if (n != OVERLAY_BLOCK_SIZE) {
			if (fread_helper(curofs, block, sizeof(block), d) < 0)
				return -1;
			memcpy(block + blockofs, p, n);
			p = block;
		}

		clearerr(f);
		if (my_fseek(f, curofs, SEEK_SET) != 0 ||
		    fwrite(p, 1, OVERLAY_BLOCK_SIZE, f) != OVERLAY_BLOCK_SIZE)
			return -1;

		if (do_fsync)
			fsync(fileno(f));

		/*  Mark this block in the last overlay as in use:  */
		if (overlay_block_in_use(d, overlay_nr, curofs, true) < 0)
			return -1;

		done += n;
	}

	return len;
}


/*
 *  fread_helper():
 *
 *  Internal helper function. Reads from a disk image file, or if the
 *  disk image has overlays, from the last overlay that has the specific
 *  data (or the disk image file itself).
 *
 *  Returns the number of bytes read, which can be less than len at the end of
 *  the image, or -1 if there was an error.
 */
static ssize_t fread_helper(off_t offset, unsigned char *buf,
	size_t len, struct diskimage *d)
{
	size_t done = 0;

	/*  Fast return-path for the case when no overlays are used:  */
	if (d->nr_of_overlays == 0) {
		clearerr(d->f);
		if (my_fseek(d->f, offset, SEEK_SET) != 0)
			return -1;

		done = fread(buf, 1, len, d->f);
		return ferror(d->f)? -1 : (ssize_t) done;
	}

	/*  Split the read at the overlay's blocks:  */
	while (done < len) {
		off_t curofs = offset + done;
		size_t n = OVERLAY_BLOCK_SIZE -
		    (curofs & (OVERLAY_BLOCK_SIZE-1)), lenread;
		FILE *f = d->f;
		int overlay_nr;

		if (n > len - done)
			n = len - done;

		/*  Find the overlay, if any, that has this block:  */
		for (overlay_nr = d->nr_of_overlays-1;
		    overlay_nr >= 0; overlay_nr --) {
			int res = overlay_block_in_use(d, overlay_nr, curofs,
			    false);
			if (res < 0)
				return -1;
			if (res > 0) {
				f = d->overlays[overlay_nr].f_data;
				break;
			}
		}

		clearerr(f);
		if (my_fseek(f, curofs, SEEK_SET) != 0)
			return -1;
		lenread = fread(buf + done, 1, n, f);
		if (ferror(f))
			return -1;

		/*  After the end of the image, there can still be blocks in
		    an overlay:  */
		if (lenread < n)
			memset(buf + done + lenread, 0, n - lenread);

		done += n;
	}

	return done;
}


/*
 *  diskimage__internal_access():
 *
 *  Read from or write to a struct diskimage.
 *
 *  Returns 1 if the access completed successfully, 0 otherwise. The caller
 *  should then tell the guest, as a disk with a bad sector would. (Reading
 *  after the end of the image isn't an error: the size that the guest sees can
 *  be larger, as it is rounded up to whole cylinders. It reads zeros there.)
 */
int diskimage__internal_access(struct diskimage *d, int writeflag,
	off_t offset, unsigned char *buf, size_t len)
{
	ssize_t lendone;

	if (len == 0)
		return 1;
	if (buf == NULL) {
		fatal_error(SUBSYS_DISK, "diskimage",  "diskimage__internal_access(): buf = NULL");
		return 0;
	}
	if (d->f == NULL)
		return 0;

	if (writeflag) {
		if (!d->writable)
			return 0;

		lendone = fwrite_helper(offset, buf, len, d);
	} else {
		/*
		 *  Special case for CD-ROMs. Actually, this is not needed
		 *  for .iso images, only for physical CDROMS on some OSes,
		 *  such as FreeBSD.
		 */
		if (d->is_a_cdrom)
			lendone = diskimage_access__cdrom(d, offset, buf, len);
		else
			lendone = fread_helper(offset, buf, len, d);

		/*  Zeros for what couldn't be read:  */
		if (lendone < (ssize_t)len)
			memset(buf + (lendone < 0? 0 : lendone), 0,
			    len - (lendone < 0? 0 : lendone));
	}

	if (lendone < 0 || (writeflag && lendone != (ssize_t)len)) {
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_ERROR,
		    "%s disk id %i failed, offset %lli, len %lli: %s",
		    writeflag? "writing to" : "reading from", d->id,
		    (long long)offset, (long long)len, strerror(errno));
		return 0;
	}

	return 1;
}


/*
 *  diskimage_access():
 *
 *  Read from or write to a disk image on a machine.
 *
 *  Returns 1 if the access completed successfully, 0 otherwise.
 */
int diskimage_access(struct machine *machine, int id, int type, int writeflag,
	off_t offset, unsigned char *buf, size_t len)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id)
			break;
		d = d->next;
	}

	if (d == NULL) {
		/*  (A guest can do this, with e.g. the "disk" device.)  */
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_WARNING,
		    "access to a non-existent %s disk image (id %i)",
		    diskimage_types[type], id);
		return 0;
	}

	offset -= d->override_base_offset;
	if (offset < 0 && offset + d->override_base_offset >= 0) {
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG,
		    "reading before start of disk image\n");
		/*  Returning zeros.  */
		memset(buf, 0, len);
		return 1;
	}

	return diskimage__internal_access(d, writeflag, offset, buf, len);
}


/*
 *  diskimage_default_type():
 *
 *  The bus of a machine's drives, unless given: SCSI for machines that have
 *  only that, IDE for the others.
 */
int diskimage_default_type(int machine_type)
{
	if (machine_type == MACHINE_PMAX ||
	    machine_type == MACHINE_ARC ||
	    machine_type == MACHINE_SGI ||
	    machine_type == MACHINE_LUNA88K ||
	    machine_type == MACHINE_MVME88K ||
	    machine_type == MACHINE_TP881V ||
	    machine_type == MACHINE_NCD88K ||
	    machine_type == MACHINE_AVIION ||
	    machine_type == MACHINE_XD88 ||
	    machine_type == MACHINE_TC2000 ||
	    machine_type == MACHINE_DEC3000 ||
	    machine_type == MACHINE_JENSEN ||
	    machine_type == MACHINE_AVANTI)
		return DISKIMAGE_SCSI;

	return DISKIMAGE_IDE;
}


int get_default_disk_type_for_machine(struct machine *machine)
{
	return diskimage_default_type(machine->machine_type);
}


/*
 *  assign_id():
 *
 *  Gives a new disk image an ID: prefix_id, or (if that is -1) the first
 *  free one.  Returns the ID.
 */
static int assign_id(struct machine *machine, struct diskimage *d,
	int prefix_id)
{
	struct diskimage *d2;
	int id = 0;

	if (prefix_id == -1) {
		int start = 0;
		int delta = 1;
		
		if (machine->machine_type == MACHINE_LUNA88K) {
			start = 6;
			delta = -1;
		}
		
		int free = start;
		
		bool collision = true;

		while (collision) {
			collision = false;
			d2 = machine->first_diskimage;
			while (d2 != NULL) {
				/*  (don't compare against ourselves :)  */
				if (d2 == d) {
					d2 = d2->next;
					continue;
				}
				if (d2->id == free && d2->type == d->type) {
					collision = true;
					break;
				}
				d2 = d2->next;
			}
			if (!collision)
				id = free;
			else
				free += delta;
		}
		
		if (id < 0) {
			fatal_error(SUBSYS_DISK, "diskimage",  "Too many IDs used?\n");
		}
	} else {
		id = prefix_id;
		d2 = machine->first_diskimage;
		while (d2 != NULL) {
			/*  (don't compare against ourselves :)  */
			if (d2 == d) {
				d2 = d2->next;
				continue;
			}
			if (d2->id == id && d2->type == d->type) {
				fatal_error(SUBSYS_DISK, "diskimage",  "disk image id %i "
				    "already in use", id);
			}
			d2 = d2->next;
		}
	}

	d->id = id;
	return id;
}


/*
 *  add_temp_overlay():
 *
 *  Adds a temporary overlay (for the R: prefix), which is removed when
 *  gxemul exits.
 */
static bool add_temp_overlay(struct diskimage *d)
{
	char tmpname[1000];
	const char* tmpdir = temp_dir();
	
	int old_umask = umask(077);

	// TODO: Not secure. Both the .img and the .img.map file
	// need to be created by the process itself to avoid a race.
	// NOTE/TODO: Ideally fopen mode "x" (from C11) for exclusive open.
	snprintf(tmpname, sizeof(tmpname), "%s/gxemul.%i.temp-diskimage-overlay.%i.img.map",
	    tmpdir, d->id, getpid());

	FILE* f_img_map = fopen(tmpname, "wb");
	if (f_img_map != NULL)
		fclose(f_img_map);

	snprintf(tmpname, sizeof(tmpname), "%s/gxemul.%i.temp-diskimage-overlay.%i.img",
	    tmpdir, d->id, getpid());

	/*  (If this fails, diskimage_add_overlay() says so.)  */
	FILE* f_img = fopen(tmpname, "wb");
	if (f_img != NULL)
		fclose(f_img);

	umask(old_umask);

	if (!diskimage_add_overlay(d, tmpname, true)) {
		debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
		    "could not add overlay name '%s'",
		    d->fname);
		return false;
	}

	return true;
}


/*
 *  diskimage_add():
 *
 *  Add a disk image.  fname is the filename of the disk image.
 *  The filename may be prefixed with one or more modifiers, followed
 *  by a colon.
 *
 *	b	specifies that this is a bootable device
 *	c	CD-ROM (instead of a normal DISK)
 *	d	DISK (this is the default)
 *	f	FLOPPY (instead of SCSI)
 *	gH;S;	set geometry (H=heads, S=sectors per track, cylinders are
 *		automatically calculated). (This is ignored for floppies.)
 *	i	IDE (instead of SCSI)
 *	oOFS;	set base offset in bytes, when booting from an ISO9660 fs
 *	r       read-only (don't allow changes to the file)
 *	s	SCSI (this is the default)
 *	t	tape
 *	R	read-only, with a temporary overlay for writes
 *	V	add an overlay to a disk image
 *	0-7	force a specific SCSI ID number
 *
 *  A CD-ROM or tape drive with an empty filename (e.g. "4c:") starts
 *  without a medium.
 *
 *  machine is assumed to be non-NULL.
 *
 *  Returns an integer >= 0 identifying the disk image. On error, a value less
 *  than zero is returned.
 */
int diskimage_add(struct machine *machine, char *fname)
{
	struct diskimage *d, *d2;
	int override_heads=0, override_spt=0;
	int64_t override_base_offset=0;
	char *cp;
	int prefix_b=0, prefix_c=0, prefix_d=0, prefix_f=0, prefix_g=0;
	int prefix_i=0, prefix_r=0, prefix_s=0, prefix_t=0, prefix_id=-1;
	int prefix_o=0, prefix_V=0;
	bool prefix_R = false;

	if (fname == NULL) {
		debugmsg(SUBSYS_DISK, "diskimage_add()", VERBOSITY_ERROR,
		    "NULL ptr");
		return -1;
	}

	/*  Get prefix from fname:  */
	cp = strchr(fname, ':');
	if (cp != NULL) {
		while (fname <= cp) {
			char c = *fname++;
			switch (c) {
			case '0':
			case '1':
			case '2':
			case '3':
			case '4':
			case '5':
			case '6':
			case '7':
				prefix_id = c - '0';
				break;
			case 'b':
				prefix_b = 1;
				break;
			case 'c':
				prefix_c = 1;
				break;
			case 'd':
				prefix_d = 1;
				break;
			case 'f':
				prefix_f = 1;
				break;
			case 'g':
				prefix_g = 1;
				override_heads = atoi(fname);
				while (*fname != '\0' && *fname != ';')
					fname ++;
				if (*fname == ';')
					fname ++;
				override_spt = atoi(fname);
				while (*fname != '\0' && *fname != ';' &&
				    *fname != ':')
					fname ++;
				if (*fname == ';')
					fname ++;
				if (override_heads < 1 ||
				    override_spt < 1) {
					fatal_error(SUBSYS_DISK, "diskimage", "Bad geometry: heads=%i "
					    "spt=%i", override_heads,
					    override_spt);
					return -1;
				}
				break;
			case 'i':
				prefix_i = 1;
				break;
			case 'o':
				prefix_o = 1;
				override_base_offset = atoi(fname);
				while (*fname != '\0' && *fname != ':'
				    && *fname != ';')
					fname ++;
				if (*fname == ':' || *fname == ';')
					fname ++;
				if (override_base_offset < 0) {
					fatal_error(SUBSYS_DISK, "diskimage", "Bad base offset: %" PRIi64
					    "", override_base_offset);
					return -1;
				}
				break;
			case 'R':
				prefix_R = true;
				break;
			case 'r':
				prefix_r = 1;
				break;
			case 's':
				prefix_s = 1;
				break;
			case 't':
				prefix_t = 1;
				break;
			case 'V':
				prefix_V = 1;
				break;
			case ':':
				break;
			default:
				fatal_error(SUBSYS_DISK, "diskimage",  "diskimage_add(): invalid "
				    "prefix char '%c'", c);
				return -1;
			}
		}
	}

	/*  Allocate a new diskimage struct:  */
	CHECK_ALLOCATION(d = (struct diskimage *) malloc(sizeof(struct diskimage)));
	memset(d, 0, sizeof(struct diskimage));

	if (prefix_i + prefix_f + prefix_s > 1) {
		fatal_error(SUBSYS_DISK, "diskimage",  "Invalid disk image prefix(es). You can "
		    "only use one of i, f, and s for each disk image.");
	}

	if (prefix_i)
		d->type = DISKIMAGE_IDE;
	if (prefix_f)
		d->type = DISKIMAGE_FLOPPY;
	if (prefix_s)
		d->type = DISKIMAGE_SCSI;

	if (prefix_V && prefix_R) {
		debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
		    "'V' and 'R' prefixes can not be combined!");
		return -1;
	}

	/*  Special case: Add an overlay for an already added disk image:  */
	if (prefix_V) {
		struct diskimage *dx = machine->first_diskimage;

		if (prefix_id < 0) {
			debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
			    "The 'V' disk image prefix requires"
			    " a disk ID to also be supplied.");
			return -1;
		}

		if (d->type == DISKIMAGE_UNKNOWN)
			d->type = get_default_disk_type_for_machine(machine);

		while (dx != NULL) {
			if (d->type == dx->type && prefix_id == dx->id)
				break;
			dx = dx->next;
		}

		/*  Free the preliminary d struct:  */
		free(d);

		if (dx == NULL) {
			fatal_error(SUBSYS_DISK, "diskimage",  "Bad ID supplied for overlay?\n");
			return -1;
		}

		if (!diskimage_add_overlay(dx, fname, false)) {
			debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
			    "could not add overlay name '%s'",
			    fname);
			return -1;
		}

		/*  Return the ID of the disk image, even though no disk
		    image was added.  */
		return dx->id;
	}

	/*  Add the new disk image in the disk image chain:  */
	d2 = machine->first_diskimage;
	if (d2 == NULL) {
		machine->first_diskimage = d;
	} else {
		while (d2->next != NULL)
			d2 = d2->next;
		d2->next = d;
	}

	if (prefix_o)
		d->override_base_offset = override_base_offset;

	CHECK_ALLOCATION(d->fname = strdup(fname));

	d->logical_block_size = 512;

	/*
	 *  Is this a tape, CD-ROM or a normal disk?
	 *
	 *  An intelligent guess, if no prefixes are used, would be that
	 *  filenames ending with .iso or .cdr are CD-ROM images.
	 */
	if (prefix_t) {
		d->is_a_tape = 1;

		/*  Filenames ending with .tap are SIMH-format tape images.  */
		if (strlen(d->fname) > 4 && strcasecmp(d->fname +
		    strlen(d->fname) - 4, ".tap") == 0)
			d->tape_simh = 1;
	} else {
		if (prefix_c ||
		    ((strlen(d->fname) > 4 &&
		    (strcasecmp(d->fname + strlen(d->fname) - 4, ".cdr") == 0 ||
		    strcasecmp(d->fname + strlen(d->fname) - 4, ".iso") == 0))
		    && !prefix_d)
		   ) {
			d->is_a_cdrom = 1;

			/*
			 *  This is tricky. Should I use 512 or 2048 here?
			 *  NetBSD/pmax 1.6.2 and Ultrix likes 512 bytes
			 *  per sector, but NetBSD 2.0_BETA suddenly ignores
			 *  this value and uses 2048 instead.
			 *
			 *  OpenBSD/arc doesn't like 2048, it requires 512
			 *  to work correctly.
			 *
			 *  TODO
			 */

#if 0
			if (machine->machine_type == MACHINE_PMAX)
				d->logical_block_size = 512;
			else
				d->logical_block_size = 2048;
#endif
			d->logical_block_size = 512;
		}
	}

	if (prefix_g) {
		d->chs_override = 1;
		d->heads = override_heads;
		d->sectors_per_track = override_spt;
	}

	d->read_only = prefix_r;
	d->temp_overlay = prefix_R;

	/*  A CD-ROM, tape, or floppy drive without a file name starts empty:  */
	if (fname[0] == '\0' && (d->is_a_cdrom || d->is_a_tape ||
	    d->type == DISKIMAGE_FLOPPY))
		d->no_medium = true;
	else if (fname[0] == '\0') {
		debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
		    "only CD-ROM, tape, and floppy drives (c:, t:, f:) can be empty");
		return -1;
	}

	if (!d->no_medium && !diskimage_recalc_size(d))
		debugmsg(SUBSYS_DISK, "", VERBOSITY_WARNING,
		    "diskimage_recalc_size() failed!");

	if (d->type == DISKIMAGE_UNKNOWN)
		d->type = get_default_disk_type_for_machine(machine);

	d->rpms = 3600;

	if (prefix_b)
		d->is_boot_device = 1;

	if (d->no_medium)
		return assign_id(machine, d, prefix_id);

	bool readable = access(fname, R_OK) == 0? 1 : 0;
	d->writable = access(fname, W_OK) == 0? 1 : 0;

	if (!readable) {
		debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
		    "could not access '%s': %s", fname, strerror(errno));
		return -1;
	}

	if (d->is_a_cdrom || prefix_r) {
		d->writable = 0;
	} else if (!d->writable) {
		if (prefix_R) {
			d->writable = 1;
		} else {
			debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
			    "'%s' is read-only in the host file system.\n"
			    "Use the r: prefix to indicate that the file should be treated\n"
			    "as read-only, the R: prefix to use a temporary overlay (allowing\n"
			    "guest operating systems to write to that temporary overlay), or\n"
			    "make the file writable.",
			    d->fname);
			return -1;
		}
	}

	d->f = open_image(fname, d->writable && !prefix_R ? "r+b" : "rb");
	if (d->f == NULL) {
		debugmsg(SUBSYS_DISK, "", VERBOSITY_ERROR,
		    "could not open '%s' for reading%s: %s",
		    fname,
		    d->writable? " and writing" : "",
		    strerror(errno));
		return -1;
	}

	if (assign_id(machine, d, prefix_id) < 0)
		return -1;

	if (prefix_R && !add_temp_overlay(d))
		return -1;

	return d->id;
}


/*
 *  diskimage_bootdev():
 *
 *  Returns the disk id of the device which we're booting from.  If typep is
 *  non-NULL, the type is returned as well.
 *
 *  If no disk was used as boot device, then -1 is returned. (In practice,
 *  this is used to fake network (tftp) boot.)
 */
int diskimage_bootdev(struct machine *machine, int *typep)
{
	struct diskimage *d;

	d = machine->first_diskimage;
	while (d != NULL) {
		if (d->is_boot_device) {
			if (typep != NULL)
				*typep = d->type;
			return d->id;
		}
		d = d->next;
	}

	d = machine->first_diskimage;
	if (d != NULL) {
		if (typep != NULL)
			*typep = d->type;
		return d->id;
	}

	return -1;
}


/*
 *  diskimage_getname():
 *
 *  Returns 1 if a valid disk image name was returned, 0 otherwise.
 */
int diskimage_getname(struct machine *machine, int id, int type,
	char *buf, size_t bufsize)
{
	struct diskimage *d = machine->first_diskimage;

	if (buf == NULL)
		return 0;

	while (d != NULL) {
		if (d->type == type && d->id == id) {
			char *p = strrchr(d->fname, '/');
			if (p == NULL)
				p = d->fname;
			else
				p ++;
			snprintf(buf, bufsize, "%s", p);
			return 1;
		}
		d = d->next;
	}
	return 0;
}


/*
 *  diskimage_is_a_cdrom():
 *
 *  Returns 1 if a disk image is a CDROM, 0 otherwise.
 */
int diskimage_is_a_cdrom(struct machine *machine, int id, int type)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id)
			return d->is_a_cdrom;
		d = d->next;
	}
	return 0;
}


/*
 *  diskimage_is_a_tape():
 *
 *  Returns 1 if a disk image is a tape, 0 otherwise.
 *
 *  (Used in src/machine.c, to select 'rz' vs 'tz' for DECstation
 *  boot strings.)
 */
int diskimage_is_a_tape(struct machine *machine, int id, int type)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		if (d->type == type && d->id == id)
			return d->is_a_tape;
		d = d->next;
	}
	return 0;
}


/*
 *  diskimage_dump_info():
 *
 *  Debug dump of all diskimages that are loaded for a specific machine.
 */
void diskimage_dump_info(struct machine *machine)
{
	struct diskimage *d = machine->first_diskimage;

	while (d != NULL) {
		debugmsg(SUBSYS_MACHINE, "diskimage", VERBOSITY_INFO, "%s", d->fname);

		debug_indentation(1);

		switch (d->type) {
		case DISKIMAGE_SCSI:
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "SCSI");
			break;
		case DISKIMAGE_IDE:
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "IDE");
			break;
		case DISKIMAGE_FLOPPY:
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "FLOPPY");
			break;
		default:
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "UNKNOWN type %i", d->type);
		}

		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, " %s", d->is_a_tape? "TAPE" :
			(d->is_a_cdrom? "CD-ROM" : "DISK"));
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, " id %i, ", d->id);
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "%s, ", d->writable? "read/write" : "read-only");

		int64_t s = d->nr_of_logical_blocks * d->logical_block_size;

		if (d->type == DISKIMAGE_FLOPPY)
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "%lli KB", (long long) (s / 1024));
		else
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "%lli MB", (long long) (s / 1048576));

		if (d->type == DISKIMAGE_FLOPPY || d->chs_override)
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, " (CHS=%" PRIi64 ",%i,%" PRIi64 ")", d->cylinders, d->heads,
			    d->sectors_per_track);
		else
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, " (%lli %i-byte blocks)", (long long)d->nr_of_logical_blocks, d->logical_block_size);

		if (d->is_boot_device)
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, " (BOOT)");
		debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "\n");

		debug_indentation(1);

		for (int i=0; i<d->nr_of_overlays; i++) {
			debugmsg(SUBSYS_DISK, "diskimage", VERBOSITY_DEBUG, "overlay %i: %s\n",
			    i, d->overlays[i].overlay_basename);
		}

		debug_indentation(-2);

		d = d->next;
	}
}



/**************************************************************************/

/*
 *  Removable media:
 *
 *  CD-ROMs and tapes can be ejected, and other media loaded, while the
 *  machine runs (from the display's Media menu, or the debugger's media
 *  command).  A new medium is opened the same way as the first one was,
 *  read-only with the r: prefix and with a new temporary overlay with
 *  the R: prefix.  Other overlays belong to the medium, and are closed
 *  when it is ejected.  The SCSI emulation reports a missing medium
 *  (NOT READY) and a new one (UNIT ATTENTION), as a real drive does.
 */

unsigned long diskimage_media_generation = 0;


/*
 *  diskimage_is_removable():
 *
 *  Returns true for CD-ROM, tape, and floppy drives.
 */
bool diskimage_is_removable(const struct diskimage *d)
{
	return d->is_a_cdrom || d->is_a_tape || d->type == DISKIMAGE_FLOPPY;
}


/*
 *  diskimage_device_name():
 *
 *  Describes a drive for people, e.g. "SCSI 4 CD-ROM" or "Floppy 0".
 */
void diskimage_device_name(const struct diskimage *d, char *buf, size_t len)
{
	if (d->type == DISKIMAGE_FLOPPY)
		snprintf(buf, len, "Floppy %i", d->id);
	else
		snprintf(buf, len, "%s %i %s", diskimage_types[d->type], d->id,
		    d->is_a_tape? "tape" : (d->is_a_cdrom? "CD-ROM" : "disk"));
}


/*  Closes a drive's medium and its overlays, leaving the drive empty.  */
static void close_medium(struct diskimage *d)
{
	if (d->f != NULL)
		fclose(d->f);
	d->f = NULL;

	for (int i = 0; i < d->nr_of_overlays; i++) {
		fclose(d->overlays[i].f_data);
		fclose(d->overlays[i].f_bitmap);
		free(d->overlays[i].overlay_basename);
	}
	free(d->overlays);
	d->overlays = NULL;
	d->nr_of_overlays = 0;

	d->total_size = 0;
	d->nr_of_logical_blocks = 0;
	d->writable = 0;

	d->tape_offset = 0;
	d->tape_filenr = 0;
	d->tape_blocknr = 0;
	d->tape_partial_len = 0;
	d->filemark = 0;
	d->tape_sense_key = 0;
	d->tape_sense_flags = 0;
	d->tape_sense_info_valid = 0;
	d->tape_sense_info = 0;

	d->no_medium = true;
	d->medium_changed = false;
	d->prevent_removal = false;
	d->sense_key = 0;
	d->sense_asc = 0;
}


/*
 *  diskimage_eject_medium():
 *
 *  Ejects a removable medium, if the drive has one.
 */
void diskimage_eject_medium(struct diskimage *d)
{
	if (d->no_medium)
		return;

	close_medium(d);
	diskimage_media_generation ++;
}


/*
 *  diskimage_load_medium():
 *
 *  Loads a file as the new medium of a CD-ROM or tape drive, ejecting any
 *  old one.  Returns false (with a message in errbuf) if that isn't
 *  possible, leaving the old medium in place.
 */
bool diskimage_load_medium(struct diskimage *d, const char *fname,
	char *errbuf, size_t errlen)
{
	struct stat st;
	FILE *f;

	if (!diskimage_is_removable(d)) {
		snprintf(errbuf, errlen, "the medium is not removable");
		return false;
	}
	if (stat(fname, &st) != 0) {
		snprintf(errbuf, errlen, "%s", strerror(errno));
		return false;
	}
	if (S_ISDIR(st.st_mode)) {
		snprintf(errbuf, errlen, "it is a folder");
		return false;
	}

	/*  A file that can't be written is a write-protected medium:  */
	bool writable = !d->is_a_cdrom && !d->read_only &&
	    access(fname, W_OK) == 0;

	f = open_image(fname, writable && !d->temp_overlay ? "r+b" : "rb");
	if (f == NULL) {
		snprintf(errbuf, errlen, "%s", strerror(errno));
		return false;
	}

	close_medium(d);

	free(d->fname);
	CHECK_ALLOCATION(d->fname = strdup(fname));
	d->f = f;
	d->no_medium = false;
	d->writable = writable || (d->temp_overlay && !d->is_a_cdrom);

	if (d->is_a_tape)
		d->tape_simh = strlen(fname) > 4 &&
		    strcasecmp(fname + strlen(fname) - 4, ".tap") == 0;

	diskimage_recalc_size(d);

	if (d->temp_overlay && d->writable && !add_temp_overlay(d))
		d->writable = 0;

	d->medium_changed = true;
	diskimage_media_generation ++;
	return true;
}
