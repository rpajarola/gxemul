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
 *  COMMENT: NVRAM and clock (MK48T18) behind ISA ports 0x74-0x77
 *
 *  As on the Motorola MVME1600: the address is written to ports 0x74 (low
 *  byte) and 0x75 (high byte), and the data is at port 0x77. The last eight
 *  bytes are the clock. The ports, the board identification's layout and the
 *  clock's year 0 are as in NetBSD 5's sys/arch/mvmeppc (platform_160x.c and
 *  isa/mkclock_isa.c). The contents aren't saved, and a time set by the guest
 *  is ignored.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu.h"
#include "device.h"
#include "guest_time.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/mk48txxreg.h"


#define	NVRAM_SIZE		0x2000
#define	CLOCK			(NVRAM_SIZE - 8)
#define	YEAR0			68	/*  1968  */

#define	BOARD_ID		0x1ef8
#define	BOARD_ID_ID		16
#define	BOARD_ID_SPEED_MPU	62
#define	BOARD_ID_SPEED_BUS	65

#define	BCD(x)			((((x) / 10) << 4) + ((x) % 10))

struct nvram_data {
	uint16_t	addr;
	uint8_t		ram[NVRAM_SIZE];
};


static void nvram_update_clock(struct nvram_data *d)
{
	time_t t = guest_time();
	struct tm *tmp = gmtime(&t);

	d->ram[CLOCK + 1] = BCD(tmp->tm_sec);
	d->ram[CLOCK + 2] = BCD(tmp->tm_min);
	d->ram[CLOCK + 3] = BCD(tmp->tm_hour);
	d->ram[CLOCK + 4] = tmp->tm_wday + 1;
	d->ram[CLOCK + 5] = BCD(tmp->tm_mday);
	d->ram[CLOCK + 6] = BCD(tmp->tm_mon + 1);
	d->ram[CLOCK + 7] = BCD((tmp->tm_year - YEAR0) % 100);
}


DEVICE_ACCESS(nvram)
{
	struct nvram_data *d = (struct nvram_data *) extra;
	uint8_t idata = 0, odata = 0;
	int a = d->addr % NVRAM_SIZE;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	switch (relative_addr) {

	case 0:
		if (writeflag == MEM_WRITE)
			d->addr = (d->addr & 0xff00) | idata;
		else
			odata = d->addr;
		break;

	case 1:
		if (writeflag == MEM_WRITE)
			d->addr = (d->addr & 0xff) | (idata << 8);
		else
			odata = d->addr >> 8;
		break;

	case 3:
		/*  The clock registers stand still while the R or W bit is
		    set:  */
		if (a >= CLOCK && !(d->ram[CLOCK] & (MK48TXX_CSR_READ |
		    MK48TXX_CSR_WRITE)))
			nvram_update_clock(d);

		if (writeflag == MEM_WRITE)
			d->ram[a] = idata;
		else
			odata = d->ram[a];
		break;
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


DEVINIT(nvram)
{
	struct nvram_data *d;

	CHECK_ALLOCATION(d = (struct nvram_data *) malloc(sizeof(struct nvram_data)));
	memset(d, 0, sizeof(struct nvram_data));

	if (devinit->name2 != NULL && strcmp(devinit->name2, "mvme1600") == 0) {
		uint8_t *id = &d->ram[BOARD_ID];

		/*  Text fields, padded with spaces. The speeds are in MHz, the
		    same as in machine_mvmeppc.c's boot information.
		    XXX guess: the board's name.  */
		memset(id, ' ', BOARD_ID_SPEED_BUS + 3);
		memcpy(id + BOARD_ID_ID, "MVME1600", 8);
		memcpy(id + BOARD_ID_SPEED_MPU, "033", 3);
		memcpy(id + BOARD_ID_SPEED_BUS, "033", 3);
	}

	memory_device_register(devinit->machine->memory, devinit->name,
	    devinit->addr, 4, dev_nvram_access, d, DM_DEFAULT, NULL);

	return 1;
}
