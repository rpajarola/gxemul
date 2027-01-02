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
 *  Unit test of the Dreamcast's GD-ROM drive (dev_dreamcast_gdrom.c): the
 *  guest must see the errors of its disk.
 */

#include "test_disk.h"

#define	GDROM		0x005f7000
#define	GDROM_DMA	0x005f7400
#define	BUF		0x10000

#define	CHECK_CONDITION	0x01
#define	DATA_AVAIL	0x08


static uint32_t rd(int reg)
{
	return dev_rw(GDROM + reg, 0, 1, MEM_READ);
}

static uint32_t rd_data(void)
{
	return dev_rw(GDROM + 0x80, 0, 2, MEM_READ);
}

/*  A command which wants cnt bytes, as NetBSD's gdrom_do_command(). Returns
    the condition.  */
static int command(const uint8_t *cmd, int cnt)
{
	dev_rw(GDROM + 0x90, cnt & 255, 1, MEM_WRITE);
	dev_rw(GDROM + 0x94, cnt >> 8, 1, MEM_WRITE);
	dev_rw(GDROM + 0x9c, 0xa0, 1, MEM_WRITE);
	CHECK_EQ(rd(0x18) & 0x88, 0x08);
	for (int i = 0; i < 12; i += 2)
		dev_rw(GDROM + 0x80, cmd[i] + (cmd[i + 1] << 8), 2,
		    MEM_WRITE);
	CHECK_EQ(rd(0x18) & 0x88, 0);
	return rd(0x9c) & (CHECK_CONDITION | DATA_AVAIL);
}

/*  (NetBSD adds 150 to the number of a sector.)  */
static int read_sector(int nr)
{
	uint8_t cmd[12] = { 0x30, 0x20, 0, 0, nr + 150, 0, 0, 0, 0, 0, 1, 0 };

	return command(cmd, 2048);
}

/*  The sense key and the additional sense code:  */
static int sense(void)
{
	static const uint8_t cmd[12] = { 0x13, 0, 0, 0, 10 };
	int i, res = 0;

	CHECK_EQ(command(cmd, 10), DATA_AVAIL);
	CHECK_EQ(rd(0x90) + (rd(0x94) << 8), 10);
	for (i = 0; i < 10; i += 2) {
		int x = rd_data();
		if (i == 2)
			res = (x & 15) << 8;
		if (i == 8)
			res += x & 255;
	}
	CHECK_EQ(rd(0x9c) & (CHECK_CONDITION | DATA_AVAIL), 0);
	return res;
}


int main(void)
{
	struct emul *emul = disk_test_init();
	struct diskimage *d;
	FILE *f;
	int i;

	/*  (The device doesn't need the rest of a Dreamcast, but it has the
	    CPU's byte order.)  */
	disk_test_machine(emul, "baremips");
	cpu->byte_order = EMUL_LITTLE_ENDIAN;
	d = add_disk("ic0:", DISKIMAGE_IDE, 16);
	device_add(machine, "dreamcast_gdrom");

	CHECK_EQ(read_sector(1), DATA_AVAIL);
	for (i = 0; i < 1024; i++)
		CHECK_EQ(rd_data(), 0x101 * SECTOR_BYTE(4 + i / 256));
	CHECK_EQ(rd(0x9c) & (CHECK_CONDITION | DATA_AVAIL), 0);
	CHECK_EQ(sense(), 0);

	f = broken(&d->f, "wb");
	CHECK_EQ(read_sector(1), CHECK_CONDITION);
	CHECK_EQ(rd(0x90) + (rd(0x94) << 8), 0);

	/*  DMA, without data:  */
	dev_rw(BUF, 0x12345678, 4, MEM_WRITE);
	dev_rw(GDROM_DMA + 0x04, 0x8c000000 + BUF, 4, MEM_WRITE);
	dev_rw(GDROM_DMA + 0x08, 2048, 4, MEM_WRITE);
	dev_rw(GDROM_DMA + 0x0c, 1, 4, MEM_WRITE);
	dev_rw(GDROM_DMA + 0x14, 1, 4, MEM_WRITE);
	dev_rw(GDROM_DMA + 0x18, 1, 4, MEM_WRITE);
	CHECK_EQ(dev_rw(BUF, 0, 4, MEM_READ), 0x12345678);

	CHECK_EQ(sense(), 0x0311);
	CHECK_EQ(sense(), 0);
	repaired(&d->f, f);

	/*  ... and afterwards, all is well again:  */
	CHECK_EQ(read_sector(2), DATA_AVAIL);
	CHECK_EQ(rd_data(), 0x101 * SECTOR_BYTE(8));

	return disk_test_result();
}
