#ifndef	DEV_MVME374_H
#define	DEV_MVME374_H

/*
 *  Copyright (C) 2026  Rico Pajarola.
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
 *  Motorola MVME374 VMEbus Ethernet IPC Controller (VMEbus shared-memory
 *  mailbox + AMD Am7990 LANCE).
 *  Reference: Motorola 188Bug 5.2 firmware (_v374ed*).
 */

#include <stddef.h>
#include <stdint.h>

struct cpu;
struct machine;
struct memory;

/*  Default MVME374 card 0 VMEbus shared memory base and size (1 MB):  */
#define	MVME374_BASE0			0xff000000ULL
#define	MVME374_RAM_SIZE		0x00100000ULL

/*  Control / mailbox offsets inside the 1 MB shared-memory window:  */
#define	MVME374_OFF_CTRL_STATUS		0x00000U	/*  8-bit R/W  */
#define	MVME374_OFF_MBOX_READY		0x05000U	/*  16-bit BE  */
#define	MVME374_OFF_MBOX_CMD		0x05002U	/*  16-bit BE  */
#define	MVME374_OFF_MBOX_COUNT		0x05004U	/*  16-bit BE  */
#define	MVME374_OFF_MBOX_DATA		0x05006U	/*  6 bytes / 16-bit  */
#define	MVME374_OFF_LM_SIG		0xfff80U	/*  8-bit W trigger  */

#define	MVME374_CTRL_RESET		0x08
#define	MVME374_STATUS_READY		0x01

/*  Mailbox commands (matching 188Bug _v374edscmd / 68k helper stub):  */
#define	MVME374_MBOX_GET_MAC		1
#define	MVME374_MBOX_WRITE_RAP		2
#define	MVME374_MBOX_WRITE_RDP		3
#define	MVME374_MBOX_READ_RDP		4

struct mvme374_data;

struct mvme374_callbacks {
	void		*extra;
	/*  Optional overrides for standalone unit testing (NULL = use dev_le):  */
	const uint8_t	*mac;
	uint16_t	(*lance_reg_cb)(void *extra, int rap, int writeflag,
			    uint16_t val);
	void		(*lance_reset_cb)(void *extra);
};

struct mvme374_data *dev_mvme374_create(struct machine *machine,
	const struct mvme374_callbacks *cb);
void dev_mvme374_destroy(struct mvme374_data *d);
void dev_mvme374_reset(struct mvme374_data *d);

int dev_mvme374_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra);

#endif	/*  DEV_MVME374_H  */
