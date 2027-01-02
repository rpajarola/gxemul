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
 *  Unit test of the 82077AA floppy controller (dev_fdc.c): the guest must see
 *  the errors of its disk.
 */

#include "test_disk.h"

#include "cop0.h"

#define	IO		0x18000000ULL
#define	FDC		(IO + 0x3f0)
#define	BUF		0x10000

#define	READ		0xe6
#define	WRITE		0xc5
#define	FORMAT		0x4d
#define	VERIFY		0xf6

/*  The result bytes of the last command:  */
static int st0, st1, st2, res_c, res_h, res_r;


static uint32_t rd(int port)
{
	return dev_rw(IO + port, 0, 1, MEM_READ);
}

static void wr(int port, int value)
{
	dev_rw(IO + port, value, 1, MEM_WRITE);
}

static bool interrupt(void)
{
	return (cpu->cd.mips.coproc[0]->reg[COP0_CAUSE] >> 10) & 1;
}

/*  DMA channel 2, for len bytes at BUF:  */
static void dma(bool to_memory, int len)
{
	wr(0x0a, 6);
	wr(0x0c, 0);
	wr(0x0b, to_memory? 0x46 : 0x4a);
	wr(0x04, BUF & 255);
	wr(0x04, (BUF >> 8) & 255);
	wr(0x81, BUF >> 16);
	wr(0x05, (len - 1) & 255);
	wr(0x05, (len - 1) >> 8);
	wr(0x0a, 2);
}

/*  Without DMA, the data goes through the FIFO:  */
static void specify(bool pio)
{
	wr(0x3f5, 0x03);
	wr(0x3f5, 0xaf);
	wr(0x3f5, pio? 3 : 2);
}

/*  Up to 9 sectors at cylinder 0, head 1:  */
static void command(int cmd, int sector, int count)
{
	wr(0x3f5, cmd);
	wr(0x3f5, 4);		/*  head 1, drive 0  */
	wr(0x3f5, 0);
	wr(0x3f5, 1);
	wr(0x3f5, sector);
	wr(0x3f5, 2);
	wr(0x3f5, sector + count - 1);
	wr(0x3f5, 0x1b);
	wr(0x3f5, 0xff);
}

static void format(int count)
{
	wr(0x3f5, FORMAT);
	wr(0x3f5, 4);
	wr(0x3f5, 2);
	wr(0x3f5, count);
	wr(0x3f5, 0x54);
	wr(0x3f5, 0xe5);
}

static void result(void)
{
	CHECK(interrupt());
	CHECK_EQ(rd(0x3f4), 0xd0);
	st0 = rd(0x3f5);
	st1 = rd(0x3f5);
	st2 = rd(0x3f5);
	res_c = rd(0x3f5);
	res_h = rd(0x3f5);
	res_r = rd(0x3f5);
	rd(0x3f5);
	CHECK(!interrupt());
	CHECK_EQ(rd(0x3f4), 0x80);
}

static void check_error(int s1, int s2, int sector)
{
	result();
	CHECK_EQ(st0, 0x44);
	CHECK_EQ(st1, s1);
	CHECK_EQ(st2, s2);
	CHECK_EQ(res_c, 0);
	CHECK_EQ(res_h, 1);
	CHECK_EQ(res_r, sector);
}

static void fill(int value, int len)
{
	for (int i = 0; i < len; i++)
		dev_rw(BUF + i, value, 1, MEM_WRITE);
}

static int buf_byte(int ofs)
{
	return dev_rw(BUF + ofs, 0, 1, MEM_READ);
}


static void test_dma(struct diskimage *d)
{
	FILE *f;
	int i;

	specify(false);

	/*  Without errors. Sector 1 of head 1 is the image's 18:  */
	dma(true, 1024);
	command(READ, 1, 2);
	result();
	CHECK_EQ(st0, 4);
	CHECK_EQ(st1, 0);
	CHECK_EQ(buf_byte(0), SECTOR_BYTE(18));
	CHECK_EQ(buf_byte(1023), SECTOR_BYTE(19));
	fill(0x77, 1024);
	dma(false, 1024);
	command(WRITE, 2, 2);
	result();
	CHECK_EQ(st0, 4);
	CHECK_EQ(st1, 0);

	/*  Just sectors 2 and 3, which are in the overlay, can be read:  */
	f = broken(&d->f, "wb");
	fill(0, 2048);
	dma(true, 1024);
	command(READ, 2, 2);
	result();
	CHECK_EQ(st0, 4);
	CHECK_EQ(buf_byte(1023), 0x77);
	fill(0xee, 2048);
	dma(true, 2048);
	command(READ, 2, 4);
	check_error(0x20, 0x20, 4);
	CHECK_EQ(buf_byte(1023), 0x77);
	CHECK_EQ(buf_byte(1024), 0xee);
	command(VERIFY, 2, 4);
	check_error(0x20, 0x20, 4);
	repaired(&d->f, f);

	f = broken(&d->overlays[0].f_data, "rb");
	dma(false, 1024);
	command(WRITE, 7, 2);
	check_error(0x20, 0, 7);

	for (i = 0; i < 18; i++) {
		dev_rw(BUF + i * 4, 0, 1, MEM_WRITE);
		dev_rw(BUF + i * 4 + 1, 1, 1, MEM_WRITE);
		dev_rw(BUF + i * 4 + 2, i + 1, 1, MEM_WRITE);
		dev_rw(BUF + i * 4 + 3, 2, 1, MEM_WRITE);
	}
	dma(false, 18 * 4);
	format(18);
	check_error(0x20, 0, 1);
	repaired(&d->overlays[0].f_data, f);

	/*  ... and afterwards, all is well again:  */
	dma(true, 512);
	command(READ, 7, 1);
	result();
	CHECK_EQ(st0, 4);
	CHECK_EQ(st1, 0);
	CHECK_EQ(buf_byte(0), SECTOR_BYTE(24));
}


static void test_pio(struct diskimage *d)
{
	FILE *f;
	int i;

	specify(true);

	/*  Without DMA, the end is always an "end of cylinder":  */
	command(READ, 2, 1);
	CHECK(interrupt());
	for (i = 0; i < 512; i++)
		CHECK_EQ(rd(0x3f5), 0x77);
	result();
	CHECK_EQ(st0, 0x44);
	CHECK_EQ(st1, 0x80);

	f = broken(&d->f, "wb");
	command(READ, 3, 2);
	check_error(0x20, 0x20, 4);
	repaired(&d->f, f);

	f = broken(&d->overlays[0].f_data, "rb");
	command(WRITE, 7, 2);
	for (i = 0; i < 1024; i++)
		wr(0x3f5, 0x55);
	check_error(0x20, 0, 7);

	format(18);
	for (i = 0; i < 18; i++) {
		wr(0x3f5, 0);
		wr(0x3f5, 1);
		wr(0x3f5, i + 1);
		wr(0x3f5, 2);
	}
	result();
	CHECK_EQ(st0, 0x44);
	CHECK_EQ(st1, 0x20);
	repaired(&d->overlays[0].f_data, f);

	command(WRITE, 7, 1);
	for (i = 0; i < 512; i++)
		wr(0x3f5, 0x55);
	result();
	CHECK_EQ(st1, 0x80);
	command(READ, 7, 2);
	for (i = 0; i < 1024; i++)
		CHECK_EQ(rd(0x3f5), i < 512? 0x55 : SECTOR_BYTE(25));
	result();
	CHECK_EQ(st1, 0x80);
}


int main(void)
{
	struct emul *emul = disk_test_init();
	struct diskimage *d;
	char irq[100];

	disk_test_machine(emul, "baremips");
	d = add_disk("fR0:", DISKIMAGE_FLOPPY, 2880);
	snprintf(irq, sizeof(irq), "%s.2", cpu->path);
	dev_fdc_init(machine, cpu->mem, FDC, irq,
	    dev_isadma_init(machine, cpu->mem, IO), 2);

	wr(0x3f2, 0x1c);	/*  motor 0, DMA and interrupts, no reset  */
	wr(0x3f7, 0);		/*  500 kbps  */

	test_dma(d);
	test_pio(d);

	return disk_test_result();
}
