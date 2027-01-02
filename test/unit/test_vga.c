/*
 *  Unit test of the address windows of the VGA device (src/devices/dev_vga.c):
 *  all accesses from the first to the last byte must work, in all modes. Also
 *  reading and writing with 4 bits per pixel, the display start address in text
 *  mode, and text in a terminal.
 */

#include <stdio.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "vga.h"

#include "unit.h"

#define	VIDEOMEM	0x100a0000	/*  physical addresses  */
#define	CONTROL		0x110003c0
#define	TEXTMEM		(VIDEOMEM + 0x18000)
#define	TEXTSIZE	0x8000
#define	FRAMEBUFFER	0x1c00000000ULL

#define	MODE_TEXT	0x03
#define	MODE_8BIT	0x13		/*  320 x 200  */

#define	N_ELEM(x)	(sizeof(x) / sizeof((x)[0]))

extern struct settings *global_settings;

DEVICE_TICK(vga);

static struct machine *machine;
static struct cpu *cpu;


static int rw(uint64_t addr, unsigned char *data, int len, int writeflag)
{
	return cpu->memory_rw(cpu, cpu->mem, addr, data, len, writeflag,
	    CACHE_NONE | PHYSICAL);
}


/*  (The emulator uses CRTC register 0xff to select a mode.)  */
static void set_mode(int mode)
{
	unsigned char reg = 0xff, m = mode;

	CHECK(rw(CONTROL + VGA_CRTC_ADDR, &reg, 1, MEM_WRITE));
	CHECK(rw(CONTROL + VGA_CRTC_DATA, &m, 1, MEM_WRITE));
}


static void set_reg(int addr_reg, int reg, int value)
{
	unsigned char r = reg, v = value;

	/*  (The data register is always the next one.)  */
	CHECK(rw(CONTROL + addr_reg, &r, 1, MEM_WRITE));
	CHECK(rw(CONTROL + addr_reg + 1, &v, 1, MEM_WRITE));
}


static struct memory_device *find(const char *name)
{
	struct memory *mem = machine->memory;
	int i;

	for (i = 0; i < mem->n_mmapped_devices; i++)
		if (strcmp(mem->devices[i].name, name) == 0)
			return &mem->devices[i];
	return NULL;
}


/*  Accesses of 1 to 8 bytes at both ends of a window:  */
static void test_window(const char *name, uint64_t base, uint64_t size,
	int mode, bool readback)
{
	struct memory_device *dev = find(name);
	int len, end, i;

	CHECK(dev != NULL);
	if (dev == NULL)
		return;
	CHECK_EQ(dev->baseaddr, base);
	CHECK_EQ(dev->length, size);

	for (len = 1; len <= 8; len *= 2)
		for (end = 0; end < 2; end++) {
			uint64_t addr = end ? base + size - len : base;
			unsigned char out[8], in[8];
			int failed = unit_n_failed;

			for (i = 0; i < 8; i++)
				out[i] = 0x31 + 16 * end + len + i;
			memset(in, 0, sizeof(in));
			CHECK(rw(addr, out, len, MEM_WRITE));
			CHECK(rw(addr, in, len, MEM_READ));
			if (readback)
				CHECK(memcmp(in, out, len) == 0);
			if (unit_n_failed != failed)
				printf("    ^ %s, mode 0x%02x, %i bytes at the "
				    "%s\n", name, mode, len,
				    end ? "end" : "start");
		}
}


/*
 *  The window for graphics is larger than what a mode can show. The part which
 *  isn't shown must be memory, too, and must not be drawn. (Without that, other
 *  data is overwritten, which malloc() or the address sanitizer notices.)
 */
static void test_invisible(int mode, uint32_t size)
{
	struct memory_device *dev = find("vga_gfx");
	uint32_t i, n_wrong = 0;
	unsigned char b[4];
	int failed = unit_n_failed;

	set_mode(mode);
	for (i = 0; i < size; i += 4) {
		b[0] = i >> 2; b[1] = i >> 10; b[2] = i >> 18; b[3] = 0x42;
		if (!rw(VIDEOMEM + i, b, 4, MEM_WRITE))
			n_wrong ++;
	}
	dev_vga_tick(cpu, dev->extra);
	for (i = 0; mode == MODE_8BIT && i < size; i += 4)
		if (!rw(VIDEOMEM + i, b, 4, MEM_READ) || b[0] != ((i >> 2) &
		    0xff) || b[1] != ((i >> 10) & 0xff) || b[3] != 0x42)
			n_wrong ++;
	CHECK_EQ(n_wrong, 0);

	/*  This frees the memory:  */
	set_mode(MODE_TEXT);
	if (unit_n_failed != failed)
		printf("    ^ mode 0x%02x, 0x%x bytes\n", mode, (int) size);
}


/*
 *  4 bits per pixel: each address has 8 pixels, one bit of each in every plane. A
 *  write changes those planes which are set in Map Mask. In read mode 0, Read Map
 *  Select selects one plane; in read mode 1, Color Compare is compared with the
 *  planes which are set in Color Don't Care.
 */
static void test_planes(int mode)
{
	static const unsigned char planes[4] = { 0x5a, 0x33, 0x0f, 0xc1 };
	static const uint32_t addrs[] = { 0, 1, 81, 900 };
	int i, j, p, failed = unit_n_failed;
	size_t a;

	set_mode(mode);
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_GRAPHICSMODE, 0);
	for (a = 0; a < N_ELEM(addrs); a++) {
		unsigned char in[4], out[4];

		for (p = 0; p < 4; p++) {
			for (i = 0; i < 4; i++)
				out[i] = planes[(p + a) & 3] + i;
			set_reg(VGA_SEQUENCER_ADDR, VGA_SEQ_MAP_MASK, 1 << p);
			CHECK(rw(VIDEOMEM + addrs[a] * 4, out, 4, MEM_WRITE));
		}
		for (p = 0; p < 4; p++) {
			set_reg(VGA_GRAPHCONTR_ADDR,
			    VGA_GRAPHCONTR_READMAPSELECT, p);
			CHECK(rw(VIDEOMEM + addrs[a] * 4, in, 4, MEM_READ));
			for (i = 0; i < 4; i++)
				CHECK_EQ(in[i], (planes[(p + a) & 3] + i) &
				    0xff);
		}
	}

	/*  Read mode 1, of the first byte:  */
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_GRAPHICSMODE, 8);
	for (i = 0; i < 256; i++) {
		unsigned char in, expected = 0xff;

		set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_COLORCMP, i & 15);
		set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_COLORDONTCARE,
		    i >> 4);
		for (p = 0; p < 4; p++)
			for (j = 0; j < 8; j++)
				if (i >> 4 & 1 << p && (planes[p] >> j & 1) !=
				    (i >> p & 1))
					expected &= ~(1 << j);
		CHECK(rw(VIDEOMEM, &in, 1, MEM_READ));
		CHECK_EQ(in, expected);
	}

	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_GRAPHICSMODE, 0);
	set_reg(VGA_SEQUENCER_ADDR, VGA_SEQ_MAP_MASK, 0x0f);
	if (unit_n_failed != failed)
		printf("    ^ planes, mode 0x%02x\n", mode);
}


/*  Set or check the byte of each plane at an address. This needs write mode 0
    and read mode 0, as after setting the mode.  */
static void set_planes(uint32_t addr, const unsigned char *planes)
{
	unsigned char b;
	int p;

	for (p = 0; p < 4; p++) {
		set_reg(VGA_SEQUENCER_ADDR, VGA_SEQ_MAP_MASK, 1 << p);
		b = planes[p];
		CHECK(rw(VIDEOMEM + addr, &b, 1, MEM_WRITE));
	}
	set_reg(VGA_SEQUENCER_ADDR, VGA_SEQ_MAP_MASK, 0x0f);
}

static void check_planes(uint32_t addr, const unsigned char *planes)
{
	unsigned char b;
	int p;

	for (p = 0; p < 4; p++) {
		set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_READMAPSELECT, p);
		CHECK(rw(VIDEOMEM + addr, &b, 1, MEM_READ));
		CHECK_EQ(b, planes[p]);
	}
}


/*
 *  The write modes: what a write at DST stores, after a read at SRC has loaded
 *  the latches.
 */
static void test_write_mode(int mode, int rotate, int function, int set_reset,
	int enable, int bit_mask, int map_mask, int data)
{
	static const unsigned char src[4] = { 0x5a, 0x33, 0x0f, 0xc1 };
	static const unsigned char dst[4] = { 0x96, 0xf0, 0x55, 0x3c };
	const uint32_t SRC = 20000, DST = 4321;	/*  (SRC isn't shown)  */
	int rotated = (data >> rotate | data << (8 - rotate)) & 255;
	unsigned char expected[4], b;
	int p, failed = unit_n_failed;

	set_mode(0x0d);
	set_planes(SRC, src);
	set_planes(DST, dst);
	check_planes(SRC, src);
	check_planes(DST, dst);
	CHECK(rw(VIDEOMEM + SRC, &b, 1, MEM_READ));

	for (p = 0; p < 4; p++) {
		int v, mask = bit_mask, sr = set_reset >> p & 1 ? 255 : 0;

		switch (mode) {
		case 0:	v = enable >> p & 1 ? sr : rotated; break;
		case 1:	v = src[p]; mask = 255; break;
		case 2:	v = data >> p & 1 ? 255 : 0; break;
		default:v = sr; mask &= rotated;
		}
		if (mode == 0 && function == 1)
			v &= src[p];
		if (mode == 0 && function == 2)
			v |= src[p];
		if (mode == 0 && function == 3)
			v ^= src[p];
		v = (v & mask) | (src[p] & ~mask);
		expected[p] = map_mask >> p & 1 ? v : dst[p];
	}

	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_GRAPHICSMODE, mode);
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_DATAROTATE,
	    function << 3 | rotate);
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_SETRESET, set_reset);
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_ENABLE, enable);
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_MASK, bit_mask);
	set_reg(VGA_SEQUENCER_ADDR, VGA_SEQ_MAP_MASK, map_mask);
	b = data;
	CHECK(rw(VIDEOMEM + DST, &b, 1, MEM_WRITE));
	set_reg(VGA_GRAPHCONTR_ADDR, VGA_GRAPHCONTR_GRAPHICSMODE, 0);
	check_planes(DST, expected);
	check_planes(SRC, src);

	if (unit_n_failed != failed)
		printf("    ^ write mode %i, rotate %i, function %i, set/reset "
		    "0x%x, enable 0x%x, bit mask 0x%02x, map mask 0x%x, data "
		    "0x%02x\n", mode, rotate, function, set_reset, enable,
		    bit_mask, map_mask, data);
}

static void test_write_modes(void)
{
	int i;

	test_write_mode(0, 0, 0, 0, 0, 0xff, 0x0f, 0xa7);
	test_write_mode(0, 3, 0, 0, 0, 0xff, 0x0f, 0xa7);
	test_write_mode(0, 0, 0, 0x0a, 0x06, 0xff, 0x0f, 0xa7);
	test_write_mode(0, 0, 0, 0, 0, 0x3c, 0x05, 0xa7);
	for (i = 1; i < 4; i++)
		test_write_mode(0, 1, i, 0x09, 0x05, 0x7e, 0x0e, 0xa7);
	test_write_mode(1, 2, 3, 0x0f, 0x0f, 0x00, 0x0f, 0xa7);
	test_write_mode(1, 0, 0, 0, 0, 0xff, 0x03, 0xa7);
	test_write_mode(2, 2, 0, 0x0f, 0x0f, 0xff, 0x0f, 0xa6);
	test_write_mode(2, 0, 0, 0, 0, 0x81, 0x0f, 0xa9);
	test_write_mode(3, 0, 0, 0x0c, 0, 0xff, 0x0f, 0xa7);
	test_write_mode(3, 5, 0, 0x05, 0x0f, 0x3f, 0x07, 0xa7);
}


/*  The window for graphics isn't decoded in text mode, so nothing may be left
    as it was in the caller's buffer.  */
static void test_graphics_in_text_mode(void)
{
	unsigned char a[4] = { 1, 2, 3, 4 };
	int i;

	set_mode(MODE_TEXT);
	CHECK(rw(VIDEOMEM + 0x100, a, 4, MEM_READ));
	for (i = 0; i < 4; i++)
		CHECK_EQ(a[i], 0xff);
}


/*  Set the number of the first character which is shown, and draw:  */
static void set_start(int start)
{
	set_reg(VGA_CRTC_ADDR, VGA_CRTC_START_ADDR_HIGH, start >> 8);
	set_reg(VGA_CRTC_ADDR, VGA_CRTC_START_ADDR_LOW, start & 0xff);
	dev_vga_tick(cpu, find("vga_gfx")->extra);
}


/*  The color of the first pixel of a character on the 80 x 25 screen:  */
static uint32_t pixel(int x, int y)
{
	unsigned char rgb[3] = { 1, 2, 3 };

	CHECK(rw(FRAMEBUFFER + (y * 16 * 640 + x * 8) * 3, rgb, 3, MEM_READ));
	return rgb[0] << 16 | rgb[1] << 8 | rgb[2];
}


/*
 *  In text mode, the screen can reach past the end of the memory; what is there
 *  is blank. Writes before the start of the screen don't change it, and don't
 *  prevent others from being drawn.
 */
static void test_start_address(void)
{
	static const unsigned char blue[2] = { ' ', 0x10 };
	static const unsigned char red[2] = { ' ', 0x40 };
	unsigned char buf[2];
	const int end = TEXTSIZE / 2;
	int i;

	set_mode(MODE_TEXT);
	set_start(0);
	for (i = 0; i < end; i++) {
		memcpy(buf, blue, 2);
		CHECK(rw(TEXTMEM + i * 2, buf, 2, MEM_WRITE));
	}
	set_start(0);
	CHECK_EQ(pixel(0, 0), 0x0000aa);
	CHECK_EQ(pixel(79, 24), 0x0000aa);

	/*  Two and a half rows at the top are in the memory:  */
	set_start(end - 200);
	CHECK_EQ(pixel(0, 0), 0x0000aa);
	CHECK_EQ(pixel(39, 2), 0x0000aa);
	CHECK_EQ(pixel(40, 2), 0);
	CHECK_EQ(pixel(0, 3), 0);
	CHECK_EQ(pixel(79, 24), 0);

	/*  Nothing at all:  */
	set_start(0xffff);
	CHECK_EQ(pixel(0, 0), 0);
	CHECK_EQ(pixel(79, 24), 0);

	set_start(1000);
	CHECK_EQ(pixel(5, 0), 0x0000aa);
	memcpy(buf, red, 2);
	CHECK(rw(TEXTMEM, buf, 2, MEM_WRITE));
	dev_vga_tick(cpu, find("vga_gfx")->extra);
	CHECK_EQ(pixel(0, 0), 0x0000aa);
	CHECK(rw(TEXTMEM + 2, buf, 2, MEM_WRITE));
	CHECK(rw(TEXTMEM + 1005 * 2, buf, 2, MEM_WRITE));
	dev_vga_tick(cpu, find("vga_gfx")->extra);
	CHECK_EQ(pixel(4, 0), 0x0000aa);
	CHECK_EQ(pixel(5, 0), 0xaa0000);
	CHECK_EQ(pixel(6, 0), 0x0000aa);
	set_start(0);
	CHECK_EQ(pixel(0, 0), 0xaa0000);
	CHECK_EQ(pixel(2, 0), 0x0000aa);
}


/*  What is sent to the terminal: the position, and the last row it was set to,
    and how many of a character.  */
static int term_row, term_max_row, term_n_row, term_n_z;
static char term_escape[20];

static void term_putchar(void *ctx, int ch)
{
	size_t n = strlen(term_escape);

	if (ch == '\033' || n > 0) {
		if (ch == '\033')
			n = 0;
		if (n < sizeof(term_escape) - 1) {
			term_escape[n] = ch;
			term_escape[n + 1] = '\0';
		}
		if (ch == 'H') {
			sscanf(term_escape, "\033[%i;", &term_row);
			term_n_row ++;
			if (term_row > term_max_row || term_row < 1)
				term_max_row = term_row;
		}
		if (ch == 'H' || ch == 'm')
			term_escape[0] = '\0';
	} else if (ch == 'Z')
		term_n_z ++;
}

/*
 *  Without a window, text is sent to the terminal, which can have more than 25
 *  rows: only what is on the screen may be.
 */
static void test_terminal(void)
{
	struct console_port_info ports[10];
	int i, n = console_list_ports(machine, ports, N_ELEM(ports));
	unsigned char z[2] = { 'Z', 0x07 };
	void *vga = find("vga_gfx")->extra;

	set_mode(MODE_TEXT);
	set_start(0);
	for (i = 0; i < n && i < (int) N_ELEM(ports); i++)
		if (strcmp(ports[i].name, "vga") == 0)
			console_set_output_sink(ports[i].handle, term_putchar,
			    NULL, true);

	/*  The last character on the screen, and the first ones below it:  */
	CHECK(rw(TEXTMEM + 1999 * 2, z, 2, MEM_WRITE));
	dev_vga_tick(cpu, vga);
	CHECK_EQ(term_n_z, 1);
	CHECK_EQ(term_max_row, 25);
	CHECK(rw(TEXTMEM + 2000 * 2, z, 2, MEM_WRITE));
	CHECK(rw(TEXTMEM + 2400 * 2, z, 2, MEM_WRITE));
	dev_vga_tick(cpu, vga);
	CHECK_EQ(term_n_z, 1);
	CHECK_EQ(term_max_row, 25);

	/*  They are shown once the start address says so:  */
	set_start(80);
	CHECK_EQ(term_n_z, 3);
	CHECK_EQ(term_max_row, 25);

	/*  A cursor outside of the screen isn't shown:  */
	set_start(0);
	set_reg(VGA_CRTC_ADDR, VGA_CRTC_CURSOR_LOCATION_HIGH, 2000 >> 8);
	set_reg(VGA_CRTC_ADDR, VGA_CRTC_CURSOR_LOCATION_LOW, 2000 & 0xff);
	term_n_row = 0;
	dev_vga_tick(cpu, vga);
	CHECK_EQ(term_n_row, 0);
	set_reg(VGA_CRTC_ADDR, VGA_CRTC_CURSOR_LOCATION_HIGH, 0);
	set_reg(VGA_CRTC_ADDR, VGA_CRTC_CURSOR_LOCATION_LOW, 80);
	dev_vga_tick(cpu, vga);
	CHECK(term_n_row > 0);
	CHECK_EQ(term_row, 2);
}


int main(void)
{
	static char prog[] = "0x20000:0:0x20000:test/FileLoader_NonsenseFile";
	static char type[] = "barearm";
	static const int modes[] = { MODE_TEXT, 0x01, 0x08, 0x0d, 0x0e, 0x10,
	    0x12, MODE_8BIT };
	char *files[1] = { prog };
	struct emul *emul;
	size_t i;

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

	if (!machine_name_to_type(type, NULL, &machine->machine_type,
	    &machine->machine_subtype)) {
		CHECK(!"machine type not found");
		return unit_result();
	}

	/*  The loaded program isn't used, but there must be one.  */
	if (!emul_machine_setup(machine, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	cpu = machine->cpus[0];
	dev_vga_init(machine, machine->memory, VIDEOMEM, CONTROL, "vga");

	for (i = 1; i < N_ELEM(modes); i++)
		test_invisible(modes[i], 0x17ff0);

	for (i = 0; i < N_ELEM(modes); i++) {
		set_mode(modes[i]);
		test_window("vga_gfx", VIDEOMEM, 0x18000, modes[i],
		    modes[i] == MODE_8BIT);
		test_window("vga_charcells", VIDEOMEM + 0x18000, 0x8000,
		    modes[i], true);
	}

	for (i = 2; i < N_ELEM(modes) - 1; i++)
		test_planes(modes[i]);
	test_write_modes();
	test_graphics_in_text_mode();
	test_start_address();
	test_terminal();

	/*  Some of the registers have side effects, or can't be read back.  */
	test_window("vga_ctrl", CONTROL, 32, MODE_TEXT, false);

	return unit_result();
}
