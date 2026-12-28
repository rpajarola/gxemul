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

/*  Initialization Command Word 4 (figure 7 on page 12):  */
#define	ICW4_8086		0x01	/*  not MCS-80/85  */
#define	ICW4_AEOI		0x02	/*  automatic end of interrupt  */
#define	ICW4_SFNM		0x10	/*  special fully nested mode  */

/*  Operation Command Word 2 (figure 8 on page 13):  */
#define	OCW2_COMMAND		0xe0
#define	OCW2_ROTATE_AEOI_CLEAR	0x00
#define	OCW2_EOI		0x20	/*  non-specific  */
#define	OCW2_NOP		0x40
#define	OCW2_SPECIFIC_EOI	0x60
#define	OCW2_ROTATE_AEOI_SET	0x80
#define	OCW2_ROTATE_EOI		0xa0	/*  non-specific  */
#define	OCW2_SET_PRIORITY	0xc0
#define	OCW2_ROTATE_SPECIFIC	0xe0

/*  Operation Command Word 3 (figure 8 on page 14):  */
#define	OCW3_POLL		0x04
#define	OCW3_READ		0x02
#define	OCW3_SMM		0x20
#define	OCW3_ESMM		0x40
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


/*  The one of these inputs (at least one) with the highest priority:  */
static int pic8259_highest(const struct pic8259_data *d, int inputs)
{
	int i, irq = 0;

	for (i = 1; i <= 8; i++) {
		irq = (d->lowest_priority + i) & 7;
		if (inputs & (1 << irq))
			break;
	}

	return irq;
}


/*
 *  pic8259_in_service():
 *
 *  The interrupts in service that hold back others, and that a non-specific
 *  EOI can end. In special mask mode, those are only the ones that aren't
 *  masked (pages 15 and 16).
 *
 *  XXX guess: the datasheet can also be read as if unmasked ones don't hold
 *  back others in special mask mode either.
 */
static int pic8259_in_service(const struct pic8259_data *d)
{
	return d->special_mask? d->isr & ~d->ier : d->isr;
}


/*
 *  pic8259_pending():
 *
 *  The unmasked requests that the 8259 interrupts for. One in service holds
 *  back the ones of the same or a lower priority until its EOI (Intel 8259A
 *  datasheet, 231468-003, "Fully Nested Mode", page 15). In special fully
 *  nested mode, a slave doesn't hold back itself (page 18). Without
 *  acknowledge code that sets isr, nothing is held back.
 */
int pic8259_pending(const struct pic8259_data *d)
{
	int pending, in_service, irq, held_back;

	/*  Not ready for requests during initialization (figure 6):  */
	if (d->init_state)
		return 0;

	pending = pic8259_requests(d) & ~d->ier;
	in_service = pic8259_in_service(d);
	if (pending == 0 || in_service == 0)
		return pending;

	/*  From the lowest priority up to the highest one in service:  */
	held_back = pic8259_highest(d, in_service);
	for (irq = d->lowest_priority; irq != held_back; irq = (irq - 1) & 7)
		pending &= ~(1 << irq);
	if (!d->special_fully_nested || !(d->slaves & (1 << held_back)))
		pending &= ~(1 << held_back);

	return pending;
}


/*  A non-specific EOI (page 15). With rotation, the interrupt that ends gets
    the lowest priority.  */
static void pic8259_nonspecific_eoi(struct pic8259_data *d, int rotate)
{
	int in_service = pic8259_in_service(d), irq;

	if (in_service == 0)
		return;

	irq = pic8259_highest(d, in_service);
	d->isr &= ~(1 << irq);
	if (rotate)
		d->lowest_priority = irq;
}


/*
 *  pic8259_ack_one():
 *
 *  Acknowledges the pending request with the highest priority of one 8259,
 *  and moves it from the request to the in-service register. Returns its IR
 *  number. If there is no request (a spurious interrupt), the 8259 answers
 *  with IR7, but doesn't set the in-service bit for it (pages 7 and 18).
 */
static int pic8259_ack_one(struct pic8259_data *d)
{
	int pending = pic8259_pending(d), irq;

	if (pending == 0)
		return 7;

	irq = pic8259_highest(d, pending);
	d->isr |= 1 << irq;
	d->irr &= ~(1 << irq);

	/*  Automatic End of Interrupt mode (page 15):  */
	if (d->auto_eoi)
		pic8259_nonspecific_eoi(d, d->rotate_in_auto_eoi);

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
 *  Software can also say that there is none, in ICW1 or ICW3.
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
	if (irq == 2 && pic2 != NULL && (pic1->slaves & 0x04)) {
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
	/*
	 *  ICW1_LTIM is not used: these are the 8259s inside a PCI to ISA (or
	 *  EISA) bridge, which ignore it, and have the ELCR registers for each
	 *  input instead (Intel 82371AB datasheet, 290562-001, page 75; Intel
	 *  82378ZB/82379AB datasheet, 290571-001, pages 72 and 101).
	 */

	d->icw1 = icw1;
	d->init_state = 2;
	d->ier = 0;
	d->current_command = OCW3_READ_IRR;
	d->poll = 0;

	d->lowest_priority = 7;
	d->special_mask = 0;
	d->special_fully_nested = 0;
	d->auto_eoi = 0;
	if (icw1 & ICW1_SNGL)
		d->slaves = 0;

	/*  XXX guess: the datasheet doesn't mention this one.  */
	d->rotate_in_auto_eoi = 0;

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
		/*  A slave gets its ID here (page 10). It is always 2.  */
		if (!d->is_slave)
			d->slaves = icw;
		break;
	case 4:
		d->special_fully_nested = (icw & ICW4_SFNM) != 0;
		d->auto_eoi = (icw & ICW4_AEOI) != 0;
		if (!(icw & ICW4_8086))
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
	int irq = ocw2 & 7;

	switch (ocw2 & OCW2_COMMAND) {
	case OCW2_EOI:
		pic8259_nonspecific_eoi(d, 0);
		break;
	case OCW2_ROTATE_EOI:
		pic8259_nonspecific_eoi(d, 1);
		break;
	case OCW2_SPECIFIC_EOI:
		d->isr &= ~(1 << irq);
		break;
	case OCW2_ROTATE_SPECIFIC:
		d->isr &= ~(1 << irq);
		d->lowest_priority = irq;
		break;
	case OCW2_SET_PRIORITY:
		d->lowest_priority = irq;
		break;
	case OCW2_ROTATE_AEOI_SET:
		d->rotate_in_auto_eoi = 1;
		break;
	case OCW2_ROTATE_AEOI_CLEAR:
		d->rotate_in_auto_eoi = 0;
		break;
	case OCW2_NOP:
		break;
	}
}


/*  Operation Command Word 3: poll, read register, and special mask mode
    (figure 8 on page 14).  */
static void pic8259_write_ocw3(struct pic8259_data *d, uint8_t ocw3)
{
	if (ocw3 & OCW3_ESMM)
		d->special_mask = (ocw3 & OCW3_SMM) != 0;

	/*  A poll command overrides a read register command (page 17):  */
	if (ocw3 & OCW3_POLL)
		d->poll = 1;
	else if (ocw3 & OCW3_READ)
		d->current_command = ocw3 & OCW3_READ_ISR;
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
 *  The Edge/Level Control Registers of two 8259s, at I/O ports 0x4d0 and
 *  0x4d1, choose the level triggered inputs. The timer, the keyboard, the
 *  cascade, the RTC and the FPU are always edge triggered (Intel 82371AB
 *  datasheet, 290562-001, page 79).
 */
#define	ELCR1_MASK		0xf8
#define	ELCR2_MASK		0xde

DEVICE_ACCESS(8259_elcr)
{
	struct machine *machine = (struct machine *) extra;
	struct pic8259_data *d;
	uint8_t mask;
	size_t i;
	int old_pending;

	for (i = 0; i < len; i++) {
		if (relative_addr + i == 0) {
			d = machine->isa_pic_data.pic1;
			mask = ELCR1_MASK;
		} else {
			d = machine->isa_pic_data.pic2;
			mask = ELCR2_MASK;
		}

		if (writeflag == MEM_READ) {
			data[i] = d != NULL? d->elcr & mask : 0;
		} else if (d != NULL) {
			old_pending = pic8259_pending(d);
			d->elcr = (d->elcr & ~mask) | (data[i] & mask);
			pic8259_update(d, old_pending);
		}
	}

	return 1;
}


/*
 *  dev_8259_elcr_init():
 *
 *  Registers the ELCRs of the machine's two ISA 8259s.
 */
void dev_8259_elcr_init(struct machine *machine, uint64_t isa_portbase)
{
	memory_device_register(machine->memory, "8259_elcr",
	    isa_portbase + 0x4d0, 2, dev_8259_elcr_access, machine,
	    DM_DEFAULT, NULL);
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
	d->lowest_priority = 7;
	d->slaves = 0x04;

	INTERRUPT_CONNECT(devinit->interrupt_path, d->irq);

	CHECK_ALLOCATION(name2 = (char *) malloc(nlen));
	snprintf(name2, nlen, "%s", devinit->name);
	if ((devinit->addr & 0xfff) == 0xa0) {
		strlcat(name2, " [secondary]", nlen);
		d->irq_base = 8;
		d->is_slave = 1;
		d->slaves = 0;
	}

	memory_device_register(devinit->machine->memory, name2,
	    devinit->addr, DEV_8259_LENGTH, dev_8259_access, d,
	    DM_DEFAULT, NULL);

	devinit->return_ptr = d;
	return 1;
}

