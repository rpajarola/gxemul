/*
 *  Unit test of the guest's date and time (src/core/guest_time.c), and of how
 *  the clocks which are kept in an NVRAM file use it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "guest_time.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

/*  test/check.sh runs this in the top directory:  */
#define	MC_FILE		"test/out/unit/guest_time_mc146818"
#define	MK_FILE		"test/out/unit/guest_time_mk48txx"
#define	DP_FILE		"test/out/unit/guest_time_dp8573"

#define	MC_ADDR		0x1c000000
#define	MK_ADDR		0x1d000000
#define	MK_LEN		8192
#define	DP_LEN		74

/*  The date for the clocks to start with. (Before March, so that it is the
    same in the DECstation's calendar, that of 1972.)  */
#define	DATE		"1995-02-03T04:05:06"
#define	DATE_T		791784306

extern struct settings *global_settings;

static struct emul *emul;
static struct machine *m;
static struct cpu *cpu;


static void test_parse(void)
{
	static const struct {
		const char	*s;
		int64_t		t;	/*  -1 = not valid  */
	} dates[] = {
		{ "1970-01-01",			0 },
		{ "1970-01-01T00:00:01",	1 },
		{ DATE,				DATE_T },
		{ "2000-02-29",			951782400 },
		{ "2026-12-26T14:00",		1798293600 },
		{ "2026-12-26T14:00:00",	1798293600 },
		{ "2038-01-19T03:14:08",	2147483648LL },
		{ "2099-12-31T23:59:59",	4102444799LL },
		{ "",				-1 },
		{ "1969-12-31T23:59:59",	-1 },
		{ "2100-01-01",			-1 },
		{ "2026-02-29",			-1 },
		{ "2026-04-31",			-1 },
		{ "2026-00-01",			-1 },
		{ "2026-13-01",			-1 },
		{ "2026-01-00",			-1 },
		{ "2026-01-01T24:00:00",	-1 },
		{ "2026-01-01T00:60:00",	-1 },
		{ "2026-01-01T00:00:60",	-1 },
		{ "2026",			-1 },
		{ "2026-01",			-1 },
		{ "2026-1-1",			-1 },
		{ "2026-01-01T",		-1 },
		{ "2026-01-01T12",		-1 },
		{ "2026-01-01T12:00:",		-1 },
		{ "2026-01-01 12:00:00",	-1 },
		{ "2026-01-01T12:00:00Z",	-1 },
		{ " 2026-01-01",		-1 },
		{ "+026-01-01",			-1 },
		{ "26-01-01",			-1 },
	};

	for (size_t i = 0; i < sizeof(dates) / sizeof(dates[0]); i++) {
		int failed = unit_n_failed;
		time_t t = 0;
		bool ok = guest_time_parse(dates[i].s, &t);

		CHECK_EQ(ok, dates[i].t >= 0);
		if (ok)
			CHECK_EQ(t, dates[i].t);
		if (unit_n_failed != failed)
			printf("    ^ \"%s\"\n", dates[i].s);
	}
}


/*  Is t the time expected, or up to 20 seconds later (on a slow host)?  */
static int about(int64_t t, int64_t expected)
{
	if (t >= expected && t <= expected + 20)
		return 1;
	printf("    %lli isn't about %lli\n", (long long) t,
	    (long long) expected);
	return 0;
}


/*
 *  Files:
 */

static void put64(unsigned char *p, uint64_t x, int big_endian)
{
	for (int i = 0; i < 8; i++)
		p[i] = x >> (8 * (big_endian ? 7 - i : i));
}


static void write_file(const char *name, const void *buf, size_t len)
{
	FILE *f = fopen(name, "wb");

	CHECK(f != NULL && fwrite(buf, 1, len, f) == len);
	if (f != NULL)
		fclose(f);
}


static size_t read_file(const char *name, unsigned char *buf, size_t size)
{
	FILE *f = fopen(name, "rb");
	size_t len;

	memset(buf, 0, size);
	if (f == NULL)
		return 0;
	len = fread(buf, 1, size, f);
	fclose(f);
	return len;
}


static int from_bcd(int x)
{
	return (x >> 4) * 10 + (x & 15);
}


static int access_byte(uint64_t addr, int value, int writeflag)
{
	unsigned char byte = value;

	/*  (With NO_EXCEPTIONS, devices aren't accessed.)  */
	cpu->memory_rw(cpu, cpu->mem, addr, &byte, 1, writeflag,
	    CACHE_NONE | PHYSICAL);
	return byte;
}


/*
 *  MC146818, as in a DECstation. The file has a time that the guest has set,
 *  100 seconds ago, after the 50 bytes of NVRAM.
 */

#define	MC_FILE_LEN	(50 + 25)
#define	MC_BASE		(DATE_T + 40 * 86400)

static unsigned char mc_file[MC_FILE_LEN];

static void mc_init(void)
{
	char irq[200];

	snprintf(irq, sizeof(irq), "%s.cpu[0].2", m->path);
	m->nvram_filename = strdup(MC_FILE);
	dev_mc146818_init(m, cpu->mem, MC_ADDR, irq, MC146818_DEC, 1);
}

static int mc_reg(int reg)
{
	return access_byte(MC_ADDR + reg * 4, 0, MEM_READ);
}

static void mc_write(int reg, int value)
{
	access_byte(MC_ADDR + reg * 4, value, MEM_WRITE);
}

/*  The time in the registers, in this year:  */
static int64_t mc_time(int year)
{
	struct tm tm;

	memset(&tm, 0, sizeof(tm));
	tm.tm_year = year - 1900;
	tm.tm_mon = mc_reg(8) - 1;
	tm.tm_mday = mc_reg(7);
	tm.tm_hour = mc_reg(4);
	tm.tm_min = mc_reg(2);
	tm.tm_sec = mc_reg(0);
	return timegm(&tm);
}

static void mc_make_file(void)
{
	memset(mc_file, 0x55, 50);
	memcpy(mc_file + 50, "GXCLOCK1", 8);
	put64(mc_file + 58, MC_BASE, 0);
	put64(mc_file + 66, time(NULL) - 100, 0);
	mc_file[74] = 3;
	write_file(MC_FILE, mc_file, sizeof(mc_file));
}

static void test_mc146818(void)
{
	unsigned char buf[MC_FILE_LEN + 1];

	/*  The clock starts with the date, not with the time in the file:  */
	mc_init();
	CHECK(about(mc_time(1995), DATE_T));
	CHECK_EQ(mc_reg(9), 72);
	CHECK_EQ(mc_reg(6), 6);		/*  Friday  */
	CHECK_EQ(mc_reg(20), 0x55);

	/*  The guest sets the clock, and changes the NVRAM:  */
	mc_write(11, 0x86);
	mc_write(0, 7);
	mc_write(2, 8);
	mc_write(4, 9);
	mc_write(7, 10);
	mc_write(8, 11);
	mc_write(9, 72);
	mc_write(11, 0x06);
	CHECK(about(mc_time(1995), 815994487));	/*  1995-11-10 09:08:07  */
	mc_write(20, 0xaa);

	/*  Only the NVRAM is changed in the file:  */
	dev_mc146818_save_nvram();
	CHECK_EQ(read_file(MC_FILE, buf, sizeof(buf)), MC_FILE_LEN);
	mc_file[20 - 14] = 0xaa;
	CHECK(memcmp(buf, mc_file, MC_FILE_LEN) == 0);
}


/*
 *  MK48T08. The file has the 8 KB, and then the clock's offset.
 */

static int mk_reg(int reg)
{
	return from_bcd(access_byte(MK_ADDR + MK_LEN - 8 + reg, 0, MEM_READ));
}

static void test_mk48txx(void)
{
	static unsigned char buf[MK_LEN + 100];
	char dev[100];

	memset(buf, 0, sizeof(buf));
	strcpy((char *) buf + MK_LEN, "-86400\n");
	write_file(MK_FILE, buf, MK_LEN + 7);

	m->nvram_filename = strdup(MK_FILE);
	snprintf(dev, sizeof(dev), "mk48txx addr=0x%x", MK_ADDR);
	device_add(m, dev);

	CHECK_EQ(mk_reg(7), 95);
	CHECK_EQ(mk_reg(6), 2);
	CHECK_EQ(mk_reg(5), 3);
	CHECK_EQ(mk_reg(3), 4);
	CHECK_EQ(mk_reg(2), 5);

	/*  Set the day, and change the RAM, which writes the file:  */
	access_byte(MK_ADDR + MK_LEN - 8, 0x80, MEM_WRITE);
	access_byte(MK_ADDR + MK_LEN - 3, 0x23, MEM_WRITE);
	access_byte(MK_ADDR + MK_LEN - 8, 0, MEM_WRITE);
	CHECK_EQ(mk_reg(5), 23);
	access_byte(MK_ADDR + 5, 0xaa, MEM_WRITE);

	CHECK_EQ(read_file(MK_FILE, buf, sizeof(buf)), MK_LEN + 7);
	CHECK_EQ(buf[5], 0xaa);
	CHECK(memcmp(buf + MK_LEN, "-86400\n", 7) == 0);
}


/*
 *  DP8573A. The file has the registers, and the host's time.
 */

static unsigned char dp_file[DP_LEN];

static void dp_make_file(void)
{
	static const unsigned char clock[] = {	/*  1988-06-05 01:02:00  */
	    0x00, 0x00, 0x02, 0x01, 0x05, 0x06, 0x88 };

	memset(dp_file, 0, sizeof(dp_file));
	dp_file[1] = 0x08;			/*  running, leap year  */
	memcpy(dp_file + 5, clock, sizeof(clock));
	dp_file[14] = 1;
	dp_file[20] = 0x55;
	dp_file[65] = 0xd5;
	put64(dp_file + 66, time(NULL) - 86400, 1);
	write_file(DP_FILE, dp_file, sizeof(dp_file));
}

/*  Runs the tick functions, which write the file (in the next second, if it
    was already written in this one):  */
static void tick(void)
{
	for (int s = 0; s < 2; s++) {
		for (int i = 0; i < m->tick_functions.n_entries; i++)
			m->tick_functions.f[i](cpu,
			    m->tick_functions.extra[i]);
		sleep(1);
	}
}

static void test_dp8573(void)
{
	unsigned char buf[DP_LEN + 1];
	struct dp8573_data *d = dev_dp8573_init(m, 0, 0, DP_FILE, 0);

	CHECK_EQ(dev_dp8573_read(d, 11), 0x95);
	CHECK_EQ(dev_dp8573_read(d, 10), 0x02);
	CHECK_EQ(dev_dp8573_read(d, 9), 0x03);
	CHECK_EQ(dev_dp8573_read(d, 8), 0x04);
	CHECK_EQ(dev_dp8573_read(d, 7), 0x05);
	CHECK_EQ(dev_dp8573_read(d, 14), 6);
	CHECK_EQ(dev_dp8573_read(d, 20), 0x55);

	dev_dp8573_write(d, 9, 0x23);
	dev_dp8573_write(d, 20, 0xaa);
	CHECK_EQ(dev_dp8573_read(d, 9), 0x23);
	tick();

	CHECK_EQ(read_file(DP_FILE, buf, sizeof(buf)), DP_LEN);
	dp_file[20] = 0xaa;
	CHECK(memcmp(buf, dp_file, DP_LEN) == 0);
}


static void new_machine(void)
{
	static char program[] = "test/FileLoader_ELF_MIPS";
	static char type[] = "baremips";
	char *files[1] = { program };

	m = emul_add_machine(emul, NULL);
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype) || !emul_machine_setup(m, 1, files, 0, NULL)) {
		printf("machine setup failed\n");
		exit(1);
	}
	cpu = m->cpus[0];
}


int main(void)
{
	struct dp8573_data *d;
	time_t t = 0;
	int64_t us;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);

	test_parse();
	mc_make_file();
	dp_make_file();

	/*  Without a date, the guest has the host's time, and a clock in a file
	    has run on:  */
	CHECK(!guest_time_is_set());
	t = time(NULL);
	CHECK(about(guest_time(), t));
	CHECK(about(guest_time_us() / 1000000, t));
	new_machine();
	mc_init();
	CHECK(about(mc_time(1995), MC_BASE + 100));
	d = dev_dp8573_init(m, 0, 0, DP_FILE, 0);
	CHECK_EQ(dev_dp8573_read(d, 9), 0x06);
	CHECK_EQ(dev_dp8573_read(d, 8), 0x01);
	mc_make_file();

	/*  With one, it starts with that, and runs on:  */
	CHECK(guest_time_parse(DATE, &t));
	guest_time_start_at(t);
	CHECK(guest_time_is_set());
	us = guest_time_us();
	CHECK(about(us / 1000000, DATE_T));
	CHECK(about(guest_time(), DATE_T));
	usleep(100000);
	CHECK(guest_time_us() >= us + 90000);

	new_machine();
	guest_time_start_at(t);
	test_mc146818();
	guest_time_start_at(t);
	test_mk48txx();
	guest_time_start_at(t);
	test_dp8573();

	return unit_result();
}
