/*
 *  Unit tests for the Motorola MVME181 single-board computer
 *  (src/machines/machine_mvme88k.c, src/devices/dev_mvme181.c,
 *   and MVME327A high-level BPP GET_CONFIG/CONFIG/READ/WRITE commands).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "cpu.h"
#include "dev_mvme181.h"
#include "dev_mvme327.h"
#include "dev_mvme376.h"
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

static struct machine *make_mvme181(int ram_mb)
{
	static char program[] = "test/FileLoader_A.OUT_M88K";
	char *files[1] = { program };
	struct machine *m = emul_add_machine(test_emul, NULL);
	char type_buf[16] = "mvme88k";
	char sub_buf[16] = "mvme181";

	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->physical_ram_in_mb = ram_mb;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	return m;
}


static void test_mvme181_cmmus_and_relocation(void)
{
	struct machine *m = make_mvme181(8);
	struct cpu *c0 = m->cpus[0];
	unsigned char tmp[4];

	/*  Default CMMU locations: Code at 0xfff7e000, Data at 0xfff7f000.  */
	CHECK_EQ(rd32(c0, 0xfff7e000U) >> 24, MVME181_CMMU_CODE_ID);
	CHECK_EQ((rd32(c0, 0xfff7e000U) >> 21) & 7U, (uint32_t) M88200_ID);
	CHECK_EQ(rd32(c0, 0xfff7f000U) >> 24, MVME181_CMMU_DATA_ID);
	CHECK_EQ((rd32(c0, 0xfff7f000U) >> 21) & 7U, (uint32_t) M88200_ID);

	/*  Unmapped CMMU slot returns bus error on read.  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff10000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);

	/*  Dynamic IDR[31:24] relocation (as exercised by 181-Diag mmu id).  */
	wr32(c0, 0xfff7f000U, 0x6f000000U);
	CHECK_EQ(rd32(c0, 0xfff6f000U) >> 24, 0x6fU);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfff7f000U, tmp, 4, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);

	/*  Restore Data CMMU back to 0xfff7f000.  */
	wr32(c0, 0xfff6f000U, 0x7f000000U);
	CHECK_EQ(rd32(c0, 0xfff7f000U) >> 24, 0x7fU);
}


static void test_mvme181_rom0_and_dram(void)
{
	struct machine *m = make_mvme181(8);
	struct cpu *c0 = m->cpus[0];
	unsigned char rom[0x2000];

	memset(rom, 0, sizeof(rom));
	rom[0] = 0xf4; rom[1] = 0x00; rom[2] = 0x58; rom[3] = 0x00;
	rom[4] = 0xc8; rom[5] = 0x00; rom[6] = 0x04; rom[7] = 0x45;

	dev_mvme181_set_rom(m->md.mvme181, rom, sizeof(rom));

	/*  ROM is visible at both 0xff800000 and reset alias 0x00000000.  */
	CHECK_EQ(rd32(c0, 0xff800000U), 0xf4005800U);
	CHECK_EQ(rd32(c0, 0xff800004U), 0xc8000445U);
	CHECK_EQ(rd32(c0, 0x00000000U), 0xf4005800U);
	CHECK_EQ(rd32(c0, 0x00000004U), 0xc8000445U);

	/*  Setting SCR bit 2 (M181_SCR_ROM0_DIS) exposes DRAM at 0.  */
	wr32(c0, (uint32_t) MVME181_SCR_BASE, M181_SCR_ROM0_DIS);
	wr32(c0, 0x00000000U, 0x12345678U);
	CHECK_EQ(rd32(c0, 0x00000000U), 0x12345678U);
	CHECK_EQ(rd32(c0, 0xff800000U), 0xf4005800U);

	/*  Clearing SCR bit 2 maps ROM0 back over address 0.  */
	wr32(c0, (uint32_t) MVME181_SCR_BASE, 0);
	CHECK_EQ(rd32(c0, 0x00000000U), 0xf4005800U);
}


static void test_mvme181_ssr_scr_and_irqs(void)
{
	struct machine *m = make_mvme181(8);
	struct cpu *c0 = m->cpus[0];
	uint32_t ssr;

	/*  Default straps: SYSCON=1, BOARDMODE=1, DRAM base bits[4:3]=0.  */
	ssr = rd32(c0, (uint32_t) MVME181_SSR_BASE);
	CHECK_EQ(ssr & (M181_SSR_SYSCON | M181_SSR_BOARDMODE |
	    M181_SSR_DRAM_MASK | M181_SSR_ACFAIL),
	    M181_SSR_SYSCON | M181_SSR_BOARDMODE);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);

	/*  Parity error: SSR bit 5 latched, gated by SCR bit 5, cleared by CPEI.  */
	dev_mvme181_set_parity_error(m->md.mvme181, 1);
	CHECK((rd32(c0, (uint32_t) MVME181_SSR_BASE) & M181_IRQ_PARITY) != 0);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);
	wr32(c0, (uint32_t) MVME181_SCR_BASE,
	    M181_SCR_ROM0_DIS | M181_SCR_PEIE);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 1);
	(void) rd32(c0, (uint32_t) MVME181_CPEI_BASE);
	CHECK_EQ(rd32(c0, (uint32_t) MVME181_SSR_BASE) & M181_IRQ_PARITY, 0U);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);

	/*  Abort switch: SSR bit 7 latched, gated by SCR bit 7, cleared by CLRABRT. */
	dev_mvme181_set_abort(m->md.mvme181, 1);
	CHECK((rd32(c0, (uint32_t) MVME181_SSR_BASE) & M181_IRQ_ABORT) != 0);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);
	wr32(c0, (uint32_t) MVME181_SCR_BASE,
	    M181_SCR_ROM0_DIS | M181_SCR_ABORT_IE);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 1);
	(void) rd32(c0, (uint32_t) MVME181_CLRABRT_BASE);
	CHECK_EQ(rd32(c0, (uint32_t) MVME181_SSR_BASE) & M181_IRQ_ABORT, 0U);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);

	/*  MC68681 DUART TXRDYA interrupt -> SSR bit 6, gated by SCR bit 6.  */
	wr32(c0, (uint32_t) MVME181_SCR_BASE, M181_SCR_ROM0_DIS);
	wr32(c0, (uint32_t) MVME181_DUART_BASE + 0x14U, 0x00U);	/*  IMR = 0  */
	CHECK_EQ(rd32(c0, (uint32_t) MVME181_SSR_BASE) & M181_IRQ_DUART, 0U);
	wr32(c0, (uint32_t) MVME181_DUART_BASE + 0x08U, 0x04U);	/*  CRA TXEN  */
	wr32(c0, (uint32_t) MVME181_DUART_BASE + 0x14U, 0x01U);	/*  IMR TXRDYA */
	CHECK((rd32(c0, (uint32_t) MVME181_SSR_BASE) & M181_IRQ_DUART) != 0);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);
	wr32(c0, (uint32_t) MVME181_SCR_BASE,
	    M181_SCR_ROM0_DIS | M181_SCR_DUART_IE);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 1);
	wr32(c0, (uint32_t) MVME181_DUART_BASE + 0x14U, 0x00U);
	CHECK_EQ(c0->cd.m88k.irq_asserted, 0);

	/*  Byte-wide LSB access to DUART CTU/CTL (+0x1b / +0x1f) works too.  */
	wr32(c0, (uint32_t) MVME181_DUART_BASE + 0x18U, 0x12U);
	wr32(c0, (uint32_t) MVME181_DUART_BASE + 0x1cU, 0x34U);
	(void) rd8(c0, (uint32_t) MVME181_DUART_BASE + 0x1bU);
	(void) rd8(c0, (uint32_t) MVME181_DUART_BASE + 0x1fU);
}


static void test_mvme181_vme_a16_and_iack(void)
{
	struct machine *m = make_mvme181(8);
	struct cpu *c0 = m->cpus[0];
	unsigned char tmp[4];

	/*  MVME327A SCSI at VME A16 0xffffa600 responds with host ID 7.  */
	CHECK_EQ(rd8(c0, 0xffffa6ffU), MVME327_DEFAULT_HOST_ID);

	/*  MVME376 Ethernet at VME A16 0xffff1200 + SRAM at 0xfd6c0000.  */
	wr32(c0, MVME376_SRAM_BASE0, 0xdeadbeefU);
	CHECK_EQ(rd32(c0, MVME376_SRAM_BASE0), 0xdeadbeefU);
	(void) rd16(c0, 0xffff1200U);

	/*  Unmapped VME A16 slots (e.g. MVME320 0xffffb007, MVME323 0xffffa020)
	    must terminate with TEA (bus error) so 181Bug probes cleanly.  */
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xffffb007U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xffffa020U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);
	CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xffff1000U, tmp, 1, MEM_READ,
	    CACHE_DATA | PHYSICAL), MEMORY_ACCESS_FAILED);

	/*  VMEVEC IACK returns 0xff when no VME interrupter is active.  */
	CHECK_EQ(rd16(c0, (uint32_t) MVME181_VMEVEC_BASE + 0x0aU), 0x00ffU);
	wr8(c0, 0xffffa606U, 0x00U);	/*  CSR_CONTROL write succeeds  */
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

	test_mvme181_cmmus_and_relocation();
	test_mvme181_rom0_and_dram();
	test_mvme181_ssr_scr_and_irqs();
	test_mvme181_vme_a16_and_iack();

	return unit_result();
}
