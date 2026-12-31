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
#include "diskimage.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


MACHINE_SETUP(xd88)
{
	(void) cpu;

	if (machine->ncpus != 1)
		fatal_error(SUBSYS_MACHINE, "machine",
		    "XD88 currently supports 1 CPU (got %i)", machine->ncpus);

	switch (machine->machine_subtype) {
	case MACHINE_XD88_01:
		machine->machine_name = strdup("Tektronix XD88/01");
		machine->prom_emulation = false;
		machine->md.xd88 = dev_xd88_init(machine);
		break;
	case MACHINE_XD88_10:
		machine->machine_name = strdup("Tektronix XD88/10");
		machine->md.xd88_10 = dev_xd88_10_init(machine);
		break;
	default:
		fatal_error(SUBSYS_MACHINE, "machine",
		    "Unimplemented XD88 machine subtype %i",
		    machine->machine_subtype);
	}

	machine->cpus[0]->running = true;
}


/*
 *  xd88_10_load_coff():
 *
 *  Loads an M88K BCS COFF (magic 0x016d) kernel image (such as UTekV 3.2d
 *  /unix for XD88/10 Redwing) into physical DRAM, zeroes .bss, populates
 *  DIAGS_CONFIG at 0x1000, and sets *entrypointp.
 */
static int xd88_10_load_coff(struct machine *machine,
	const unsigned char *buf, size_t size, uint64_t *entrypointp)
{
	uint16_t magic, nscns, opthdr;
	uint32_t entry;
	size_t off;
	struct cpu *cpu = machine->cpus[0];

	if (size < 48)
		return 0;
	magic = (uint16_t) (((uint16_t) buf[0] << 8) | buf[1]);
	if (magic != 0x016dU)
		return 0;
	nscns = (uint16_t) (((uint16_t) buf[2] << 8) | buf[3]);
	opthdr = (uint16_t) (((uint16_t) buf[16] << 8) | buf[17]);
	if (opthdr < 28 || (size_t) (20 + opthdr) + (size_t) nscns * 44 > size)
		return 0;

	entry = ((uint32_t) buf[36] << 24) | ((uint32_t) buf[37] << 16) |
	    ((uint32_t) buf[38] << 8) | buf[39];

	off = 20 + opthdr;
	for (uint16_t i = 0; i < nscns; i++, off += 44) {
		uint32_t vaddr = ((uint32_t) buf[off + 12] << 24) |
		    ((uint32_t) buf[off + 13] << 16) |
		    ((uint32_t) buf[off + 14] << 8) | buf[off + 15];
		uint32_t ssz = ((uint32_t) buf[off + 16] << 24) |
		    ((uint32_t) buf[off + 17] << 16) |
		    ((uint32_t) buf[off + 18] << 8) | buf[off + 19];
		uint32_t scnptr = ((uint32_t) buf[off + 20] << 24) |
		    ((uint32_t) buf[off + 21] << 16) |
		    ((uint32_t) buf[off + 22] << 8) | buf[off + 23];

		if (ssz == 0)
			continue;
		if (scnptr != 0) {
			uint32_t rem = ssz, cur = vaddr;
			const unsigned char *src = buf + scnptr;
			if ((size_t) scnptr + ssz > size)
				return 0;
			while (rem > 0) {
				uint32_t page_rem = 4096 - (cur & 4095);
				uint32_t step = rem < page_rem ? rem : page_rem;
				cpu->memory_rw(cpu, cpu->mem, cur,
				    (unsigned char *) src, step,
				    MEM_WRITE, CACHE_NONE | PHYSICAL);
				cur += step;
				src += step;
				rem -= step;
			}
		} else {
			unsigned char zeros[4096];
			uint32_t rem = ssz, cur = vaddr;
			memset(zeros, 0, sizeof(zeros));
			while (rem > 0) {
				uint32_t page_rem = 4096 - (cur & 4095);
				uint32_t step = rem < page_rem ? rem : page_rem;
				cpu->memory_rw(cpu, cpu->mem, cur, zeros, step,
				    MEM_WRITE, CACHE_NONE | PHYSICAL);
				cur += step;
				rem -= step;
			}
		}
	}

	dev_xd88_10_populate_diags_config(machine->md.xd88_10);
	*entrypointp = entry;
	return 1;
}


static uint32_t xd88_be32(const unsigned char *p)
{
	return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
	    ((uint32_t) p[2] << 8) | p[3];
}

static uint16_t xd88_be16(const unsigned char *p)
{
	return (uint16_t) (((uint16_t) p[0] << 8) | p[1]);
}

/*
 *  xd88_10_ffs_read_file():
 *
 *  Reads a file by inode number from a big-endian 4.2BSD FFS root partition
 *  (as used by Tektronix UTekV 3.2d on XD88/10).  Supports direct and
 *  single-indirect blocks (sufficient for /unix and root directories).
 */
static unsigned char *xd88_10_ffs_read_file(struct machine *m, int disk_id,
	int disk_type, uint64_t part_off, uint32_t fs_bsize, uint32_t fs_fsize,
	uint32_t fs_iblkno, uint32_t fs_ipg, uint32_t fs_fpg,
	uint32_t ino, size_t *sizep)
{
	unsigned char dinode[128];
	unsigned char *out = NULL, *ind_buf = NULL;
	uint64_t ino_off;
	uint32_t fsize, di_db[12], di_ib0;
	size_t got = 0;

	if (fs_ipg == 0 || fs_bsize == 0 || fs_fsize == 0 ||
	    fs_bsize > 65536U || (fs_bsize & 3U) != 0)
		return NULL;

	ino_off = part_off +
	    (uint64_t) ((ino / fs_ipg) * fs_fpg + fs_iblkno) * fs_fsize +
	    (uint64_t) (ino % fs_ipg) * 128ULL;
	if (!diskimage_access(m, disk_id, disk_type, 0, ino_off, dinode, 128))
		return NULL;

	fsize = xd88_be32(dinode + 8);
	if (fsize == 0 || fsize > 16U * 1024U * 1024U)
		return NULL;

	for (int i = 0; i < 12; i++)
		di_db[i] = xd88_be32(dinode + 40 + i * 4);
	di_ib0 = xd88_be32(dinode + 88);

	CHECK_ALLOCATION(out = (unsigned char *) malloc(fsize));

	for (int i = 0; i < 12 && got < fsize; i++) {
		size_t step = (fsize - got < fs_bsize) ?
		    (fsize - got) : (size_t) fs_bsize;
		if (di_db[i] == 0) {
			memset(out + got, 0, step);
		} else if (!diskimage_access(m, disk_id, disk_type, 0,
		    part_off + (uint64_t) di_db[i] * fs_fsize,
		    out + got, step)) {
			free(out);
			return NULL;
		}
		got += step;
	}

	if (got < fsize && di_ib0 != 0) {
		uint32_t nptrs = fs_bsize / 4U;
		CHECK_ALLOCATION(ind_buf = (unsigned char *) malloc(fs_bsize));
		if (!diskimage_access(m, disk_id, disk_type, 0,
		    part_off + (uint64_t) di_ib0 * fs_fsize,
		    ind_buf, fs_bsize)) {
			free(ind_buf);
			free(out);
			return NULL;
		}
		for (uint32_t i = 0; i < nptrs && got < fsize; i++) {
			uint32_t blk = xd88_be32(ind_buf + i * 4U);
			size_t step = (fsize - got < fs_bsize) ?
			    (fsize - got) : (size_t) fs_bsize;
			if (blk == 0) {
				memset(out + got, 0, step);
			} else if (!diskimage_access(m, disk_id, disk_type, 0,
			    part_off + (uint64_t) blk * fs_fsize,
			    out + got, step)) {
				free(ind_buf);
				free(out);
				return NULL;
			}
			got += step;
		}
		free(ind_buf);
	}

	if (got < fsize) {
		free(out);
		return NULL;
	}
	*sizep = fsize;
	return out;
}

/*
 *  xd88_10_boot_from_disk():
 *
 *  Parses a Tektronix VTOC disk (pdinfo at sector 0, vtoc at sector 1),
 *  locates the FFS root partition (tag 2 = V_ROOT, or partition 0), extracts
 *  /unix (M88K BCS COFF), loads it into DRAM, and populates DIAGS_CONFIG.
 */
int xd88_10_boot_from_disk(struct machine *machine, int disk_id,
	int disk_type, uint64_t *entrypointp)
{
	unsigned char pdinfo[512], vtoc[512], sb[1536];
	unsigned char *rootdir = NULL, *kbuf = NULL;
	size_t dir_len = 0, klen = 0;
	uint32_t logicalst = 0, root_start = 0, unix_ino = 0;
	uint32_t fs_iblkno, fs_bsize, fs_fsize, fs_ipg, fs_fpg, fs_magic;
	uint64_t part_off;
	int ok = 0;

	if (machine->md.xd88_10 == NULL)
		return 0;
	if (!diskimage_access(machine, disk_id, disk_type, 0, 0, pdinfo, 512) ||
	    !diskimage_access(machine, disk_id, disk_type, 0, 512, vtoc, 512))
		return 0;

	if (xd88_be32(pdinfo + 4) != 0xca5e600dU ||
	    xd88_be32(vtoc + 12) != 0x600ddeeeU)
		return 0;
	logicalst = xd88_be32(pdinfo + 0x28);

	/*  Find V_ROOT (tag 2) partition in vtoc (16 entries at +0x80, 12B each):  */
	for (int p = 0; p < 16; p++) {
		const unsigned char *e = vtoc + 0x80 + p * 12;
		uint16_t tag = xd88_be16(e + 0);
		uint32_t pstart = xd88_be32(e + 4);
		uint32_t psize = xd88_be32(e + 8);
		if (tag == 2U && psize > 0) {
			root_start = pstart;
			break;
		}
	}
	if (root_start == 0)
		root_start = xd88_be32(vtoc + 0x84);

	part_off = (uint64_t) (logicalst + root_start) * 512ULL;
	if (!diskimage_access(machine, disk_id, disk_type, 0,
	    part_off + 8192ULL, sb, sizeof(sb)))
		return 0;

	fs_magic = xd88_be32(sb + 1372);
	if (fs_magic != 0x00011954U)
		return 0;
	fs_iblkno = xd88_be32(sb + 16);
	fs_bsize = xd88_be32(sb + 48);
	fs_fsize = xd88_be32(sb + 52);
	fs_ipg = xd88_be32(sb + 184);
	fs_fpg = xd88_be32(sb + 188);

	rootdir = xd88_10_ffs_read_file(machine, disk_id, disk_type, part_off,
	    fs_bsize, fs_fsize, fs_iblkno, fs_ipg, fs_fpg, 2U, &dir_len);
	if (rootdir == NULL)
		return 0;

	for (size_t pos = 0; pos + 8 <= dir_len; ) {
		uint32_t d_ino = xd88_be32(rootdir + pos);
		uint16_t d_reclen = xd88_be16(rootdir + pos + 4);
		uint16_t d_namlen = xd88_be16(rootdir + pos + 6);
		if (d_reclen == 0 || pos + d_reclen > dir_len)
			break;
		if (d_ino != 0 && d_namlen == 4 &&
		    pos + 8 + 4 <= dir_len &&
		    memcmp(rootdir + pos + 8, "unix", 4) == 0) {
			unix_ino = d_ino;
			break;
		}
		pos += d_reclen;
	}
	free(rootdir);
	if (unix_ino == 0)
		return 0;

	kbuf = xd88_10_ffs_read_file(machine, disk_id, disk_type, part_off,
	    fs_bsize, fs_fsize, fs_iblkno, fs_ipg, fs_fpg, unix_ino, &klen);
	if (kbuf == NULL)
		return 0;

	ok = xd88_10_load_coff(machine, kbuf, klen, entrypointp);
	free(kbuf);
	if (ok) {
		debugmsg(SUBSYS_DISK, "bootblock", VERBOSITY_INFO,
		    "XD88/10: loaded /unix (%zu bytes) from FFS root, entry=0x%08"
		    PRIx64, klen, *entrypointp);
	}
	return ok;
}


/*
 *  xd88_load_rom():
 *
 *  For XD88/01: loads a 256 KB Tektronix XD88 boot EPROM image at 0xfe000000.
 *  For XD88/10: loads an M88K BCS COFF kernel (/unix) and populates Redwing's
 *  DIAGS_CONFIG table at 0x1000.
 */
int xd88_load_rom(struct machine *machine, const char *filename,
	uint64_t *entrypointp)
{
	unsigned char *buf;
	FILE *f;
	long size;

	f = fopen(filename, "rb");
	if (f == NULL)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return 0;
	}
	size = ftell(f);
	if (fseek(f, 0, SEEK_SET) != 0 || size < 0x1000) {
		fclose(f);
		return 0;
	}

	if (machine->machine_subtype == MACHINE_XD88_10) {
		int ok;
		if (machine->md.xd88_10 == NULL || size > 16L * 1024L * 1024L) {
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
		ok = xd88_10_load_coff(machine, buf, (size_t) size,
		    entrypointp);
		free(buf);
		return ok;
	}

	if (machine->md.xd88 == NULL || size > 0x00040000L) {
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
	    "xd88_01", "xd8801", "xd88-01", "xd88", NULL);

	machine_entry_add_subtype(me, "XD88/10", MACHINE_XD88_10,
	    "xd88_10", "xd8810", "xd88-10", "redwing", NULL);

	me->set_default_ram = machine_default_ram_xd88;
}
