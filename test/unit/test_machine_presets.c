/*
 *  Unit tests for machine presets, UI capability helpers, CPU count validation,
 *  vendor MAC generation, TFTP export listing, and XD88/NCD88K config wiring.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "device.h"
#include "devices.h"
#include "emul.h"
#include "machine.h"
#include "machine_config.h"
#include "memory.h"
#include "misc.h"
#include "net.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"

extern struct settings *global_settings;


static struct machine_config *make_cfg(const char *type, const char *model)
{
	struct machine_config *c = machine_config_new();
	machine_config_set(&c->type, type);
	machine_config_set(&c->model, model);
	c->prom_emulation = false;
	return c;
}


static void test_all_presets_parse_and_match(void)
{
	const struct machine_preset *list;
	int n = machine_presets(&list);
	int i;

	CHECK(n >= 10);
	for (i = 0; i < n; i++) {
		char *err = NULL;
		struct machine_config *c =
		    machine_config_parse(list[i].json, NULL, &err);
		int mt, mst;

		CHECK(c != NULL);
		if (err != NULL) {
			fprintf(stderr, "preset %s/%s parse error: %s\n",
			    list[i].type, list[i].model, err);
			free(err);
		}
		if (c == NULL)
			continue;

		/*  Preset type/model must resolve to a registered machine:  */
		{
			char tbuf[64], mbuf[64];
			snprintf(tbuf, sizeof(tbuf), "%s", c->type);
			snprintf(mbuf, sizeof(mbuf), "%s", c->model);
			CHECK(machine_name_to_type(tbuf, mbuf, &mt, &mst));
		}

		/*  With ROM replaced by an existing file, check_ex(..., true)
		    must pass cleanly for every preset that uses a ROM:  */
		if (machine_config_uses_rom(c)) {
			machine_config_set(&c->rom,
			    "test/FileLoader_A.OUT_M88K");
			err = machine_config_check_ex(c, true);
			if (err != NULL) {
				fprintf(stderr, "preset %s/%s check error: %s\n",
				    list[i].type, list[i].model, err);
			}
			CHECK(err == NULL);
			free(err);
		}

		machine_config_free(c);
	}
}


static void test_m88k_ui_capabilities_and_cpus(void)
{
	struct machine_config *c;
	char *err;

	/*  PROM emulation availability:  */
	c = make_cfg("mvme88k", "mvme181");
	CHECK(!machine_config_has_prom_emulation(c));
	CHECK(!machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	CHECK(!machine_config_has_ide(c->type));
	machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
	c->ncpus = 1;
	err = machine_config_check_ex(c, true);
	CHECK(err == NULL);
	free(err);
	c->ncpus = 2;
	err = machine_config_check_ex(c, true);
	CHECK(err != NULL);
	free(err);
	machine_config_free(c);

	c = make_cfg("mvme88k", "mvme187");
	CHECK(machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(machine_config_has_failing_tests(c));
	machine_config_free(c);

	c = make_cfg("mvme88k", "mvme188");
	CHECK(!machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
	c->ncpus = 4;
	CHECK((err = machine_config_check_ex(c, true)) == NULL);
	free(err);
	c->ncpus = 3;
	CHECK((err = machine_config_check_ex(c, true)) != NULL);
	free(err);
	machine_config_free(c);

	c = make_cfg("aviion", "av4600");
	CHECK(!machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	CHECK(!machine_config_has_ide(c->type));
	machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
	c->ncpus = 2;
	CHECK((err = machine_config_check_ex(c, true)) == NULL);
	free(err);
	c->ncpus = 3;
	CHECK((err = machine_config_check_ex(c, true)) != NULL);
	free(err);
	machine_config_free(c);

	c = make_cfg("luna88k", "luna-88k2");
	CHECK(machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
	c->ncpus = 4;
	CHECK((err = machine_config_check_ex(c, true)) == NULL);
	free(err);
	c->ncpus = 5;
	CHECK((err = machine_config_check_ex(c, true)) != NULL);
	free(err);
	machine_config_free(c);

	c = make_cfg("xd88", "xd88_01");
	CHECK(!machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	CHECK(!machine_config_has_ide(c->type));
	machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
	c->ncpus = 2;
	CHECK((err = machine_config_check_ex(c, true)) != NULL);
	free(err);
	machine_config_free(c);

	c = make_cfg("xd88", "xd88_10");
	CHECK(machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	CHECK(!machine_config_has_ide(c->type));
	c->ncpus = 2;
	CHECK((err = machine_config_check_ex(c, true)) != NULL);
	free(err);
	machine_config_free(c);

	c = make_cfg("ncd88k", "ncd19c");
	CHECK(!machine_config_has_prom_emulation(c));
	CHECK(machine_config_has_nvram(c));
	CHECK(!machine_config_has_failing_tests(c));
	CHECK(!machine_config_has_ide(c->type));
	machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
	c->ncpus = 2;
	CHECK((err = machine_config_check_ex(c, true)) != NULL);
	free(err);
	machine_config_free(c);
}


static void test_vendor_macs_and_tftp_export(void)
{
	unsigned char mac[6];
	struct machine_config *c;
	struct mc_file *files = NULL;
	int n, i;
	bool saw_tftp = false;

	net_random_mac(MACHINE_NCD88K, mac);
	CHECK_EQ(mac[0], 0x00);
	CHECK_EQ(mac[1], 0x00);
	CHECK_EQ(mac[2], 0xa7);

	net_random_mac(MACHINE_MVME88K, mac);
	CHECK_EQ(mac[0], 0x08);
	CHECK_EQ(mac[1], 0x00);
	CHECK_EQ(mac[2], 0x3e);

	net_random_mac(MACHINE_AVIION, mac);
	CHECK_EQ(mac[0], 0x08);
	CHECK_EQ(mac[1], 0x00);
	CHECK_EQ(mac[2], 0x1b);

	net_random_mac(MACHINE_XD88, mac);
	CHECK_EQ(mac[0], 0x08);
	CHECK_EQ(mac[1], 0x00);
	CHECK_EQ(mac[2], 0x11);

	/*  TFTP boot file is included in machine_config_files() for export:  */
	c = make_cfg("ncd88k", "ncd19c");
	c->net = true;
	c->net_nat = true;
	machine_config_set(&c->net_nat_tftp, "test/FileLoader_A.OUT_M88K");
	n = machine_config_files(c, &files);
	for (i = 0; i < n; i++)
		if (strcmp(files[i].label, "TFTP boot file") == 0)
			saw_tftp = true;
	CHECK(saw_tftp);
	machine_config_free_files(n, files);
	machine_config_free(c);
}


static void test_xd88_nvram_persistence(void)
{
	char tmpl[] = "/tmp/gx_xd88_nv_XXXXXX";
	int fd = mkstemp(tmpl);
	FILE *f;
	uint8_t img[32], rd[32];
	struct emul *emul;
	struct machine *m;
	static char program[] = "test/FileLoader_A.OUT_M88K";
	char *files[1] = { program };
	char type_buf[16] = "xd88";
	char sub_buf[16] = "xd88_01";
	uint8_t mac[6] = { 0x08, 0x00, 0x11, 0xaa, 0xbb, 0xcc };
	int i;

	CHECK(fd >= 0);
	close(fd);
	remove(tmpl);

	/*  1. Fresh machine with custom MAC seeds X2444 and persists on STO:  */
	emul = emul_new(NULL);
	m = emul_add_machine(emul, NULL);
	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->physical_ram_in_mb = 16;
	m->nvram_filename = strdup(tmpl);
	memcpy(m->nic_mac, mac, 6);
	m->nic_mac_set = true;
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));

	/*  Attach CE & IOB MSPC, map IOB at 0xe0000000, issue X2444 WREN+STO:  */
	{
		struct cpu *c0 = m->cpus[0];
		unsigned char b4[4];
		uint8_t z = 0;
		uint8_t seq[2] = { 0x84U, 0x81U };
		int k, bit;

		CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdffffe0U, &z, 1,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdfe1fe0U, &z, 1,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		memory_writemax64(c0, b4, 4, 0xe0000000U);
		CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xfdfe1810U, b4, 4,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);

		for (k = 0; k < 2; k++) {
			uint8_t v = 0x00U;
			CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xe0001003U, &v, 1,
			    MEM_WRITE, CACHE_DATA | PHYSICAL),
			    MEMORY_ACCESS_OK);
			for (bit = 7; bit >= 0; bit--) {
				uint8_t di = (seq[k] >> bit) & 1U;
				v = (uint8_t) (0x04U | di);
				CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xe0001003U,
				    &v, 1, MEM_WRITE, CACHE_DATA | PHYSICAL),
				    MEMORY_ACCESS_OK);
				v = (uint8_t) (0x06U | di);
				CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xe0001003U,
				    &v, 1, MEM_WRITE, CACHE_DATA | PHYSICAL),
				    MEMORY_ACCESS_OK);
			}
			v = 0x00U;
			CHECK_EQ(c0->memory_rw(c0, c0->mem, 0xe0001003U, &v, 1,
			    MEM_WRITE, CACHE_DATA | PHYSICAL),
			    MEMORY_ACCESS_OK);
		}
	}

	f = fopen(tmpl, "rb");
	CHECK(f != NULL);
	if (f != NULL) {
		CHECK_EQ(fread(rd, 1, sizeof(rd), f), sizeof(rd));
		fclose(f);
		for (i = 0; i < 6; i++)
			CHECK_EQ(rd[2 + i], mac[i]);
	}

	/*  2. Pre-populated file is loaded back on next init (machine[1]):  */
	memset(img, 0x33, sizeof(img));
	img[2] = 0x08; img[3] = 0x00; img[4] = 0x11;
	img[5] = 0xde; img[6] = 0xad; img[7] = 0x42;
	f = fopen(tmpl, "wb");
	CHECK(f != NULL);
	if (f != NULL) {
		CHECK_EQ(fwrite(img, 1, sizeof(img), f), sizeof(img));
		fclose(f);
	}

	m = emul_add_machine(emul, NULL);
	CHECK(machine_name_to_type(type_buf, sub_buf, &m->machine_type,
	    &m->machine_subtype));
	m->physical_ram_in_mb = 16;
	m->nvram_filename = strdup(tmpl);
	CHECK(emul_machine_setup(m, 1, files, 0, NULL));

	/*  Verify loaded word 1 (bytes[2..3] = 0x0800) & word 3 (0xad42):  */
	{
		struct cpu *c1 = m->cpus[0];
		unsigned char b4[4];
		uint8_t z = 0;
		uint16_t w3 = 0;
		uint8_t rdcmd = (uint8_t) (0x86U | (3U << 3));	/*  READ addr 3 */
		int bit;

		CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xfdffffe0U, &z, 1,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xfdfe1fe0U, &z, 1,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		memory_writemax64(c1, b4, 4, 0xe0000000U);
		CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xfdfe1810U, b4, 4,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);

		CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xe0001003U, &z, 1,
		    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		for (bit = 7; bit >= 0; bit--) {
			uint8_t di = (rdcmd >> bit) & 1U;
			uint8_t v = (uint8_t) (0x04U | di);
			CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xe0001003U, &v, 1,
			    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
			v = (uint8_t) (0x06U | di);
			CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xe0001003U, &v, 1,
			    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		}
		for (bit = 15; bit >= 0; bit--) {
			uint8_t st = 0, v;
			CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xe000a002U, &st, 1,
			    MEM_READ, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
			w3 = (uint16_t) ((w3 << 1) | ((st >> 5) & 1U));
			v = 0x04U;
			CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xe0001003U, &v, 1,
			    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
			v = 0x06U;
			CHECK_EQ(c1->memory_rw(c1, c1->mem, 0xe0001003U, &v, 1,
			    MEM_WRITE, CACHE_DATA | PHYSICAL), MEMORY_ACCESS_OK);
		}
		CHECK_EQ(w3, 0xad42U);
	}

	remove(tmpl);
}


static void test_dip_switches_json_config(void)
{
	char tmpl[] = "/tmp/gxemul-dip-cfg-XXXXXX";
	char *err = NULL;
	struct machine_config *c;
	FILE *f;
	char buf[4096];
	size_t n;
	int fd;

	/*  Hex string, decimal integer, and empty string parsing:  */
	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"xd88\","
	    "  \"model\": \"xd88_01\", \"dip_switches\": \"0x8b\" } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->dip_switches, 0x8b);
	machine_config_free(c);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"xd88\","
	    "  \"model\": \"xd88_01\", \"dip_switches\": 11 } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->dip_switches, 0x0b);
	machine_config_free(c);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"xd88\","
	    "  \"model\": \"xd88_01\", \"dip_switches\": \"\" } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->dip_switches, -1);
	machine_config_free(c);

	/*  Out-of-range and malformed values are rejected:  */
	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"xd88\","
	    "  \"model\": \"xd88_01\", \"dip_switches\": \"0x100\" } }",
	    NULL, &err);
	CHECK(c == NULL && err != NULL);
	free(err);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"xd88\","
	    "  \"model\": \"xd88_01\", \"dip_switches\": 256 } }",
	    NULL, &err);
	CHECK(c == NULL && err != NULL);
	free(err);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"xd88\","
	    "  \"model\": \"xd88_01\", \"dip_switches\": \"bogus\" } }",
	    NULL, &err);
	CHECK(c == NULL && err != NULL);
	free(err);

	/*  Save omits dip_switches when unset (-1) and writes hex when set:  */
	fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);

	c = make_cfg("xd88", "xd88_01");
	CHECK_EQ(c->dip_switches, -1);
	CHECK(machine_config_save(c, tmpl, &err));
	free(err);
	f = fopen(tmpl, "rb");
	CHECK(f != NULL);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);
	CHECK(strstr(buf, "dip_switches") == NULL);

	c->dip_switches = 0x0b;
	CHECK(machine_config_save(c, tmpl, &err));
	free(err);
	machine_config_free(c);

	f = fopen(tmpl, "rb");
	CHECK(f != NULL);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);
	CHECK(strstr(buf, "\"dip_switches\":\t\"0x0b\"") != NULL ||
	    strstr(buf, "\"dip_switches\": \"0x0b\"") != NULL);

	c = machine_config_load(tmpl, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK_EQ(c->dip_switches, 0x0b);
	machine_config_free(c);

	remove(tmpl);
}


static void test_threads_json_config(void)
{
	char tmpl[] = "/tmp/gxemul-threads-cfg-XXXXXX";
	char *err = NULL;
	struct machine_config *c;
	FILE *f;
	char buf[4096];
	size_t n;
	int fd;

	/*  Numeric, "auto", "default", and empty string parsing:  */
	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"cpus\": 4, \"threads\": 8 } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->n_threads, 8);
	machine_config_free(c);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"cpus\": 4, \"threads\": \"auto\" } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->n_threads, -1);
	machine_config_free(c);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"cpus\": 4, \"threads\": \"default\" } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->n_threads, 0);
	machine_config_free(c);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"cpus\": 4, \"threads\": \"\" } }",
	    NULL, &err);
	CHECK(c != NULL && err == NULL);
	CHECK_EQ(c->n_threads, 0);
	machine_config_free(c);

	/*  Out-of-range and malformed values are rejected:  */
	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"threads\": -1 } }",
	    NULL, &err);
	CHECK(c == NULL && err != NULL);
	free(err);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"threads\": 65 } }",
	    NULL, &err);
	CHECK(c == NULL && err != NULL);
	free(err);

	c = machine_config_parse(
	    "{ \"gxemul\": 1, \"machine\": { \"type\": \"tc2000\","
	    "  \"threads\": \"bogus\" } }",
	    NULL, &err);
	CHECK(c == NULL && err != NULL);
	free(err);

	/*  Save omits threads when 0, writes "auto" for -1, number for >0:  */
	fd = mkstemp(tmpl);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	close(fd);

	c = make_cfg("tc2000", "tc2000");
	CHECK_EQ(c->n_threads, 0);
	CHECK(machine_config_save(c, tmpl, &err));
	free(err);
	f = fopen(tmpl, "rb");
	CHECK(f != NULL);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);
	CHECK(strstr(buf, "\"threads\"") == NULL);

	c->n_threads = -1;
	CHECK(machine_config_save(c, tmpl, &err));
	free(err);
	f = fopen(tmpl, "rb");
	CHECK(f != NULL);
	n = fread(buf, 1, sizeof(buf) - 1, f);
	buf[n] = '\0';
	fclose(f);
	CHECK(strstr(buf, "\"threads\":\t\"auto\"") != NULL ||
	    strstr(buf, "\"threads\": \"auto\"") != NULL);

	{
		struct machine_config *r = machine_config_load(tmpl, &err);
		CHECK(r != NULL && err == NULL);
		free(err);
		CHECK_EQ(r->n_threads, -1);
		machine_config_free(r);
	}

	c->n_threads = 4;
	CHECK(machine_config_save(c, tmpl, &err));
	free(err);
	machine_config_free(c);

	c = machine_config_load(tmpl, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK_EQ(c->n_threads, 4);
	machine_config_free(c);

	remove(tmpl);
}


static void test_rs6000_860_capabilities(void)
{
	static const char *const models[2] = { "ibm860", "ibm850" };
	int i;

	for (i = 0; i < 2; i++) {
		struct machine_config *c = make_cfg("prep", models[i]);
		char *err;

		CHECK(!machine_config_has_prom_emulation(c));
		CHECK(machine_config_has_nvram(c));
		CHECK(machine_config_uses_rom(c));
		CHECK(!machine_config_has_failing_tests(c));
		CHECK_EQ(machine_config_default_bus(c), MC_BUS_SCSI);
		machine_config_set(&c->rom, "test/FileLoader_A.OUT_M88K");
		err = machine_config_check_ex(c, true);
		CHECK(err == NULL);
		free(err);

		c->ncpus = 2;
		err = machine_config_check_ex(c, true);
		CHECK(err != NULL);
		free(err);
		c->ncpus = 1;
		err = machine_config_check_ex(c, true);
		CHECK(err == NULL);
		free(err);

		machine_config_free(c);
	}
}


static void test_all_templates(void)
{
	const struct machine_template *list = NULL;
	int n = machine_templates(&list);
	int i, j;

	CHECK(n >= 20);
	for (i = 0; i < n; i++) {
		const struct machine_template *t = &list[i];
		char *err = NULL;
		struct machine_config *c;

		CHECK(t->id != NULL && t->id[0] != '\0');
		CHECK(t->name != NULL && t->name[0] != '\0');
		CHECK(t->vendor != NULL && t->vendor[0] != '\0');
		CHECK(t->arch != NULL && t->arch[0] != '\0');
		CHECK(machine_template_by_id(t->id) == t);

		/*  Unique IDs across all templates:  */
		for (j = 0; j < i; j++)
			CHECK(strcmp(list[j].id, t->id) != 0);

		/*  Instantiation succeeds and sets portable network profile:  */
		c = machine_template_instantiate(t, &err);
		CHECK(c != NULL && err == NULL);
		free(err);
		if (c != NULL) {
			if (c->net)
				CHECK(strcmp(c->net_profile, "default") == 0);
			machine_config_free(c);
		}
	}

	CHECK(machine_template_by_id("nonexistent_template_xyz") == NULL);
	CHECK(machine_template_by_id("testmips") == NULL);
	CHECK(machine_template_by_id("testalpha") == NULL);
	CHECK(machine_template_by_id("decstation_3max_prom") == NULL);
	CHECK(machine_template_by_id("xd88_10") != NULL);
	CHECK(machine_template_by_id("xd88_01") != NULL);
	CHECK(machine_template_by_id("sgi_ip6") != NULL);
	CHECK(machine_template_by_id("mvme187") != NULL);

	/*  Every template type offers curated drive models:  */
	for (i = 0; i < n; i++) {
		const struct mc_drive_model *models = NULL;
		int nm = machine_drive_models(list[i].type, &models);
		CHECK(nm >= 5 && models != NULL);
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

	test_all_presets_parse_and_match();
	test_all_templates();
	test_m88k_ui_capabilities_and_cpus();
	test_rs6000_860_capabilities();
	test_vendor_macs_and_tftp_export();
	test_xd88_nvram_persistence();
	test_dip_switches_json_config();
	test_threads_json_config();

	return unit_result();
}
