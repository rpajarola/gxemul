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
 *  Unit test of packets which the LANCE sends in several buffers
 *  (src/devices/dev_le.c), and of ones that are too long or never end.
 */

#include <stdio.h>
#include <stdlib.h>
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
#include "net.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/if_lereg.h"

#include "unit.h"

#define	LE		0x20000000ULL	/*  its SRAM  */
#define	REGS		(LE + 0x100000)
#define	LE_SIZE		0x200000

/*  In the SRAM:  */
#define	INIT_BLOCK	0x0100
#define	RX_RING		0x0200
#define	TX_RING		0x0300
#define	BUFFERS		0x1000
#define	N_BUFFERS	4
#define	BUFFER_SIZE	0x800

#define	MODE_DTCR	0x0008		/*  the guest adds the CRC  */

extern struct settings *global_settings;

static struct machine *machine;
static struct cpu *cpu;
static struct nic_data receiver;


static void irq_nop(struct interrupt *interrupt)
{
}


static void access16(uint64_t addr, uint16_t *value, int writeflag)
{
	unsigned char data[2] = { 0, 0 };

	if (writeflag == MEM_WRITE)
		memory_writemax64(cpu, data, 2, *value);
	memory_device_dispatch(cpu, cpu->mem, addr, data, 2, writeflag);
	*value = memory_readmax64(cpu, data, 2);
}

static void put(uint32_t ofs, uint16_t value)
{
	access16(LE + ofs, &value, MEM_WRITE);
}

static uint16_t get(uint32_t ofs)
{
	uint16_t value;

	access16(LE + ofs, &value, MEM_READ);
	return value;
}

static void set_csr(uint16_t nr, uint16_t value)
{
	access16(REGS + 4, &nr, MEM_WRITE);
	access16(REGS, &value, MEM_WRITE);
}

static uint16_t csr0(void)
{
	uint16_t nr = 0, value;

	access16(REGS + 4, &nr, MEM_WRITE);
	access16(REGS, &value, MEM_READ);
	return value;
}


static void start(uint16_t mode)
{
	int i;

	for (i = 0; i < 0x1000; i += 2)
		put(i, 0);
	put(INIT_BLOCK, mode);
	put(INIT_BLOCK + 2, 0x0002);		/*  its address  */
	put(INIT_BLOCK + 16, RX_RING);
	put(INIT_BLOCK + 20, TX_RING);
	put(INIT_BLOCK + 22, 2 << 13);		/*  1 << 2 buffers  */
	set_csr(0, LE_STOP);
	set_csr(1, INIT_BLOCK);
	set_csr(2, 0);
	set_csr(0, LE_INIT);
	set_csr(0, LE_STRT | LE_IDON);
	CHECK(csr0() & LE_TXON);
}


/*  Gives a buffer to the chip, which takes it at once.  */
static void send_buffer(int nr, int len, uint16_t flags)
{
	uint32_t descr = TX_RING + 8 * nr, addr = BUFFERS + BUFFER_SIZE * nr;

	put(descr, addr);
	put(descr + 4, 0xf000 | ((4096 - len) & 0xfff));
	put(descr + 2, LE_OWN | flags);
	set_csr(0, LE_TDMD);
	CHECK_EQ(get(descr + 2), flags);
}


/*  The length of the packet that was sent, or -1. Each byte of a buffer is the
    buffer's number, plus 1.  */
static int received(const int *lengths, int n)
{
	unsigned char *packet;
	int len, i, j, ofs = 0;

	if (!net_ethernet_rx_avail(machine->emul->net, &receiver))
		return -1;
	net_ethernet_rx(machine->emul->net, &receiver, &packet, &len);
	for (i = 0; i < n; i++)
		for (j = 0; j < lengths[i] && ofs < len; j++, ofs++)
			if (packet[ofs] != i + 1) {
				CHECK_EQ(packet[ofs], i + 1);
				i = n - 1;
				break;
			}
	free(packet);
	CHECK(!net_ethernet_rx_avail(machine->emul->net, &receiver));
	return len;
}


static void test_chained(void)
{
	static const int lengths[] = { 100, 1000, 8 };

	start(0);
	send_buffer(0, 100, LE_STP);
	send_buffer(1, 1000, 0);
	CHECK_EQ(received(NULL, 0), -1);
	send_buffer(2, 8, LE_ENP);
	CHECK_EQ(received(lengths, 3), 1108);
	CHECK_EQ(csr0() & (LE_BABL | LE_TINT), LE_TINT);
}


/*  The chip adds the 4 bytes of the CRC, if the guest doesn't.  */
static void test_babble(void)
{
	static const struct {
		uint16_t	mode;
		int		lengths[2];
		bool		babble;
	} t[] = {
		{ 0,		{ 1000,  514 },	false },
		{ 0,		{ 1000,  515 },	true },
		{ 0,		{ 1600,  100 },	true },
		{ MODE_DTCR,	{ 1000,  518 },	false },
		{ MODE_DTCR,	{ 1000,  519 },	true },
	};
	size_t i;

	for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
		start(t[i].mode);
		send_buffer(0, t[i].lengths[0], LE_STP);
		send_buffer(1, t[i].lengths[1], LE_ENP);

		/*  It is sent anyway:  */
		CHECK_EQ(received(t[i].lengths, 2),
		    t[i].lengths[0] + t[i].lengths[1]);
		CHECK_EQ((csr0() & LE_BABL) != 0, t[i].babble);
		CHECK_EQ((csr0() & LE_SERR) != 0, t[i].babble);
		set_csr(0, LE_BABL);
		CHECK_EQ(csr0() & (LE_BABL | LE_SERR), 0);
	}
}


static void test_without_end(void)
{
	static const int lengths[] = { 60 };
	int i;

	start(0);
	send_buffer(0, 1000, LE_STP);
	for (i = 1; i < 1000; i++)
		send_buffer(i % N_BUFFERS, 1000, 0);
	CHECK(csr0() & LE_BABL);
	CHECK(!(csr0() & LE_TINT));

	/*  Just one error for one packet:  */
	set_csr(0, LE_BABL);
	send_buffer(0, 1000, 0);
	CHECK(!(csr0() & LE_BABL));

	/*  The packet isn't sent, but the guest gets its buffers back:  */
	send_buffer(1, 1000, LE_ENP);
	CHECK_EQ(received(NULL, 0), -1);
	CHECK(csr0() & LE_TINT);

	/*  The next packet is a normal one again. (It starts at buffer 2.)  */
	send_buffer(2, 60, LE_STP | LE_ENP);
	CHECK_EQ(received(lengths, 0), 60);
	CHECK(!(csr0() & LE_BABL));
}


int main(void)
{
	static char program[] = "0x80010000:0:0x80010000:test/FileLoader_NonsenseFile";
	static char type[] = "testmips";
	static char irq_name[] = "test.le";
	char *files[1] = { program };
	struct interrupt templ;
	struct emul *emul;
	int i, j;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
	emul->net = net_init(emul, 0, NULL, NET_DEFAULT_IPV4_MASK,
	    NET_DEFAULT_IPV4_LEN, NULL, NULL, 0, 0, NULL);
	machine = emul_add_machine(emul, NULL);

	/*  Any machine will do. The loaded program isn't used.  */
	if (!machine_name_to_type(type, NULL, &machine->machine_type,
	    &machine->machine_subtype) ||
	    !emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = machine->cpus[0];

	memset(&templ, 0, sizeof(templ));
	templ.name = irq_name;
	templ.interrupt_assert = irq_nop;
	templ.interrupt_deassert = irq_nop;
	interrupt_handler_register(&templ);
	dev_le_init(machine, machine->memory, LE, 0, 0, irq_name, LE_SIZE);
	net_add_nic(emul->net, &receiver);

	for (i = 0; i < N_BUFFERS; i++)
		for (j = 0; j < BUFFER_SIZE; j += 2)
			put(BUFFERS + BUFFER_SIZE * i + j, 0x0101 * (i + 1));

	test_chained();
	test_babble();
	test_without_end();

	return unit_result();
}
