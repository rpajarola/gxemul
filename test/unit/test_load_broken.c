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
 *  Unit test of executables and boot disks which are unusual or broken: what
 *  isn't needed to run them is just a warning, and lengths in them are checked.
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
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "symbol.h"
#include "timer.h"

#include "unit.h"

#define	SECTOR	2048

extern struct settings *global_settings;
extern bool emul_executing;

static struct machine *machine;
static struct cpu *cpu;
static char tmpname[500], diskname[510];
static unsigned char buf[32 * SECTOR];


static void put16(size_t ofs, int x)
{
	buf[ofs] = x >> 8;
	buf[ofs + 1] = x;
}

static void put32(size_t ofs, uint32_t x)
{
	put16(ofs, x >> 16);
	put16(ofs + 2, x);
}

static void put32_le(size_t ofs, uint32_t x)
{
	for (int i = 0; i < 4; i++)
		buf[ofs + i] = x >> (i * 8);
}

static void write_file(const char *name, size_t len)
{
	FILE *f = fopen(name, "wb");

	CHECK(f != NULL);
	if (f == NULL)
		exit(unit_result());
	CHECK_EQ(fwrite(buf, 1, len, f), len);
	fclose(f);
}

static uint32_t word_at(uint64_t addr)
{
	unsigned char b[4] = { 0, 0, 0, 0 };

	cpu->memory_rw(cpu, cpu->mem, addr, b, sizeof(b), MEM_READ,
	    NO_EXCEPTIONS);
	return ((uint32_t) b[0] << 24) + (b[1] << 16) + (b[2] << 8) + b[3];
}

/*  Loads len bytes of buf as a file. Returns the entry point:  */
static uint32_t load(size_t len, int arch)
{
	uint64_t entry = 0, gp = 0, toc = 0;
	int byte_order = 0;

	write_file(tmpname, len);
	symbol_init(&machine->symbol_context);
	store_32bit_word(cpu, 0xffffffff80100000ULL, 0);
	fatal_error_dropped = false;
	file_load(machine, cpu->mem, tmpname, &entry, arch, &gp, &byte_order,
	    &toc);
	return entry;
}

static bool have_symbol(const char *name)
{
	uint64_t addr;

	return get_symbol_addr(&machine->symbol_context, name, &addr);
}


/*  A 32-bit MIPS ELF file with a segment, symbols, and strings:  */
static size_t make_elf(void)
{
	memset(buf, 0, sizeof(buf));
	memcpy(buf, "\177ELF\001\002\001", 7);
	put16(16, 2);			/*  ET_EXEC  */
	put16(18, 8);			/*  EM_MIPS  */
	put32(20, 1);
	put32(24, 0x80100000);		/*  e_entry  */
	put32(28, 52);			/*  e_phoff  */
	put32(32, 0x200);		/*  e_shoff  */
	put16(40, 52);
	put16(42, 32);			/*  e_phentsize, e_phnum  */
	put16(44, 1);
	put16(46, 40);			/*  e_shentsize, e_shnum  */
	put16(48, 3);

	put32(52, 1);			/*  PT_LOAD  */
	put32(56, 0x100);
	put32(60, 0x80100000);
	put32(64, 0x80100000);
	put32(68, 16);
	put32(72, 16);
	put32(0x100, 0x12345678);

	/*  Two symbols, and their names:  */
	put32(0x120, 1);
	put32(0x124, 0x80100000);
	put32(0x130, 7);
	put32(0x134, 0x80100008);
	memcpy(buf + 0x150, "\0first\0other", 13);

	put32(0x200 + 40 + 4, 2);	/*  SHT_SYMTAB  */
	put32(0x200 + 40 + 16, 0x120);
	put32(0x200 + 40 + 20, 32);
	put32(0x200 + 40 + 36, 16);
	put32(0x200 + 80 + 4, 3);	/*  SHT_STRTAB  */
	put32(0x200 + 80 + 16, 0x150);
	put32(0x200 + 80 + 20, 13);
	return 0x200 + 3 * 40;
}

static void check_elf(size_t len, bool first, bool other)
{
	CHECK_EQ(load(len, ARCH_MIPS), 0x80100000);
	CHECK(!fatal_error_dropped);
	CHECK_EQ(word_at(0xffffffff80100000ULL), 0x12345678);
	CHECK_EQ(have_symbol("first"), first);
	CHECK_EQ(have_symbol("other"), other);
}

static void test_elf(void)
{
	size_t len = make_elf();

	check_elf(len, true, true);

	/*  The name of a symbol after the end of the string table:  */
	put32(0x130, 0x7ffffff0);
	check_elf(len, true, false);
	put32(0x130, 0xfffffff0);
	check_elf(len, true, false);

	/*  Half a symbol at the end:  */
	make_elf();
	put32(0x200 + 40 + 20, 24);
	check_elf(len, true, false);

	/*  Sections which are larger than the file:  */
	make_elf();
	put32(0x200 + 40 + 20, 0x7ffffff0);
	check_elf(len, false, false);
	make_elf();
	put32(0x200 + 80 + 20, 0xfffffff0);
	check_elf(len, false, false);
	make_elf();
	put32(0x200 + 80 + 16, 0x10000);
	check_elf(len, false, false);

	/*  No or other section headers:  */
	make_elf();
	check_elf(0x200, false, false);
	make_elf();
	put16(46, 0);
	check_elf(len, false, false);
	put16(48, 0);
	check_elf(len, false, false);
}


/*  A Mach-O file with a segment, symbols, and a thread:  */
#define	SEG	28
#define	SYMTAB	(SEG + 56)
#define	THREAD	(SYMTAB + 24)
#define	OTHER	(THREAD + 176)
static size_t make_macho(void)
{
	memset(buf, 0, sizeof(buf));
	put32(0, 0xfeedface);
	put32(4, 0x12);
	put32(12, 2);
	put32(16, 4);
	put32(20, 56 + 24 + 176 + 16);	/*  sizeofcmds  */
	put32(24, 1);

	put32(SEG, 1);
	put32(SEG + 4, 56);
	put32(SEG + 24, 0x80100000);
	put32(SEG + 28, 16);
	put32(SEG + 32, 0x200);
	put32(SEG + 36, 16);
	put32(0x200, 0x12345678);

	put32(SYMTAB, 2);
	put32(SYMTAB + 4, 24);
	put32(SYMTAB + 8, 0x220);
	put32(SYMTAB + 12, 2);
	put32(SYMTAB + 16, 0x240);
	put32(SYMTAB + 20, 13);
	put32(0x220, 1);
	put32(0x228, 0x80100000);
	put32(0x22c, 7);
	put32(0x234, 0x80100008);
	memcpy(buf + 0x240, "\0first\0other", 13);

	put32(THREAD, 5);
	put32(THREAD + 4, 176);
	put32(THREAD + 8, 1);
	put32(THREAD + 16, 0x80100000);

	put32(OTHER, 0x1b);		/*  LC_UUID, which isn't known  */
	put32(OTHER + 4, 16);
	return 0x300;
}

static void check_macho(size_t len, bool first, bool other)
{
	CHECK_EQ(load(len, ARCH_PPC), 0x80100000);
	CHECK(!fatal_error_dropped);
	CHECK_EQ(word_at(0xffffffff80100000ULL), 0x12345678);
	CHECK_EQ(have_symbol("first"), first);
	CHECK_EQ(have_symbol("other"), other);
}

static void test_macho(void)
{
	size_t len = make_macho();

	check_macho(len, true, true);

	put32(0x22c, 0x7ffffff0);
	check_macho(len, true, false);
	put32(0x22c, 0xfffffff0);
	check_macho(len, true, false);

	make_macho();
	put32(SYMTAB + 12, 0x7fffffff);
	check_macho(len, false, false);
	make_macho();
	put32(SYMTAB + 20, 0xffffffff);
	check_macho(len, false, false);

	/*  Load commands which don't end, or are too long:  */
	make_macho();
	put32(OTHER + 4, 0);
	load(len, ARCH_PPC);
	CHECK(fatal_error_dropped);
	make_macho();
	put32(THREAD + 4, 0x7ffffff0);
	load(len, ARCH_PPC);
	CHECK(fatal_error_dropped);
}


/*  An ISO9660 image with the file DIR/KERNEL.;1:  */
static void make_iso(void)
{
	memset(buf, 0, sizeof(buf));
	memcpy(buf + 16 * SECTOR, "\001CD001", 6);
	buf[16 * SECTOR + 0x84] = 22;		/*  the path table  */
	buf[16 * SECTOR + 0x8b] = 22;
	put32_le(16 * SECTOR + 0x8c, 19);
	buf[19 * SECTOR] = 1;
	put32_le(19 * SECTOR + 2, 20);
	buf[19 * SECTOR + 6] = 1;
	buf[19 * SECTOR + 10] = 3;
	put32_le(19 * SECTOR + 12, 21);
	buf[19 * SECTOR + 16] = 1;
	memcpy(buf + 19 * SECTOR + 18, "DIR", 3);

	buf[21 * SECTOR] = 44;			/*  the directory  */
	put32_le(21 * SECTOR + 2, 22);
	put32_le(21 * SECTOR + 10, 1000);
	buf[21 * SECTOR + 32] = 10;
	memcpy(buf + 21 * SECTOR + 33, "KERNEL.;1", 9);
	memset(buf + 22 * SECTOR, 0x5a, SECTOR);
}

static int boot(int machine_type, const char *kernel)
{
	char **names, *first = NULL;
	int n = 0, old_type = machine->machine_type, res;

	write_file(diskname, sizeof(buf));
	names = &first;
	machine->machine_type = machine_type;
	machine->boot_kernel_filename = strdup(kernel);
	fatal_error_dropped = false;
	res = load_bootblock(machine, cpu, &n, &names);
	machine->machine_type = old_type;

	if (res && n > 0) {
		FILE *f = fopen(names[0] + 1, "rb");
		CHECK(f != NULL);
		if (f != NULL) {
			CHECK_EQ(fread(buf, 1, sizeof(buf), f), 1000);
			CHECK_EQ(buf[999], 0x5a);
			fclose(f);
		}
		remove(names[0] + 1);
	}
	return res;
}

static void check_iso(const char *kernel, int expected)
{
	CHECK_EQ(boot(machine->machine_type, kernel), expected);
	CHECK(!fatal_error_dropped);
}

/*  A directory of several sectors, whose first entry is its own. The kernel's
    entry is at ofs in it.  */
static void make_long_dir(int n_sectors, int ofs)
{
	size_t dir = 23 * SECTOR, pos, next;

	make_iso();
	put32_le(19 * SECTOR + 12, 23);
	for (pos = 0; pos < (size_t) n_sectors * SECTOR; pos = next) {
		unsigned char *e = buf + dir + pos;

		next = pos + (pos < 68? 34 : 46);
		if (pos % SECTOR + 46 > SECTOR) {
			/*  Entries don't cross sectors. Zeros follow.  */
			next = (pos / SECTOR + 1) * SECTOR;
			continue;
		}
		e[0] = next - pos;
		e[32] = pos < 68? 1 : 12;
		if (pos < 68)
			e[33] = pos / 34;	/*  "." and ".."  */
		else
			memcpy(e + 33, "OTHERFILE.;1", 12);
		put32_le(dir + pos + 2, pos < 68? 23 : 20);
		put32_le(dir + pos + 10, pos < 68? n_sectors * SECTOR : 1000);
	}
	memset(buf + dir + ofs, 0, 46);
	buf[dir + ofs] = 46;
	put32_le(dir + ofs + 2, 22);
	put32_le(dir + ofs + 10, 1000);
	buf[dir + ofs + 32] = 12;
	memcpy(buf + dir + ofs + 33, "KERNEL.BIN;1", 12);
}

static void test_iso_long_dir(void)
{
	/*  (43 entries of 46 bytes after the first two, then 2 bytes.)  */
	const int last = 68 + 42 * 46;

	make_long_dir(1, 68);
	check_iso("DIR/KERNEL.BIN", 1);
	make_long_dir(1, last);
	check_iso("DIR/KERNEL.BIN", 1);
	make_long_dir(4, last);
	check_iso("DIR/KERNEL.BIN", 1);
	make_long_dir(4, SECTOR);
	check_iso("DIR/KERNEL.BIN", 1);
	make_long_dir(4, 3 * SECTOR + 5 * 46);
	check_iso("DIR/KERNEL.BIN", 1);

	make_long_dir(4, 68);
	check_iso("DIR/NOSUCH", 0);
	/*  After the end of the directory, and not in it:  */
	put32_le(23 * SECTOR + 10, 2 * SECTOR);
	memcpy(buf + 23 * SECTOR + 3 * SECTOR + 33, "NOSUCH.BIN;1", 12);
	check_iso("DIR/NOSUCH", 0);
}


static void test_iso(void)
{
	char name[100];

	make_iso();
	check_iso("DIR/KERNEL", 1);

	/*  Files which aren't there; one name is longer than its entry:  */
	make_iso();
	check_iso("DIR/NOSUCH", 0);
	check_iso("NOSUCH/KERNEL", 0);
	memset(name, 'K', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	memcpy(name, "DIR/", 4);
	check_iso(name, 0);

	/*  The two lengths of the path table differ:  */
	buf[16 * SECTOR + 0x8b] = 20;
	check_iso("DIR/KERNEL", 1);

	/*  A path table which ends in the middle of an entry:  */
	for (int len = 0; len < 21; len++) {
		make_iso();
		buf[16 * SECTOR + 0x84] = buf[16 * SECTOR + 0x8b] = len;
		check_iso("DIR/KERNEL", 0);
	}

	/*  A file that is larger than the disk:  */
	make_iso();
	put32_le(21 * SECTOR + 10, 1000000);
	check_iso("DIR/KERNEL", 0);

	/*  A nonsensical base offset:  */
	make_iso();
	strcpy((char *) buf + 0x9000, "MKI mkisofs -C 0,-9999999999");
	check_iso("DIR/KERNEL", 1);
	CHECK_EQ(diskimage_get_baseoffset(machine, 0, DISKIMAGE_SCSI), 0);
}


/*  An Apple partition map. Just one partition must have HFS (which can't be
    booted yet, but that isn't an error).  */
static void check_apple(int n_partitions, int hfs, bool ok)
{
	int i;

	memset(buf, 0, sizeof(buf));
	memcpy(buf, "ER", 2);
	for (i = 1; i <= n_partitions; i++) {
		memcpy(buf + i * 512, "PM", 2);
		put32(i * 512 + 4, n_partitions);
		put32(i * 512 + 8, i * 1000);
		put32(i * 512 + 12, 1000);
		memset(buf + i * 512 + 0x10, 'x', 32);
		strcpy((char *) buf + i * 512 + 0x30, i == hfs? "Apple_HFS" :
		    "Apple_Free");
	}
	CHECK_EQ(boot(machine->machine_type, "KERNEL"), 0);
	CHECK_EQ(fatal_error_dropped, !ok);
}

static void test_apple(void)
{
	check_apple(3, 2, true);
	check_apple(3, 0, false);
	check_apple(63, 63, true);
	check_apple(64, 64, true);
	check_apple(120, 120, true);

	/*  The map says more than there are:  */
	check_apple(3, 2, true);
	put32(512 + 4, 0xffffffff);
	CHECK_EQ(boot(machine->machine_type, "KERNEL"), 0);
	CHECK(!fatal_error_dropped);
}


/*  The boot block of a DECstation's disk:  */
static void test_pmax(void)
{
	/*  An address that isn't in kseg0 or kseg1, and a large bootblock:  */
	memset(buf, 0, sizeof(buf));
	put32_le(0x10, 0x00100000);
	put32_le(0x14, 0x00100010);
	put32_le(0x18, 20);
	put32_le(0x1c, 1);
	put32_le(0x20, 100);
	put32_le(0x24, 24);
	put32(512, 0x12345678);
	put32(24 * 512, 0x9abcdef0);
	CHECK_EQ(boot(MACHINE_PMAX, ""), 1);
	CHECK(!fatal_error_dropped);
	CHECK_EQ((uint32_t) cpu->pc, 0xa0100010);
	CHECK_EQ(word_at(0xffffffff80100000ULL), 0x12345678);
	CHECK_EQ(word_at(0xffffffff80100000ULL + 20 * 512), 0x9abcdef0);

	put32_le(0x20, 200);
	CHECK_EQ(boot(MACHINE_PMAX, ""), 1);
	CHECK(!fatal_error_dropped);

	/*  Larger than the memory:  */
	put32_le(0x20, 0x7fffffff);
	CHECK_EQ(boot(MACHINE_PMAX, ""), 0);
	CHECK(fatal_error_dropped);
}


int main(void)
{
	char type[20] = "baremips", subtype[20] = "", s[600];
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

	snprintf(tmpname, sizeof(tmpname), "%s/gxemul.test_load.%i",
	    temp_dir(), (int) getpid());
	snprintf(diskname, sizeof(diskname), "%s.disk", tmpname);
	write_file(diskname, sizeof(buf));

	emul = emul_new(NULL);
	machine = emul_add_machine(emul, NULL);
	snprintf(s, sizeof(s), "ds0:%s", diskname);
	if (!machine_name_to_type(type, subtype, &machine->machine_type,
	    &machine->machine_subtype) || diskimage_add(machine, s) != 0 ||
	    !emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = machine->cpus[0];

	/*  (Otherwise, the first fatal_error() ends this program:)  */
	emul_executing = true;

	test_elf();
	test_macho();
	test_iso();
	test_iso_long_dir();
	test_apple();
	test_pmax();

	fclose(machine->first_diskimage->f);
	remove(diskname);
	remove(tmpname);

	return unit_result();
}
