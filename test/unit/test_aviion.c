/*
 *  Unit tests for the Data General AViiON 4600 machine and board devices
 *  (src/machines/machine_aviion.c, src/devices/dev_aviion.c,
 *   src/devices/dev_m8820x.c sub-word access, src/devices/dev_osiop.c LE mode).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_aviion.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "thirdparty/m8820x.h"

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

static struct machine *make_aviion(int ncpus, int ram_mb)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(test_emul, NULL);
	char type_buf[16] = "aviion";
	char sub_buf[16] = "av4600";

	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->ncpus = ncpus;
	m->physical_ram_in_mb = ram_mb;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	return m;
}


static void test_aviion_cmmu_and_whoami(void)
{
	struct machine *m = make_aviion(2, 32);
	struct cpu *c0 = m->cpus[0];
	struct cpu *c1 = m->cpus[1];
	unsigned char tmp[4];

	/*  WHOAMI encodes 2-CPU 2-CMMU/CPU config (0x50) | (1 << cpuid).  */
	CHECK_EQ(rd32(c0, 0xfff88018U), 0x51U);
	CHECK_EQ(rd32(c1, 0xfff88018U), 0x52U);

	/*  Power-on CMMU straps: D0=0x78, I0=0x79, D1=0x7a, I1=0x7b.  */
	CHECK_EQ(rd32(c0, 0xfff78000U) >> 24, 0x78U);
	CHECK_EQ((rd32(c0, 0xfff78000U) >> 21) & 7U, (uint32_t) M88200_ID);
	CHECK_EQ(rd32(c0, 0xfff79000U) >> 24, 0x79U);
	CHECK_EQ(rd32(c0, 0xfff7a000U) >> 24, 0x7aU);
	CHECK_EQ(rd32(c0, 0xfff7b000U) >> 24, 0x7bU);

	/*  Dynamic IDR relocation: move D0 to 0xfff00000 and I0 to 0xfff01000.  */
	wr32(c0, 0xfff78000U, 0x00000000U);
	wr32(c0, 0xfff79000U, 0x01000000U);
	CHECK_EQ(rd32(c0, 0xfff00000U) >> 24, 0x00U);
	CHECK_EQ(rd32(c0, 0xfff01000U) >> 24, 0x01U);
	/*  Old address 0xfff78000 is now unmapped (bus error).  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff78000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);

	/*  Sub-word lane access (e.g. DG/UX ld.bu on CMMU registers).  */
	wr32(c0, 0xfff0000cU, 0x12345678U);	/*  CMMU_SAR  */
	CHECK_EQ(rd8(c0, 0xfff0000cU), 0x12U);
	CHECK_EQ(rd8(c0, 0xfff0000dU), 0x34U);
	CHECK_EQ(rd8(c0, 0xfff0000eU), 0x56U);
	CHECK_EQ(rd8(c0, 0xfff0000fU), 0x78U);
}


static void test_aviion_board_regs(void)
{
	struct machine *m = make_aviion(1, 32);
	struct cpu *c0 = m->cpus[0];
	unsigned char tmp[4];

	/*  1-CPU WHOAMI = 0xa0 | 0x01.  */
	CHECK_EQ(rd32(c0, 0xfff88018U), 0xa1U);

	/*  Cold power-on: UCSR bit 14 (warm-reset flag) is clear.  */
	CHECK_EQ(rd32(c0, 0xfff87000U) & 0x4000U, 0U);

	/*  Memory config (0xfff8ff00): 32 MB = two 16 MB SIMMs -> (8-2)<<13.  */
	CHECK_EQ((rd32(c0, 0xfff8ff00U) >> 13) & 7U, 6U);

	/*  Unpopulated DRAM above 32 MB: bus error normally, 0xff in sizing mode.  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0x02000000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	wr32(c0, 0xfff8ff00U, 0x18U);
	CHECK_EQ(rd32(c0, 0x02000000U), 0xffffffffU);
	wr32(c0, 0xfff8ff00U, 0x02U);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0x02000000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);

	/*  ROM overlay at 0x0 activates on set_rom and clears on write to 0xfff8fffc.  */
	{
		unsigned char rom_img[64];
		memset(rom_img, 0, sizeof(rom_img));
		rom_img[0] = 0xc0; rom_img[1] = 0x12;
		rom_img[2] = 0x34; rom_img[3] = 0x56;
		wr32(c0, 0x00000000U, 0x11223344U);
		dev_aviion_set_rom(m->md.aviion, rom_img, sizeof(rom_img));
		CHECK_EQ(rd32(c0, 0xffc00000U), 0xc0123456U);
		CHECK_EQ(rd32(c0, 0x00000000U), 0xc0123456U);
		wr32(c0, 0xfff8fffcU, 0x0U);
		CHECK_EQ(rd32(c0, 0x00000000U), 0x11223344U);
		CHECK_EQ(rd32(c0, 0xffc00000U), 0xc0123456U);
	}

	/*  MK48T02 stride-4 NVRAM round-trip and RTC readout.  */
	wr32(c0, 0xfff80100U, 0xa5U);
	CHECK_EQ(rd32(c0, 0xfff80100U) & 0xffU, 0xa5U);
	wr32(c0, 0xfff81fe0U, 0x40U);		/*  READ freeze  */
	CHECK((rd32(c0, 0xfff81ff8U) & 0xffU) >= 1U);	/*  month  */
	CHECK((rd32(c0, 0xfff81ff4U) & 0xffU) >= 1U);	/*  day  */
	wr32(c0, 0xfff81fe0U, 0x00U);

	/*  Graphics option slot (absent): open-bus 0xff without bus error.  */
	CHECK_EQ(rd32(c0, 0xfff89018U), 0xffffffffU);

	/*  Integrated I/O fuse/config register (0xfffb0040): fuses OK, SE SCSI.  */
	CHECK_EQ(rd8(c0, 0xfffb0040U), 0x03U);
	CHECK_EQ(rd32(c0, 0xfffb0040U) & 0x02U, 0U);

	/*  Integrated Ethernet MAC PROM (0xfffb0110..0xfffb0127): DG OUI 08:00:1b.  */
	CHECK_EQ(rd32(c0, 0xfffb0110U) & 0xffU, 0x08U);
	CHECK_EQ(rd32(c0, 0xfffb0114U) & 0xffU, 0x00U);
	CHECK_EQ(rd32(c0, 0xfffb0118U) & 0xffU, 0x1bU);
}


static void test_aviion_timers_and_scsi_le(void)
{
	struct machine *m = make_aviion(1, 32);
	struct cpu *c0 = m->cpus[0];

	/*  System timer (0xfff8f084/0xfff8f088): overflow sets ext_ist bit 31,
	    writing 0x02 clears the IRQ without stopping the timer.  */
	wr32(c0, 0xfff8f084U, 0xffffff00U);
	wr32(c0, 0xfff8f088U, 0x01U);		/*  start  */
	c0->ninstrs += 1000;
	CHECK((rd32(c0, 0xfff8e040U) & 0x80000000U) != 0);
	wr32(c0, 0xfff8f088U, 0x02U);		/*  clear IRQ only  */
	CHECK_EQ(rd32(c0, 0xfff8e040U) & 0x80000000U, 0U);
	CHECK_EQ(rd32(c0, 0xfff8f088U) & 0x01U, 1U);	/*  still running  */

	/*  Per-CPU timer 0 (0xfff8f004/0xfff8f044): overflow sets ext_ist bit 27.  */
	wr32(c0, 0xfff8f004U, 0xffffff00U);
	wr32(c0, 0xfff8f044U, 0x08U);		/*  enable  */
	c0->ninstrs += 1000;
	CHECK((rd32(c0, 0xfff8e040U) & (1U << 27)) != 0);
	wr32(c0, 0xfff8f044U, 0x0aU);		/*  ack IRQ, stay enabled  */
	CHECK_EQ(rd32(c0, 0xfff8e040U) & (1U << 27), 0U);

	/*  Little-endian NCR 53C710 (0xfffb0000): register offsets match
	    NCR 53C710 datasheet little-endian addresses (SCNTL1=0x01,
	    SSTAT1=0x0e, CTEST0=0x14).  SCNTL1.RST reflects in SSTAT1 bit 1.  */
	wr8(c0, 0xfffb0001U, 0x08U);
	CHECK_EQ(rd8(c0, 0xfffb000eU) & 0x02U, 0x02U);
	wr8(c0, 0xfffb0001U, 0x00U);
	CHECK_EQ(rd8(c0, 0xfffb000eU) & 0x02U, 0x00U);

	/*  CTEST0 (LE offset 0x14) is writable (used by AV4600 SCM diagnostics).  */
	wr8(c0, 0xfffb0014U, 0x40U);
	CHECK_EQ(rd8(c0, 0xfffb0014U), 0x40U);
}


static void ilacc_wr(struct cpu *c0, uint32_t csr, uint16_t val)
{
	wr32(c0, 0xfffb0104U, csr);
	wr32(c0, 0xfffb0100U, val);
}

static uint16_t ilacc_rd(struct cpu *c0, uint32_t csr)
{
	wr32(c0, 0xfffb0104U, csr);
	return (uint16_t) (rd32(c0, 0xfffb0100U) & 0xffffU);
}

static void test_aviion_ilacc_32bit(void)
{
	struct machine *m = make_aviion(1, 32);
	struct cpu *c0 = m->cpus[0];
	/*  Place init block & rings above 16 MB to exercise full 32-bit CSR2.  */
	uint32_t init_addr = 0x01010000U;
	uint32_t rx_ring   = 0x01011000U;
	uint32_t tx_ring   = 0x01012000U;
	uint32_t rx_buf    = 0x01013002U;
	uint32_t tx_buf    = 0x01014002U;
	static const uint8_t frame[60] = {
		0x08, 0x00, 0x1b, 0x46, 0x00, 0x99,	/*  dst MAC  */
		0x08, 0x00, 0x1b, 0x46, 0x00, 0x99,	/*  src MAC  */
		0x08, 0x00,				/*  EtherType  */
		'A', 'V', 'i', 'i', 'O', 'N', '4', '6', '0', '0'
	};
	size_t i;

	/*  Write 28-byte 32-bit ILACC initialization block:
	    MODE = 0x0044 (INTL | LOOP), RLEN = 2 (4 descs), TLEN = 2 (4 descs),
	    PADR = 08:00:1b:46:00:99.  */
	wr32(c0, init_addr + 0x00, (2U << 28) | (2U << 20) | 0x0044U);
	wr32(c0, init_addr + 0x04, 0x461b0008U);
	wr32(c0, init_addr + 0x08, 0x00009900U);
	wr32(c0, init_addr + 0x0c, 0x00000000U);
	wr32(c0, init_addr + 0x10, 0x00000000U);
	wr32(c0, init_addr + 0x14, rx_ring);
	wr32(c0, init_addr + 0x18, tx_ring);

	/*  16-byte 32-bit RX descriptor 0 (OWN, buflen = 2045 -> 0xf803).  */
	wr32(c0, rx_ring + 0x00, rx_buf);
	wr32(c0, rx_ring + 0x04, 0x8000f803U);
	wr32(c0, rx_ring + 0x08, 0x00000000U);
	wr32(c0, rx_ring + 0x0c, 0x00000000U);

	/*  16-byte 32-bit TX descriptor 0 (OWN|STP|ENP, buflen = 60).  */
	for (i = 0; i < sizeof(frame); i++)
		wr8(c0, tx_buf + (uint32_t) i, frame[i]);
	wr32(c0, tx_ring + 0x00, tx_buf);
	wr32(c0, tx_ring + 0x04, 0x8300f000U | ((4096U - sizeof(frame)) & 0xfffU));
	wr32(c0, tx_ring + 0x08, 0x00000000U);
	wr32(c0, tx_ring + 0x0c, 0x00000000U);

	/*  Stop, program CSR1/CSR2/CSR3, INIT, then STRT|TDMD|INEA.  */
	ilacc_wr(c0, 0, 0x0004);		/*  STOP  */
	ilacc_wr(c0, 1, (uint16_t) (init_addr & 0xffffU));
	ilacc_wr(c0, 2, (uint16_t) (init_addr >> 16));
	CHECK_EQ(ilacc_rd(c0, 2), (uint16_t) (init_addr >> 16));
	ilacc_wr(c0, 3, 0x0004);		/*  BSWP  */
	ilacc_wr(c0, 0, 0x0001);		/*  INIT  */
	CHECK((ilacc_rd(c0, 0) & 0x0100U) != 0);	/*  IDON  */

	ilacc_wr(c0, 0, 0x014a);		/*  IDON clear | INEA | TDMD | STRT  */

	/*  Verify loopback TX and RX completion + EXT_IRQ_LAN0 (bit 19).  */
	CHECK_EQ(rd32(c0, tx_ring + 0x04) & 0x80000000U, 0U);	/*  TX !OWN  */
	CHECK_EQ(rd32(c0, rx_ring + 0x04) & 0x80000000U, 0U);	/*  RX !OWN  */
	CHECK_EQ((rd32(c0, rx_ring + 0x04) >> 16) & 0x0300U, 0x0300U);	/*  STP|ENP  */
	CHECK_EQ(rd32(c0, rx_ring + 0x08) & 0xfffU, (uint32_t) (sizeof(frame) + 4));
	for (i = 0; i < sizeof(frame); i++)
		CHECK_EQ(rd8(c0, rx_buf + (uint32_t) i), frame[i]);
	CHECK((ilacc_rd(c0, 0) & 0x0600U) == 0x0600U);	/*  RINT | TINT  */
	CHECK((rd32(c0, 0xfff8e040U) & (1U << 19)) != 0);	/*  EXT_IRQ_LAN0  */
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

	test_aviion_cmmu_and_whoami();
	test_aviion_board_regs();
	test_aviion_timers_and_scsi_le();
	test_aviion_ilacc_32bit();

	return unit_result();
}
