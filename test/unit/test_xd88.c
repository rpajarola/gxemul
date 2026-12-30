/*
 *  Unit tests for the Tektronix XD88/01 workstation machine and board devices
 *  (src/machines/machine_xd88.c, src/devices/dev_xd88.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_xd88.h"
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

	/*  WO_BITBUCKET (0xfff18000): writes succeed, reads raise bus error.  */
	wr32(c0, 0xfff18000U, 0xdeadbeefU);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff18000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);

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

	/*  FBUS ID PROMs in slot 1 (CE) and slot 2 (IOB):  */
	for (i = 0; i < 29; i++)
		id[i] = (char) rd8(c0, 0xfdfe1003U + (uint32_t) i * 4U);
	id[29] = '\0';
	CHECK(strstr(id, "XD88 CE") != NULL);

	for (i = 0; i < 29; i++)
		id[i] = (char) rd8(c0, 0xfdfe2003U + (uint32_t) i * 4U);
	id[29] = '\0';
	CHECK(strstr(id, "XD88 IOB") != NULL);

	/*  Empty slot 3 raises DACC with ADR error (0x10).  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdfe3807U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(rd8(c0, 0xfdfff80bU), 0x10U);
	wr8(c0, 0xfdfff803U, 0x80U);		/*  ESR_CLR  */
	CHECK_EQ(rd8(c0, 0xfdfff80bU), 0x00U);

	/*  CE MSPC attach/detach and Broadcast detach with BC=1:  */
	wr8(c0, 0xfdffffe0U, 0U);		/*  CE MSPC attach  */
	CHECK_EQ(rd8(c0, 0xfdfff807U) & 0x5fU, 0x41U);
	wr8(c0, 0xfdfe2fe0U, 0U);		/*  IOB MSPC attach  */
	CHECK_EQ(rd8(c0, 0xfdfe2807U) & 0x5fU, 0x42U);
	wr8(c0, 0xfdfff803U, 0x02U);		/*  BC enable  */
	wr8(c0, 0xfdfe0fe4U, 0U);		/*  Broadcast MSPC detach  */
	CHECK_EQ(rd8(c0, 0xfdfff807U) & 0x40U, 0x00U);
	/*  With CE MSPC detached, off-board IOB fbus_sr read raises DACC:  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdfe2807U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	/*  Re-attach CE MSPC and confirm IOB MSPC was detached too:  */
	wr8(c0, 0xfdffffe0U, 0U);
	CHECK_EQ(rd8(c0, 0xfdfe2807U) & 0x40U, 0x00U);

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
	wr8(c0, 0xfdfe2fe0U, 0U);
	wr32(c0, 0xfdfe2810U, 0xe0000000U);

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
	CHECK_EQ(rd16(c0, 0xfdfe2822U), 0xfffbU);	/*  IOBgenint bit 2  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0010U);	/*  CEintr bit 4  */
	wr16(c0, 0xe0002002U, 0x0100U);		/*  clear IDON  */
	wr16(c0, 0xfdfe283eU, 0x0004U);
	wr16(c0, 0xfdfff82aU, 0x0010U);
	CHECK_EQ(rd16(c0, 0xfdfe2822U), 0xffffU);

	/*  NCR 53C90 ESP FIFO, flush, and illegal command IRQ:  */
	wr8(c0, 0xe001008bU, 0xa5U);		/*  esp_fifo  */
	CHECK_EQ(rd8(c0, 0xe001009fU) & 0x1fU, 1U);
	CHECK_EQ(rd8(c0, 0xe001008bU), 0xa5U);
	CHECK_EQ(rd8(c0, 0xe001009fU) & 0x1fU, 0U);
	wr8(c0, 0xe001008fU, 0x07U);		/*  illegal command  */
	CHECK_EQ(rd8(c0, 0xe000a002U) & 0x80U, 0x00U);	/*  SCSI_INTR low  */
	CHECK_EQ(rd16(c0, 0xfdfe2822U), 0xff7fU);	/*  IOBgenint bit 7  */
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0100U);	/*  CEintr bit 8  */
	CHECK_EQ(rd8(c0, 0xe0010097U), 0x40U);		/*  ESP_INTR_IC  */
	CHECK_EQ(rd8(c0, 0xe000a002U) & 0x80U, 0x80U);	/*  cleared  */
	wr16(c0, 0xfdfe283eU, 0x0040U);
	wr16(c0, 0xfdfff82aU, 0x0100U);

	/*  FTV VMEbus window: BERR on unmapped address & slot 12 reg:  */
	wr32(c0, 0xfdfe2818U, 0xc0000000U);	/*  IOBftv_bar  */
	wr8(c0, 0xe000a003U, 0xc0U);		/*  IRQ EN | FTV_ENABLE  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xdef00000U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(rd8(c0, 0xfdfff80bU) & 0x36U, 0x06U);	/*  VME BERR, no BTO  */
	CHECK_EQ(rd16(c0, 0xfdfe2832U), 0xf7ffU);	/*  VME BERR bit 11  */
	wr8(c0, 0xfdfe282bU, 0x04U);			/*  clear VME BERR  */
	CHECK_EQ(rd16(c0, 0xfdfe2832U), 0xffffU);

	/*  VME slot 12 register (0xdef00081): R/W mask 0xf7 & IRQ trigger:  */
	wr8(c0, 0xdef00081U, 0x40U);
	CHECK_EQ(rd8(c0, 0xdef00081U) & 0xf7U, 0x40U);
	wr8(c0, 0xfdfe2837U, 0x01U);		/*  enable VME IRQ routing  */
	wr8(c0, 0xdef00081U, 0x7fU);		/*  assert VME IRQ  */
	CHECK_EQ(rd16(c0, 0xfdfe2832U), 0xfdffU);
	CHECK_EQ(rd16(c0, 0xfdfff822U), 0x0008U);
	wr8(c0, 0xdef00081U, 0xffU);
	CHECK_EQ(rd16(c0, 0xfdfe2832U), 0xffffU);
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

	return unit_result();
}
