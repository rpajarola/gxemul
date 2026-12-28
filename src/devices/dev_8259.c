/*
 *  Copyright (C) 2005-2009  Anders Gavare.  All rights reserved.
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
 *  COMMENT: Intel 8259 Programmable Interrupt Controller
 *
 *  See the following URL for more details:
 *	http://www.nondot.org/sabre/os/files/MiscHW/8259pic.txt
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"


#define	DEV_8259_LENGTH		2

/*  #define DEV_8259_DEBUG  */


/*
 *  pic8259_pending():
 *
 *  The unmasked requests that the 8259 interrupts for. One in service holds
 *  back the ones of the same or a lower priority until its EOI (Intel 8259A
 *  datasheet, 231468-003, "Fully Nested Mode", page 15). Without acknowledge
 *  code that sets isr, nothing is held back.
 *
 *  TODO: Special mask mode, special fully nested mode, and rotation.
 */
int pic8259_pending(const struct pic8259_data *d)
{
	return d->irr & ~d->ier & ((d->isr & -d->isr) - 1);
}


/*
 *  pic8259_ack_one():
 *
 *  Acknowledges the pending request with the highest priority of one 8259,
 *  and marks it in service. Returns its IR number. If there is no request (a
 *  spurious interrupt), the 8259 answers with IR7, but doesn't set the
 *  in-service bit for it (pages 7 and 18).
 */
static int pic8259_ack_one(struct pic8259_data *d)
{
	int pending = pic8259_pending(d), irq;

	if (pending == 0)
		return 7;

	for (irq = 0; irq < 7; irq++)
		if (pending & (1 << irq))
			break;

	d->isr |= 1 << irq;

	return irq;
}


/*
 *  pic8259_acknowledge():
 *
 *  An interrupt acknowledge (INTA) sequence of the 8259 that interrupts the
 *  CPU, and of the one that is connected to its IR2 (NULL if there is none).
 *  Returns the vector. This is what machines should use when the CPU reads
 *  the interrupt vector.
 *
 *  If the second PIC's request is gone, the first one still had one on IR2,
 *  so that is in service, and the vector is the second PIC's IR7.
 */
int pic8259_acknowledge(struct pic8259_data *pic1, struct pic8259_data *pic2)
{
	int had_request, irq, vector;

	if (pic1 == NULL)
		return 7;

	had_request = pic8259_pending(pic1) != 0;
	irq = pic8259_ack_one(pic1);
	vector = pic1->irq_base + irq;
	if (irq == 2 && pic2 != NULL)
		vector = pic2->irq_base + pic8259_ack_one(pic2);

	/*  What is left has a lower priority than the ones that are in
	    service now, so it has to wait (page 15):  */
	if (pic2 != NULL && pic8259_pending(pic2) == 0)
		INTERRUPT_DEASSERT(pic2->irq);
	if (had_request)
		INTERRUPT_DEASSERT(pic1->irq);

	return vector;
}


/*  Recalculate interrupt assertions, if necessary:  */
static void pic8259_update(struct pic8259_data *d, int old_pending)
{
	int pending = pic8259_pending(d);

	if (pending == old_pending)
		return;

	if (pending)
		INTERRUPT_ASSERT(d->irq);
	else
		INTERRUPT_DEASSERT(d->irq);
}


DEVICE_ACCESS(8259)
{
	struct pic8259_data *d = (struct pic8259_data *) extra;
	uint64_t idata = 0, odata = 0;
	int i;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

#ifdef DEV_8259_DEBUG
	if (writeflag == MEM_READ)
		debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG, "[ 8259: read from 0x%x ]", (int)relative_addr);
	else
		debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG, "[ 8259: write to 0x%x: 0x%x ]",
		    (int)relative_addr, (int)idata);
#endif

	switch (relative_addr) {
	case 0x00:
		if (writeflag == MEM_WRITE) {
			if ((idata & 0x10) == 0x10) {
				int old_pending = pic8259_pending(d);

				/*  Bit 3: 0=edge, 1=level  */
				if (idata & 0x08)
					debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG, "[ 8259: TODO: Level "
					    "triggered (MCA bus) ]\n");
				if (idata & 0x04)
					debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING, "[ 8259: WARNING: Bit 2 set ]\n");
				/*  Bit 1: 0=cascade, 1=single  */
				/*  Bit 0: 1=4th init byte  */
				/*  This happens on non-x86 systems:
				    if (!(idata & 0x01))
					debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING, "[ 8259: WARNING: Bit 0 NOT set!"
					    "!! ]\n");  */
				d->init_state = 1;

				/*  XXX guess: the datasheet doesn't say that
				    ICW1 clears the in-service bits (pages 9
				    and 17). But if it didn't, an interrupt
				    that the firmware left in service would
				    block the operating system's.  */
				d->isr = 0;
				pic8259_update(d, old_pending);
				break;
			}

			/*  TODO: Is it ok to abort init state when there
			    is a non-init command?  */
			if (d->init_state)
				debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING, "[ 8259: WARNING: Was in init-state, but"
				    " it was aborted? ]\n");
			d->init_state = 0;

			if (idata == 0x0a) {
				d->current_command = 0x0a;
			} else if (idata == 0x0b) {
				d->current_command = 0x0b;
			} else if (idata == 0x0c) {
				/*  Put Master in Buffered Mode  */
				d->current_command = 0x0c;
			} else if (idata == 0x20) {
				/*  Non-specific End Of Interrupt: only of the
				    highest priority in service (Intel 8259A
				    datasheet, 231468-003, page 15). On most
				    machines, nothing ever sets isr, and this
				    does nothing.  */
				int old_pending = pic8259_pending(d);
				int highest = d->isr & -d->isr;
				d->irr &= ~highest;
				d->irr |= highest & ((d->elcr & d->line) |
				    d->latched);
				d->latched &= ~highest;
				d->isr &= ~highest;
				pic8259_update(d, old_pending);
			} else if ((idata >= 0x21 && idata <= 0x27) ||
			    (idata >= 0x60 && idata <= 0x67) ||
			    (idata >= 0xe0 && idata <= 0xe7)) {
				/*  Specific EOI  */
				int old_pending = pic8259_pending(d);
				d->irr &= ~(1 << (idata & 7));
				d->irr |= (1 << (idata & 7)) &
				    ((d->elcr & d->line) | d->latched);
				d->latched &= ~(1 << (idata & 7));
				d->isr &= ~(1 << (idata & 7));
				pic8259_update(d, old_pending);
			} else if (idata == 0x68) {
				/*  Set Special Mask Mode  */
				/*  TODO  */
			} else if (idata >= 0xc0 && idata <= 0xc7) {
				/*  Set IRQ Priority Order  */
				/*  TODO  */
			} else if (idata >= 0x40 && idata <= 0x47) {
				/*  NOP / Set Priority Command (R=0, SL=1, EOI=0)  */
				/*  TODO  */
			} else {
				debugmsg(SUBSYS_DEVICE, "dev_8259", VERBOSITY_DEBUG, "[ 8259: unimplemented command 0x%02x ]\n", (int)idata);
			}
		} else {
			switch (d->current_command) {
			case 0x0a:
				odata = d->irr;
				break;
			case 0x0b:
				odata = d->isr;
				break;
			case 0x0c:
				/*  Buffered mode.  */
				odata = 0x00;
				for (i=0; i<8; i++)
					if ((d->irr >> i) & 1) {
						odata = 0x80 | i;
						break;
					}
				break;
			default:
				odata = 0x00;
				for (i=0; i<8; i++)
					if ((d->irr >> i) & 1) {
						odata = 0x80 | i;
						break;
					}
				break;
			/*
			 *  TODO: The "default" label should really do
			 *  something like this:
			 *
			 *	debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG, "[ 8259: unimplemented command 0x%02x"
			 *	    " while reading ]", d->current_command);
			 *	cpu->running = 0;
			 *
			 *  but Linux seems to read from the secondary PIC
			 *  in a manner which works better the way things
			 *  are coded right now.
			 */
			}
		}
		break;
	case 0x01:
		if (d->init_state > 0) {
			if (d->init_state == 1) {
				d->irq_base = idata & 0xf8;
				/*  This happens on non-x86 machines:
				    if (idata & 7)
					debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING, "[ 8259: WARNING! Lowest"
					    " bits in Init Cmd 1 are"
					    " non-zero! ]\n");  */
				d->init_state = 2;
			} else if (d->init_state == 2) {
				/*  Slave attachment. TODO  */
				d->init_state = 3;
			} else if (d->init_state == 3) {
				if (idata & 0x02) {
					/*  Should not be set in PCs, but
					    on CATS, for example, it is set.  */
					debugmsg(SUBSYS_DEVICE, "dev_8259", VERBOSITY_DEBUG, "[ 8259: WARNING! Bit 1 i"
					    "n Init Cmd 4 is set! ]\n");
				}
				if (!(idata & 0x01))
					debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING, "[ 8259: WARNING! Bit 0 "
					    "in Init Cmd 4 is not"
					    " set! ]\n");
				d->init_state = 0;
			}
			break;
		}

		if (writeflag == MEM_WRITE) {
			int old_pending = pic8259_pending(d);
			d->ier = idata;
			pic8259_update(d, old_pending);
		} else {
			odata = d->ier;
		}
		break;
	default:
		if (writeflag == MEM_WRITE) {
			fatal_error_cpu(cpu, SUBSYS_DEVICE, "8259", "unimplemented write to address 0x%x"
			    " data=0x%02x", (int)relative_addr, (int)idata);
		} else {
			fatal_error_cpu(cpu, SUBSYS_DEVICE, "8259", "unimplemented read from address 0x%x",
			    (int)relative_addr);
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


/*
 *  devinit_8259():
 *
 *  Initialize an 8259 PIC. Important notes:
 *
 *	x)  Most systems use _TWO_ 8259 PICs. These should be registered
 *	    as separate devices.
 *
 *	x)  The irq number specified is the number used to re-calculate
 *	    CPU interrupt assertions.  It is _not_ the irq number at
 *	    which the PIC is connected. (That is left to machine specific
 *	    code in src/machine.c.)
 */
DEVINIT(8259)
{
	struct pic8259_data *d;
	char *name2;
	size_t nlen = strlen(devinit->name) + 20;

	CHECK_ALLOCATION(d = (struct pic8259_data *) malloc(sizeof(struct pic8259_data)));
	memset(d, 0, sizeof(struct pic8259_data));

	INTERRUPT_CONNECT(devinit->interrupt_path, d->irq);

	CHECK_ALLOCATION(name2 = (char *) malloc(nlen));
	snprintf(name2, nlen, "%s", devinit->name);
	if ((devinit->addr & 0xfff) == 0xa0) {
		strlcat(name2, " [secondary]", nlen);
		d->irq_base = 8;
	}

	memory_device_register(devinit->machine->memory, name2,
	    devinit->addr, DEV_8259_LENGTH, dev_8259_access, d,
	    DM_DEFAULT, NULL);

	devinit->return_ptr = d;
	return 1;
}

