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
 *  COMMENT: Algor P5064 misc. stuff
 *
 *  TODO: This is hardcoded for P5064 right now. Generalize it to P40xx etc.
 *
 *  CPU irq 2 = ISA, 3 = PCI, 4 = Local.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/algor_p5064reg.h"


struct algor_data {
	uint64_t		base_addr;
	struct interrupt	mips_irq_3;
};


/*
 *  The ISA interrupts which are in the LOCINT register. (See p5064_irqmap and
 *  p5064_isa_to_irqmap in NetBSD's algor_p5064_intr.c.) dev_v3.c sends them to
 *  the CPU's local interrupt.
 */
static const struct {
	int	isa_irq;
	int	locint;
} local_irqs[] = {
	{  1,	LOCINT_MKBD	},	/*  keyboard  */
	{  3,	LOCINT_COM2	},
	{  4,	LOCINT_COM1	},
	{  6,	LOCINT_FLP	},
	{  7,	LOCINT_CENT	},	/*  parallel port  */
	{  8,	LOCINT_RTC	},
	{ 12,	LOCINT_MKBD	}	/*  mouse  */
};
#define	N_LOCAL_IRQS	(sizeof(local_irqs) / sizeof(local_irqs[0]))


/*  Is an ISA interrupt asserted, and not masked?  */
static bool isa_irq_pending(struct cpu *cpu, int irq)
{
	struct pic8259_data *pic = irq < 8 ? cpu->machine->isa_pic_data.pic1 :
	    cpu->machine->isa_pic_data.pic2;

	return pic->irr & ~pic->ier & (1 << (irq & 7));
}


/*
 *  algor_update_isa_irqs():
 *
 *  The interrupt registers here change the masks in the 8259s directly, so
 *  dev_v3.c has to look at them again: something that was masked can be
 *  pending. (It uses the interrupt line of the first 8259 for that.)
 */
static void algor_update_isa_irqs(struct cpu *cpu)
{
	INTERRUPT_ASSERT(cpu->machine->isa_pic_data.pic1->irq);
}


DEVICE_ACCESS(algor)
{
	struct algor_data *d = (struct algor_data *) extra;
	uint64_t idata = 0, odata = 0;
	const char *n = NULL;
	size_t i;

	if (writeflag == MEM_WRITE)
		idata = memory_readmax64(cpu, data, len);

	relative_addr += d->base_addr;

	switch (relative_addr) {

	case P5064_LED1 + 0x0:
	case P5064_LED1 + 0x4:
	case P5064_LED1 + 0x8:
	case P5064_LED1 + 0xc:
		break;

	case P5064_LOCINT:
		n = "P5064_LOCINT";
		for (i = 0; i < N_LOCAL_IRQS; i++) {
			int irq = local_irqs[i].isa_irq;
			struct pic8259_data *pic = irq < 8 ?
			    cpu->machine->isa_pic_data.pic1 :
			    cpu->machine->isa_pic_data.pic2;

			/*
			 *  The device ends the request, and not this register.
			 *  (NetBSD measures the speed of the CPU's count
			 *  register with the RTC's.)
			 */
			if (writeflag == MEM_READ) {
				if (isa_irq_pending(cpu, irq))
					odata |= local_irqs[i].locint;
			} else if (idata & local_irqs[i].locint)
				pic->ier &= ~(1 << (irq & 7));
			else
				pic->ier |= 1 << (irq & 7);
		}
		if (writeflag == MEM_WRITE)
			algor_update_isa_irqs(cpu);
		break;

	case P5064_PANIC:
		n = "P5064_PANIC";
		if (writeflag == MEM_READ)
			odata = 0;
		break;

	case P5064_PCIINT:
		/*
		 *  TODO: See how ISAINT is implemented.
		 */
		n = "P5064_PCIINT";
		if (writeflag == MEM_READ) {
			odata = 0;
			INTERRUPT_DEASSERT(d->mips_irq_3);
		}
		break;

	case P5064_ISAINT:
		/*
		 *  ISA interrupts:
		 *
		 *	Bit:  IRQ Source:
		 *	0     ISAINT_ISABR
		 *	1     ISAINT_IDE0
		 *	2     ISAINT_IDE1
		 *
		 *  NOTE/TODO: Ugly redirection to the ISA controller.
		 */
		n = "P5064_ISAINT";
		if (writeflag == MEM_WRITE) {
			if (idata & ISAINT_IDE0)
				cpu->machine->isa_pic_data.pic2->ier &= ~0x40;
			else
				cpu->machine->isa_pic_data.pic2->ier |= 0x40;
			if (idata & ISAINT_IDE1)
				cpu->machine->isa_pic_data.pic2->ier &= ~0x80;
			else
				cpu->machine->isa_pic_data.pic2->ier |= 0x80;
			cpu->machine->isa_pic_data.pic1->ier &= ~0x04;
			algor_update_isa_irqs(cpu);
		} else {
			if (cpu->machine->isa_pic_data.pic2->irr &
			    ~cpu->machine->isa_pic_data.pic2->ier & 0x40)
				odata |= ISAINT_IDE0;
			if (cpu->machine->isa_pic_data.pic2->irr &
			    ~cpu->machine->isa_pic_data.pic2->ier & 0x80)
				odata |= ISAINT_IDE1;
		}
		break;

	case P5064_KBDINT:
		/*
		 *  Tells the two sources of LOCINT_MKBD apart.
		 *
		 *  XXX guess: a write to it has no effect. NetBSD writes 0 to
		 *  it, and expects interrupts from the keyboard.
		 */
		n = "P5064_KBDINT";
		if (writeflag == MEM_READ) {
			if (isa_irq_pending(cpu, 1))
				odata |= KBDINT_KBD;
			if (isa_irq_pending(cpu, 12))
				odata |= KBDINT_MOUSE;
		}
		break;

	default:if (writeflag == MEM_READ) {
			debugmsg(SUBSYS_DEVICE, "algor", VERBOSITY_DEBUG, "[ algor: read from 0x%x ]",
			    (int)relative_addr);
		} else {
			debugmsg(SUBSYS_DEVICE, "algor", VERBOSITY_DEBUG, "[ algor: write to 0x%x: 0x%" PRIx64" ]",
			    (int) relative_addr, (uint64_t) idata);
		}
	}

	if (n != NULL) {
		if (writeflag == MEM_READ) {
			debugmsg(SUBSYS_DEVICE, "dev_algor", VERBOSITY_DEBUG, "[ algor: read from %s: 0x%" PRIx64" ]\n",
			    n, (uint64_t) odata);
		} else {
			debugmsg(SUBSYS_DEVICE, "dev_algor", VERBOSITY_DEBUG, "[ algor: write to %s: 0x%" PRIx64" ]\n",
			    n, (uint64_t) idata);
		}
	}

	if (writeflag == MEM_READ)
		memory_writemax64(cpu, data, len, odata);

	return 1;
}


DEVINIT(algor)
{
	char tmpstr[200];
	struct algor_data *d;

	CHECK_ALLOCATION(d = (struct algor_data *) malloc(sizeof(struct algor_data)));
	memset(d, 0, sizeof(struct algor_data));

	d->base_addr = devinit->addr;
	if (devinit->addr != 0x1ff00000) {
		fatal_error(SUBSYS_DEVICE, "algor", "The Algor base address should be 0x1ff00000.\n");
	}

	/*  Connect to MIPS irq 3. (dev_v3.c does 2 and 4.)  */
	snprintf(tmpstr, sizeof(tmpstr), "%s.3", devinit->interrupt_path);
	INTERRUPT_CONNECT(tmpstr, d->mips_irq_3);

	memory_device_register(devinit->machine->memory, devinit->name,
	    devinit->addr, 0x100000, dev_algor_access, d, DM_DEFAULT, NULL);

	devinit->return_ptr = d;

	return 1;
}

