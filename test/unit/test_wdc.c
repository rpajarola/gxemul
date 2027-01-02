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
 *  Unit test of the IDE controller (dev_wdc.c): the guest must see the errors
 *  of its disk.
 */

#include "test_disk.h"

#include "cop0.h"
#include "thirdparty/wdcreg.h"

#define	WDC		0x180001f0ULL

/*  Status bits (without an error):  */
#define	IDLE		(WDCS_DRDY | WDCS_DSC)


static uint32_t rd(int reg)
{
	return dev_rw(WDC + reg, 0, 1, MEM_READ);
}

static void wr(int reg, int value)
{
	dev_rw(WDC + reg, value, 1, MEM_WRITE);
}

static bool interrupt(void)
{
	return (cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] >> 10) & 1;
}

/*  A command for sectors of head 1, cylinder 0:  */
static void command(int cmd, int sector, int count)
{
	wr(wd_seccnt, count);
	wr(wd_sector, sector);
	wr(wd_cyl_lo, 0);
	wr(wd_cyl_hi, 0);
	wr(wd_sdh, WDSD_IBM | 1);
	wr(wd_command, cmd);
}

/*  The registers after an error in a sector. (Error before status, which
    clears the interrupt.)  */
static void check_error(int error, int sector, int head, int cyl)
{
	CHECK(interrupt());
	CHECK_EQ(rd(wd_error), error);
	CHECK_EQ(rd(wd_sector), sector);
	CHECK_EQ(rd(wd_cyl_lo), cyl);
	CHECK_EQ(rd(wd_cyl_hi), 0);
	CHECK_EQ(rd(wd_sdh), WDSD_IBM + head);
	CHECK_EQ(rd(wd_status), IDLE | WDCS_ERR);
	CHECK(!interrupt());
}

/*  Reads sectors of head 1, whose first byte (of each) is expected:  */
static void check_read(int cmd, int sector, int count, int expected)
{
	int i, j;

	command(cmd, sector, count);
	for (i = 0; i < count; i++) {
		CHECK(interrupt());
		CHECK_EQ(rd(wd_status), IDLE | WDCS_DRQ);
		CHECK(!interrupt());
		for (j = 0; j < 256; j++) {
			uint32_t x = dev_rw(WDC + wd_data, 0, 2, MEM_READ);
			if (j == 0 || j == 255)
				CHECK_EQ(x, 0x101 * (expected + i));
		}
	}
	CHECK_EQ(rd(wd_status), IDLE);
}

static void write_sector(int value)
{
	for (int i = 0; i < 256; i++)
		dev_rw(WDC + wd_data, 0x101 * value, 2, MEM_WRITE);
}


int main(void)
{
	struct emul *emul = disk_test_init();
	struct diskimage *d;
	char s[100];
	FILE *f;
	int i;

	disk_test_machine(emul, "baremips");
	/*  (16 heads, 63 sectors per track, so head 1 begins at 63.)  */
	d = add_disk("idR0:", DISKIMAGE_IDE, 16 * 63 * 2);
	snprintf(s, sizeof(s), "wdc addr=0x%llx irq=%s.2", (long long) WDC,
	    cpu->path);
	device_add(machine, s);

	/*  Without errors:  */
	check_read(WDCC_READ, 1, 3, SECTOR_BYTE(63));
	command(WDCC_WRITE, 2, 2);
	CHECK_EQ(rd(wd_status), IDLE | WDCS_DRQ);
	write_sector(0x77);
	CHECK(interrupt());
	CHECK_EQ(rd(wd_status), IDLE | WDCS_DRQ);
	write_sector(0x78);
	CHECK(interrupt());
	CHECK_EQ(rd(wd_status), IDLE);
	check_read(WDCC_READ, 2, 2, 0x77);

	/*  Just sectors 2 and 3, which are in the overlay, can be read:  */
	f = broken(&d->f, "wb");
	check_read(WDCC_READ, 2, 2, 0x77);
	command(WDCC_READ, 1, 1);
	check_error(WDCE_UNC, 1, 1, 0);
	command(WDCC_READ, 2, 5);
	check_error(WDCE_UNC, 4, 1, 0);
	command(WDCC_READMULTI, 2, 128);
	check_error(WDCE_UNC, 4, 1, 0);
	/*  ... on the next cylinder:  */
	wr(wd_cyl_lo, 1);
	wr(wd_sdh, WDSD_IBM | 15);
	wr(wd_sector, 63);
	wr(wd_seccnt, 1);
	wr(wd_command, WDCC_READ);
	check_error(WDCE_UNC, 63, 15, 1);
	repaired(&d->f, f);

	/*  No old data, and no error, afterwards:  */
	check_read(WDCC_READMULTI, 2, 2, 0x77);

	/*  Writes:  */
	f = broken(&d->overlays[0].f_data, "rb");
	command(WDCC_WRITE, 10, 3);
	write_sector(0x55);
	check_error(WDCE_ABRT, 10, 1, 0);
	/*  ... the other sectors aren't taken:  */
	write_sector(0x55);
	CHECK(!interrupt());
	CHECK_EQ(rd(wd_status), IDLE | WDCS_ERR);

	command(WDCC_WRITEMULTI, 10, 3);
	for (i = 0; i < 3; i++)
		write_sector(0x55);
	check_error(WDCE_ABRT, 10, 1, 0);
	repaired(&d->overlays[0].f_data, f);
	check_read(WDCC_READ, 10, 3, SECTOR_BYTE(63 + 9));

	/*  Sector 0 doesn't exist (and here, it is before the disk):  */
	wr(wd_sdh, WDSD_IBM);
	wr(wd_sector, 0);
	wr(wd_seccnt, 1);
	wr(wd_command, WDCC_READ);
	check_error(WDCE_UNC, 0, 0, 0);

	return disk_test_result();
}
