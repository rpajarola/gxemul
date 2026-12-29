/*
 *  Unit test of the address windows of the VGA device (src/devices/dev_vga.c):
 *  all accesses from the first to the last byte must work, in all modes.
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

	/*  Some of the registers have side effects, or can't be read back.  */
	test_window("vga_ctrl", CONTROL, 32, modes[i - 1], false);

	return unit_result();
}
