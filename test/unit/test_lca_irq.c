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
 *  Unit test of the interrupts of the 21066's PCI bus (src/devices/dev_lca.c),
 *  as on the AlphaBook 1: the ISA interrupts go to the CPU's pin irq<0>, and the
 *  interrupt acknowledge register returns their vector.
 */

#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "interrupt.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

/*  Alpha 21066 and 21066A Microprocessors Hardware Reference Manual, section
    6.4.13:  */
#define	IACK		0x1a0000000ULL

/*  Sparse I/O space: the port number is shifted, and a byte is in its lane.  */
#define	IO_SPARSE	0x1c0000000ULL

#define	PIC1		0x20
#define	PIC2		0xa0
#define	BASE1		0x00
#define	BASE2		0x08
#define	EOI		0x20

extern struct settings *global_settings;

static struct machine *m;
static struct cpu *cpu;


static void outb(int port, int value)
{
	unsigned char b[4];

	memset(b, value, sizeof(b));
	memory_device_dispatch(cpu, cpu->mem, IO_SPARSE + (port << 5), b, 4,
	    MEM_WRITE);
}

static int iack(void)
{
	unsigned char b[8];

	memset(b, 0xaa, sizeof(b));
	memory_device_dispatch(cpu, cpu->mem, IACK, b, 8, MEM_READ);
	CHECK_EQ(b[1] | b[2] | b[3] | b[4] | b[5] | b[6] | b[7], 0);
	return b[0];
}

static void pic_init(int pic, int base, int icw3)
{
	outb(pic, 0x11);
	outb(pic + 1, base);
	outb(pic + 1, icw3);
	outb(pic + 1, 0x01);
	outb(pic + 1, 0x00);
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "alpha", subtype[] = "alphabook1";
	static const int irqs[] = { 4, 14 };
	char *files[1] = { prog }, name[100];
	size_t i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	/*  The loaded program isn't used, but there must be one.  */
	m = emul_add_machine(emul_new(NULL), NULL);
	if (!machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype) || !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = m->cpus[0];

	pic_init(PIC1, BASE1, 0x04);
	pic_init(PIC2, BASE2, 0x02);
	CHECK_EQ(cpu->cd.alpha.irq_lines, 0);

	/*  A serial port, and the SCSI controller:  */
	for (i = 0; i < 2; i++) {
		struct interrupt irq;

		snprintf(name, sizeof(name), "%s.lca.isa.%i", m->path, irqs[i]);
		memset(&irq, 0, sizeof(irq));
		INTERRUPT_CONNECT(name, irq);

		INTERRUPT_ASSERT(irq);
		CHECK_EQ(cpu->cd.alpha.irq_lines, 1);
		CHECK_EQ(iack(), irqs[i]);
		CHECK_EQ(cpu->cd.alpha.irq_lines, 0);
		INTERRUPT_DEASSERT(irq);
		if (irqs[i] >= 8)
			outb(PIC2, EOI);
		outb(PIC1, EOI);
		CHECK_EQ(cpu->cd.alpha.irq_lines, 0);

		/*  One that goes away by itself:  */
		INTERRUPT_ASSERT(irq);
		CHECK_EQ(cpu->cd.alpha.irq_lines, 1);
		INTERRUPT_DEASSERT(irq);
		CHECK_EQ(cpu->cd.alpha.irq_lines, 0);
	}

	return unit_result();
}
