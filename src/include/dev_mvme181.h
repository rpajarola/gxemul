#ifndef	DEV_MVME181_H
#define	DEV_MVME181_H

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
 *  Motorola MVME181 board logic (OBIO, SSR/SCR, CMMUs, VMEbus glue).
 */

#include <stddef.h>
#include <stdint.h>

struct machine;
struct mvme181_data;

/*  Physical memory map:  */
#define	MVME181_ROM_BASE	0xff800000ULL
#define	MVME181_ROM_SIZE	0x00080000ULL	/*  512 KB EPROM  */
#define	MVME181_SSR_BASE	0xffe10000ULL	/*  System Status Register  */
#define	MVME181_SCR_BASE	0xffe20000ULL	/*  System Control Register  */
#define	MVME181_CPEI_BASE	0xffe30000ULL	/*  Clear Parity Error Int  */
#define	MVME181_DUART_BASE	0xffe40000ULL	/*  MC68681 DUART (stride-4) */
#define	MVME181_VMEVEC_BASE	0xffe80000ULL	/*  VME IACK vector regs  */
#define	MVME181_CLRABRT_BASE	0xffee0000ULL	/*  Clear Abort Interrupt  */
#define	MVME181_CMMU_BASE	0xfff00000ULL	/*  MC88200 CMMU window  */
#define	MVME181_CMMU_CODE_ID	0x7eU		/*  0xfff7e000  */
#define	MVME181_CMMU_DATA_ID	0x7fU		/*  0xfff7f000  */
#define	MVME181_VMEA16_BASE	0xffff0000ULL	/*  VMEbus A16 Short I/O  */

/*  System Status Register (M181_SSR, 0xffe10000, read-only):  */
#define	M181_SSR_ACFAIL		0x0002U		/*  ACFAIL interrupt  */
#define	M181_SSR_SYSCON		0x0004U		/*  Switch S3-1 (SYSCON)  */
#define	M181_SSR_DRAM_SHIFT	3
#define	M181_SSR_DRAM_MASK	0x0018U		/*  Onboard DRAM base (8M*)  */
#define	M181_IRQ_PARITY		0x0020U		/*  Parity error interrupt  */
#define	M181_IRQ_DUART		0x0040U		/*  MC68681 DUART interrupt  */
#define	M181_IRQ_ABORT		0x0080U		/*  Abort switch interrupt  */
#define	M181_SSR_BOARDMODE	0x0100U		/*  Switch S3-6 (Bug direct) */
#define	M181_IRQ_VME(lvl)	(1U << (8 + (lvl)))
#define	M181_IRQ_VME_MASK	0xfe00U
#define	M181_IRQ_MASK		(M181_IRQ_PARITY | M181_IRQ_DUART | \
				 M181_IRQ_ABORT | M181_IRQ_VME_MASK)

/*  System Control Register (M181_SCR, 0xffe20000, read/write):  */
#define	M181_SCR_LED_RUN	0x0001U		/*  RUN / PASS status LED  */
#define	M181_SCR_LED_FAIL	0x0002U		/*  FAIL status LED  */
#define	M181_SCR_ROM0_DIS	0x0004U		/*  Disable ROM0 alias at 0  */
#define	M181_SCR_WPE		0x0008U		/*  Write wrong parity  */
#define	M181_SCR_PEEN		0x0010U		/*  Parity checking enable  */
#define	M181_SCR_PEIE		0x0020U		/*  Parity error IRQ enable  */
#define	M181_SCR_DUART_IE	0x0040U		/*  DUART IRQ enable  */
#define	M181_SCR_ABORT_IE	0x0080U		/*  Abort IRQ enable  */
#define	M181_SCR_VALID_MASK	0xffffU

struct mvme181_data *dev_mvme181_init(struct machine *machine);
void dev_mvme181_set_rom(struct mvme181_data *d, const unsigned char *image,
	size_t len);
int dev_mvme181_console_handle(struct mvme181_data *d);

/*  Test/diagnostic helpers:  */
void dev_mvme181_set_abort(struct mvme181_data *d, int asserted);
void dev_mvme181_set_parity_error(struct mvme181_data *d, int asserted);

#endif	/*  DEV_MVME181_H  */
