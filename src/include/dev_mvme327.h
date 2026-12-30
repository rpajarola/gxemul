#ifndef	DEV_MVME327_H
#define	DEV_MVME327_H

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
 *  Motorola MVME327A VMEbus SCSI IPC Controller (Buffered Pipe Protocol).
 *  Protocol reference: OpenBSD sys/arch/mvme88k/dev/{bppvar.h,bpp.c,vsbic.c}.
 */

#include <stddef.h>
#include <stdint.h>

struct cpu;
struct machine;
struct memory;
struct scsi_transfer;

/*  Standard MVME327A VMEbus A16 short I/O addresses and window size:  */
#define	MVME327_A16_ADDR0		0xa600
#define	MVME327_A16_ADDR1		0xa700
#define	MVME327_CSR_SIZE		0x100
#define	MVME327_DEFAULT_HOST_ID		7

/*  BPP CSR register offsets:  */
#define	MVME327_CSR_ADDR		0x00	/*  32-bit BE  */
#define	MVME327_CSR_ADDR_MOD		0x04	/*  8-bit  */
#define	MVME327_CSR_DATA_WIDTH		0x05	/*  8-bit  */
#define	MVME327_CSR_CONTROL		0x06	/*  16-bit BE  */
#define	MVME327_CSR_STATUS		0x08	/*  8-bit  */
#define	MVME327_CSR_DIAG		0x09	/*  8-bit  */
#define	MVME327_CSR_TAS			0x0e	/*  16-bit BE  */
#define	MVME327_CSR_ID			0xff	/*  8-bit host SCSI ID  */

/*  CSR_CONTROL bits:  */
#define	MVME327_CSR_BUSY		0x8000
#define	MVME327_CSR_RESET		0x4000
#define	MVME327_CSR_ATTENTION		0x2000
#define	MVME327_CSR_INHIBIT_SYSFAIL	0x1000

/*  CSR_TAS bits and CSR commands:  */
#define	MVME327_TAS_TAS			0x8000
#define	MVME327_TAS_VALID_COMMAND	0x4000
#define	MVME327_TAS_VALID_STATUS	0x2000
#define	MVME327_TAS_COMMAND_COMPLETE	0x1000
#define	MVME327_TAS_COMMAND_MASK	0x0fff

#define	MVME327_CMD_CHANNEL_CREATE	0x001
#define	MVME327_CMD_CHANNEL_DELETE	0x002

/*  CSR_STATUS values:  */
#define	MVME327_STATUS_OK		0x00
#define	MVME327_STATUS_INVALID_CMD	0x01
#define	MVME327_STATUS_NO_MORE_CH	0x06
#define	MVME327_STATUS_NO_SUCH_CH	0x07

/*  BPP packet command opcodes:  */
#define	MVME327_PKT_BPP_TEST		0x00
#define	MVME327_PKT_READ		0x01
#define	MVME327_PKT_WRITE		0x02
#define	MVME327_PKT_GET_CONFIG		0x03
#define	MVME327_PKT_CONFIG		0x04
#define	MVME327_PKT_INQUIRY		0x09
#define	MVME327_PKT_RESET		0x25
#define	MVME327_PKT_SCSI		0x26
#define	MVME327_PKT_SELF_TEST		0x27
#define	MVME327_PKT_SET_SCSI_ADDR	0x2b
#define	MVME327_PKT_OPEN		0x2d

/*  BPP packet device types:  */
#define	MVME327_DEV_SCSI		0x05
#define	MVME327_DEV_HOST		0x0f

/*  BPP packet status error codes:  */
#define	MVME327_ERR_OK			0x00
#define	MVME327_ERR_INVALID_CMD		0x01
#define	MVME327_ERR_SELECT_TIMEOUT	0x8d
#define	MVME327_ERR_BUS_RESET		0x8e

/*  vsbic_scsi.ctrl flags:  */
#define	MVME327_SCSI_CTRL_SG		0x0200

struct mvme327_data;

struct mvme327_callbacks {
	void	*extra;
	void	(*vme_irq_cb)(void *extra, int level, int assert);
	/*  Optional overrides for standalone unit testing (NULL = use GXemul):  */
	int	(*dma_rw)(void *extra, uint32_t paddr, uint8_t *buf,
		    size_t len, int writeflag);
	int	(*scsi_exist)(void *extra, int target);
	int	(*scsi_cmd)(void *extra, int target,
		    struct scsi_transfer *xfer);
};

struct mvme327_data *dev_mvme327_create(struct machine *machine,
	uint8_t host_id, const struct mvme327_callbacks *cb);
void dev_mvme327_destroy(struct mvme327_data *d);
void dev_mvme327_reset(struct mvme327_data *d);

int dev_mvme327_csr_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra);

/*  Returns 0..255 interrupt vector if MVME327 has a pending IRQ at level,
    or -1 if not active at that level:  */
int dev_mvme327_vme_iack(struct mvme327_data *d, int level);

#endif	/*  DEV_MVME327_H  */
