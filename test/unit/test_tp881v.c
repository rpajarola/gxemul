/*
 *  Unit tests for Tadpole TP881V multi-CPU HyperMODULE support
 *  (src/devices/dev_tp881v.c, src/machines/machine_tp881v.c,
 *   src/core/machine_config.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "dev_z8036.h"
#include "device.h"
#include "devices.h"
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

static struct machine *make_tp881v(int ncpus)
{
	char tmpl[] = "/tmp/gxemul-tp881v-rom-XXXXXX";
	unsigned char dummy[4096];
	char *files[1];
	struct machine *m = emul_add_machine(test_emul, NULL);
	char type_buf[16] = "tp881v";
	char sub_buf[16] = "tp881v";
	int fd;

	memset(dummy, 0, sizeof(dummy));
	fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	CHECK_EQ(write(fd, dummy, sizeof(dummy)), (ssize_t) sizeof(dummy));
	close(fd);

	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->ncpus = ncpus;
	m->physical_ram_in_mb = 32;
	m->prom_emulation = false;
	files[0] = tmpl;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));
	remove(tmpl);
	return m;
}


static void test_tp881v_config_ncpus(void)
{
	static const int valid[] = { 1, 2, 4 };
	static const int invalid[] = { 3, 5, 8 };
	char tmpl[] = "/tmp/gxemul-tp881v-cfg-XXXXXX";
	unsigned char dummy[4096];
	size_t i;
	int fd;

	memset(dummy, 0, sizeof(dummy));
	fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	CHECK_EQ(write(fd, dummy, sizeof(dummy)), (ssize_t) sizeof(dummy));
	close(fd);

	for (i = 0; i < sizeof(valid) / sizeof(valid[0]); i++) {
		char json[512];
		char *err = NULL;
		struct machine_config *c;

		snprintf(json, sizeof(json),
		    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tp881v\","
		    "  \"model\": \"tp881v\", \"cpus\": %d },"
		    "  \"boot\": { \"prom_emulation\": false, \"rom\": \"%s\" } }",
		    valid[i], tmpl);
		c = machine_config_parse(json, NULL, &err);
		CHECK(c != NULL && err == NULL);
		err = machine_config_check_ex(c, false);
		CHECK(err == NULL);
		free(err);
		machine_config_free(c);
	}

	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		char json[512];
		char *err = NULL;
		struct machine_config *c;

		snprintf(json, sizeof(json),
		    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tp881v\","
		    "  \"model\": \"tp881v\", \"cpus\": %d },"
		    "  \"boot\": { \"prom_emulation\": false, \"rom\": \"%s\" } }",
		    invalid[i], tmpl);
		c = machine_config_parse(json, NULL, &err);
		CHECK(c != NULL && err == NULL);
		err = machine_config_check_ex(c, false);
		CHECK(err != NULL && strstr(err, "1, 2, or 4") != NULL);
		free(err);
		machine_config_free(c);
	}

	remove(tmpl);
}


static void test_tp881v_hypermodule_cmmus(int ncpus)
{
	struct machine *m = make_tp881v(ncpus);
	struct cpu *c0 = m->cpus[0];
	int i, slot;

	/*  All HyperMODULE CPUs start running with synchronous M-bus IRQs:  */
	for (i = 0; i < ncpus; i++) {
		CHECK(m->cpus[i]->running);
		CHECK(m->cpus[i]->cd.m88k.immediate_irq);
	}

	/*  Verify 16 CMMU slots at 0xfff00000..0xfff0f000:
	    Code CMMUs at 0..ncpus-1, Data CMMUs at 8..8+ncpus-1,
	    absent slots read as 0.  */
	for (slot = 0; slot < 16; slot++) {
		uint32_t addr = 0xfff00000U + (uint32_t) (slot * 0x1000);
		uint32_t idr = rd32(c0, addr);
		int present = (slot < ncpus) ||
		    (slot >= 8 && slot < 8 + ncpus);

		if (present) {
			CHECK_EQ((idr >> 24) & 0xffU, (uint32_t) slot);
			CHECK_EQ((idr >> 21) & 0x07U, (uint32_t) M88200_ID);
			CHECK_EQ((idr >> 16) & 0x1fU, 9U);
			CHECK_EQ(idr & 0xffffU, 0U);
		} else {
			CHECK_EQ(idr, 0U);
		}
	}

	/*  High CMMU gap 0xfff10000..0xfff1ffff also reads as 0:  */
	CHECK_EQ(rd32(c0, 0xfff10000U), 0U);
}


static void test_tp881v_per_cpu_cio_ipi(void)
{
	struct machine *m = make_tp881v(4);
	struct cpu *c0 = m->cpus[0];
	int i, j;

	/*  Configure CIO 0..3 Port B bit 6 as active-low IPI output
	    (matching TPROM V5.04's cio_init at 0x3868..0x39d8):  */
	for (i = 0; i < 4; i++) {
		uint32_t base = 0xfff80000U + (uint32_t) (i * 0x400);

		wr8(c0, base + Z8036_MICR * 4 + 3, 0x01);	/*  RESET  */
		wr8(c0, base + Z8036_MICR * 4 + 3, 0x00);	/*  clear  */
		wr8(c0, base + Z8036_PB_MODE * 4 + 3, 0x06);	/*  OR-PEV */
		wr8(c0, base + Z8036_PB_IVR * 4 + 3, 0x20);
		wr8(c0, base + Z8036_PB_DDR * 4 + 3, 0xbf);	/*  bit 6 out */
		wr8(c0, base + Z8036_PB_SIOC * 4 + 3, 0x40);
		wr8(c0, base + Z8036_PB_PP * 4 + 3, 0x00);	/*  match 0  */
		wr8(c0, base + Z8036_PB_PT * 4 + 3, 0x00);
		wr8(c0, base + Z8036_PB_PM * 4 + 3, 0x40);	/*  bit 6    */
		wr8(c0, base + Z8036_PB_DATA * 4 + 3, 0x40);	/*  high=off */
		wr8(c0, base + Z8036_PB_CSR * 4 + 3, 0xc0);	/*  SET IE   */
		wr8(c0, base + Z8036_PB_CSR * 4 + 3, 0x20);	/*  CLR IP   */
		wr8(c0, base + Z8036_MICR * 4 + 3, 0xf8);	/*  MIE      */
		wr8(c0, base + Z8036_MCCR * 4 + 3, 0x80);	/*  PBE      */
		CHECK_EQ(m->cpus[i]->cd.m88k.irq_asserted, 0);
	}

	/*  Triggering Port B bit 6 = 0 on CIO i must assert ONLY CPU i's
	    INT pin and report vector 0x2c on CIO i's CVR:  */
	for (i = 0; i < 4; i++) {
		uint32_t base = 0xfff80000U + (uint32_t) (i * 0x400);

		wr8(c0, base + Z8036_PB_DATA * 4 + 3, 0x00);
		for (j = 0; j < 4; j++)
			CHECK_EQ(m->cpus[j]->cd.m88k.irq_asserted,
			    (j == i) ? 1 : 0);
		CHECK_EQ(rd8(c0, base + Z8036_CVR * 4 + 3), 0x2c);

		/*  Deassert IPI and clear IP/IUS:  */
		wr8(c0, base + Z8036_PB_DATA * 4 + 3, 0x40);
		wr8(c0, base + Z8036_PB_CSR * 4 + 3, 0x20);
		for (j = 0; j < 4; j++)
			CHECK_EQ(m->cpus[j]->cd.m88k.irq_asserted, 0);
	}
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

	test_tp881v_config_ncpus();
	test_tp881v_hypermodule_cmmus(1);
	test_tp881v_hypermodule_cmmus(2);
	test_tp881v_hypermodule_cmmus(4);
	test_tp881v_per_cpu_cio_ipi();

	return unit_result();
}
