/*
 *  Unit tests for the Tektronix XD88/01 workstation machine and board devices
 *  (src/machines/machine_xd88.c, src/devices/dev_xd88.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "dev_xd88.h"
#include "device.h"
#include "devices.h"
#include "display.h"
#include "emul.h"
#include "machine.h"
#include "machine_config.h"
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

static uint16_t rd16(struct cpu *cpu, uint32_t addr)
{
	unsigned char buf[2] = { 0, 0 };
	int ok = cpu->memory_rw(cpu, cpu->mem, addr, buf, 2, MEM_READ,
	    CACHE_DATA | PHYSICAL);
	CHECK_EQ(ok, MEMORY_ACCESS_OK);
	return (uint16_t) memory_readmax64(cpu, buf, 2);
}

static void wr16(struct cpu *cpu, uint32_t addr, uint16_t val)
{
	unsigned char buf[2];
	int ok;
	memory_writemax64(cpu, buf, 2, val);
	ok = cpu->memory_rw(cpu, cpu->mem, addr, buf, 2, MEM_WRITE,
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

static struct machine *make_xd88(int ram_mb)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(test_emul, NULL);
	char type_buf[16] = "xd88";
	char sub_buf[16] = "xd88_01";

	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->physical_ram_in_mb = ram_mb;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	return m;
}


static void test_xd88_cmmu_and_ce_io(void)
{
	struct machine *m = make_xd88(16);
	struct cpu *c0 = m->cpus[0];
	unsigned char tmp[4];

	/*  Data CMMU 0 at 0xfff00000 (ID 0), Code CMMU 0 at 0xfff04000 (ID 4).  */
	CHECK_EQ(rd32(c0, 0xfff00000U) >> 24, 0x00U);
	CHECK_EQ((rd32(c0, 0xfff00000U) >> 21) & 7U, (uint32_t) M88200_ID);
	CHECK_EQ(rd32(c0, 0xfff04000U) >> 24, 0x04U);
	CHECK_EQ((rd32(c0, 0xfff04000U) >> 21) & 7U, (uint32_t) M88200_ID);

	/*  MC88200 reset SAPR/UAPR have CI=1 (0x40).  */
	CHECK_EQ(rd32(c0, 0xfff00200U), 0x40U);
	CHECK_EQ(rd32(c0, 0xfff04200U), 0x40U);

	/*  CE local I/O straps & bitbuckets:  */
	CHECK_EQ(rd8(c0, 0xfff10001U), 0x87U);	/*  Master CE + LCA ready  */
	CHECK_EQ(rd8(c0, 0xfff10002U), 0x11U);	/*  1D + 1I CMMU  */
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x9bU);	/*  Default DIP switches  */
	/*  32-bit BE word access to 0xfff10000..0xfff10003 & armed reset:  */
	wr32(c0, 0xfff10000U, 0x08000000U);	/*  CE IRQ enable (bit 27)  */
	CHECK_EQ(rd8(c0, 0xfff10000U), 0x08U);
	CHECK_EQ(rd32(c0, 0xfff10000U), 0x0887119bU);

	/*  WO_BITBUCKET (0xfff18000): writes succeed; reads DACC when bit 6
	    of ce_ctl is 0, and trigger hardware halt/reset when bit 6 is 1.  */
	wr32(c0, 0xfff18000U, 0xdeadbeefU);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff18000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	c0->running = true;
	wr32(c0, 0xfff10000U, 0x4887119bU);	/*  arm bit 30 (ce_ctl 0x40)  */
	CHECK_EQ(rd8(c0, 0xfff10000U), 0x48U);
	CHECK_EQ(c0->running, true);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff18000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(c0->running, false);
	wr8(c0, 0xfff10000U, 0x00U);		/*  disarm  */
	c0->running = true;

	/*  RW_BITBUCKET (0xfff1a000): read/write succeeds.  */
	wr32(c0, 0xfff1a000U, 0x12345678U);
	CHECK_EQ(rd32(c0, 0xfff1a000U), 0x12345678U);

	/*  CE memory control (0xfdfff81b): 16 MB strap = 0x30; bit 7 clears ROM0.  */
	CHECK_EQ(rd8(c0, 0xfdfff81bU) & 0x70U, 0x30U);
	{
		unsigned char rom_img[64];
		memset(rom_img, 0, sizeof(rom_img));
		rom_img[0] = 0xfe; rom_img[1] = 0x00;
		rom_img[2] = 0x01; rom_img[3] = 0x24;
		wr32(c0, 0x00000000U, 0x55aa1122U);
		dev_xd88_set_rom(m->md.xd88, rom_img, sizeof(rom_img));
		CHECK_EQ(rd32(c0, 0xfe000000U), 0xfe000124U);
		CHECK_EQ(rd32(c0, 0x00000000U), 0xfe000124U);
		wr8(c0, 0xfdfff81bU, 0x80U);
		CHECK_EQ(rd32(c0, 0x00000000U), 0x55aa1122U);
		CHECK_EQ(rd32(c0, 0xfe000000U), 0xfe000124U);
	}
}


static void test_xd88_fbus_and_ce_intr(void)
{
	struct machine *m = make_xd88(16);
	struct cpu *c0 = m->cpus[0];
	unsigned char tmp[1];
	char id[30];
	int i;

	/*  FBUS ID PROMs in slot 1 (IOB) and slot 2 (CE):  */
	for (i = 0; i < 29; i++)
		id[i] = (char) rd8(c0, 0xfdfe1003U + (uint32_t) i * 4U);
	id[29] = '\0';
	CHECK(strstr(id, "XD88 IOB") != NULL);

	for (i = 0; i < 29; i++)
		id[i] = (char) rd8(c0, 0xfdfe2003U + (uint32_t) i * 4U);
	id[29] = '\0';
	CHECK(strstr(id, "XD88 CE") != NULL);

	/*  Empty slot 3 raises DACC with ADR error (0x10).  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdfe3807U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(rd8(c0, 0xfdfff80bU), 0x10U);
	wr8(c0, 0xfdfff803U, 0x80U);		/*  ESR_CLR  */
	CHECK_EQ(rd8(c0, 0xfdfff80bU), 0x00U);

	/*  CE MSPC attach/detach and Broadcast detach with BC=1:  */
	wr8(c0, 0xfdffffe0U, 0U);		/*  CE MSPC attach  */
	CHECK_EQ(rd8(c0, 0xfdfff807U) & 0x5fU, 0x42U);
	wr8(c0, 0xfdfe1fe0U, 0U);		/*  IOB MSPC attach  */
	CHECK_EQ(rd8(c0, 0xfdfe1807U) & 0x5fU, 0x41U);
	wr8(c0, 0xfdfff803U, 0x02U);		/*  BC enable  */
	wr8(c0, 0xfdfe0fe4U, 0U);		/*  Broadcast MSPC detach  */
	CHECK_EQ(rd8(c0, 0xfdfff807U) & 0x40U, 0x00U);
	/*  With CE MSPC detached, off-board IOB fbus_sr read raises DACC:  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdfe1807U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	/*  Re-attach CE MSPC and confirm IOB MSPC was detached too:  */
	wr8(c0, 0xfdffffe0U, 0U);
	CHECK_EQ(rd8(c0, 0xfdfe1807U) & 0x40U, 0x00U);

	/*  CE interrupt controller: mask, set/clr, HIGHPRIOR (bit 13), msg (bit 11):  */
	wr16(c0, 0xfdfff826U, 0x3fffU);		/*  unmask all 14 bits  */
	wr16(c0, 0xfdfff82eU, 0x0010U);		/*  set bit 4  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0010U);
	wr16(c0, 0xfdfff82aU, 0x0010U);		/*  clear bit 4  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0000U);

	wr32(c0, 0xfdffffc0U, 0U);		/*  HIGHPRIOR_intr_func -> bit 13  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x2000U);
	wr16(c0, 0xfdfff82aU, 0x2000U);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0000U);

	wr32(c0, 0xfdffff0cU, 0U);		/*  msg interrupt 3  */
	CHECK_EQ(rd8(c0, 0xfdfff833U), 0x08U);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0800U);
	wr8(c0, 0xfdfff83bU, 0x08U);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0000U);
}


static void test_xd88_iob_dmac_lance_esp_vme(void)
{
	struct machine *m = make_xd88(16);
	struct cpu *c0 = m->cpus[0];
	unsigned char tmp[1];

	/*  Attach CE & IOB MSPC, map IOB local window at 0xe0000000:  */
	wr8(c0, 0xfdffffe0U, 0U);
	wr8(c0, 0xfdfe1fe0U, 0U);
	wr32(c0, 0xfdfe1810U, 0xe0000000U);

	/*  IOB_stat LCA ready (0x1c) + SCSI_INTR_STAT idle high (0x80):  */
	CHECK_EQ(rd8(c0, 0xe000a002U) & 0x9cU, 0x9cU);
	/*  Enable IOB interrupts (IOB_ctl bit 7):  */
	wr8(c0, 0xe000a003U, 0x80U);
	wr16(c0, 0xfdfff826U, 0x3fffU);

	/*  LAN RAM 256 KB read/write at 0xe0100000:  */
	wr32(c0, 0xe0100000U, 0x11223344U);
	CHECK_EQ(rd32(c0, 0xe0100000U), 0x11223344U);

	/*  DMACA ch0 fill of LAN RAM (64 bytes):  */
	wr32(c0, 0xe0010600U, 0x55aa946bU);	/*  datbuf[0]  */
	wr32(c0, 0xe0010204U, 0xe0100000U);	/*  dadr  */
	wr32(c0, 0xe0010224U, 0x6000U);		/*  FILL mode  */
	wr32(c0, 0xe0010210U, 64U);		/*  txcnt  */
	wr32(c0, 0xe0010410U, 0x0eU);		/*  unmask ch0  */
	wr32(c0, 0xe0010220U, 0x0800U);		/*  GO  */
	CHECK_EQ(rd32(c0, 0xe0010210U), 0U);
	CHECK_EQ(rd32(c0, 0xe0010204U), 0xe0100040U);
	CHECK_EQ(rd32(c0, 0xe0100000U), 0x55aa946bU);
	CHECK_EQ(rd32(c0, 0xe010003cU), 0x55aa946bU);

	/*  DMACA ch0 fill across a 256 KB DRAM memblock boundary
	    (0x0003ff00..0x00040100) must split safely at page boundaries:  */
	wr8(c0, 0xfff10003U, 0x80U);		/*  map CE DRAM at 0x00000000  */
	wr32(c0, 0xe0010600U, 0xa55a1234U);	/*  datbuf[0]  */
	wr32(c0, 0xe0010204U, 0x0003ff00U);	/*  dadr straddling 0x40000  */
	wr32(c0, 0xe0010224U, 0x6000U);		/*  FILL mode  */
	wr32(c0, 0xe0010210U, 512U);		/*  txcnt  */
	wr32(c0, 0xe0010410U, 0x0eU);		/*  unmask ch0  */
	wr32(c0, 0xe0010220U, 0x0800U);		/*  GO  */
	CHECK_EQ(rd32(c0, 0xe0010210U), 0U);
	CHECK_EQ(rd32(c0, 0xe0010204U), 0x00040100U);
	CHECK_EQ(rd32(c0, 0x0003ff00U), 0xa55a1234U);
	CHECK_EQ(rd32(c0, 0x000400fcU), 0xa55a1234U);

	/*  DMACA ch1 ABORT (0x200) preserves bit 0x200 while clearing active:  */
	wr32(c0, 0xe00102a4U, 0x2000U);		/*  device-driven SCSI IN  */
	wr32(c0, 0xe0010410U, 0x0dU);		/*  unmask ch1  */
	wr32(c0, 0xe00102a0U, 0x0800U);		/*  GO -> active (0x0100)  */
	CHECK_EQ(rd32(c0, 0xe00102a0U) & 0x0100U, 0x0100U);
	wr32(c0, 0xe00102a0U, 0x0200U);		/*  ABORT  */
	CHECK_EQ(rd32(c0, 0xe00102a0U) & 0x0b00U, 0x0200U);

	/*  Am7990 LANCE CSR0/CSR3 + INIT interrupt:  */
	wr16(c0, 0xe0002006U, 0U);		/*  RAP = CSR0  */
	wr16(c0, 0xe0002002U, 0x0004U);		/*  STOP  */
	CHECK_EQ(rd16(c0, 0xe0002002U), 0x0004U);
	wr16(c0, 0xe0002006U, 3U);		/*  RAP = CSR3  */
	wr16(c0, 0xe0002002U, 0x0004U);		/*  BSWP  */
	CHECK_EQ(rd16(c0, 0xe0002002U), 0x0004U);
	/*  Minimal init block at LAN RAM offset 0x100:  */
	wr32(c0, 0xe0100100U, 0x00440000U);	/*  MODE_LOOP|INTL  */
	wr16(c0, 0xe0002006U, 1U);
	wr16(c0, 0xe0002002U, 0x0100U);
	wr16(c0, 0xe0002006U, 2U);
	wr16(c0, 0xe0002002U, 0x0000U);
	wr16(c0, 0xe0002006U, 0U);
	wr16(c0, 0xe0002002U, 0x0041U);		/*  INIT | INEA  */
	CHECK_EQ(rd16(c0, 0xe0002002U) & 0x01c1U, 0x01c1U);
	CHECK_EQ(rd16(c0, 0xfdfe1822U), 0xfffbU);	/*  IOBgenint bit 2  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0010U);	/*  CEintr bit 4  */
	wr16(c0, 0xe0002002U, 0x0100U);		/*  clear IDON  */
	wr16(c0, 0xfdfe183eU, 0x0004U);
	wr16(c0, 0xfdfff82aU, 0x0010U);
	CHECK_EQ(rd16(c0, 0xfdfe1822U), 0xffffU);

	/*  NCR 53C90 ESP FIFO, flush, and illegal command IRQ + IOBintsent hold-off:  */
	wr8(c0, 0xe001008bU, 0xa5U);		/*  esp_fifo  */
	CHECK_EQ(rd8(c0, 0xe001009fU) & 0x1fU, 1U);
	CHECK_EQ(rd8(c0, 0xe001008bU), 0xa5U);
	CHECK_EQ(rd8(c0, 0xe001009fU) & 0x1fU, 0U);
	wr8(c0, 0xe001008fU, 0x07U);		/*  illegal command  */
	CHECK_EQ(rd8(c0, 0xe000a002U) & 0x80U, 0x00U);	/*  SCSI_INTR low  */
	CHECK_EQ(rd16(c0, 0xfdfe1822U), 0xff7fU);	/*  IOBgenint bit 7  */
	CHECK_EQ(rd16(c0, 0xfdfe183aU), 0xffbfU);	/*  IOBintsent bit 6  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0100U);	/*  CEintr bit 8  */
	/*  Clearing CEintr bit 8 while IOBintsent bit 6 is 0 must hold off re-fire:  */
	wr16(c0, 0xfdfff82aU, 0x0100U);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0000U);
	/*  Re-arming IOBintsent_clr bit 6 while ESP IRQ is still asserted re-delivers:  */
	wr16(c0, 0xfdfe183eU, 0x0040U);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0100U);
	CHECK_EQ(rd8(c0, 0xe0010097U), 0x40U);		/*  ESP_INTR_IC  */
	CHECK_EQ(rd8(c0, 0xe000a002U) & 0x80U, 0x80U);	/*  cleared  */
	wr16(c0, 0xfdfe183eU, 0x0040U);
	wr16(c0, 0xfdfff82aU, 0x0100U);

	/*  FTV VMEbus window: BERR on unmapped address & slot 12 reg:  */
	wr32(c0, 0xfdfe1818U, 0xc0000000U);	/*  IOBftv_bar  */
	wr8(c0, 0xe000a003U, 0xc0U);		/*  IRQ EN | FTV_ENABLE  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xdef00000U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(rd8(c0, 0xfdfff80bU) & 0x36U, 0x06U);	/*  VME BERR, no BTO  */
	CHECK_EQ(rd16(c0, 0xfdfe1832U), 0xf7ffU);	/*  VME BERR bit 11  */
	wr8(c0, 0xfdfe182bU, 0x04U);			/*  clear VME BERR  */
	CHECK_EQ(rd16(c0, 0xfdfe1832U), 0xffffU);

	/*  VME slot 12 register (0xdef00081): R/W mask 0xf7 & IRQ trigger:  */
	wr8(c0, 0xdef00081U, 0x40U);
	CHECK_EQ(rd8(c0, 0xdef00081U) & 0xf7U, 0x40U);
	wr8(c0, 0xfdfe1837U, 0x01U);		/*  enable VME IRQ routing  */
	wr8(c0, 0xdef00081U, 0x7fU);		/*  assert VME IRQ  */
	CHECK_EQ(rd16(c0, 0xfdfe1832U), 0xfdffU);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0008U);
	wr8(c0, 0xdef00081U, 0xffU);
	CHECK_EQ(rd16(c0, 0xfdfe1832U), 0xffffU);
}


static void test_xd88_dp8571_and_ce_scc_irq(void)
{
	struct machine *m = make_xd88(16);
	struct cpu *c0 = m->cpus[0];
	uint8_t sec, mon, yr, jlo, jhi;

	/*  Attach CE & IOB MSPC, map IOB local window at 0xe0000000:  */
	wr8(c0, 0xfdffffe0U, 0U);
	wr8(c0, 0xfdfe1fe0U, 0U);
	wr32(c0, 0xfdfe1810U, 0xe0000000U);
	wr8(c0, 0xe000a003U, 0x80U);		/*  IOB IRQ enable  */
	wr16(c0, 0xfdfff826U, 0x3fffU);		/*  unmask all CE IRQs  */

	/*  DP8571A Bank 2 CMOS RAM: UTekV magic (0x5b) + read/write scratch:  */
	wr8(c0, 0xe0000003U, 0x80U);		/*  MSR = Bank 2  */
	CHECK_EQ(rd8(c0, 0xe0000007U), 0x5bU);	/*  UTekV valid-TOD magic  */
	wr8(c0, 0xe000007bU, 0xa5U);		/*  reg 30 scratch byte  */
	CHECK_EQ(rd8(c0, 0xe000007bU), 0xa5U);

	/*  Bank 0: oscillator OK (PFR bit 6 == 0), battery OK (IRR bit 6 == 0),
	    and valid BCD TOD + Julian day counters:  */
	wr8(c0, 0xe0000003U, 0x00U);		/*  MSR = Bank 0  */
	CHECK_EQ(rd8(c0, 0xe000000fU) & 0x40U, 0x00U);	/*  PFR OSF == 0  */
	CHECK_EQ(rd8(c0, 0xe0000013U) & 0x40U, 0x00U);	/*  IRR LBF == 0  */
	sec = rd8(c0, 0xe000001bU);		/*  reg 6: BCD seconds  */
	mon = rd8(c0, 0xe000002bU);		/*  reg 10: BCD month  */
	yr = rd8(c0, 0xe000002fU);		/*  reg 11: BCD year  */
	jlo = rd8(c0, 0xe0000033U);		/*  reg 12: Julian day low  */
	jhi = rd8(c0, 0xe0000037U);		/*  reg 13: Julian day high  */
	CHECK((sec & 0x0fU) <= 9U && (sec >> 4) <= 5U);
	CHECK((mon & 0x0fU) <= 9U && mon >= 0x01U && mon <= 0x12U);
	CHECK((yr & 0x0fU) <= 9U && (yr >> 4) <= 9U);
	CHECK((jlo & 0x0fU) <= 9U && (jhi & 0x0fU) <= 3U);

	/*  Bank 0 PFR 1 kHz pulse (bit 5) advances on virtual instruction count
	    and clears on read:  */
	(void) rd8(c0, 0xe000000fU);
	c0->ninstrs += 50000;
	CHECK_EQ(rd8(c0, 0xe000000fU) & 0x20U, 0x20U);
	CHECK_EQ(rd8(c0, 0xe000000fU) & 0x20U, 0x00U);

	/*  Timer 0 reload + enable (T0CR=0x03, ICR0 bit 6 = T0IE) -> routes
	    through IOBgenint bit 8 (0x0100), IOBintsent bit 7 (0x0080),
	    and CEintr_sr bit 10 (0x0400):  */
	wr8(c0, 0xe000003fU, 0x22U);		/*  T0 low = 0x0222 (546)  */
	wr8(c0, 0xe0000043U, 0x02U);		/*  T0 high  */
	wr8(c0, 0xe0000007U, 0x03U);		/*  T0CR: enable + reload  */
	wr8(c0, 0xe0000003U, 0x40U);		/*  MSR = Bank 1  */
	wr8(c0, 0xe000000fU, 0x40U);		/*  ICR0: T0IE  */
	wr8(c0, 0xe0000003U, 0x00U);		/*  MSR = Bank 0  */
	c0->ninstrs += 200000;
	CHECK_EQ(rd8(c0, 0xe0000003U) & 0x11U, 0x11U);	/*  MSR.INT | T0F  */
	CHECK_EQ(rd16(c0, 0xfdfe1822U) & 0x0100U, 0x0000U);	/*  IOBgenint bit 8  */
	CHECK_EQ(rd16(c0, 0xfdfe183aU) & 0x0080U, 0x0000U);	/*  IOBintsent bit 7  */
	CHECK_EQ(rd16(c0, 0xfdfff822U) & 0x0400U, 0x0400U);	/*  CEintr bit 10  */
	wr8(c0, 0xe0000003U, 0x10U);		/*  W1C MSR.T0F  */
	CHECK_EQ(rd8(c0, 0xe0000003U) & 0x11U, 0x00U);
	CHECK_EQ(rd16(c0, 0xfdfe1822U) & 0x0100U, 0x0100U);
	wr16(c0, 0xfdfe183eU, 0x0080U);
	wr16(c0, 0xfdfff82aU, 0x0400U);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0000U);

	/*  CE Z85C30 SCC level-sensitive IRQ -> CEintr_sr bit 9 (0x0200):  */
	wr8(c0, 0xfff1400bU, 9U);		/*  WR9: MIE (0x08)  */
	wr8(c0, 0xfff1400bU, 0x08U);
	wr8(c0, 0xfff1400bU, 1U);		/*  WR1: Tx IE (0x02)  */
	wr8(c0, 0xfff1400bU, 0x02U);
	wr8(c0, 0xfff1400fU, 'A');		/*  Tx byte -> asserts TxIP  */
	CHECK_EQ(rd16(c0, 0xfdfff822U) & 0x0200U, 0x0200U);
	wr8(c0, 0xfff1400bU, 0x28U);		/*  WR0: Reset TxIP  */
	CHECK_EQ(rd16(c0, 0xfdfff822U) & 0x0200U, 0x0000U);
}


static void test_xd88_dip_switches_and_menu(void)
{
	char tmpl[] = "/tmp/gxemul-xd88-sw-XXXXXX";
	char rom_tmpl[] = "/tmp/gxemul-xd88-rom-XXXXXX";
	unsigned char dummy_rom[4096];
	char *err = NULL;
	struct machine_config *c, *reloaded;
	struct machine *m;
	struct cpu *c0;
	struct display_menus *menus;
	uint64_t val = 0;
	int fd, rfd;

	fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);

	rfd = mkstemp(rom_tmpl);
	CHECK(rfd >= 0);
	if (rfd < 0) {
		remove(tmpl);
		return;
	}
	memset(dummy_rom, 0, sizeof(dummy_rom));
	CHECK_EQ(write(rfd, dummy_rom, sizeof(dummy_rom)),
	    (ssize_t) sizeof(dummy_rom));
	close(rfd);

	c = machine_config_new();
	machine_config_set(&c->name, "XD88 DIP switch test");
	machine_config_set(&c->type, "xd88");
	machine_config_set(&c->model, "xd88_01");
	machine_config_set(&c->rom, rom_tmpl);
	c->memory_mb = 16;
	c->prom_emulation = false;
	c->net = false;
	c->dip_switches = 0x9b;
	CHECK(machine_config_save(c, tmpl, &err));
	free(err);
	machine_config_free(c);

	c = machine_config_load(tmpl, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	if (c == NULL) {
		remove(tmpl);
		remove(rom_tmpl);
		return;
	}
	CHECK_EQ(c->dip_switches, 0x9b);

	m = emul_add_machine(test_emul, NULL);
	CHECK(machine_config_apply(c, test_emul, m));
	machine_config_free(c);
	if (m->cpus == NULL || m->cpus[0] == NULL) {
		remove(tmpl);
		remove(rom_tmpl);
		return;
	}
	c0 = m->cpus[0];

	/*  Initial value from JSON config:  */
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x9bU);
	CHECK_EQ(dev_xd88_get_switches(m->md.xd88), 0x9bU);

	/*  Four checkable DIP switch actions registered in "DIP Switches":  */
	CHECK_EQ(m->actions.n, 4);
	for (int i = 0; i < 4; i++) {
		CHECK(m->actions.submenu[i] != NULL);
		CHECK(strcmp(m->actions.submenu[i], "DIP Switches") == 0);
		CHECK(m->actions.checked[i] != NULL);
	}

	/*  Menu builds checkable items and syncs checked state:  */
	menus = display_menus(m);
	CHECK(menus != NULL && menus->n_action_items == 4);
	CHECK(menus->action_items[0]->checked);		/*  Verbose ON  */
	CHECK(!menus->action_items[1]->checked);	/*  Auto-boot OFF  */
	CHECK(!menus->action_items[2]->checked);	/*  LAN OFF  */
	CHECK(!menus->action_items[3]->checked);	/*  Setup menu OFF  */

	/*  Toggle 0 (Verbose OFF -> 0x8b) and verify JSON persistence:  */
	display_menu_activate(m, menus->action_items[0]);
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x8bU);
	CHECK(!menus->action_items[0]->checked);
	reloaded = machine_config_load(tmpl, &err);
	CHECK(reloaded != NULL && err == NULL);
	free(err);
	CHECK_EQ(reloaded->dip_switches, 0x8b);
	machine_config_free(reloaded);

	/*  Toggle 1 (Auto-boot ON -> 0x0b):  */
	display_menu_activate(m, menus->action_items[1]);
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x0bU);
	CHECK(menus->action_items[1]->checked);

	/*  Toggle 2 (Auto-boot from LAN ON -> 0x2b):  */
	display_menu_activate(m, menus->action_items[2]);
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x2bU);
	CHECK(menus->action_items[2]->checked);

	/*  Toggle 3 (Setup Menu ON -> 0xdb), then toggle Verbose -> 0x8b
	    (must not land on invalid 0xcb early-diag code):  */
	display_menu_activate(m, menus->action_items[3]);
	CHECK_EQ(rd8(c0, 0xfff10003U), 0xdbU);
	CHECK(menus->action_items[3]->checked);
	CHECK(!menus->action_items[1]->checked);
	CHECK(!menus->action_items[2]->checked);

	display_menu_activate(m, menus->action_items[0]);
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x8bU);
	CHECK(!menus->action_items[3]->checked);

	/*  Debugger settings access:  */
	CHECK_EQ(settings_access(m->settings, "dip_switches", 0, &val),
	    SETTINGS_OK);
	CHECK_EQ(val, 0x8bULL);
	val = 0x1bULL;
	CHECK_EQ(settings_access(m->settings, "dip_switches", 1, &val),
	    SETTINGS_OK);
	CHECK_EQ(rd8(c0, 0xfff10003U), 0x1bU);
	display_menus_update(m);
	CHECK(menus->action_items[0]->checked);
	CHECK(menus->action_items[1]->checked);

	remove(tmpl);
	remove(rom_tmpl);
}


static struct machine *make_xd88_10(int ram_mb)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(test_emul, NULL);
	char type_buf[16] = "xd88";
	char sub_buf[16] = "xd88_10";

	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->physical_ram_in_mb = ram_mb;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	return m;
}


static void test_xd88_10_board_pic_cdp_and_duart(void)
{
	struct machine *m = make_xd88_10(16);
	struct cpu *c0 = m->cpus[0];

	/*  CMMUs: Data CMMU 0 @ 0xfff00000 (ID 0), Code CMMU 0 @ 0xfff04000 (ID 4):  */
	CHECK_EQ(rd32(c0, 0xfff00000U) >> 24, 0x00U);
	CHECK_EQ(rd32(c0, 0xfff04000U) >> 24, 0x04U);

	/*  ce_CSR: PONSW + BANK0/1 + default serial switches (0x8b):  */
	CHECK_EQ(rd32(c0, 0xfff10000U) & 0xffU, 0x8bU);
	CHECK((rd32(c0, 0xfff10000U) & 0x00800000U) != 0);

	/*  Hardcopy status (0xfff30103): bit 7 = 1 (no HC IRQ):  */
	CHECK_EQ(rd8(c0, 0xfff30103U), 0x80U);

	/*  Intel 82C59A PIC: init ICW1..4, unmask IRQ 7, trigger soft IRQ via
	    ce_CSR bit 28 (SMI), poll via OCW3 (0x0c), and Specific EOI (0x67):  */
	wr8(c0, 0xfff1c003U, 0x13U);	/*  ICW1: edge, single, ICW4  */
	wr8(c0, 0xfff1c007U, 0x00U);	/*  ICW2  */
	wr8(c0, 0xfff1c007U, 0x01U);	/*  ICW4  */
	wr8(c0, 0xfff1c007U, 0x7fU);	/*  OCW1: unmask IRQ 7  */
	CHECK_EQ(rd8(c0, 0xfff1c007U), 0x7fU);

	wr32(c0, 0xfff10000U, rd32(c0, 0xfff10000U) | 0x10000000U); /* SMI */
	wr8(c0, 0xfff1c003U, 0x0cU);	/*  OCW3 Poll  */
	CHECK_EQ(rd8(c0, 0xfff1c003U), 0x87U);	/*  valid | IRQ 7  */
	wr32(c0, 0xfff10000U, rd32(c0, 0xfff10000U) & ~0x10000000U);
	wr8(c0, 0xfff1c003U, 0x67U);	/*  Specific EOI IRQ 7  */
	wr8(c0, 0xfff1c003U, 0x0cU);
	CHECK_EQ(rd8(c0, 0xfff1c003U), 0x00U);

	/*  Armed warm reset via ce_CSR bit 30 (WRSTEN) + 0xfff18000:  */
	{
		unsigned char tmp[4] = { 0, 0, 0, 0 };
		c0->running = true;
		wr32(c0, 0xfff10000U, rd32(c0, 0xfff10000U) | 0x40000000U);
		CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff18000U, tmp, 4,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
		CHECK_EQ(c0->running, false);
		wr32(c0, 0xfff10000U, rd32(c0, 0xfff10000U) & ~0x40000000U);
		c0->running = true;
	}

	/*  DP8571A Bank 1 RTMR has CLKRUN (bit 3) and Bank 2 has 0x5b magic:  */
	wr8(c0, 0xfff20003U, 0x40U);	/*  Bank 1  */
	CHECK((rd8(c0, 0xfff20007U) & 0x08U) != 0);
	wr8(c0, 0xfff20003U, 0x80U);	/*  Bank 2  */
	CHECK_EQ(rd8(c0, 0xfff20007U), 0x5bU);

	/*  WE32104 DMAC ch0 mem-to-mem copy + maskr aliasing at +0x490:  */
	wr32(c0, 0x00020000U, 0x11223344U);
	wr32(c0, 0x00020100U, 0x00000000U);
	wr32(c0, 0xfff30490U, 0x00U);	/*  unmask all channels via +0x490  */
	CHECK_EQ(rd32(c0, 0xfff30410U), 0x00U);
	wr32(c0, 0xfff30200U, 0x00020000U);	/*  sadr  */
	wr32(c0, 0xfff30204U, 0x00020100U);	/*  dadr  */
	wr32(c0, 0xfff30210U, 4U);		/*  txcnt  */
	wr32(c0, 0xfff30224U, 0x0080U);		/*  mem->mem  */
	wr32(c0, 0xfff30220U, 0x0800U);		/*  SCR_STR  */
	CHECK_EQ(rd32(c0, 0x00020100U), 0x11223344U);
	CHECK_EQ(rd32(c0, 0xfff30220U) & 0x0101U, 0x0001U);

	/*  CDP + Two-Color (0x80180000) + One-Color (0x80100000) +
	    Packed-Pixel MSKREG (0x80200000) + 32-pixel VRAM latch copy:  */
	wr32(c0, 0x80040000U, 0xffU);		/*  plane_enable = 0xff  */
	wr32(c0, 0x80040004U, 0x2aU);		/*  filter = 0x2a  */
	wr32(c0, 0x80040008U, 0x10U);		/*  wr0 (0-bit) = 0x10  */
	wr32(c0, 0x8004000cU, 0x2aU);		/*  wr1 (1-bit) = 0x2a  */
	wr8(c0, 0x80180000U, 0xa5U);		/*  Two-Color 8 px at (0,0)  */
	CHECK_EQ(rd8(c0, 0x80200000U), 0x2aU);
	CHECK_EQ(rd8(c0, 0x80200001U), 0x10U);
	CHECK_EQ(rd8(c0, 0x80200007U), 0x2aU);
	CHECK_EQ(rd8(c0, 0x80180000U), 0xa5U);

	/*  One-Color transparent stipple leaves 0-bits untouched:  */
	wr32(c0, 0x8004000cU, 0x77U);		/*  wr1 = 0x77  */
	wr8(c0, 0x80100000U, 0x40U);		/*  only pixel 1  */
	CHECK_EQ(rd8(c0, 0x80200000U), 0x2aU);
	CHECK_EQ(rd8(c0, 0x80200001U), 0x77U);

	/*  Packed-Pixel MSKREG persistent (+0x14) and one-shot (+0x10):  */
	wr32(c0, 0x80040014U, 0x00ff00ffU);
	wr32(c0, 0x80200000U, 0x11223344U);
	CHECK_EQ(rd8(c0, 0x80200000U), 0x2aU);	/*  masked out  */
	CHECK_EQ(rd8(c0, 0x80200001U), 0x22U);	/*  written  */
	/*  Persistent mask remains active across multiple writes:  */
	wr32(c0, 0x80200000U, 0x55223344U);
	CHECK_EQ(rd8(c0, 0x80200000U), 0x2aU);
	/*  One-shot mask (+0x10) applies once, then auto-resets to ~0:  */
	wr32(c0, 0x80040010U, 0x00ff0000U);
	CHECK((rd32(c0, 0x80040000U) & 0x80000000U) != 0);
	wr32(c0, 0x80200000U, 0x99223344U);
	CHECK_EQ(rd8(c0, 0x80200000U), 0x2aU);
	CHECK_EQ(rd32(c0, 0x80040000U) & 0x80000000U, 0U);
	CHECK_EQ(rd32(c0, 0x80040014U), 0xffffffffU);

	/*  VideoStatus bit 0 = 1 -> 32-pixel VRAM latch block-copy:  */
	wr8(c0, 0x80020000U, 0x01U);
	(void) rd32(c0, 0x80100000U);		/*  latch pixels 0..31  */
	wr32(c0, 0x80100004U, 0U);		/*  replicate to pixels 32..63  */
	wr8(c0, 0x80020000U, 0x00U);
	CHECK_EQ(rd8(c0, 0x80200020U), 0x2aU);
	CHECK_EQ(rd8(c0, 0x80200021U), 0x22U);

	/*  Bt458 RAMDAC palette write/readback & Bt431 cursor reg readback:  */
	wr8(c0, 0x80020500U, 0x05U);
	wr8(c0, 0x80020504U, 0x12U);
	wr8(c0, 0x80020504U, 0x34U);
	wr8(c0, 0x80020504U, 0x56U);
	wr8(c0, 0x80020500U, 0x05U);
	CHECK_EQ(rd8(c0, 0x80020504U), 0x12U);
	CHECK_EQ(rd8(c0, 0x80020504U), 0x34U);
	CHECK_EQ(rd8(c0, 0x80020504U), 0x56U);

	wr8(c0, 0x80020600U, 0x01U);
	wr8(c0, 0x80020604U, 0x00U);
	wr8(c0, 0x8002060cU, 0x55U);
	wr8(c0, 0x8002060cU, 0x0aU);
	wr8(c0, 0x80020600U, 0x01U);
	CHECK_EQ(rd8(c0, 0x8002060cU), 0x55U);
	CHECK_EQ(rd8(c0, 0x8002060cU), 0x0aU);

	/*  SCN2681 TNT keyboard reset & identify handshake:  */
	wr8(c0, 0x8002013cU, 0x08U);		/*  ROPBC release reset  */
	CHECK_EQ(rd8(c0, 0x8002010cU), 0xf0U);	/*  Self-test OK  */
	wr8(c0, 0x8002010cU, 0x20U);		/*  Identify keyboard  */
	CHECK_EQ(rd8(c0, 0x8002010cU), 0xf1U);	/*  TNT US keyboard  */
	wr8(c0, 0x8002010cU, 0x28U);		/*  Query TNT mode  */
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x02U);	/*  TNT mode rev 2  */

	/*  PROM vector table (0x0000..0x0fff) + DIAGS_CONFIG at 0x1000:  */
	dev_xd88_10_populate_diags_config(m->md.xd88_10);
	CHECK_EQ(rd32(c0, 0x00000000U), 0xc3800000U);	/*  br 0xfe000000  */
	CHECK(rd8(c0, 0x00000021U) != 0);		/*  non-zero page 0  */
	CHECK(rd8(c0, 0x0000007eU) != 0);
	CHECK_EQ(rd32(c0, 0x00001000U), 0xf1d3b597U);
	CHECK_EQ(rd32(c0, 0x00001010U), 16U * 1024U * 1024U);
}


static void test_xd88_10_kbd_immediate_make_break(void)
{
	struct machine *m = make_xd88_10(16);
	struct cpu *c0 = m->cpus[0];
	int h = console_start_slave_inputonly(m, "test_xd88_10_kbd", 0);

	/*  Simulate SDL2 keydown + textinput (CONSOLE_KEY_HOLD + 'r') before
	    SDL_KEYUP arrives.  TNT must emit both make (0x2e) and break (0xae)
	    immediately so UTekV's instruction-counted clock does not falsely
	    auto-repeat a single human keypress ~20 times.  */
	console_key_hold(h);
	console_makeavail(h, 'r');
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);

	CHECK((rd8(c0, 0x80020104U) & 0x01U) != 0);	/*  SRA RxRDY  */
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x2eU);		/*  'r' make  */
	CHECK((rd8(c0, 0x80020104U) & 0x01U) != 0);	/*  break queued  */
	CHECK_EQ(rd8(c0, 0x8002010cU), 0xaeU);		/*  'r' break  */
	CHECK_EQ(rd8(c0, 0x80020104U) & 0x01U, 0U);	/*  FIFO empty  */

	/*  Subsequent CONSOLE_KEY_UP must not emit a duplicate break:  */
	console_key_up(h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	CHECK_EQ(rd8(c0, 0x80020104U) & 0x01U, 0U);

	/*  Shifted key 'R': Shift make, 'r' make, 'r' break, Shift break:  */
	console_key_hold(h);
	console_makeavail(h, 'R');
	console_key_up(h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x01U);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x2eU);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0xaeU);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x81U);
	CHECK_EQ(rd8(c0, 0x80020104U) & 0x01U, 0U);

	/*  Lone Escape followed by CONSOLE_KEY_UP must emit ESC immediately:  */
	console_key_hold(h);
	console_makeavail(h, 0x1b);
	console_key_up(h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x0aU);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x8aU);
	CHECK_EQ(rd8(c0, 0x80020104U) & 0x01U, 0U);

	/*  CSI Up arrow (ESC [ A) emits TNT Up (0x3c / 0xbc):  */
	console_key_hold(h);
	console_makeavail(h, 0x1b);
	console_makeavail(h, '[');
	console_makeavail(h, 'A');
	console_key_up(h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	dev_xd88_10_kbd_poll(m->md.xd88_10, h);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0x3cU);
	CHECK_EQ(rd8(c0, 0x8002010cU), 0xbcU);
	CHECK_EQ(rd8(c0, 0x80020104U) & 0x01U, 0U);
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

	test_xd88_cmmu_and_ce_io();
	test_xd88_fbus_and_ce_intr();
	test_xd88_iob_dmac_lance_esp_vme();
	test_xd88_dp8571_and_ce_scc_irq();
	test_xd88_dip_switches_and_menu();
	test_xd88_10_board_pic_cdp_and_duart();
	test_xd88_10_kbd_immediate_make_break();

	return unit_result();
}
