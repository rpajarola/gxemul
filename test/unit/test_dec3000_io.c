/*
 *  Unit test of parts of the DEC 3000's I/O space (src/devices/dev_dec3000.c)
 *  which its console tests at power-up: the 79C30A ISDN controller's indirect
 *  registers, loopbacks, and interrupt; ISDN DMA; and that a write to I/O space
 *  clears the lock flag of LDx_L and STx_C.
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
#include "settings.h"
#include "timer.h"

#include "unit.h"

/*  Slot 7, dense space:  */
#define	IOCTL		0x1e0000000ULL
#define	IOCTL_REGS	(IOCTL + 0x40000)
#define	ISDN		(IOCTL + 0x240000)

#define	TX_POINTER	0x080
#define	TX_NEXT		0x090
#define	RX_POINTER	0x0a0
#define	RX_NEXT		0x0b0
#define	SSR		0x100
#define	SIR		0x110

#define	SSR_TX_DMA	(1 << 20)
#define	SSR_RX_DMA	(1 << 19)
#define	SIR_TX_LOAD	(1 << 22)
#define	SIR_RX_LOAD	(1 << 21)
#define	SIR_OVERRUN	(1 << 20)
#define	SIR_ISDN	(1 << 13)

/*  Direct registers of the 79C30A (read/write):  */
#define	CR_IR		0
#define	DR		1
#define	DSR1		2
#define	DCRB_DCTB	4
#define	BBRB_BBTB	5
#define	BCRB_BCTB	6
#define	DSR2		7

/*  Indirect ones:  */
#define	INIT		0x21
#define	MCR1		0x41
#define	MCR3		0x43
#define	MCR1_4		0x45		/*  a group  */
#define	MMR3		0x6c
#define	FRAR1_3		0x81
#define	SRAR1_3		0x82
#define	TAR		0x83
#define	DTCR		0x85
#define	DMR1		0x86
#define	DRCR		0x89
#define	DMR3		0x8e
#define	DMR4		0x8f
#define	ASR		0x91
#define	LMR2		0xa4

extern struct settings *global_settings;

static struct machine *machine;
static struct cpu *cpu;
static int first_tick;		/*  the first one of the DEC 3000's  */


static void irq_nop(struct interrupt *interrupt)
{
}


static void put32(uint64_t addr, uint32_t x)
{
	unsigned char data[4] = { x, x >> 8, x >> 16, x >> 24 };

	memory_device_dispatch(cpu, cpu->mem, addr, data, 4, MEM_WRITE);
}

static uint32_t get32(uint64_t addr)
{
	unsigned char data[4] = { 0, 0, 0, 0 };

	memory_device_dispatch(cpu, cpu->mem, addr, data, 4, MEM_READ);
	return data[0] | (data[1] << 8) | (data[2] << 16) |
	    ((uint32_t) data[3] << 24);
}

static void put_ram(uint64_t addr, uint32_t x)
{
	unsigned char data[4] = { x, x >> 8, x >> 16, x >> 24 };

	cpu->memory_rw(cpu, cpu->mem, addr, data, 4, MEM_WRITE,
	    NO_EXCEPTIONS | PHYSICAL);
}

static uint32_t get_ram(uint64_t addr)
{
	unsigned char data[4] = { 0, 0, 0, 0 };

	cpu->memory_rw(cpu, cpu->mem, addr, data, 4, MEM_READ,
	    NO_EXCEPTIONS | PHYSICAL);
	return data[0] | (data[1] << 8) | (data[2] << 16) |
	    ((uint32_t) data[3] << 24);
}


/*  The ISDN controller is on byte lane 1.  */
static void put(int reg, uint8_t b)
{
	put32(ISDN + reg * 4, b << 8);
}

static uint8_t get(int reg)
{
	return get32(ISDN + reg * 4) >> 8;
}

static void put_ind(int cmd, uint8_t b)
{
	put(CR_IR, cmd);
	put(DR, b);
}

static uint8_t get_ind(int cmd)
{
	put(CR_IR, cmd);
	return get(DR);
}


static int isdn_irq(void)
{
	return (get32(IOCTL_REGS + SIR) & SIR_ISDN) != 0;
}


static void tick(void)
{
	int i;

	for (i = first_tick; i < machine->tick_functions.n_entries; i++)
		machine->tick_functions.f[i](cpu,
		    machine->tick_functions.extra[i]);
}


/*  Registers have 1, 2, 3, or 16 bytes. After the last byte comes the first.  */
static void test_registers(void)
{
	static const struct { uint8_t cmd, len; } regs[] = {
	    { MCR1, 1 }, { 0x61, 16 }, { 0x63, 2 }, { FRAR1_3, 3 },
	    { TAR, 2 } };
	size_t r;
	int i;

	for (r = 0; r < sizeof(regs) / sizeof(regs[0]); r++) {
		int len = regs[r].len, failed = unit_n_failed;

		put(CR_IR, regs[r].cmd);
		for (i = 0; i < len; i++)
			put(DR, 0x51 + i);
		for (i = 0; i < 2 * len; i++)
			CHECK_EQ(get(DR), 0x51 + i % len);
		if (unit_n_failed != failed)
			printf("    ^ register 0x%02x\n", regs[r].cmd);
	}

	/*  One command goes through MCR1 to MCR4:  */
	put(CR_IR, MCR1_4);
	for (i = 0; i < 4; i++)
		put(DR, 0x10 + i);
	for (i = 0; i < 4; i++)
		CHECK_EQ(get_ind(MCR1 + i), 0x10 + i);
	put(CR_IR, MCR1_4);
	for (i = 0; i < 8; i++)
		CHECK_EQ(get(DR), 0x10 + i % 4);
	for (i = 0; i < 4; i++)
		put_ind(MCR1 + i, 0);
}


/*  A byte sent on channel Bb or Bc comes back only through the loopback.  */
static void test_map_loopback(void)
{
	put_ind(INIT, 1);
	put_ind(MCR1, 0x43);		/*  Bb and Ba  */
	put(BBRB_BBTB, 0x10);
	CHECK_EQ(get(BBRB_BBTB), 0);

	put_ind(MMR3, 0x04);
	put(BBRB_BBTB, 0x20);
	CHECK_EQ(get(BBRB_BBTB), 0x20);
	put(BCRB_BCTB, 0x30);		/*  (not connected)  */
	CHECK_EQ(get(BCRB_BCTB), 0);

	put_ind(MCR1, 0x35);		/*  Ba and Bc  */
	put(BCRB_BCTB, 0x30);
	CHECK_EQ(get(BCRB_BCTB), 0x30);
	put(BBRB_BBTB, 0x40);
	CHECK_EQ(get(BBRB_BBTB), 0x20);

	put_ind(INIT, 0);		/*  idle  */
	put(BCRB_BCTB, 0x50);
	CHECK_EQ(get(BCRB_BCTB), 0x30);
	put_ind(MCR1, 0);
	put_ind(MMR3, 0);
}


/*  Sends a packet with the address 12 34, and n bytes from 0x61.  */
static void send_packet(int n)
{
	int i;

	for (i = 0; i < n; i++)
		put(DCRB_DCTB, 0x61 + i);
	put(CR_IR, DTCR);
	put(DR, n);
	put(DR, 0);
}

static void test_d_channel(void)
{
	static const uint8_t packet[] = { 0x12, 0x34, 0x61, 0x62, 0x63 };
	int i, fcs = 0xffff, bit;

	put_ind(INIT, 1);
	put(CR_IR, TAR);
	put(DR, 0x12);
	put(DR, 0x34);
	get(CR_IR);
	CHECK_EQ(isdn_irq(), 0);

	/*  Without the loopback, nothing is received. DMR1: send the address,
	    receive threshold interrupt.  */
	put_ind(DMR1, 0x04 | 0x02);
	send_packet(3);
	CHECK_EQ(get(DCRB_DCTB), 0);
	CHECK_EQ(isdn_irq(), 0);

	/*  With it, there is one interrupt for each byte. Reading IR clears
	    it.  */
	put_ind(LMR2, 0x01);
	send_packet(3);
	for (i = 0; i < 5; i++) {
		CHECK_EQ(isdn_irq(), 1);
		CHECK_EQ(get(CR_IR), 0x02);
		CHECK_EQ(isdn_irq(), 0);
		CHECK_EQ(get(CR_IR), 0);
		CHECK_EQ(get(DSR2) & 0x02, 0x02);
		CHECK_EQ(get(DCRB_DCTB), packet[i]);
	}
	CHECK_EQ(isdn_irq(), 0);
	CHECK_EQ(get(DSR2) & 0x03, 0x01);	/*  that was the last one  */
	CHECK_EQ(get_ind(DRCR), 5);

	/*  With the frame check sequence. That of a whole frame is constant
	    (0xf0b8).  */
	put_ind(DMR3, 0x80);
	send_packet(3);
	CHECK_EQ(get_ind(DRCR), 7);
	for (i = 0; i < 7; i++) {
		uint8_t b = get(DCRB_DCTB);

		if (i < 5)
			CHECK_EQ(b, packet[i]);
		for (bit = 0; bit < 8; bit++)
			fcs = (fcs >> 1) ^ (((fcs ^ (b >> bit)) & 1) ?
			    0x8408 : 0);
	}
	CHECK_EQ(fcs, 0xf0b8);
	put_ind(DMR3, 0);
	get(CR_IR);

	/*  INIT<2> disables the interrupt pin, but not IR:  */
	put_ind(INIT, 0x05);
	send_packet(1);
	CHECK_EQ(isdn_irq(), 0);
	put_ind(INIT, 0x01);
	CHECK_EQ(isdn_irq(), 1);
	CHECK_EQ(get(CR_IR), 0x02);

	/*  Idle mode empties the FIFOs:  */
	put_ind(INIT, 0);
	put_ind(INIT, 1);
	CHECK_EQ(get(DCRB_DCTB), 0);
	CHECK_EQ(isdn_irq(), 0);
}


/*  Address recognition: a packet is taken if an enabled pair matches.  */
static void test_d_address(void)
{
	static const struct {
		uint8_t		dmr1, dmr4, first, second;
		int		taken;
	} tests[] = {
		{ 0x10, 0x40, 0x12, 0x34, 1 },
		{ 0x10, 0x40, 0x12, 0x35, 0 },
		{ 0x10, 0x40, 0x13, 0x34, 0 },
		{ 0x20, 0x40, 0x12, 0x34, 0 },	/*  the second pair  */
		{ 0x10, 0x00, 0x10, 0x34, 1 },	/*  ignores the C/R bit  */
		{ 0x10, 0x40, 0x10, 0x34, 0 },
		{ 0x10, 0x60, 0x12, 0x99, 1 },	/*  only the first byte  */
		{ 0x10, 0x60, 0x13, 0x34, 0 },
		{ 0x10, 0xe0, 0x99, 0x34, 1 },	/*  only the second  */
		{ 0x10, 0xe0, 0x12, 0x99, 0 },
	};
	size_t i;

	put_ind(LMR2, 0x01);
	put(CR_IR, TAR);
	put(DR, 0x12);
	put(DR, 0x34);

	for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
		int failed = unit_n_failed;

		put_ind(INIT, 0);
		put_ind(INIT, 1);
		put_ind(DMR1, tests[i].dmr1 | 0x04);
		put_ind(DMR4, tests[i].dmr4);
		put_ind(FRAR1_3, tests[i].first);
		put_ind(SRAR1_3, tests[i].second);
		send_packet(2);
		CHECK_EQ(get(DCRB_DCTB), tests[i].taken ? 0x12 : 0);
		if (tests[i].taken)
			CHECK_EQ(get_ind(ASR), 0x01);
		if (unit_n_failed != failed)
			printf("    ^ address test %i\n", (int) i);
	}

	put_ind(DMR1, 0);
	put_ind(DMR4, 0);
	put_ind(LMR2, 0);
	put_ind(INIT, 0);
}


/*  A DMA pointer has bits 28..2 of the address in bits 31..5.  */
static uint32_t dma_pointer(uint32_t addr)
{
	return addr << 3;
}

/*
 *  DMA through the serial port's channels Bd, Be, and Bf, one word for each
 *  frame. At the end of a page, the next pointer is loaded; if it wasn't written
 *  again since then, DMA stops at the end of the following page.
 */
static void test_dma(void)
{
	uint32_t tx = 0x100000, rx = 0x110000, sir;
	int i, wrong = 0;

	put_ind(INIT, 1);
	put_ind(MCR1, 0x77);		/*  Be looped back,  */
	put_ind(MCR3, 0x68);		/*  Bd to Bf, and Bf to Bd  */

	for (i = 0; i < 2048; i++) {
		put_ram(tx + 4 * i, 0x00102030 + i);
		put_ram(rx + 4 * i, 0xffffffff);
	}
	put_ram(rx + 8192, 0x12345678);

	put32(IOCTL_REGS + TX_POINTER, dma_pointer(tx + 0xff8));
	put32(IOCTL_REGS + TX_NEXT, dma_pointer(tx + 0x1000));
	put32(IOCTL_REGS + RX_POINTER, dma_pointer(rx + 0xff8));
	put32(IOCTL_REGS + RX_NEXT, dma_pointer(rx + 0x1000));

	tick();
	CHECK_EQ(get_ram(rx + 0xff8), 0xffffffff);
	put32(IOCTL_REGS + SSR, SSR_TX_DMA | SSR_RX_DMA);
	tick();
	CHECK_EQ(get_ram(rx + 0xff8), 0x002e2410);
	CHECK_EQ(get_ram(rx + 0xffc), 0xffffffff);
	sir = get32(IOCTL_REGS + SIR);
	CHECK_EQ(sir & (SIR_TX_LOAD | SIR_RX_LOAD | SIR_OVERRUN), 0);

	/*  The end of the page:  */
	tick();
	sir = get32(IOCTL_REGS + SIR);
	CHECK_EQ(sir & (SIR_TX_LOAD | SIR_RX_LOAD | SIR_OVERRUN),
	    SIR_TX_LOAD | SIR_RX_LOAD);
	CHECK_EQ(get32(IOCTL_REGS + TX_POINTER), dma_pointer(tx + 0x1000));
	CHECK_EQ(get32(IOCTL_REGS + RX_POINTER), dma_pointer(rx + 0x1000));
	put32(IOCTL_REGS + SIR, 0);

	/*  The next page, and then an overrun:  */
	for (i = 0; i < 1023; i++)
		tick();
	CHECK_EQ(get32(IOCTL_REGS + SIR) & SIR_OVERRUN, 0);
	for (i = 0; i < 5; i++)
		tick();
	CHECK_EQ(get32(IOCTL_REGS + SIR) & SIR_OVERRUN, SIR_OVERRUN);
	for (i = 1022; i < 2048; i++) {
		uint32_t x = 0x00102030 + i;

		if (get_ram(rx + 4 * i) != ((x & 0xff) << 16 | (x & 0xff00) |
		    x >> 16))
			wrong ++;
	}
	CHECK_EQ(wrong, 0);
	CHECK_EQ(get_ram(rx + 8192), 0x12345678);

	/*  A new next pointer lets it go on:  */
	put32(IOCTL_REGS + TX_NEXT, dma_pointer(tx));
	put32(IOCTL_REGS + RX_NEXT, dma_pointer(rx));
	put32(IOCTL_REGS + SIR, 0);
	tick();
	CHECK_EQ(get_ram(rx), 0x00302010);

	put32(IOCTL_REGS + SSR, 0);
	put32(IOCTL_REGS + SIR, 0);
	put_ind(INIT, 0);
}


static void test_lock_flag(void)
{
	cpu->cd.alpha.ll_flag = 1;
	get32(IOCTL_REGS + SSR);
	put_ram(0x2000, 1);
	CHECK_EQ(cpu->cd.alpha.ll_flag, 1);
	put32(IOCTL_REGS + SSR, 0);
	CHECK_EQ(cpu->cd.alpha.ll_flag, 0);
}


int main(void)
{
	static char program[] = "0x10000:0:0x10000:test/FileLoader_NonsenseFile";
	static char type[] = "barealpha";
	static char cpu_irq[] = "test";
	char *files[1] = { program };
	char name[50];
	struct interrupt templ;
	struct emul *emul;
	int i;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
	machine = emul_add_machine(emul, NULL);

	/*  A real DEC 3000 needs its firmware. The loaded program isn't
	    used.  */
	if (!machine_name_to_type(type, NULL, &machine->machine_type,
	    &machine->machine_subtype) ||
	    !emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = machine->cpus[0];

	for (i = 0; i < 6; i++) {
		snprintf(name, sizeof(name), "%s.%i", cpu_irq, i);
		memset(&templ, 0, sizeof(templ));
		templ.line = i;
		templ.name = name;
		templ.interrupt_assert = irq_nop;
		templ.interrupt_deassert = irq_nop;
		interrupt_handler_register(&templ);
	}
	first_tick = machine->tick_functions.n_entries;
	dev_dec3000_init(machine, machine->memory, 32 << 20, cpu_irq);

	test_registers();
	test_map_loopback();
	test_d_channel();
	test_d_address();
	test_dma();
	test_lock_flag();

	return unit_result();
}
