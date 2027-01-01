/*
 *  Unit test of the MVME1600's machine setup (src/machines/machine_mvmeppc.c):
 *  its PCI bus, and the NVRAM with the board's identification and the clock
 *  (src/devices/dev_nvram.c).
 */

#include <string.h>
#include <time.h>

#include "test_ppc.h"

#define	PORTS		0x80000000ULL
#define	BOARD_ID	0x1ef8
#define	CLOCK		0x1ff8

static uint64_t rw(uint64_t addr, uint64_t value, int len, int writeflag)
{
	unsigned char buf[8] = { 0 };

	memory_writemax64(cpu, buf, len, value);
	cpu->memory_rw(cpu, cpu->mem, addr, buf, len, writeflag,
	    CACHE_NONE | PHYSICAL);
	return memory_readmax64(cpu, buf, len);
}

/*  The PCI registers are little endian:  */
static uint32_t pci_id(int device)
{
	rw(PORTS + 0xcf8, __builtin_bswap32(0x80000000 | device << 11), 4,
	    MEM_WRITE);
	return __builtin_bswap32(rw(PORTS + 0xcfc, 0, 4, MEM_READ));
}

static void nvram_address(int a)
{
	rw(PORTS + 0x74, a & 255, 1, MEM_WRITE);
	rw(PORTS + 0x75, a >> 8, 1, MEM_WRITE);
}

static int nvram(int a)
{
	nvram_address(a);
	return rw(PORTS + 0x77, 0, 1, MEM_READ);
}

static void nvram_write(int a, int value)
{
	nvram_address(a);
	rw(PORTS + 0x77, value, 1, MEM_WRITE);
}

static int clock_reg(int i)
{
	int bcd = nvram(CLOCK + i);

	return (bcd >> 4) * 10 + (bcd & 15);
}

static void check_clock(void)
{
	struct tm tm;
	time_t t, now = time(NULL);

	nvram_write(CLOCK, 0x40);	/*  R: the registers stand still  */
	memset(&tm, 0, sizeof(tm));
	tm.tm_sec = clock_reg(1);
	tm.tm_min = clock_reg(2);
	tm.tm_hour = clock_reg(3);
	tm.tm_mday = clock_reg(5);
	tm.tm_mon = clock_reg(6) - 1;
	tm.tm_year = clock_reg(7) + 68;
	nvram_write(CLOCK, 0);

	t = timegm(&tm);
	CHECK(t >= now && t <= time(NULL));
}


int main(void)
{
	static char program[] = "0x1000:0:0x1000:test/FileLoader_NonsenseFile";
	static char type[] = "mvmeppc", subtype[] = "mvme1600";
	char *files[1] = { program };
	struct machine *m;
	char speed[7];
	int i;

	ppc_init();
	m = emul_add_machine(emul, NULL);
	CHECK(machine_name_to_type(type, subtype, &m->machine_type,
	    &m->machine_subtype));
	m->prom_emulation = 1;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	cpu = m->cpus[0];

	CHECK_EQ(pci_id(0), 0x00011057);	/*  MPC105  */
	CHECK_EQ(pci_id(11), 0x04848086);	/*  82378ZB  */
	CHECK_EQ(pci_id(14), 0x00191011);	/*  21143  */
	CHECK_EQ(pci_id(15), 0xffffffff);

	/*  The speed of the CPU and of the bus, in MHz:  */
	memset(speed, 0, sizeof(speed));
	for (i = 0; i < 6; i++)
		speed[i] = nvram(BOARD_ID + 62 + i);
	CHECK(strcmp(speed, "033033") == 0);

	nvram_write(0x123, 0x5a);
	nvram_write(0x023, 0xa5);
	CHECK_EQ(nvram(0x123), 0x5a);
	CHECK_EQ(nvram(0x023), 0xa5);

	check_clock();

	return unit_result();
}
