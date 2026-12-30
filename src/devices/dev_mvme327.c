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
 *  COMMENT: Motorola MVME327A VMEbus SCSI IPC Controller (BPP protocol)
 *
 *  Emulates the MVME327A at the VMEbus Buffered Pipe Protocol (BPP) level,
 *  handling the A16 CSR handshake (CSR_ADDR, CSR_CONTROL, CSR_TAS, CSR_ID),
 *  BPP channels and command/status envelope pipes, and SCSI pass-through
 *  (CMD_SCSI, CMD_INQUIRY, CMD_RESET, CMD_BPP_TEST, etc.) backed by GXemul's
 *  generic SCSI disk/CD-ROM/tape engine.
 *
 *  Protocol reference: OpenBSD sys/arch/mvme88k/dev/{bppvar.h,bpp.c,vsbic.c}
 *  (ISC-licensed, Miodrag Vallat) and Motorola MVME327A/188Bug firmware.
 */

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "dev_mvme327.h"
#include "diskimage.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


#define	MVME327_MAX_CHANNELS		16
#define	MVME327_IRQ_QUEUE_LEN		64
#define	MVME327_MAX_DRAIN_PER_CH	256

#define	BPP_CHANNEL_SIZE		24
#define	BPP_ENVELOPE_SIZE		12
#define	VSBIC_PKT_SIZE			48
#define	VSBIC_SCSI_SIZE			64

struct mvme327_channel {
	bool		valid;
	uint32_t	ch_pa;
	uint32_t	cmd_head;
	uint32_t	status_tail;
	uint8_t		ipl;
	uint8_t		ivec;
	uint8_t		priority;
	uint8_t		addrmod;
	uint8_t		num;
	uint8_t		buswidth;
};

struct mvme327_irq_queue {
	uint8_t		vec[MVME327_IRQ_QUEUE_LEN];
	unsigned int	head;
	unsigned int	count;
	bool		asserted;
};

struct mvme327_data {
	struct machine		*machine;
	int			subsys;
	uint8_t			host_id;
	struct mvme327_callbacks cb;

	/*  CSR registers:  */
	uint32_t		csr_addr;
	uint8_t			csr_addr_mod;
	uint8_t			csr_data_width;
	uint16_t		csr_control;
	uint8_t			csr_status;
	uint8_t			csr_diag;
	uint16_t		csr_tas;

	struct mvme327_channel	channels[MVME327_MAX_CHANNELS];
	struct mvme327_irq_queue irq_q[8];
};


static inline uint16_t get_be16(const uint8_t *p)
{
	return (uint16_t) (((uint16_t) p[0] << 8) | p[1]);
}

static inline uint32_t get_be32(const uint8_t *p)
{
	return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
	    ((uint32_t) p[2] << 8) | p[3];
}

static inline void put_be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t) (v >> 8);
	p[1] = (uint8_t) v;
}

static inline void put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t) (v >> 24);
	p[1] = (uint8_t) (v >> 16);
	p[2] = (uint8_t) (v >> 8);
	p[3] = (uint8_t) v;
}


/*****************************************************************************
 *  DMA and SCSI backend helpers
 */

static int mvme327_dma_rw(struct mvme327_data *d, struct cpu *cpu,
	uint32_t paddr, uint8_t *buf, size_t len, int writeflag)
{
	if (len == 0)
		return 1;
	if (d->cb.dma_rw != NULL)
		return d->cb.dma_rw(d->cb.extra, paddr, buf, len, writeflag);
	if (cpu == NULL && d->machine != NULL && d->machine->ncpus > 0)
		cpu = d->machine->cpus[0];
	if (cpu == NULL)
		return 0;

	/*  memory_rw() cannot cross a memory block boundary in one call,
	    so split DMA transfers at 4 KB page boundaries:  */
	while (len > 0) {
		size_t chunk = 4096U - (paddr & 4095U);
		if (chunk > len)
			chunk = len;
		if (!cpu->memory_rw(cpu, cpu->mem, paddr, buf, chunk,
		    writeflag, PHYSICAL | NO_EXCEPTIONS))
			return 0;
		paddr += (uint32_t) chunk;
		buf += chunk;
		len -= chunk;
	}
	return 1;
}

static int mvme327_target_exists(struct mvme327_data *d, int target)
{
	if (target < 0 || target > 7 || target == d->host_id)
		return 0;
	if (d->cb.scsi_exist != NULL)
		return d->cb.scsi_exist(d->cb.extra, target);
	if (d->machine == NULL)
		return 0;
	return diskimage_exist(d->machine, target, DISKIMAGE_SCSI);
}

static int mvme327_run_scsi(struct mvme327_data *d, struct cpu *cpu,
	int target, struct scsi_transfer *xfer)
{
	if (d->cb.scsi_cmd != NULL)
		return d->cb.scsi_cmd(d->cb.extra, target, xfer);
	if (cpu == NULL && d->machine != NULL && d->machine->ncpus > 0)
		cpu = d->machine->cpus[0];
	return diskimage_scsicommand(cpu, target, DISKIMAGE_SCSI, xfer);
}


/*****************************************************************************
 *  VMEbus interrupt queue
 */

static void mvme327_irq_push(struct mvme327_data *d, int level, uint8_t vec)
{
	struct mvme327_irq_queue *q;

	if (level < 1 || level > 7)
		return;
	q = &d->irq_q[level];
	if (q->count < MVME327_IRQ_QUEUE_LEN) {
		unsigned int tail = (q->head + q->count) % MVME327_IRQ_QUEUE_LEN;
		q->vec[tail] = vec;
		q->count++;
	}
	if (!q->asserted) {
		q->asserted = true;
		if (d->cb.vme_irq_cb != NULL)
			d->cb.vme_irq_cb(d->cb.extra, level, 1);
	}
}

int dev_mvme327_vme_iack(struct mvme327_data *d, int level)
{
	struct mvme327_irq_queue *q;
	uint8_t vec;

	if (d == NULL || level < 1 || level > 7)
		return -1;
	q = &d->irq_q[level];
	if (q->count == 0)
		return -1;

	vec = q->vec[q->head];
	q->head = (q->head + 1) % MVME327_IRQ_QUEUE_LEN;
	q->count--;

	if (q->count == 0 && q->asserted) {
		q->asserted = false;
		if (d->cb.vme_irq_cb != NULL)
			d->cb.vme_irq_cb(d->cb.extra, level, 0);
	}
	return vec;
}

static void mvme327_irq_clear_all(struct mvme327_data *d)
{
	int lvl;

	for (lvl = 1; lvl <= 7; lvl++) {
		bool was = d->irq_q[lvl].asserted;
		memset(&d->irq_q[lvl], 0, sizeof(d->irq_q[lvl]));
		if (was && d->cb.vme_irq_cb != NULL)
			d->cb.vme_irq_cb(d->cb.extra, lvl, 0);
	}
}


/*****************************************************************************
 *  Scatter/gather and flat DMA data transfer
 */

static uint32_t mvme327_xfer_data(struct mvme327_data *d, struct cpu *cpu,
	bool is_sg, uint16_t sg_count, uint32_t dataptr, uint32_t datalen,
	uint8_t *buf, uint32_t buf_len, int writeflag)
{
	uint32_t total = buf_len < datalen ? buf_len : datalen;
	uint32_t cur = 0;
	uint16_t i;

	if (total == 0)
		return 0;

	if (!is_sg) {
		if (!mvme327_dma_rw(d, cpu, dataptr, buf, total, writeflag))
			return 0;
		return total;
	}

	for (i = 0; i < sg_count && cur < total; i++) {
		uint8_t sg_raw[8];
		uint32_t seg_addr, seg_len, chunk;

		if (!mvme327_dma_rw(d, cpu, dataptr + (uint32_t) i * 8,
		    sg_raw, sizeof(sg_raw), MEM_READ))
			break;
		seg_addr = get_be32(sg_raw + 0);
		seg_len = get_be32(sg_raw + 4);
		if (seg_len == 0)
			continue;
		chunk = total - cur;
		if (chunk > seg_len)
			chunk = seg_len;
		if (!mvme327_dma_rw(d, cpu, seg_addr, buf + cur, chunk,
		    writeflag))
			break;
		cur += chunk;
	}
	return cur;
}


/*****************************************************************************
 *  BPP packet execution
 */

static void mvme327_exec_inquiry(struct mvme327_data *d, struct cpu *cpu,
	int target, int lun, uint32_t dataptr, uint32_t datalen,
	uint8_t *sts_error, uint32_t *actual_xfer)
{
	struct scsi_transfer *xfer;
	uint8_t cdb[6];
	uint32_t n;

	if (!mvme327_target_exists(d, target)) {
		*sts_error = MVME327_ERR_SELECT_TIMEOUT;
		*actual_xfer = 0;
		return;
	}

	if (lun != 0) {
		uint8_t no_lun[36];
		memset(no_lun, 0, sizeof(no_lun));
		no_lun[0] = 0x7f;	/*  qualifier 3, no device  */
		n = datalen < sizeof(no_lun) ? datalen : (uint32_t) sizeof(no_lun);
		mvme327_dma_rw(d, cpu, dataptr, no_lun, n, MEM_WRITE);
		*sts_error = MVME327_ERR_OK;
		*actual_xfer = n;
		return;
	}

	memset(cdb, 0, sizeof(cdb));
	cdb[0] = SCSICMD_INQUIRY;
	cdb[4] = datalen > 255 ? 255 : (uint8_t) datalen;

	xfer = scsi_transfer_alloc();
	scsi_transfer_allocbuf(&xfer->cmd_len, &xfer->cmd, sizeof(cdb), 0);
	memcpy(xfer->cmd, cdb, sizeof(cdb));

	mvme327_run_scsi(d, cpu, target, xfer);

	n = (uint32_t) xfer->data_in_len;
	if (n > datalen)
		n = datalen;
	if (n > 0 && xfer->data_in != NULL)
		mvme327_dma_rw(d, cpu, dataptr, xfer->data_in, n, MEM_WRITE);

	*sts_error = MVME327_ERR_OK;
	*actual_xfer = n;
	scsi_transfer_free(xfer);
}

static void mvme327_exec_scsi_pkt(struct mvme327_data *d, struct cpu *cpu,
	int target, int lun, uint32_t scsi_pa, uint16_t sg_count,
	uint8_t *sts_error, uint32_t *actual_xfer)
{
	uint8_t scsi[VSBIC_SCSI_SIZE];
	uint16_t ctrl;
	uint8_t cmdlen;
	uint32_t datalen, dataptr;
	bool is_sg;
	struct scsi_transfer *xfer;
	int res;
	uint32_t xfer_done = 0;
	uint8_t scsi_status = 0x00;

	if (!mvme327_dma_rw(d, cpu, scsi_pa, scsi, sizeof(scsi), MEM_READ)) {
		*sts_error = MVME327_ERR_INVALID_CMD;
		*actual_xfer = 0;
		return;
	}

	if (!mvme327_target_exists(d, target)) {
		*sts_error = MVME327_ERR_SELECT_TIMEOUT;
		*actual_xfer = 0;
		return;
	}

	ctrl = get_be16(scsi + 0x04);
	cmdlen = scsi[0x06];
	if (cmdlen == 0 || cmdlen > 12)
		cmdlen = 6;
	datalen = get_be32(scsi + 0x14);
	dataptr = get_be32(scsi + 0x18);
	is_sg = (ctrl & MVME327_SCSI_CTRL_SG) != 0;

	/*  Handle non-zero LUNs cleanly per SCSI-2:  */
	if (lun != 0) {
		if (scsi[0x08] == SCSICMD_INQUIRY) {
			uint8_t no_lun[36];
			memset(no_lun, 0, sizeof(no_lun));
			no_lun[0] = 0x7f;
			xfer_done = mvme327_xfer_data(d, cpu, is_sg, sg_count,
			    dataptr, datalen, no_lun, sizeof(no_lun),
			    MEM_WRITE);
			scsi_status = 0x00;
		} else if (scsi[0x08] == SCSICMD_REQUEST_SENSE) {
			uint8_t sense[18];
			memset(sense, 0, sizeof(sense));
			sense[0] = 0x70;	/*  current error  */
			sense[2] = 0x05;	/*  ILLEGAL REQUEST  */
			sense[7] = 10;
			sense[12] = 0x25;	/*  LUN NOT SUPPORTED  */
			xfer_done = mvme327_xfer_data(d, cpu, is_sg, sg_count,
			    dataptr, datalen, sense, sizeof(sense), MEM_WRITE);
			scsi_status = 0x00;
		} else {
			scsi_status = 0x02;	/*  CHECK CONDITION  */
			xfer_done = 0;
		}
		scsi[0x1c] = scsi_status;
		mvme327_dma_rw(d, cpu, scsi_pa + 0x1c, &scsi[0x1c], 1,
		    MEM_WRITE);
		*sts_error = MVME327_ERR_OK;
		*actual_xfer = xfer_done;
		return;
	}

	xfer = scsi_transfer_alloc();
	scsi_transfer_allocbuf(&xfer->cmd_len, &xfer->cmd, cmdlen, 0);
	memcpy(xfer->cmd, scsi + 0x08, cmdlen);

	/*  Pass internal message-out bytes (e.g. IDENTIFY) if provided:  */
	if (scsi[0x1f] == 0x00) {
		uint16_t molen = get_be16(scsi + 0x2c);
		if (molen > 0 && molen <= 6) {
			scsi_transfer_allocbuf(&xfer->msg_out_len,
			    &xfer->msg_out, molen, 0);
			memcpy(xfer->msg_out, scsi + 0x32, molen);
		}
	}

	res = mvme327_run_scsi(d, cpu, target, xfer);

	if (res == 2 && xfer->data_out_len > 0) {
		/*  DATA OUT phase: DMA from guest RAM and commit command:  */
		if (xfer->data_out == NULL)
			scsi_transfer_allocbuf(&xfer->data_out_len,
			    &xfer->data_out, xfer->data_out_len, 0);
		xfer_done = mvme327_xfer_data(d, cpu, is_sg, sg_count,
		    dataptr, datalen, xfer->data_out,
		    (uint32_t) xfer->data_out_len, MEM_READ);
		xfer->data_out_offset = xfer_done;
		res = mvme327_run_scsi(d, cpu, target, xfer);
	} else if (res == 1 && xfer->data_in_len > 0 && xfer->data_in != NULL) {
		/*  DATA IN phase: DMA to guest RAM:  */
		xfer_done = mvme327_xfer_data(d, cpu, is_sg, sg_count,
		    dataptr, datalen, xfer->data_in,
		    (uint32_t) xfer->data_in_len, MEM_WRITE);
	}

	if (xfer->status != NULL && xfer->status_len > 0)
		scsi_status = xfer->status[0];

	scsi[0x1c] = scsi_status;
	if (xfer->msg_in != NULL && xfer->msg_in_len > 0) {
		size_t milen = xfer->msg_in_len > 6 ? 6 : xfer->msg_in_len;
		put_be16(scsi + 0x20, (uint16_t) milen);
		memcpy(scsi + 0x26, xfer->msg_in, milen);
		mvme327_dma_rw(d, cpu, scsi_pa + 0x1c, scsi + 0x1c,
		    0x10, MEM_WRITE);
	} else {
		mvme327_dma_rw(d, cpu, scsi_pa + 0x1c, &scsi[0x1c], 1,
		    MEM_WRITE);
	}

	*sts_error = MVME327_ERR_OK;
	*actual_xfer = xfer_done;
	scsi_transfer_free(xfer);
}

static void mvme327_exec_rw(struct mvme327_data *d, struct cpu *cpu,
	int target, int lun, bool is_write, uint32_t lba, uint32_t dataptr,
	uint32_t nblocks, uint8_t *sts_error, uint32_t *actual_xfer)
{
	struct scsi_transfer *xfer;
	uint32_t datalen;
	int res;

	*actual_xfer = 0;
	if (!mvme327_target_exists(d, target) || lun != 0) {
		*sts_error = MVME327_ERR_SELECT_TIMEOUT;
		return;
	}
	if (nblocks == 0) {
		*sts_error = MVME327_ERR_OK;
		return;
	}
	if (nblocks > 0xffffU) {
		*sts_error = MVME327_ERR_INVALID_CMD;
		return;
	}

	datalen = nblocks * 512U;
	xfer = scsi_transfer_alloc();
	scsi_transfer_allocbuf(&xfer->cmd_len, &xfer->cmd, 10, 0);
	xfer->cmd[0] = is_write ? SCSICMD_WRITE_10 : SCSICMD_READ_10;
	xfer->cmd[2] = (uint8_t) (lba >> 24);
	xfer->cmd[3] = (uint8_t) (lba >> 16);
	xfer->cmd[4] = (uint8_t) (lba >> 8);
	xfer->cmd[5] = (uint8_t) lba;
	xfer->cmd[7] = (uint8_t) (nblocks >> 8);
	xfer->cmd[8] = (uint8_t) nblocks;

	res = mvme327_run_scsi(d, cpu, target, xfer);
	if (is_write && res == 2 && xfer->data_out_len > 0) {
		if (xfer->data_out == NULL)
			scsi_transfer_allocbuf(&xfer->data_out_len,
			    &xfer->data_out, xfer->data_out_len, 0);
		*actual_xfer = mvme327_xfer_data(d, cpu, false, 0,
		    dataptr, datalen, xfer->data_out,
		    (uint32_t) xfer->data_out_len, MEM_READ);
		xfer->data_out_offset = *actual_xfer;
		res = mvme327_run_scsi(d, cpu, target, xfer);
	} else if (!is_write && res == 1 && xfer->data_in_len > 0 &&
	    xfer->data_in != NULL) {
		*actual_xfer = mvme327_xfer_data(d, cpu, false, 0,
		    dataptr, datalen, xfer->data_in,
		    (uint32_t) xfer->data_in_len, MEM_WRITE);
	}

	if (xfer->status != NULL && xfer->status_len > 0 &&
	    xfer->status[0] != 0)
		*sts_error = MVME327_ERR_INVALID_CMD;
	else
		*sts_error = MVME327_ERR_OK;
	scsi_transfer_free(xfer);
}

static void mvme327_exec_pkt(struct mvme327_data *d, struct cpu *cpu,
	uint32_t pkt_pa)
{
	uint8_t pkt[VSBIC_PKT_SIZE];
	uint8_t cmd, device, unit;
	int target, lun;
	uint8_t sts_error = MVME327_ERR_OK;
	uint16_t sts_status = 0;
	uint32_t actual_xfer = 0;

	if (!mvme327_dma_rw(d, cpu, pkt_pa, pkt, sizeof(pkt), MEM_READ))
		return;

	cmd = pkt[0x00];
	device = pkt[0x02];
	unit = pkt[0x03];
	target = (unit >> 4) & 0x07;
	lun = unit & 0x07;

	/*  Clear status area (0x1c..0x2f):  */
	memset(pkt + 0x1c, 0, sizeof(pkt) - 0x1c);

	switch (cmd) {
	case MVME327_PKT_BPP_TEST:
	case MVME327_PKT_SELF_TEST:
	case MVME327_PKT_RESET:
	case MVME327_PKT_SET_SCSI_ADDR:
	case MVME327_PKT_OPEN:
		sts_error = MVME327_ERR_OK;
		break;

	case MVME327_PKT_GET_CONFIG:
		if (device != MVME327_DEV_SCSI ||
		    !mvme327_target_exists(d, target) || lun != 0) {
			sts_error = MVME327_ERR_SELECT_TIMEOUT;
		} else {
			uint8_t cfg[36];
			uint32_t dataptr = get_be32(pkt + 0x0c);
			memset(cfg, 0, sizeof(cfg));
			cfg[0x00] = 0x0f;	/*  SCSI direct-access  */
			cfg[0x01] = 0x02;	/*  disk  */
			cfg[0x02] = 1;		/*  heads  */
			put_be32(cfg + 0x04, 1024);	/*  cylinders  */
			put_be16(cfg + 0x08, 512);	/*  bytes/sector  */
			cfg[0x0c] = 32;		/*  sectors/track  */
			mvme327_dma_rw(d, cpu, dataptr, cfg, sizeof(cfg),
			    MEM_WRITE);
			actual_xfer = sizeof(cfg);
			sts_error = MVME327_ERR_OK;
		}
		break;

	case MVME327_PKT_CONFIG:
		if (device != MVME327_DEV_SCSI ||
		    !mvme327_target_exists(d, target) || lun != 0)
			sts_error = MVME327_ERR_SELECT_TIMEOUT;
		else
			sts_error = MVME327_ERR_OK;
		break;

	case MVME327_PKT_READ:
	case MVME327_PKT_WRITE:
		if (device != MVME327_DEV_SCSI) {
			sts_error = MVME327_ERR_SELECT_TIMEOUT;
		} else {
			uint32_t lba = get_be32(pkt + 0x08);
			uint32_t dataptr = get_be32(pkt + 0x0c);
			uint32_t nblocks = get_be32(pkt + 0x10);
			mvme327_exec_rw(d, cpu, target, lun,
			    cmd == MVME327_PKT_WRITE, lba, dataptr, nblocks,
			    &sts_error, &actual_xfer);
		}
		break;

	case MVME327_PKT_INQUIRY: {
		uint32_t dataptr = get_be32(pkt + 0x0c);
		uint32_t datalen = ((uint32_t) get_be16(pkt + 0x18) << 16) |
		    get_be16(pkt + 0x1a);
		if (device != MVME327_DEV_SCSI) {
			sts_error = MVME327_ERR_SELECT_TIMEOUT;
		} else {
			mvme327_exec_inquiry(d, cpu, target, lun,
			    dataptr, datalen, &sts_error, &actual_xfer);
		}
		break;
	}

	case MVME327_PKT_SCSI: {
		uint32_t scsi_pa = get_be32(pkt + 0x08);
		uint16_t sg_count = get_be16(pkt + 0x14);
		if (device != MVME327_DEV_SCSI) {
			sts_error = MVME327_ERR_SELECT_TIMEOUT;
		} else {
			mvme327_exec_scsi_pkt(d, cpu, target, lun,
			    scsi_pa, sg_count, &sts_error, &actual_xfer);
		}
		break;
	}

	default:
		debugmsg(d->subsys, "pkt", VERBOSITY_WARNING,
		    "unhandled BPP packet cmd=0x%02x dev=0x%02x unit=0x%02x",
		    cmd, device, unit);
		sts_error = MVME327_ERR_INVALID_CMD;
		break;
	}

	pkt[0x1c] = sts_error;
	pkt[0x1d] = MVME327_ERR_OK;
	put_be16(pkt + 0x1e, sts_status);
	put_be16(pkt + 0x26, (uint16_t) (actual_xfer >> 16));
	put_be16(pkt + 0x28, (uint16_t) (actual_xfer & 0xffff));

	mvme327_dma_rw(d, cpu, pkt_pa + 0x1c, pkt + 0x1c,
	    sizeof(pkt) - 0x1c, MEM_WRITE);
}


/*****************************************************************************
 *  BPP CSR commands and channel draining
 */

static void mvme327_channel_create(struct mvme327_data *d, struct cpu *cpu)
{
	uint8_t chbuf[BPP_CHANNEL_SIZE];
	int i, slot = -1;
	struct mvme327_channel *ch;
	uint8_t reply[2];

	for (i = 0; i < MVME327_MAX_CHANNELS; i++) {
		if (!d->channels[i].valid) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		d->csr_status = MVME327_STATUS_NO_MORE_CH;
		return;
	}

	if (!mvme327_dma_rw(d, cpu, d->csr_addr, chbuf, sizeof(chbuf),
	    MEM_READ)) {
		d->csr_status = MVME327_STATUS_INVALID_CMD;
		return;
	}

	ch = &d->channels[slot];
	memset(ch, 0, sizeof(*ch));
	ch->valid = true;
	ch->ch_pa = d->csr_addr;
	ch->cmd_head = get_be32(chbuf + 0x00);
	ch->status_tail = get_be32(chbuf + 0x0c);
	ch->ipl = chbuf[0x10] & 0x07;
	ch->ivec = chbuf[0x11];
	ch->priority = chbuf[0x12];
	ch->addrmod = chbuf[0x13];
	ch->num = (uint8_t) slot;
	ch->buswidth = chbuf[0x16];

	/*  Write ch_num (+0x14) and ch_valid (+0x15) back to host RAM:  */
	reply[0] = ch->num;
	reply[1] = 1;
	mvme327_dma_rw(d, cpu, ch->ch_pa + 0x14, reply, sizeof(reply),
	    MEM_WRITE);

	d->csr_status = MVME327_STATUS_OK;
	debugmsg(d->subsys, "bpp", VERBOSITY_DEBUG,
	    "channel %d created at 0x%08x (ipl=%u vec=0x%02x prio=%u)",
	    slot, ch->ch_pa, ch->ipl, ch->ivec, ch->priority);
}

static void mvme327_channel_delete(struct mvme327_data *d, struct cpu *cpu)
{
	int i;

	for (i = 0; i < MVME327_MAX_CHANNELS; i++) {
		if (d->channels[i].valid &&
		    d->channels[i].ch_pa == d->csr_addr) {
			uint8_t zero = 0;
			mvme327_dma_rw(d, cpu, d->channels[i].ch_pa + 0x15,
			    &zero, 1, MEM_WRITE);
			memset(&d->channels[i], 0, sizeof(d->channels[i]));
			d->csr_status = MVME327_STATUS_OK;
			return;
		}
	}
	d->csr_status = MVME327_STATUS_NO_SUCH_CH;
}

static void mvme327_drain_channel(struct mvme327_data *d, struct cpu *cpu,
	struct mvme327_channel *ch)
{
	int count;

	for (count = 0; count < MVME327_MAX_DRAIN_PER_CH; count++) {
		uint8_t env[BPP_ENVELOPE_SIZE];
		uint8_t st_env[BPP_ENVELOPE_SIZE];
		uint8_t tmp4[4];
		uint8_t zero = 0;
		uint32_t env_link, pkt_pa, consumed_env;

		if (!mvme327_dma_rw(d, cpu, ch->cmd_head, env, sizeof(env),
		    MEM_READ))
			break;

		/*  env_valid == 0 means NULL sentinel (pipe empty):  */
		if (env[0x08] == 0)
			break;

		env_link = get_be32(env + 0x00);
		pkt_pa = get_be32(env + 0x04);
		consumed_env = ch->cmd_head;

		/*  Advance cmd_head past consumed envelope:  */
		ch->cmd_head = env_link;
		put_be32(tmp4, ch->cmd_head);
		mvme327_dma_rw(d, cpu, ch->ch_pa + 0x00, tmp4, 4, MEM_WRITE);

		/*  Execute the command packet:  */
		mvme327_exec_pkt(d, cpu, pkt_pa);

		/*
		 *  Return completion on the status pipe, recycling
		 *  consumed_env as the new NULL sentinel on the status pipe:
		 *    1. Mark consumed_env invalid (new status NULL sentinel).
		 *    2. Populate old status_tail with link=consumed_env,
		 *       pkt=pkt_pa, valid=1.
		 *    3. Advance status_tail = consumed_env.
		 */
		mvme327_dma_rw(d, cpu, consumed_env + 0x08, &zero, 1,
		    MEM_WRITE);

		memset(st_env, 0, sizeof(st_env));
		put_be32(st_env + 0x00, consumed_env);
		put_be32(st_env + 0x04, pkt_pa);
		st_env[0x08] = 1;
		mvme327_dma_rw(d, cpu, ch->status_tail, st_env,
		    sizeof(st_env), MEM_WRITE);

		ch->status_tail = consumed_env;
		put_be32(tmp4, ch->status_tail);
		mvme327_dma_rw(d, cpu, ch->ch_pa + 0x0c, tmp4, 4, MEM_WRITE);

		if (ch->ipl != 0)
			mvme327_irq_push(d, ch->ipl, ch->ivec);
	}
}

static void mvme327_handle_attention(struct mvme327_data *d, struct cpu *cpu)
{
	int order[MVME327_MAX_CHANNELS];
	int n_valid = 0;
	int i, j;

	/*  1. Service CSR TAS handshake if active:  */
	if (d->csr_tas & MVME327_TAS_COMMAND_COMPLETE) {
		d->csr_tas = 0;
	} else if ((d->csr_tas & MVME327_TAS_VALID_COMMAND) &&
	    !(d->csr_tas & MVME327_TAS_VALID_STATUS)) {
		uint16_t cmd = d->csr_tas & MVME327_TAS_COMMAND_MASK;
		switch (cmd) {
		case MVME327_CMD_CHANNEL_CREATE:
			mvme327_channel_create(d, cpu);
			break;
		case MVME327_CMD_CHANNEL_DELETE:
			mvme327_channel_delete(d, cpu);
			break;
		default:
			d->csr_status = MVME327_STATUS_INVALID_CMD;
			break;
		}
		d->csr_tas |= MVME327_TAS_VALID_STATUS;
	}

	/*  2. Drain all valid BPP channels in priority order (0 = highest):  */
	for (i = 0; i < MVME327_MAX_CHANNELS; i++) {
		if (d->channels[i].valid)
			order[n_valid++] = i;
	}
	for (i = 1; i < n_valid; i++) {
		int key = order[i];
		j = i - 1;
		while (j >= 0 && d->channels[order[j]].priority >
		    d->channels[key].priority) {
			order[j + 1] = order[j];
			j--;
		}
		order[j + 1] = key;
	}
	for (i = 0; i < n_valid; i++)
		mvme327_drain_channel(d, cpu, &d->channels[order[i]]);
}


/*****************************************************************************
 *  CSR register byte-level access (big-endian, supports 8/16/32-bit cycles)
 */

static uint8_t mvme327_csr_read_byte(struct mvme327_data *d, uint32_t off)
{
	switch (off) {
	case 0x00: return (uint8_t) (d->csr_addr >> 24);
	case 0x01: return (uint8_t) (d->csr_addr >> 16);
	case 0x02: return (uint8_t) (d->csr_addr >> 8);
	case 0x03: return (uint8_t) d->csr_addr;
	case 0x04: return d->csr_addr_mod;
	case 0x05: return d->csr_data_width;
	case 0x06: return (uint8_t) (d->csr_control >> 8);
	case 0x07: return (uint8_t) d->csr_control;
	case 0x08: return d->csr_status;
	case 0x09: return d->csr_diag;
	case 0x0e: return (uint8_t) (d->csr_tas >> 8);
	case 0x0f: return (uint8_t) d->csr_tas;
	case MVME327_CSR_ID:
		return d->host_id & 0x07;
	default:
		return 0;
	}
}

static void mvme327_csr_write_byte(struct mvme327_data *d, uint32_t off,
	uint8_t val, bool *want_attention, bool *want_reset_on,
	bool *want_reset_off)
{
	switch (off) {
	case 0x00:
		d->csr_addr = (d->csr_addr & 0x00ffffffU) |
		    ((uint32_t) val << 24);
		break;
	case 0x01:
		d->csr_addr = (d->csr_addr & 0xff00ffffU) |
		    ((uint32_t) val << 16);
		break;
	case 0x02:
		d->csr_addr = (d->csr_addr & 0xffff00ffU) |
		    ((uint32_t) val << 8);
		break;
	case 0x03:
		d->csr_addr = (d->csr_addr & 0xffffff00U) | val;
		break;
	case 0x04:
		d->csr_addr_mod = val;
		break;
	case 0x05:
		d->csr_data_width = val;
		break;
	case 0x06: {
		uint16_t old_ctrl = d->csr_control;
		uint16_t new_hi = (uint16_t) val << 8;
		/*  CSR_BUSY is read-only; preserve other rw bits:  */
		d->csr_control = (d->csr_control & (MVME327_CSR_BUSY | 0x00ff))
		    | (new_hi & (MVME327_CSR_RESET | MVME327_CSR_INHIBIT_SYSFAIL));
		if (new_hi & MVME327_CSR_RESET) {
			*want_reset_on = true;
		} else if (old_ctrl & MVME327_CSR_RESET) {
			*want_reset_off = true;
		}
		if (new_hi & MVME327_CSR_ATTENTION)
			*want_attention = true;
		break;
	}
	case 0x07:
		d->csr_control = (d->csr_control & 0xff00U) | val;
		break;
	case 0x08:
		d->csr_status = val;
		break;
	case 0x09:
		d->csr_diag = val;
		break;
	case 0x0e:
		d->csr_tas = (d->csr_tas & 0x00ffU) | ((uint16_t) val << 8);
		break;
	case 0x0f:
		d->csr_tas = (d->csr_tas & 0xff00U) | val;
		break;
	default:
		break;
	}
}

int dev_mvme327_csr_access(struct cpu *cpu, struct memory *mem,
	uint64_t relative_addr, unsigned char *data, size_t len,
	int writeflag, void *extra)
{
	struct mvme327_data *d = (struct mvme327_data *) extra;
	uint32_t off = (uint32_t) relative_addr;
	size_t i;

	(void) mem;

	if (d == NULL || off + len > MVME327_CSR_SIZE)
		return 0;

	if (writeflag == MEM_READ) {
		for (i = 0; i < len; i++)
			data[i] = mvme327_csr_read_byte(d, off + (uint32_t) i);
		return 1;
	}

	{
		bool want_attention = false;
		bool want_reset_on = false;
		bool want_reset_off = false;

		for (i = 0; i < len; i++)
			mvme327_csr_write_byte(d, off + (uint32_t) i, data[i],
			    &want_attention, &want_reset_on, &want_reset_off);

		if (want_reset_on) {
			dev_mvme327_reset(d);
			d->csr_control |= MVME327_CSR_RESET | MVME327_CSR_BUSY;
		} else if (want_reset_off) {
			d->csr_control &=
			    ~(MVME327_CSR_RESET | MVME327_CSR_BUSY);
		}
		if (want_attention && !(d->csr_control & MVME327_CSR_RESET))
			mvme327_handle_attention(d, cpu);
	}

	return 1;
}


/*****************************************************************************
 *  Lifecycle
 */

void dev_mvme327_reset(struct mvme327_data *d)
{
	if (d == NULL)
		return;
	d->csr_addr = 0;
	d->csr_addr_mod = 0;
	d->csr_data_width = 0;
	d->csr_control = 0;
	d->csr_status = MVME327_STATUS_OK;
	d->csr_diag = 0;
	d->csr_tas = 0;
	memset(d->channels, 0, sizeof(d->channels));
	mvme327_irq_clear_all(d);
}

struct mvme327_data *dev_mvme327_create(struct machine *machine,
	uint8_t host_id, const struct mvme327_callbacks *cb)
{
	struct mvme327_data *d;

	CHECK_ALLOCATION(d = (struct mvme327_data *) calloc(1, sizeof(*d)));
	d->machine = machine;
	d->subsys = debugmsg_register_subsystem("mvme327");
	d->host_id = host_id & 0x07;
	if (cb != NULL)
		d->cb = *cb;

	dev_mvme327_reset(d);
	return d;
}

void dev_mvme327_destroy(struct mvme327_data *d)
{
	if (d == NULL)
		return;
	mvme327_irq_clear_all(d);
	free(d);
}
