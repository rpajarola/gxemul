/*
 *  Unit tests for the OMRON LUNA-88K / LUNA-88K2 machine and onboard devices
 *  (src/devices/dev_luna88k.c, src/devices/dev_mb89352.c,
 *   src/devices/dev_m8820x.c).
 */

#include <stdio.h>
#include <stdlib.h>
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

#include "thirdparty/luna88k_board.h"
#include "thirdparty/m8820x.h"
#include "thirdparty/mb89352reg.h"

#include "unit.h"

extern struct settings *global_settings;
static struct emul *test_emul;


static uint32_t rd32(struct cpu *cpu, uint32_t addr)
{
	unsigned char buf[4] = { 0, 0, 0, 0 };
	int ok = cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL);
	CHECK_EQ(ok, MEMORY_ACCESS_OK);
	return (uint32_t) memory_readmax64(cpu, buf, 4);
}

static void wr32(struct cpu *cpu, uint32_t addr, uint32_t val)
{
	unsigned char buf[4];
	int ok;
	memory_writemax64(cpu, buf, 4, val);
	ok = cpu->memory_rw(cpu, cpu->mem, addr, buf, 4, MEM_WRITE,
	    CACHE_DATA | PHYSICAL);
	CHECK_EQ(ok, MEMORY_ACCESS_OK);
}

static uint8_t rd8(struct cpu *cpu, uint32_t addr)
{
	unsigned char buf[1] = { 0 };
	int ok = cpu->memory_rw(cpu, cpu->mem, addr, buf, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL);
	CHECK_EQ(ok, MEMORY_ACCESS_OK);
	return buf[0];
}

static void wr8(struct cpu *cpu, uint32_t addr, uint8_t val)
{
	unsigned char buf[1] = { val };
	int ok = cpu->memory_rw(cpu, cpu->mem, addr, buf, 1, MEM_WRITE,
	    CACHE_DATA | PHYSICAL);
	CHECK_EQ(ok, MEMORY_ACCESS_OK);
}

static struct machine *make_luna(const char *subtype, int ncpus)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(test_emul, NULL);
	char type_buf[16] = "luna88k";
	char sub_buf[32];

	snprintf(sub_buf, sizeof(sub_buf), "%s", subtype);
	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->ncpus = ncpus;
	m->physical_ram_in_mb = 16;
	m->prom_emulation = true;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	return m;
}


/*  Decode the 128-byte Fuse ROM and verify its XOR checksum at byte 127.  */
static void decode_fuserom(struct cpu *cpu, uint8_t out[128])
{
	uint8_t x = 0;
	int i;

	for (i = 0; i < 128; i++) {
		uint32_t hi = rd32(cpu, FUSE_ROM_ADDR + (uint32_t) (i * 8));
		uint32_t lo = rd32(cpu, FUSE_ROM_ADDR + (uint32_t) (i * 8 + 4));
		out[i] = (uint8_t) (((hi >> 24) & 0xf0U) | ((lo >> 28) & 0x0fU));
		x ^= out[i];
	}
	CHECK_EQ(x, 0U);
}


static void test_luna88k_fuserom_and_cmmu(void)
{
	struct machine *m = make_luna("luna-88k", 2);
	struct cpu *c0 = m->cpus[0];
	uint8_t fuse[128];

	/*  Fuse ROM starts with ENADDR= and has a valid XOR checksum.  */
	decode_fuserom(c0, fuse);
	CHECK(memcmp(fuse, "ENADDR=", 7) == 0);

	/*  Populated CMMUs (CPUs 0..1) report M88200 ID; unpopulated CMMUs
	    (CPUs 2..3) read as 0 without raising a bus error.  */
	CHECK_EQ((rd32(c0, CMMU_I0) >> 21) & 0x7, (uint32_t) M88200_ID);
	CHECK_EQ((rd32(c0, CMMU_D0) >> 21) & 0x7, (uint32_t) M88200_ID);
	CHECK_EQ((rd32(c0, CMMU_I1) >> 21) & 0x7, (uint32_t) M88200_ID);
	CHECK_EQ((rd32(c0, CMMU_D1) >> 21) & 0x7, (uint32_t) M88200_ID);
	CHECK_EQ(rd32(c0, CMMU_I2), 0U);
	CHECK_EQ(rd32(c0, CMMU_D2), 0U);
	CHECK_EQ(rd32(c0, CMMU_I3), 0U);
	CHECK_EQ(rd32(c0, CMMU_D3), 0U);

	/*  PROM overlay at 0x00000000 activates on set_rom and unmaps on
	    write to PROM_ADDR.  */
	{
		unsigned char rom_img[64];
		memset(rom_img, 0, sizeof(rom_img));
		rom_img[0] = 0x5c; rom_img[1] = 0x40;
		rom_img[2] = 0x41; rom_img[3] = 0x00;
		wr32(c0, 0x00000000, 0xdeadbeefU);
		dev_luna88k_set_rom(m->md.luna88k, rom_img, sizeof(rom_img));
		CHECK_EQ(rd32(c0, PROM_ADDR), 0x5c404100U);
		CHECK_EQ(rd32(c0, 0x00000000), 0x5c404100U);
		/*  Writing PROM space disables the 0x0 overlay, revealing RAM.  */
		wr32(c0, PROM_ADDR + 0xc, 0U);
		CHECK_EQ(rd32(c0, 0x00000000), 0xdeadbeefU);
		CHECK_EQ(rd32(c0, PROM_ADDR), 0x5c404100U);
	}

	/*  MK48T02 stride-4 NVRAM round-trip and RTC sanity.  */
	wr32(c0, NVRAM_ADDR + 0x100, 0x5a000000U);
	CHECK_EQ(rd32(c0, NVRAM_ADDR + 0x100) >> 24, 0x5aU);
	wr32(c0, OBIO_CAL_CTL, 0x40000000U);	/*  MK48T02 READ freeze  */
	CHECK((rd32(c0, OBIO_CAL_MON) >> 24) >= 1U);
	CHECK((rd32(c0, OBIO_CAL_DAY) >> 24) >= 1U);
	wr32(c0, OBIO_CAL_CTL, 0U);

	/*  PIO-0 DIP SW1: normal mode (bit 0 = 1), serial console (bit 6 = 0).  */
	{
		uint8_t sw1 = rd8(c0, OBIO_PIO0A);
		CHECK((sw1 & 0x01U) != 0);
		CHECK((sw1 & 0x40U) == 0);
	}

	/*  TAS byte and word access at 0x61000000.  */
	wr32(c0, OBIO_TAS, 0x80000000U);
	CHECK_EQ(rd8(c0, OBIO_TAS), 0x80U);
	CHECK_EQ(rd32(c0, OBIO_TAS), 0x80000000U);
	wr8(c0, OBIO_TAS, 0x00U);
	CHECK_EQ(rd32(c0, OBIO_TAS), 0U);

	/*  Per-CPU INTC and SOFT_INT / SOFT_INT_FLAG.  */
	wr32(c0, INT_ST_MASK1, INT_SET_LV0);
	wr32(c0, SOFT_INT1, 0xffffffffU);
	CHECK_EQ((rd32(c0, INT_ST_MASK1) >> 29) & 7U, 1U);
	CHECK_EQ(rd32(m->cpus[1], SOFT_INT_FLAG0), 0x80000000U);
	CHECK_EQ(rd32(c0, SOFT_INT_FLAG0), 0U);
	(void) rd32(c0, SOFT_INT1);		/*  reading clears softint  */
	CHECK_EQ((rd32(c0, INT_ST_MASK1) >> 29) & 7U, 0U);
	CHECK_EQ(rd32(m->cpus[1], SOFT_INT_FLAG0), 0U);

	/*  SIO uPD7201A WR1/WR2/RR0/RR2 vector modification.  */
	wr8(c0, OBIO_SIO + 4, 0x18);		/*  Ch A channel reset  */
	wr8(c0, OBIO_SIO + 12, 0x18);		/*  Ch B channel reset  */
	wr8(c0, OBIO_SIO + 12, 2);		/*  Ch B WR2 = 0x40  */
	wr8(c0, OBIO_SIO + 12, 0x40);
	wr8(c0, OBIO_SIO + 12, 1);		/*  Ch B WR1: status affects vec  */
	wr8(c0, OBIO_SIO + 12, 0x04);
	CHECK((rd8(c0, OBIO_SIO + 4) & 0x04U) != 0);	/*  RR0 Tx empty  */
	wr8(c0, OBIO_SIO + 12, 2);		/*  Select RR2 on Ch B  */
	CHECK_EQ(rd8(c0, OBIO_SIO + 12), 0x46U);	/*  No IRQ pending  */

	/*  MB89352 SPC0: selecting an absent target raises INTS_TIMEOUT.  */
	wr8(c0, SCSI_ADDR + SCTL * 4, 0x00);
	wr8(c0, SCSI_ADDR + BDID * 4, 7);
	wr8(c0, SCSI_ADDR + INTS * 4, 0xff);
	wr8(c0, SCSI_ADDR + TEMP * 4, (1U << 7) | (1U << 3));
	wr8(c0, SCSI_ADDR + SCMD * 4, SCMD_SELECT | SCMD_PROG_XFR);
	CHECK((rd8(c0, SCSI_ADDR + INTS * 4) & INTS_TIMEOUT) != 0);
	wr8(c0, SCSI_ADDR + INTS * 4, 0xff);
	CHECK_EQ(rd8(c0, SCSI_ADDR + INTS * 4), 0U);
}


static void test_luna88k2_devices(void)
{
	struct machine *m = make_luna("luna-88k2", 1);
	struct cpu *c0 = m->cpus[0];
	uint8_t fuse[128];
	uint8_t mac_prom[20];
	uint8_t ck = 0;
	int i;

	/*  LUNA-88K2 Fuse ROM carries MNAME=LUNA88K+ and valid checksum.  */
	decode_fuserom(c0, fuse);
	CHECK(memcmp(fuse, "MNAME=LUNA88K+", 14) == 0);

	/*  LUNA-88K2 82s129.ic18 MAC PROM at LANCE_ADDR + 8: ETHER0...X<ck>.  */
	for (i = 0; i < 20; i++) {
		uint32_t hi, lo;
		wr32(c0, LANCE_ADDR + 8, ((uint32_t) (i * 2)) << 16);
		hi = (rd32(c0, LANCE_ADDR + 8) >> 16) & 0xfU;
		wr32(c0, LANCE_ADDR + 8, ((uint32_t) (i * 2 + 1)) << 16);
		lo = (rd32(c0, LANCE_ADDR + 8) >> 16) & 0xfU;
		mac_prom[i] = (uint8_t) ((hi << 4) | lo);
		ck ^= mac_prom[i];
	}
	CHECK(memcmp(mac_prom, "ETHER0", 6) == 0);
	CHECK_EQ(mac_prom[18], (uint8_t) 'X');
	CHECK_EQ(ck, 0U);

	/*  DS1397 indexed RTC at 0x45000000: reg D has VRT (0x80), reg A UIP=0.  */
	wr8(c0, NVRAM_ADDR, 0x0d);
	CHECK((rd8(c0, NVRAM_ADDR + 1) & 0x80U) != 0);
	wr8(c0, NVRAM_ADDR, 0x0a);
	CHECK((rd8(c0, NVRAM_ADDR + 1) & 0x80U) == 0);

	/*  2 KB page-banked NVRAM at 0x47000000 (32-byte window, page at +0x20).  */
	wr8(c0, NVRAM_ADDR_88K2 + 0x20, 1);
	wr8(c0, NVRAM_ADDR_88K2 + 0x05, 0xa5);
	wr8(c0, NVRAM_ADDR_88K2 + 0x20, 2);
	wr8(c0, NVRAM_ADDR_88K2 + 0x05, 0x5a);
	wr8(c0, NVRAM_ADDR_88K2 + 0x20, 1);
	CHECK_EQ(rd8(c0, NVRAM_ADDR_88K2 + 0x05), 0xa5U);
	wr8(c0, NVRAM_ADDR_88K2 + 0x20, 2);
	CHECK_EQ(rd8(c0, NVRAM_ADDR_88K2 + 0x05), 0x5aU);

	/*  LUNA-88K2 PC-9801 C-bus interrupt status at 0x91100000 reads 0xff
	    (active-low, no C-bus interrupts pending) and accepts clears.  */
	CHECK_EQ(rd8(c0, 0x91100000U), 0xffU);
	wr8(c0, 0x91100000U, 0x06);
	CHECK_EQ(rd8(c0, 0x91100000U), 0xffU);

	/*  LUNA-88K2 second MB89352 controller (SPC1 at 0xe1000040).  */
	wr8(c0, SCSI_ADDR + 0x40 + SCTL * 4, 0x00);
	wr8(c0, SCSI_ADDR + 0x40 + BDID * 4, 7);
	wr8(c0, SCSI_ADDR + 0x40 + INTS * 4, 0xff);
	wr8(c0, SCSI_ADDR + 0x40 + TEMP * 4, (1U << 7) | (1U << 6));
	wr8(c0, SCSI_ADDR + 0x40 + SCMD * 4, SCMD_SELECT);
	CHECK((rd8(c0, SCSI_ADDR + 0x40 + INTS * 4) & INTS_TIMEOUT) != 0);
}


/*  MC88200 I-CMMU cache invalidate must invalidate translated code on its CPU.  */
static void test_m8820x_icache_invalidation(void)
{
	struct machine *m = make_luna("luna-88k", 2);
	struct cpu *c0 = m->cpus[0];
	struct cpu *c1 = m->cpus[1];
	uint32_t code = 0x20000;

	/*  CPU 1 executes: or r2,r0,0x11; br .  */
	wr32(c0, code, 0x58400011U);
	wr32(c0, code + 4, 0xc0000000U);
	c1->invalidate_code_translation(c1, 0, INVALIDATE_ALL);
	c1->pc = code;
	c1->delay_slot = 0;
	c1->run_instr(c1);
	CHECK_EQ(c1->cd.m88k.r[2], 0x11U);

	/*  Overwrite instruction in RAM directly (bypassing c1's own store
	    path) and issue an I-CMMU page invalidate (SCR = 0x15) on CPU 1's
	    I-CMMU (CMMU_I1) from CPU 0.  */
	{
		unsigned char buf[4] = { 0x58, 0x40, 0x00, 0x22 };
		/*  Write directly to host RAM via c0, then flush c1 I-CMMU:  */
		c0->memory_rw(c0, c0->mem, code, buf, 4, MEM_WRITE,
		    CACHE_NONE | NO_EXCEPTIONS | PHYSICAL);
		wr32(c0, CMMU_I1 + CMMU_SAR * 4, code);
		wr32(c0, CMMU_I1 + CMMU_SCR * 4, 0x15U);
	}

	c1->pc = code;
	c1->delay_slot = 0;
	c1->run_instr(c1);
	CHECK_EQ(c1->cd.m88k.r[2], 0x22U);
}


int main(void)
{
	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	test_emul = emul_new(NULL);

	test_luna88k_fuserom_and_cmmu();
	test_luna88k2_devices();
	test_m8820x_icache_invalidation();

	return unit_result();
}
