/*
 *  Copyright (C) 2021  Anders Gavare.  All rights reserved.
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
 *  COMMENT: Fujitsu MB89352 SCSI Protocol Controller (SPC)
 *
 *  Based on looking at openbsd/sys/arch/luna88k/stand/boot (the OpenBSD boot
 *  loader), and openbsd/sys/arch/luna88k/dev/mb89352* (the kernel), and
 *  matching their expectations.
 *
 *  TODO: Probably lots of details. Most likely, running anything other than
 *        OpenBSD/luna88k as a guest OS will trigger unimplemented code
 *        paths.
 *
 *  TODO: OpenBSD complains about
 *        probe(spc0:0:0): Check Condition (error 0) on opcode 0x0
 *        during bootup.
 */

#include <stdio.h>
#include <string.h>

#include "cpu.h"
#include "device.h"
#include "diskimage.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/mb89352reg.h"

#define	TICK_STEPS_SHIFT	14

#define MB89352_NREGS		0x10

const int MB89352_REGISTERS_LENGTH = MB89352_NREGS * 4;

const bool mb89352_abort_on_unimplemented_stuff = true;

static char *regname[16] = {
	"BDID", "SCTL", "SCMD", "TMOD", "INTS", "PSNS", "SSTS", "SERR",
	"PCTL", "MBC",  "DREG", "TEMP", "TCH",  "TCM",  "TCL",  "EXBF"
};


#define PH_BUS_FREE		4


struct mb89352_data {
	int			subsys;

	struct interrupt	irq;
	bool			irq_asserted;

	uint8_t			reg[MB89352_NREGS];
	uint8_t			sdgc;		// SPC Diagnostic Control (write to PSNS)
	
	int			target_offset;	// bus SCSI ID offset (addr2)
	int			target;		// target SCSI ID, e.g. 6
	int			phase;

	struct scsi_transfer	*xferp;
	size_t			transfer_count;
	size_t			transfer_bufpos;
};


void reg_debug(struct cpu* cpu, struct mb89352_data *d, int writeflag, int regnr, int data)
{
	if (!ENOUGH_VERBOSITY(d->subsys, VERBOSITY_DEBUG))
		return;

	if (writeflag == MEM_WRITE)
		debugmsg_cpu(cpu, d->subsys, "",
		    VERBOSITY_DEBUG, "WRITE to %s: 0x%02x", regname[regnr], data);
	else
		debugmsg_cpu(cpu, d->subsys, "",
		    VERBOSITY_DEBUG, "read from %s", regname[regnr]);
}			    


static void reassert_interrupts(struct mb89352_data *d)
{
	bool assert = d->reg[INTS] != 0;

	// TODO: BUS FREE interrupt enable: PCTL_BFINT_ENAB

	if (!(d->reg[SCTL] & SCTL_INTR_ENAB))
		assert = false;
	if (d->reg[SCTL] & SCTL_DISABLE)
		assert = false;

	if (assert && !d->irq_asserted)
		INTERRUPT_ASSERT(d->irq);
	else if (!assert && d->irq_asserted)
		INTERRUPT_DEASSERT(d->irq);

	d->irq_asserted = assert;
}


static void reset_controller(struct mb89352_data *d)
{
	if (d->xferp != NULL) {
		scsi_transfer_free(d->xferp);
		d->xferp = NULL;
	}

	memset(d->reg, 0, sizeof(d->reg));
	d->sdgc = 0;

	d->reg[BDID] = 7;
	d->reg[SCTL] = SCTL_DISABLE;
	d->target = -1;
	d->phase = PH_BUS_FREE;
	d->transfer_count = 0;
	d->transfer_bufpos = 0;
}


DEVICE_TICK(mb89352)
{
	struct mb89352_data *d = (struct mb89352_data *) extra;
	reassert_interrupts(d);
}


static size_t mb89352_in_avail(struct mb89352_data *d)
{
	size_t len = 0;

	if (d->xferp == NULL)
		return 0;

	switch (d->phase) {
	case PH_DATAIN:
		len = d->xferp->data_in_len;
		break;
	case PH_STAT:
		len = d->xferp->status_len;
		break;
	case PH_MSGIN:
		len = d->xferp->msg_in_len;
		break;
	default:
		return 0;
	}

	if (d->transfer_bufpos >= len)
		return 0;
	return len - d->transfer_bufpos;
}


int mb89352_dreg_read(struct cpu* cpu, struct mb89352_data *d, int writeflag)
{
	int odata;

	if (d->xferp == NULL) {
		fatal_error_cpu(cpu, d->subsys, "",
	    	    "DREG: no ongoing transfer to read from?");
	    	return 0;
	}
	
	uint8_t *p = d->xferp->data_in;
	size_t len = d->xferp->data_in_len;
	
	switch (d->phase) {
	case PH_DATAIN:
		p = d->xferp->data_in;
		len = d->xferp->data_in_len;
		break;
	case PH_STAT:
		p = d->xferp->status;
		len = d->xferp->status_len;
		break;
	case PH_MSGIN:
		p = d->xferp->msg_in;
		len = d->xferp->msg_in_len;
		break;
	default:
		fatal_error_cpu(cpu, d->subsys, "",
	    	    "DREG: read in unimplemented phase %i", d->phase);
	    	return 0;
	}

	if (d->transfer_bufpos >= len) {
		fatal_error_cpu(cpu, d->subsys, "",
	    	    "DREG: read longer than buffer?");
	    	return 0;
	}

	odata = p[d->transfer_bufpos ++];

	debugmsg_cpu(cpu, d->subsys, "", VERBOSITY_DEBUG,
    	    "DREG read: 0x%02x", (int)odata);

	if (d->transfer_bufpos < len)
		return odata;

	debugmsg_cpu(cpu, d->subsys, "", VERBOSITY_DEBUG,
    	    "DREG read entire result completed.");

	d->reg[SSTS] &= ~SSTS_XFR;

	if (d->phase == PH_DATAIN)
		d->phase = PH_STAT;
	else if (d->phase == PH_STAT)
		d->phase = PH_MSGIN;
	else if (d->phase == PH_MSGIN)
		d->phase = PH_BUS_FREE;

	if (d->phase == PH_BUS_FREE) {
		d->reg[PSNS] &= ~(PSNS_BSY | PSNS_REQ | PSNS_ACK | PH_MASK);
		d->reg[SSTS] &= ~(SSTS_INITIATOR | SSTS_TARGET | SSTS_BUSY);
		d->reg[INTS] |= INTS_DISCON;
	} else {
		d->reg[PSNS] |= PSNS_REQ;
		d->reg[INTS] |= INTS_CMD_DONE;
	}

	return odata;
}


void mb89352_dreg_write(struct cpu* cpu, struct mb89352_data *d, int writeflag, int idata)
{
	if (d->xferp == NULL) {
		debugmsg_cpu(cpu, d->subsys, "",
		    mb89352_abort_on_unimplemented_stuff ? VERBOSITY_ERROR : VERBOSITY_WARNING,
	    	    "DREG: no ongoing transfer to write to?");
	    	return;
	}
	
	uint8_t *p = d->xferp->data_in;
	size_t len = d->xferp->data_in_len;
	
	switch (d->phase) {
	case PH_DATAOUT:
		p = d->xferp->data_out;
		len = d->xferp->data_out_len;
		break;
	case PH_CMD:
		p = d->xferp->cmd;
		len = d->xferp->cmd_len;
		break;
	case PH_MSGOUT:
		p = d->xferp->msg_out;
		len = d->xferp->msg_out_len;
		break;
	default:
		fatal_error_cpu(cpu, d->subsys, "",
	    	    "DREG: write in unimplemented phase %i", d->phase);
	    	return;
	}

	if (d->transfer_bufpos >= len) {
		fatal_error_cpu(cpu, d->subsys, "",
	    	    "DREG: write longer than buffer?");
	    	return;
	}

	p[d->transfer_bufpos ++] = idata;

	if (d->transfer_bufpos < len)
		return;

	debugmsg_cpu(cpu, d->subsys, "",
	    VERBOSITY_DEBUG,
    	    "%zu bytes written", d->transfer_bufpos);

	int res;

	switch (d->phase) {

	case PH_MSGOUT:
		d->reg[PSNS] &= ~PSNS_ATN;
		d->phase = PH_CMD;
		break;

	case PH_DATAOUT:
		res = diskimage_scsicommand(cpu,
	    	    d->target + d->target_offset, DISKIMAGE_SCSI, d->xferp);

		// TODO: How about failure results?
		d->phase = PH_STAT;
		break;

	case PH_CMD:
		res = diskimage_scsicommand(cpu,
	    	    d->target + d->target_offset, DISKIMAGE_SCSI, d->xferp);

		if (res == 2)
			d->phase = PH_DATAOUT;
		else if (d->xferp->data_in != NULL)
			d->phase = PH_DATAIN;
		else
			d->phase = PH_STAT;
		break;

	default:
		fatal_error_cpu(cpu, d->subsys, "",
	    	    "DREG write: UNIMPLEMENTED PHASE %i", d->phase);
	}
	
	d->reg[PSNS] |= PSNS_REQ;
	d->reg[SSTS] &= ~SSTS_XFR;
	d->reg[INTS] |= INTS_CMD_DONE;
}


DEVICE_ACCESS(mb89352)
{
	struct mb89352_data *d = (struct mb89352_data *) extra;
	uint64_t idata = 0, odata = 0;

	if (len != 1) {
		debugmsg_cpu(cpu, d->subsys, "",
		    mb89352_abort_on_unimplemented_stuff ? VERBOSITY_ERROR : VERBOSITY_WARNING,
	    	    "unimplemented LEN: %zu-bit access, address 0x%x: 0x%x",
	    	    len * 8,
	    	    (int) relative_addr, (int) idata);

		if (mb89352_abort_on_unimplemented_stuff) {
			fatal_error_cpu_halt(cpu);
			return 0;
		}
	}

	int regnr = (relative_addr >> 2) & (MB89352_NREGS - 1);

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);
	else
		odata = d->reg[regnr];

	reg_debug(cpu, d, writeflag, regnr, idata);

	switch (regnr) {

	case BDID:
		if (writeflag == MEM_WRITE) {
			d->reg[BDID] = idata;
			if (idata != 7)
				debugmsg_cpu(cpu, d->subsys, "",
				    VERBOSITY_INFO, "unimplemented BDID value: 0x%x",
			    	    (int) idata);
		} else {
			odata = (1 << d->reg[BDID]);
		}
		break;

	case SCTL:
		if (writeflag == MEM_WRITE) {
			d->reg[SCTL] = idata;

			if (idata & SCTL_DIAG)
				debugmsg_cpu(cpu, d->subsys, "",
				    VERBOSITY_ERROR,
			    	    "Diagnostics mode NOT IMPLEMENTED");

			if (idata & SCTL_CTRLRST) {
				debugmsg(d->subsys, "", VERBOSITY_INFO, "resetting controller");
				reset_controller(d);
			}
		}
		break;

	case SCMD:
		if (writeflag == MEM_WRITE) {
			d->reg[SCMD] = idata;

			if (idata & SCMD_RST) {
				d->reg[SSTS] |= SSTS_RST;
				d->reg[SSTS] &= ~(SSTS_TARGET | SSTS_INITIATOR | SSTS_BUSY | SSTS_XFR);
				d->reg[PSNS] = 0;
				d->phase = PH_BUS_FREE;
				d->target = -1;
				if (d->xferp != NULL) {
					scsi_transfer_free(d->xferp);
					d->xferp = NULL;
				}
				break;
			} else {
				d->reg[SSTS] &= ~SSTS_RST;
			}

			switch (idata & 0xe0) {

			case SCMD_BUS_REL:	// 0x00
				d->reg[SSTS] &= ~(SSTS_TARGET | SSTS_INITIATOR | SSTS_BUSY | SSTS_XFR);
				d->reg[PSNS] &= ~(PSNS_BSY | PSNS_REQ | PSNS_ACK | PSNS_SEL | PH_MASK);
				d->phase = PH_BUS_FREE;
				break;

			case SCMD_SELECT:	// 0x20
				// Select target in the temp register.
				{
					int bdid = d->reg[BDID] & 7;
					int target = 0;
					while (target < 8) {
						int m = 1 << target;
						if (d->reg[TEMP] & ~(1 << bdid) & m)
							break;
						target ++;
					}

					if (target >= 8 ||
					    !diskimage_exist(cpu->machine,
					    target + d->target_offset,
					    DISKIMAGE_SCSI)) {
						debugmsg_cpu(cpu, d->subsys, "",
						    VERBOSITY_DEBUG,
						    "selection timeout for target %i",
						    target);
						d->target = -1;
						d->phase = PH_BUS_FREE;
						d->reg[PSNS] &= ~(PSNS_BSY | PSNS_REQ | PSNS_ACK | PSNS_SEL | PH_MASK);
						d->reg[SSTS] &= ~(SSTS_INITIATOR | SSTS_TARGET | SSTS_BUSY | SSTS_XFR);
						d->reg[INTS] |= INTS_TIMEOUT;
						break;
					}

					debugmsg_cpu(cpu, d->subsys, "",
					    VERBOSITY_DEBUG,
					    "selecting target %i (disk id %i)",
					    target, target + d->target_offset);

					d->target = target;
					d->reg[INTS] |= INTS_CMD_DONE;
					d->phase = (d->reg[PSNS] & PSNS_ATN) ?
					    PH_MSGOUT : PH_CMD;
					d->reg[PSNS] = (d->reg[PSNS] & PSNS_ATN) |
					    PSNS_BSY | PSNS_REQ | (d->phase & PH_MASK);

					if (d->xferp != NULL)
						scsi_transfer_free(d->xferp);

					d->xferp = scsi_transfer_alloc();
					d->transfer_bufpos = 0;

					d->reg[SSTS] &= ~SSTS_TARGET;
					d->reg[SSTS] |= SSTS_INITIATOR | SSTS_BUSY;
				}
				break;

			case SCMD_RST_ATN:	// 0x40
				d->reg[PSNS] &= ~PSNS_ATN;
				if (d->phase == PH_MSGOUT) {
					d->phase = PH_CMD;
					d->reg[PSNS] |= PSNS_REQ;
				}
				break;

			case SCMD_SET_ATN:	// 0x60
				d->reg[PSNS] |= PSNS_ATN;
				break;

			case SCMD_XFR:		// 0x80
				{
					d->reg[SSTS] |= SSTS_XFR;
					d->phase = d->reg[PCTL] & 7;

					d->transfer_bufpos = 0;

					debugmsg_cpu(cpu, d->subsys, "",
					    VERBOSITY_DEBUG,
				    	    "Transfer command: phase %i, len %zu",
				    	    d->phase, d->transfer_count);

					if (d->xferp == NULL) {
						d->xferp = scsi_transfer_alloc();
					}

					switch (d->phase) {
					case PH_DATAOUT:
						scsi_transfer_allocbuf(&d->xferp->data_out_len,
						    &d->xferp->data_out, d->transfer_count, 0);
						d->xferp->data_out_offset = d->transfer_count;
						break;
					case PH_DATAIN:
						break;
					case PH_CMD:
						scsi_transfer_allocbuf(&d->xferp->cmd_len,
						    &d->xferp->cmd, d->transfer_count, 0);
						break;
					case PH_MSGOUT:
						scsi_transfer_allocbuf(&d->xferp->msg_out_len,
						    &d->xferp->msg_out, d->transfer_count, 0);
						break;
					case PH_STAT:
						break;
					case PH_MSGIN:
						break;
					default:
						debugmsg_cpu(cpu, d->subsys, "",
						    VERBOSITY_ERROR,
					    	    "Transfer command: unimplemented phase %i",
					    	    d->phase);
					}

					if (d->transfer_count == 0) {
						d->reg[SSTS] &= ~SSTS_XFR;
						d->reg[INTS] |= INTS_CMD_DONE;
					} else if ((d->sdgc & 0x20) || !(d->phase & 1)) {
						d->reg[INTS] |= INTS_CMD_DONE;
					}
				}
				break;

			case SCMD_XFR_PAUSE:	// 0xa0
				d->reg[SSTS] &= ~SSTS_XFR;
				d->reg[INTS] |= INTS_CMD_DONE;
				break;

			case SCMD_RST_ACK:	// 0xc0
				d->reg[PSNS] &= ~PSNS_ACK;
				if (d->phase == PH_BUS_FREE) {
					d->reg[SSTS] &= ~(SSTS_INITIATOR | SSTS_TARGET | SSTS_BUSY);
					d->reg[PSNS] &= ~(PSNS_BSY | PSNS_REQ);
				}
				break;

			case SCMD_SET_ACK:	// 0xe0
				d->reg[PSNS] |= PSNS_ACK;
				d->reg[PSNS] &= ~PSNS_REQ;
				break;
			}
		}
		break;

	case TMOD:
		if (writeflag == MEM_WRITE) {
			d->reg[regnr] = idata;
			if (idata != 0)
				debugmsg_cpu(cpu, d->subsys, "",
				    VERBOSITY_WARNING,
				    "unimplemented write to TMOD: 0x%02x",
			    	    (int) idata);
		}
		break;	

	case INTS:
		if (writeflag == MEM_WRITE) {
			int old = d->reg[INTS];
			d->reg[INTS] &= ~idata;
			if (old != d->reg[INTS])
				debugmsg_cpu(cpu, d->subsys, "",
				    VERBOSITY_INFO, "INTS: 0x%02x -> 0x%02x",
			    	    old, d->reg[INTS]);
		}
		break;	

	case PSNS:
		if (writeflag == MEM_WRITE) {
			/*  Write to offset 5 is SDGC (SPC Diagnostic Control).  */
			d->sdgc = idata;
			debugmsg_cpu(cpu, d->subsys, "",
			    VERBOSITY_DEBUG,
		    	    "write to SDGC: 0x%x", (int) idata);
			break;
		}

		odata &= ~7;
		odata |= d->phase & 7;
		break;

	case SSTS:
		if (writeflag == MEM_WRITE) {
			d->reg[regnr] = idata;
			debugmsg_cpu(cpu, d->subsys, "",
			    VERBOSITY_WARNING,
		    	    "unimplemented write to SSTS: 0x%x",
			    (int) idata);
		}

		if (d->transfer_count == 0)
			odata |= SSTS_TCZERO;
		else
			odata &= ~SSTS_TCZERO;

		odata &= ~(SSTS_DREG_FULL | SSTS_DREG_EMPTY | SSTS_BUSY);

		// Inbound phase: 8-byte FIFO is full only when at least 8 bytes
		// remain both in the transfer counter and in the target's phase buffer.
		if (d->phase & 1) {
			size_t avail = mb89352_in_avail(d);
			if (avail > d->transfer_count)
				avail = d->transfer_count;
			if (avail == 0)
				odata |= SSTS_DREG_EMPTY;
			else if (avail >= 8)
				odata |= SSTS_DREG_FULL;
		}

		// Outbound phase, then the dreg is always empty.
		if (!(d->phase & 1)) {
			odata |= SSTS_DREG_EMPTY;
		}

		if ((d->reg[SSTS] & SSTS_XFR) && d->transfer_count > 0)
			odata |= SSTS_BUSY;
		break;

	case SERR:
		if (writeflag == MEM_WRITE) {
			d->reg[regnr] = idata;
			debugmsg_cpu(cpu, d->subsys, "",
			    VERBOSITY_WARNING,
		    	    "unimplemented write to SERR: 0x%x",
			    (int) idata);
		}
		break;

	case PCTL:
		if (writeflag == MEM_WRITE) {
			d->reg[regnr] = idata;
			if (idata & 0x78)
				debugmsg_cpu(cpu, d->subsys, "",
				    VERBOSITY_WARNING,
			    	    "write to read-only bits of PCTL ignored: 0x%x",
				    (int) idata);
			d->reg[regnr] &= 0x87;
		}
		break;

	case MBC:
		if (writeflag == MEM_WRITE) {
			debugmsg_cpu(cpu, d->subsys, "",
			    VERBOSITY_WARNING,
		    	    "write to read-only MBC ignored: 0x%x",
			    (int) idata);
		}
		break;

	case DREG:
		if (d->transfer_count == 0) {
			debugmsg_cpu(cpu, d->subsys, "",
			    VERBOSITY_WARNING,
		    	    "DREG %s, but transfer count = 0!",
		    	    writeflag == MEM_WRITE ? "WRITE" : "READ");
		} else {
			d->transfer_count --;

			if (writeflag == MEM_WRITE)
				mb89352_dreg_write(cpu, d, writeflag, idata);
			else
				odata = mb89352_dreg_read(cpu, d, writeflag);
		}
		break;

	case TEMP:
		if (writeflag == MEM_WRITE)
			d->reg[regnr] = idata;
		break;

	case TCH:
	case TCM:
	case TCL:
		if (writeflag == MEM_WRITE) {
			d->reg[regnr] = idata;

			// Update d->transfer_count to be in sync with the registers.
			d->transfer_count = (d->reg[TCH] << 16) + (d->reg[TCM] << 8) + d->reg[TCL];
		} else {
			d->reg[TCH] = d->transfer_count >> 16;
			d->reg[TCM] = d->transfer_count >> 8;
			d->reg[TCL] = d->transfer_count;
			odata = d->reg[regnr];
		}
		break;

	default:
		if (writeflag == MEM_WRITE)
			debugmsg_cpu(cpu, d->subsys, "",
			    mb89352_abort_on_unimplemented_stuff ? VERBOSITY_ERROR : VERBOSITY_WARNING,
		    	    "unimplemented %zu-bit WRITE to address 0x%x: 0x%x",
		    	    len * 8,
			    (int) relative_addr,
			    (int) idata);
		else
			debugmsg_cpu(cpu, d->subsys, "",
			    mb89352_abort_on_unimplemented_stuff ? VERBOSITY_ERROR : VERBOSITY_WARNING,
		    	    "unimplemented %zu-bit READ from address 0x%x",
		    	    len * 8,
			    (int) relative_addr);

		if (mb89352_abort_on_unimplemented_stuff) {
			fatal_error_cpu_halt(cpu);
			return 0;
		}
	}

	reassert_interrupts(d);

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


DEVINIT(mb89352)
{
	struct mb89352_data *d;

	CHECK_ALLOCATION(d = (struct mb89352_data *) malloc(sizeof(struct mb89352_data)));
	memset(d, 0, sizeof(struct mb89352_data));

	memory_device_register(devinit->machine->memory, devinit->name,
	    devinit->addr, MB89352_REGISTERS_LENGTH, dev_mb89352_access, (void *)d,
	    DM_DEFAULT, NULL);

	d->subsys = debugmsg_register_subsystem("mb89352");
	d->target_offset = (int) devinit->addr2;

	INTERRUPT_CONNECT(devinit->interrupt_path, d->irq);

	machine_add_tickfunction(devinit->machine, dev_mb89352_tick, d, TICK_STEPS_SHIFT);

	reset_controller(d);

	return 1;
}

