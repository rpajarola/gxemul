#ifndef	DEV_MVME376_H
#define	DEV_MVME376_H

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
 *  Motorola MVME376 VMEbus Ethernet Controller (AMD Am7990 LANCE + 256 KB
 *  dual-ported SRAM + X2444 serial NOVRAM).
 *  Reference: OpenBSD sys/arch/mvme88k/dev/{if_le.c,if_lereg.h} and 188Bug 5.2.
 */

#include <stddef.h>
#include <stdint.h>

struct cpu;
struct machine;
struct memory;

/*  Default MVME376 card 0 VMEbus addresses and window sizes:  */
#define	MVME376_A16_ADDR0		0x1200
#define	MVME376_CSR_SIZE		0x100
#define	MVME376_SRAM_BASE0		0xfd6c0000ULL
#define	MVME376_SRAM_SIZE		0x00040000ULL	/*  256 KB  */

/*  Register offsets (16-bit big-endian):  */
#define	MVME376_REG_CSR			0x00	/*  board control/status  */
#define	MVME376_REG_VEC			0x02	/*  VME interrupt vector  */
#define	MVME376_REG_RDP			0x04	/*  LANCE RDP  */
#define	MVME376_REG_RAP			0x06	/*  LANCE RAP  */
#define	MVME376_REG_EAR			0x08	/*  X2444 serial NOVRAM  */

/*  Board CSR bits:  */
#define	MVME376_CSR_IPL_MASK		0x0007	/*  active-low IPL (bits 2:0)  */
#define	MVME376_CSR_NVRAM_EN		0x0008	/*  active-low NOVRAM CS  */
#define	MVME376_CSR_INTR_EN		0x0010	/*  active-low VME IRQ enable  */
#define	MVME376_CSR_PARITYB		0x0020	/*  parity error clear  */
#define	MVME376_CSR_HW_RS		0x0040	/*  active-low hardware reset  */
#define	MVME376_CSR_SYSFAILB		0x0080	/*  SYSFAIL  */

struct mvme376_data;

struct mvme376_callbacks {
	void		*extra;
	void		(*vme_irq_cb)(void *extra, int level, int asserted);
	/*  Optional overrides for standalone unit testing (NULL = use dev_le):  */
	const uint8_t	*mac;
	uint16_t	(*lance_reg_cb)(void *extra, int rap, int writeflag,
			    uint16_t val);
	void		(*lance_reset_cb)(void *extra);
};

struct mvme376_data *dev_mvme376_create(struct machine *machine,
	const struct mvme376_callbacks *cb);
void dev_mvme376_destroy(struct mvme376_data *d);
void dev_mvme376_reset(struct mvme376_data *d);

uint8_t *dev_mvme376_sram(struct mvme376_data *d);

int dev_mvme376_csr_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra);

int dev_mvme376_sram_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra);

/*  Drive LANCE IRQ pin directly (used internally and by unit tests):  */
void dev_mvme376_set_lance_irq(struct mvme376_data *d, int asserted);

/*  Returns 0..255 vector if MVME376 has a pending IRQ at level, else -1:  */
int dev_mvme376_vme_iack(struct mvme376_data *d, int level);

#endif	/*  DEV_MVME376_H  */
