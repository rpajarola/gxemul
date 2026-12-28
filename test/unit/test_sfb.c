/*
 *  Unit test of parts of the PMAGB-BA graphics card (src/devices/dev_sfb.c and
 *  dev_bt459.c) which the DEC 3000's console tests at power-up: registers that
 *  read back inverted, what a copy shifts in, and the signature of the Bt459.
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

#include "thirdparty/bt459.h"
#include "thirdparty/sfbreg.h"

#include "unit.h"

#define	SFB		0x20000000ULL
#define	VRAM		0x200000

#define	XSIZE		1280
#define	YSIZE		1024

#define	MODE_SIMPLE	0
#define	MODE_COPY	7

#define	SEED		0x5a3c96

extern struct settings *global_settings;

static struct machine *machine;
static struct cpu *cpu;
static int first_tick;		/*  the first one of the card's  */

static unsigned char screen[YSIZE][XSIZE];
static uint32_t palette[256];	/*  blue, green, red (the low byte)  */


static void irq_nop(struct interrupt *interrupt)
{
}


static void put(uint32_t ofs, uint32_t value)
{
	unsigned char data[4];

	memory_writemax64(cpu, data, 4, value);
	memory_device_dispatch(cpu, cpu->mem, SFB + ofs, data, 4, MEM_WRITE);
}

static uint32_t get(uint32_t ofs)
{
	unsigned char data[4] = { 0, 0, 0, 0 };

	memory_device_dispatch(cpu, cpu->mem, SFB + ofs, data, 4, MEM_READ);
	return memory_readmax64(cpu, data, 4);
}

static void put_pixel(int x, int y, unsigned char color)
{
	screen[y][x] = color;
	memory_device_dispatch(cpu, cpu->mem, SFB + VRAM + y * XSIZE + x,
	    &color, 1, MEM_WRITE);
}

static unsigned char get_pixel(int x, int y)
{
	unsigned char color = 0;

	memory_device_dispatch(cpu, cpu->mem, SFB + VRAM + y * XSIZE + x,
	    &color, 1, MEM_READ);
	return color;
}


static void test_registers(void)
{
	static const struct {
		uint32_t	ofs, bits;
		int		inverted;
	} regs[] = {
		{ SFB_COPY_REG0,	0xffffffff, 0 },
		{ SFB_FOREGROUND,	0xffffffff, 1 },
		{ SFB_BACKGROUND,	0xffffffff, 1 },
		{ SFB_PLANEMASK,	0xffffffff, 0 },
		{ SFB_PIXELMASK,	0xffffffff, 1 },
		{ SFB_MODE,		0x7, 0 },
		{ SFB_BOOL_OP,		0xf, 1 },
		{ SFB_PIXELSHIFT,	0xf, 0 },
		{ SFB_BRESENHAM1,	0xffffffff, 1 },
		{ SFB_BRESENHAM2,	0xffffffff, 1 },
		{ SFB_DEEP,		0xf, 1 },
		{ SFB_VBASE,		0x1ff, 0 },
	};
	static const uint32_t values[] = { 0, 1, 0x89abcdef, 0xffffffff };
	size_t i, j;

	for (i = 0; i < sizeof(regs) / sizeof(regs[0]); i++) {
		int failed = unit_n_failed;

		for (j = 0; j < sizeof(values) / sizeof(values[0]); j++) {
			put(regs[i].ofs, values[j]);
			CHECK_EQ(get(regs[i].ofs), (regs[i].inverted ?
			    ~values[j] : values[j]) & regs[i].bits);
		}
		if (unit_n_failed != failed)
			printf("    ^ register 0x%x\n", (int) regs[i].ofs);
	}

	/*  What it draws isn't inverted. (Drawing sets the pixel mask to all
	    ones.)  */
	put(SFB_VBASE, 0);
	put(SFB_MODE, MODE_SIMPLE);
	put(SFB_PLANEMASK, 0xffffffff);
	put(SFB_PIXELMASK, 0xffffffff);
	put(SFB_BOOL_OP, 3);		/*  copy  */
	put_pixel(5, 7, 0x42);
	CHECK_EQ(get_pixel(5, 7), 0x42);
	CHECK_EQ(get(SFB_PIXELMASK), 0);
}


/*
 *  A copy with a shift moves in pixels at the left end. After a load of the copy
 *  buffer, they are from its last 8 pixels before that.
 */
static void test_copy(void)
{
	int i, cleared;

	for (cleared = 0; cleared <= 1; cleared++) {
		put(SFB_MODE, MODE_SIMPLE);
		for (i = 0; i < 32; i++) {
			put_pixel(64 + i, 20, 0x80 + i);
			put_pixel(128 + i, 20, 0);
		}

		put(SFB_MODE, MODE_COPY);
		for (i = 0; i < 8; i++)
			put(SFB_COPY_REG0 + 4 * i, cleared ? 0 : 0x04030201 +
			    0x04040404 * i);
		put(SFB_PIXELSHIFT, 3);
		put(VRAM + 20 * XSIZE + 64, 0xffffffff);
		put(VRAM + 20 * XSIZE + 128, 0xffffffff);

		for (i = 0; i < 32; i++) {
			int failed = unit_n_failed;

			CHECK_EQ(get_pixel(128 + i, 20), i >= 3 ? 0x80 + i - 3 :
			    cleared ? 0 : 30 + i);
			if (unit_n_failed != failed)
				printf("    ^ pixel %i, cleared: %i\n", i,
				    cleared);
		}
	}
	put(SFB_PIXELSHIFT, 0);
	put(SFB_MODE, MODE_SIMPLE);
	for (i = 0; i < 32; i++) {
		put_pixel(64 + i, 20, 0);
		put_pixel(128 + i, 20, 0);
	}
}


/*  The Bt459 has four ports: the address (low, high), registers, and the color
    map.  */
static void bt459_address(int addr)
{
	put(SFB_OFFSET_BT459, addr & 0xff);
	put(SFB_OFFSET_BT459 + 4, addr >> 8);
}

static void put_bt459(int reg, int value)
{
	bt459_address(reg);
	put(SFB_OFFSET_BT459 + 8, value);
}

static uint32_t get_signature(void)
{
	uint32_t sig;

	bt459_address(BT459_REG_RSIG);
	sig = get(SFB_OFFSET_BT459 + 8);
	sig |= get(SFB_OFFSET_BT459 + 8) << 8;
	return sig | get(SFB_OFFSET_BT459 + 8) << 16;
}

static void set_color(int i, uint32_t color)
{
	palette[i] = color;
	bt459_address(i);
	put(SFB_OFFSET_BT459 + 12, color & 0xff);
	put(SFB_OFFSET_BT459 + 12, (color >> 8) & 0xff);
	put(SFB_OFFSET_BT459 + 12, color >> 16);
}


/*  Until the next vertical retrace:  */
static void frame(void)
{
	int i;

	/*  Enabling the interrupt makes it come at the next tick.  */
	put(SFB_INTERRUPT_ENABLE, 0);
	put(SFB_INTERRUPT_ENABLE, 1);
	for (i = first_tick; i < machine->tick_functions.n_entries; i++)
		machine->tick_functions.f[i](cpu,
		    machine->tick_functions.extra[i]);
	put(SFB_CLEAR, 0);
}


/*
 *  The signature of a frame, one bit at a time, as in figure 16 of the Bt459 data
 *  sheet: for each group of 4 pixels, one of them is shifted in.
 */
static uint32_t expected_signature(uint32_t sig, int pixel)
{
	static const int taps[] = { 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22,
	    23 };
	int x, y, i;

	for (y = 0; y < YSIZE; y++)
		for (x = pixel; x < XSIZE; x += 4) {
			uint32_t color = palette[screen[y][x]], next = 0;

			for (i = 0; i < 24; i++) {
				int in = i > 0 ? (sig >> (i - 1)) & 1 : 0;
				size_t t;

				if (i == 0)
					for (t = 0; t < sizeof(taps) /
					    sizeof(taps[0]); t++)
						in ^= (sig >> taps[t]) & 1;
				if (in == (int) ((color >> i) & 1))
					next |= (uint32_t) 1 << i;
			}
			sig = next;
		}
	return sig;
}


static void check_signature(const char *what)
{
	int pixel, failed = unit_n_failed;

	for (pixel = 0; pixel < 4; pixel++) {
		uint32_t expected = expected_signature(SEED, pixel);

		put_bt459(BT459_REG_TEST, pixel);
		put_bt459(BT459_REG_RSIG, SEED & 0xff);
		put_bt459(BT459_REG_GSIG, (SEED >> 8) & 0xff);
		put_bt459(BT459_REG_BSIG, SEED >> 16);
		CHECK_EQ(get_signature(), SEED);
		frame();
		CHECK_EQ(get_signature(), expected);

		/*  It goes on with the next frame:  */
		frame();
		CHECK_EQ(get_signature(), expected_signature(expected, pixel));
	}
	if (unit_n_failed != failed)
		printf("    ^ %s\n", what);
}


static void test_signature(void)
{
	int i, x, y;

	put(SFB_VVALID, 1);
	put_bt459(BT459_REG_CMD0, 0x40);	/*  4:1 multiplexing  */
	put_bt459(BT459_REG_CMD1, 0);
	put_bt459(BT459_REG_CMD2, 0);
	put_bt459(BT459_REG_PRM, 0xff);
	put_bt459(BT459_REG_CCR, 0);
	for (i = 0; i < 256; i++)
		set_color(i, 0);
	for (y = 0; y < YSIZE; y++)
		for (x = 0; x < XSIZE; x += 4)
			put(VRAM + y * XSIZE + x, 0);
	memset(screen, 0, sizeof(screen));

	/*  Until the first retrace from the SFB, the Bt459 makes its own:  */
	frame();

	check_signature("a black screen");

	for (i = 0; i < 256; i++)
		set_color(i, (i * 0x010305 + 0x112233) & 0xffffff);
	for (i = 0; i < 2000; i++)
		put_pixel((i * 37) % XSIZE, (i * 101) % YSIZE, i);
	put_pixel(0, 0, 1);
	put_pixel(XSIZE - 1, YSIZE - 1, 0x99);
	check_signature("a picture");

	/*  Nothing changes while the video is off:  */
	put(SFB_VVALID, 0);
	put_bt459(BT459_REG_RSIG, 0x12);
	x = get_signature();
	frame();
	CHECK_EQ(get_signature(), x);
}


int main(void)
{
	static char program[] = "0x80010000:0:0x80010000:test/FileLoader_NonsenseFile";
	static char type[] = "testmips";
	static char irq_name[] = "test.sfb";
	char *files[1] = { program };
	struct interrupt templ;
	struct emul *emul;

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
	first_tick = machine->tick_functions.n_entries;
	dev_sfb_init(machine, machine->memory, SFB, irq_name);

	test_registers();
	test_copy();
	test_signature();

	return unit_result();
}
