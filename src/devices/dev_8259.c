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

/*  Initialization Command Word 1 (Intel 8259A datasheet, 231468-003, figure 7
    on page 11):  */
#define	ICW1_IC4		0x01	/*  ICW4 is needed  */
#define	ICW1_SNGL		0x02	/*  single: no cascade, no ICW3  */
#define	ICW1_LTIM		0x08	/*  level triggered inputs  */

/*  Operation Command Word 3 (figure 8 on page 14):  */
#define	OCW3_READ_IRR		0x0a
#define	OCW3_READ_ISR		0x0b


/*
 *  pic8259_requests():
 *
 *  The interrupt request register. An edge triggered request ends when it is
 *  acknowledged (Intel 8259A datasheet, 231468-003, pages 7 and 17), or when
 *  its input goes low before that (page 18). A level triggered input requests
 *  an interrupt as long as it is high.
 */
static int pic8259_requests(const struct pic8259_data *d)
{
	return d->irr | (d->line & d->elcr);
}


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
	/*  Not ready for requests during initialization (figure 6):  */
	if (d->init_state)
		return 0;

	return pic8259_requests(d) & ~d->ier & ((d->isr & -d->isr) - 1);
}


/*
 *  pic8259_ack_one():
 *
 *  Acknowledges the pending request with the highest priority of one 8259,
 *  and moves it from the request to the in-service register. Returns its IR
 *  number. If there is no request (a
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
	d->irr &= ~(1 << irq);

	return irq;
}


/*  The end of an acknowledge: the interrupt output goes off, and on again if
    there is something left to interrupt for (page 7).  */
static void pic8259_restart_output(struct pic8259_data *d)
{
	INTERRUPT_DEASSERT(d->irq);
	if (pic8259_pending(d))
		INTERRUPT_ASSERT(d->irq);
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
	int had_request1, had_request2 = 0, irq, vector;

	if (pic1 == NULL)
		return 7;

	had_request1 = pic8259_pending(pic1) != 0;
	irq = pic8259_ack_one(pic1);
	vector = pic1->irq_base + irq;
	if (irq == 2 && pic2 != NULL) {
		had_request2 = 1;
		vector = pic2->irq_base + pic8259_ack_one(pic2);
	}

	/*  The second PIC first, because its output is an input of the other
	    one:  */
	if (had_request2)
		pic8259_restart_output(pic2);
	if (had_request1)
		pic8259_restart_output(pic1);

	return vector;
}


/*
 *  pic8259_read_poll():
 *
 *  The read after a poll command is an acknowledge of this 8259 alone (Intel
 *  8259A datasheet, 231468-003, "Poll Command", page 16). Bit 7 of the
 *  result is set if there was a request, and bits 2..0 are its IR number.
 */
static int pic8259_read_poll(struct pic8259_data *d)
{
	int had_request = pic8259_pending(d) != 0;
	int irq = pic8259_ack_one(d);

	d->poll = 0;

	/*  XXX guess: the datasheet doesn't say what bits 2..0 are without a
	    request. An acknowledge without one gets IR7, and NetBSD/prep's
	    i8259_get_irq() takes 7 for "nothing left".  */
	if (!had_request)
		return irq;

	pic8259_restart_output(d);

	return 0x80 | irq;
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


/*
 *  pic8259_write_icw1():
 *
 *  Initialization Command Word 1 starts the initialization sequence (pages 9
 *  and 10, and figure 6): ICW2, ICW3 unless there is only a single 8259, and
 *  ICW4 if bit 0 says so.
 */
static void pic8259_write_icw1(struct pic8259_data *d, uint8_t icw1)
{
	/*  Bit 3: 0=edge, 1=level  */
	if (icw1 & ICW1_LTIM)
		debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG,
		    "[ 8259: TODO: Level triggered (MCA bus) ]\n");

	d->icw1 = icw1;
	d->init_state = 2;
	d->ier = 0;
	d->current_command = OCW3_READ_IRR;
	d->poll = 0;

	/*  The edge sense circuit is reset (page 9):  */
	d->irr = 0;

	/*  XXX guess: the datasheet doesn't say that ICW1 clears the
	    in-service bits (pages 9 and 17). But if it didn't, an interrupt
	    that the firmware left in service would block the operating
	    system's.  */
	d->isr = 0;
}


/*  ICW2 to ICW4. init_state is the number of the one that comes next, or 0
    when the 8259 is ready.  */
static void pic8259_write_icw(struct pic8259_data *d, uint8_t icw)
{
	switch (d->init_state) {
	case 2:
		d->irq_base = icw & 0xf8;
		break;
	case 3:
		/*  Slave attachment. TODO  */
		break;
	case 4:
		if (!(icw & 0x01))
			debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING,
			    "[ 8259: WARNING! Bit 0 in Init Cmd 4 is not "
			    "set! ]\n");
		break;
	}

	d->init_state ++;
	if (d->init_state == 3 && (d->icw1 & ICW1_SNGL))
		d->init_state = 4;
	if (d->init_state == 4 && !(d->icw1 & ICW1_IC4))
		d->init_state = 5;
	if (d->init_state > 4)
		d->init_state = 0;
}


/*
 *  pic8259_write_ocw2():
 *
 *  Operation Command Word 2: end of interrupt, and rotation (figure 8 on
 *  page 13). Bits 2..0 are only used if the SL bit is set.
 */
static void pic8259_write_ocw2(struct pic8259_data *d, uint8_t ocw2)
{
	int ended;

	switch (ocw2 & 0xe0) {
	case 0x20:	/*  Non-specific End Of Interrupt: only of the highest
			    priority in service (page 15). On machines without
			    acknowledge code, nothing ever sets isr, and this
			    does nothing.  */
		ended = d->isr & -d->isr;
		break;
	case 0x60:	/*  Specific EOI  */
	case 0xe0:	/*  Rotate on specific EOI. TODO: the rotation  */
		ended = 1 << (ocw2 & 7);
		break;
	case 0x40:	/*  No operation  */
		return;
	default:
		debugmsg(SUBSYS_DEVICE, "dev_8259", VERBOSITY_DEBUG,
		    "[ 8259: unimplemented command 0x%02x ]\n", ocw2);
		return;
	}

	d->isr &= ~ended;
}


/*  Operation Command Word 3: poll, read register, and special mask mode
    (figure 8 on page 14).  */
static void pic8259_write_ocw3(struct pic8259_data *d, uint8_t ocw3)
{
	if (ocw3 & 0x40) {
		/*  Set or reset Special Mask Mode  */
		/*  TODO  */
	}

	/*  A poll command overrides a read register command (page 17):  */
	if (ocw3 & 0x04)
		d->poll = 1;
	else if (ocw3 & 0x02)
		d->current_command = ocw3 & 0x0b;
}


DEVICE_ACCESS(8259)
{
	struct pic8259_data *d = (struct pic8259_data *) extra;
	uint64_t idata = 0, odata = 0;
	int old_pending;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

#ifdef DEV_8259_DEBUG
	if (writeflag == MEM_READ)
		debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG, "[ 8259: read from 0x%x ]", (int)relative_addr);
	else
		debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_DEBUG, "[ 8259: write to 0x%x: 0x%x ]",
		    (int)relative_addr, (int)idata);
#endif

	if (writeflag == MEM_READ) {
		if (d->poll)
			odata = pic8259_read_poll(d);
		else if (relative_addr == 1)
			odata = d->ier;
		else if (d->current_command == OCW3_READ_ISR)
			odata = d->isr;
		else
			odata = pic8259_requests(d);

		memory_writemax64(cpu, data, len, odata);
		return 1;
	}

	old_pending = pic8259_pending(d);

	if (relative_addr == 1) {
		if (d->init_state)
			pic8259_write_icw(d, idata);
		else
			d->ier = idata;
	} else if (idata & 0x10) {
		pic8259_write_icw1(d, idata);
	} else {
		/*  TODO: Is it ok to abort init state when there
		    is a non-init command?  */
		if (d->init_state)
			debugmsg(SUBSYS_DEVICE, "8259", VERBOSITY_WARNING, "[ 8259: WARNING: Was in init-state, but"
			    " it was aborted? ]\n");
		d->init_state = 0;

		if (idata & 0x08)
			pic8259_write_ocw3(d, idata);
		else
			pic8259_write_ocw2(d, idata);
	}

	pic8259_update(d, old_pending);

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

