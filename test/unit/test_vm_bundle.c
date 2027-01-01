/*
 *  Unit tests for VM directory bundles (vm_bundle.c):
 *  unique directory naming, asset copy vs. reference policy, sparse disk
 *  creation, cloning (full and linked overlay), and bundle discovery.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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


static char tmp_root[512];


static void setup_temp_env(void)
{
	char cfg_dir[600], machines_dir[600], roms_dir[600];

	snprintf(tmp_root, sizeof(tmp_root), "/tmp/gxemul-vmbundle-XXXXXX");
	CHECK(mkdtemp(tmp_root) != NULL);
	snprintf(cfg_dir, sizeof(cfg_dir), "%s/xdg", tmp_root);
	snprintf(machines_dir, sizeof(machines_dir), "%s/Machines", tmp_root);
	snprintf(roms_dir, sizeof(roms_dir), "%s/ROMs", tmp_root);
	CHECK(mkdir(cfg_dir, 0755) == 0);
	CHECK(mkdir(machines_dir, 0755) == 0);
	CHECK(mkdir(roms_dir, 0755) == 0);

	setenv("HOME", tmp_root, 1);
	setenv("XDG_CONFIG_HOME", cfg_dir, 1);
	appdirs_reset();
	appdirs_set_machines_dir(machines_dir);
	appdirs_set_roms_dir(roms_dir);
}


static void cleanup_temp_env(void)
{
	char cmd[700];

	appdirs_reset();
	if (tmp_root[0] != '\0' &&
	    strncmp(tmp_root, "/tmp/gxemul-vmbundle-", 21) == 0) {
		int rc;
		snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmp_root);
		rc = system(cmd);
		(void) rc;
	}
}


static void write_dummy_file(const char *path, const char *content, size_t pad)
{
	FILE *f = fopen(path, "wb");
	CHECK(f != NULL);
	if (f == NULL)
		return;
	if (content != NULL)
		fwrite(content, 1, strlen(content), f);
	if (pad > 0) {
		CHECK(fseeko(f, (off_t) pad - 1, SEEK_CUR) == 0);
		fputc(0, f);
	}
	fclose(f);
}


static bool file_exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}


static int64_t file_len(const char *path)
{
	struct stat st;
	if (stat(path, &st) != 0)
		return -1;
	return (int64_t) st.st_size;
}


static void test_unique_dir(void)
{
	char *d1, *d2, *d3;

	d1 = vm_bundle_unique_dir(NULL, "Tektronix XD88/01: Test");
	CHECK(d1 != NULL);
	CHECK(strstr(d1, "/Tektronix XD88-01- Test") != NULL);
	CHECK(mkdir(d1, 0755) == 0);

	d2 = vm_bundle_unique_dir(NULL, "Tektronix XD88/01: Test");
	CHECK(d2 != NULL);
	CHECK(strstr(d2, "/Tektronix XD88-01- Test 2") != NULL);
	CHECK(mkdir(d2, 0755) == 0);

	d3 = vm_bundle_unique_dir(NULL, "...");
	CHECK(d3 != NULL);
	CHECK(strstr(d3, "/machine") != NULL);

	free(d1);
	free(d2);
	free(d3);
}


static void test_bundle_create_and_policies(void)
{
	const struct machine_template *t = machine_template_by_id("xd88_01");
	struct machine_config *c, *loaded;
	struct vm_bundle_spec spec;
	char rom_src[600], nvram_src[600], tape_src[600], floppy_src[600];
	char expected_rom[600], expected_nvram[600], expected_disk[600];
	char expected_tape[600], expected_floppy[600];
	char *vm_dir, *json_path = NULL, *err = NULL;

	CHECK(t != NULL);

	/*  Set host terminal defaults and verify template instantiation uses them:  */
	appdirs_set_terminal_defaults("132x43", "green", true);

	c = machine_template_instantiate(t, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK(strcmp(c->net_profile, "default") == 0);
	CHECK(strcmp(c->serial_size, "132x43") == 0);
	CHECK(strcmp(c->serial_theme, "green") == 0);
	CHECK(c->serial_backspace_del);

	/*  Create dummy ROM in shared ROM dir, seed NVRAM, tape, and floppy:  */
	snprintf(rom_src, sizeof(rom_src), "%s/xd88_v1.4.bin",
	    appdirs_roms_dir());
	snprintf(nvram_src, sizeof(nvram_src), "%s/seed_nvram.bin", tmp_root);
	snprintf(tape_src, sizeof(tape_src), "%s/utekv_dist.tap", tmp_root);
	snprintf(floppy_src, sizeof(floppy_src), "%s/boot.flp", tmp_root);
	write_dummy_file(rom_src, "XD88EPROM", 256 * 1024);
	write_dummy_file(nvram_src, "NVRAM", 64);
	write_dummy_file(tape_src, "TAPEDATA", 2048);
	write_dummy_file(floppy_src, "FLOPPY", 1440 * 1024);

	machine_config_set(&c->nvram, nvram_src);
	/*  Attach install tape to drive 1 (tape ID 2) and add a floppy:  */
	CHECK(c->n_drives >= 2);
	machine_config_set(&c->drives[1].file, tape_src);
	c->drives[1].readonly = true;
	machine_config_add_drive(c, floppy_src, MC_DRIVE_FLOPPY, 0);

	vm_dir = vm_bundle_unique_dir(NULL, "My XD88-01");
	vm_bundle_spec_init(&spec, c, vm_dir);
	spec.new_disk_bytes[0] = 4 * 1024 * 1024;	/*  4 MB sparse disk  */

	CHECK(vm_bundle_create(&spec, &json_path, &err));
	if (err != NULL) {
		fprintf(stderr, "vm_bundle_create error: %s\n", err);
		free(err);
		err = NULL;
	}
	CHECK(json_path != NULL && file_exists(json_path));

	/*  Verify asset placement:
	    - ROM copied into bundle
	    - Seed NVRAM copied into bundle
	    - New sparse disk created in bundle (exact 4 MB)
	    - Install tape NOT copied (referenced by path)
	    - Small mutable floppy copied into bundle  */
	snprintf(expected_rom, sizeof(expected_rom), "%s/xd88_v1.4.bin", vm_dir);
	snprintf(expected_nvram, sizeof(expected_nvram), "%s/seed_nvram.bin",
	    vm_dir);
	snprintf(expected_disk, sizeof(expected_disk), "%s/disk.img", vm_dir);
	snprintf(expected_tape, sizeof(expected_tape), "%s/utekv_dist.tap",
	    vm_dir);
	snprintf(expected_floppy, sizeof(expected_floppy), "%s/boot.flp",
	    vm_dir);

	CHECK(file_exists(expected_rom));
	CHECK(file_exists(expected_nvram));
	CHECK(file_exists(expected_disk));
	CHECK_EQ(file_len(expected_disk), 4 * 1024 * 1024);
	CHECK(!file_exists(expected_tape));
	CHECK(file_exists(expected_floppy));

	/*  Reload machine.json and verify relative paths + auto-generated MAC:  */
	loaded = machine_config_load(json_path, &err);
	CHECK(loaded != NULL && err == NULL);
	free(err);
	err = NULL;
	if (loaded != NULL) {
		CHECK(strcmp(loaded->rom, "xd88_v1.4.bin") == 0);
		CHECK(strcmp(loaded->nvram, "seed_nvram.bin") == 0);
		CHECK(strcmp(loaded->drives[0].file, "disk.img") == 0);
		CHECK(strcmp(loaded->drives[1].file, tape_src) == 0);
		CHECK(strcmp(loaded->drives[2].file, "boot.flp") == 0);
		CHECK(loaded->net_mac[0] != '\0');
		CHECK(strcmp(loaded->net_profile, "default") == 0);
		machine_config_free(loaded);
	}

	/*  Re-creating in the same directory must fail without destroying it:  */
	{
		char *j2 = NULL, *e2 = NULL;
		CHECK(!vm_bundle_create(&spec, &j2, &e2));
		CHECK(j2 == NULL && e2 != NULL);
		free(e2);
		CHECK(file_exists(json_path));
	}

	/*  Test copy_roms=false + copy_install_media=true:  */
	{
		char *vm_dir2 = vm_bundle_unique_dir(NULL, "XD88 Shared ROM");
		char *json2 = NULL;
		struct vm_bundle_spec spec2;
		char r2[600], t2[600];

		vm_bundle_spec_init(&spec2, c, vm_dir2);
		spec2.new_disk_bytes[0] = 1024 * 1024;
		spec2.copy_roms = false;
		spec2.copy_install_media = true;

		CHECK(vm_bundle_create(&spec2, &json2, &err));
		free(err);
		err = NULL;

		snprintf(r2, sizeof(r2), "%s/xd88_v1.4.bin", vm_dir2);
		snprintf(t2, sizeof(t2), "%s/utekv_dist.tap", vm_dir2);
		CHECK(!file_exists(r2));	/*  ROM stayed in shared dir  */
		CHECK(file_exists(t2));		/*  tape copied when asked  */

		loaded = machine_config_load(json2, &err);
		CHECK(loaded != NULL && err == NULL);
		free(err);
		if (loaded != NULL) {
			/*  ROM shortened to bare name because it's in roms_dir:  */
			CHECK(strcmp(loaded->rom, "xd88_v1.4.bin") == 0);
			CHECK(strcmp(loaded->drives[1].file,
			    "utekv_dist.tap") == 0);
			machine_config_free(loaded);
		}
		free(json2);
		free(vm_dir2);
	}

	free(json_path);
	free(vm_dir);
	machine_config_free(c);
}


static void test_bundle_clone_and_discover(void)
{
	char src_json[600], clone1_dir[600], clone2_dir[600], unreg_dir[600];
	char *c1_json = NULL, *c2_json = NULL, *err = NULL;
	struct machine_config *orig, *c1, *c2;
	struct vm_clone_opts opts;
	char **found = NULL;
	int n, i;
	bool saw_unreg = false, saw_c1 = false, saw_c2 = false;

	snprintf(src_json, sizeof(src_json), "%s/My XD88-01/machine.json",
	    appdirs_machines_dir());
	orig = machine_config_load(src_json, &err);
	CHECK(orig != NULL && err == NULL);
	free(err);
	err = NULL;

	/*  1. Full clone (copies disk, fresh MAC):  */
	snprintf(clone1_dir, sizeof(clone1_dir), "%s/XD88 Full Clone",
	    appdirs_machines_dir());
	memset(&opts, 0, sizeof(opts));
	opts.new_name = "XD88 Full Clone";
	opts.linked_overlay = false;
	opts.copy_nvram = true;
	opts.register_recent = true;
	CHECK(vm_bundle_clone(src_json, clone1_dir, &opts, &c1_json, &err));
	free(err);
	err = NULL;
	c1 = machine_config_load(c1_json, &err);
	CHECK(c1 != NULL && err == NULL);
	free(err);
	err = NULL;
	if (c1 != NULL && orig != NULL) {
		char d1[640];
		CHECK(strcmp(c1->name, "XD88 Full Clone") == 0);
		CHECK(c1->net_mac[0] != '\0');
		CHECK(strcmp(c1->net_mac, orig->net_mac) != 0);
		CHECK(strcmp(c1->drives[0].file, "disk.img") == 0);
		CHECK(!c1->drives[0].overlay);
		snprintf(d1, sizeof(d1), "%s/disk.img", clone1_dir);
		CHECK(file_exists(d1));
	}

	/*  2. Linked overlay clone (does NOT copy disk, sets overlay=true):  */
	snprintf(clone2_dir, sizeof(clone2_dir), "%s/XD88 Overlay Clone",
	    appdirs_machines_dir());
	opts.new_name = "XD88 Overlay Clone";
	opts.linked_overlay = true;
	opts.register_recent = false;
	CHECK(vm_bundle_clone(src_json, clone2_dir, &opts, &c2_json, &err));
	free(err);
	err = NULL;
	c2 = machine_config_load(c2_json, &err);
	CHECK(c2 != NULL && err == NULL);
	free(err);
	err = NULL;
	if (c2 != NULL && orig != NULL) {
		char d2[640];
		CHECK(strcmp(c2->name, "XD88 Overlay Clone") == 0);
		CHECK(c2->net_mac[0] != '\0');
		CHECK(strcmp(c2->net_mac, orig->net_mac) != 0);
		CHECK(c2->drives[0].overlay);
		snprintf(d2, sizeof(d2), "%s/disk.img", clone2_dir);
		CHECK(!file_exists(d2));
		CHECK(strstr(c2->drives[0].file, "My XD88-01/disk.img") != NULL);
	}

	/*  3. Unregistered bundle in machines_dir is found by vm_bundle_discover():  */
	snprintf(unreg_dir, sizeof(unreg_dir), "%s/Dropped In VM",
	    appdirs_machines_dir());
	CHECK(mkdir(unreg_dir, 0755) == 0);
	{
		char unreg_json[640];
		snprintf(unreg_json, sizeof(unreg_json), "%s/machine.json",
		    unreg_dir);
		write_dummy_file(unreg_json, "{ \"gxemul\": 1 }\n", 0);
	}

	n = vm_bundle_discover(NULL, &found);
	CHECK(n >= 4);
	for (i = 0; i < n; i++) {
		if (strstr(found[i], "Dropped In VM/machine.json") != NULL)
			saw_unreg = true;
		if (strstr(found[i], "XD88 Full Clone/machine.json") != NULL)
			saw_c1 = true;
		if (strstr(found[i], "XD88 Overlay Clone/machine.json") != NULL)
			saw_c2 = true;
		free(found[i]);
	}
	free(found);
	CHECK(saw_unreg);
	CHECK(saw_c1);
	CHECK(saw_c2);

	machine_config_free(c2);
	machine_config_free(c1);
	machine_config_free(orig);
	free(c2_json);
	free(c1_json);
}


static void test_wizard_workflow(void)
{
	struct vm_wizard w;
	char *json_path = NULL, *err = NULL;
	char iso_path[600], sgi_rom[600];
	struct machine_config *c;
	int64_t new_bytes[VM_BUNDLE_MAX_DRIVES];

	vm_wizard_init(&w);

	/*  1. XD88/10 uses PROM emulation -> skips Firmware step:  */
	CHECK(vm_wizard_select_template(&w,
	    machine_template_by_id("xd88_10")));
	CHECK(!vm_wizard_needs_firmware_step(&w));
	CHECK(vm_wizard_firmware_ready(&w));
	CHECK_EQ(w.disk_mb, 300);

	/*  2. DECstation 5000/200: optional system ROM -> PROM emulation
	    automatic when empty, real ROM when provided:  */
	CHECK(vm_wizard_select_template(&w,
	    machine_template_by_id("decstation_3max")));
	CHECK(vm_wizard_needs_firmware_step(&w));
	CHECK(w.supports_prom_emulation);
	CHECK(vm_wizard_firmware_ready(&w));	/*  ROM is optional  */
	CHECK(vm_wizard_uses_prom_emulation(&w));
	c = vm_wizard_build_config(&w, new_bytes, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK(c->prom_emulation);
	CHECK(c->rom[0] == '\0');
	CHECK(c->display);
	machine_config_free(c);

	/*  Picking a real ROM disables PROM emulation automatically; graphics
	    and serial terminal can be configured right in the wizard:  */
	{
		char kn02_rom[600];
		snprintf(kn02_rom, sizeof(kn02_rom), "%s/kn02.bin",
		    appdirs_roms_dir());
		write_dummy_file(kn02_rom, "KN02ROM", 256 * 1024);
		vm_wizard_set_rom(&w, 0, kn02_rom);
		CHECK(!vm_wizard_uses_prom_emulation(&w));
		w.display_enabled = false;
		w.serial_window = true;
		machine_config_set(&w.serial_terminal, "dasher");
		c = vm_wizard_build_config(&w, new_bytes, &err);
		CHECK(c != NULL && err == NULL);
		free(err);
		CHECK(!c->prom_emulation);
		CHECK(strcmp(c->rom, kn02_rom) == 0);
		CHECK(!c->display);
		CHECK(c->serial_window);
		CHECK(strcmp(c->serial_terminal, "dasher") == 0);
		machine_config_free(c);
	}

	/*  3. XD88/01 auto-discovers xd88_v1.4.bin from appdirs_roms_dir():  */
	CHECK(vm_wizard_select_template(&w,
	    machine_template_by_id("xd88_01")));
	CHECK(vm_wizard_needs_firmware_step(&w));
	CHECK(!w.supports_prom_emulation);
	CHECK_EQ(w.n_roms, 1);
	CHECK(w.roms[0].found);
	CHECK(vm_wizard_firmware_ready(&w));
	CHECK(!vm_wizard_uses_prom_emulation(&w));

	/*  Renaming updates folder automatically until customized; explicit
	    folder edits (including clearing while typing) are preserved:  */
	vm_wizard_set_name(&w, "Wizard XD88");
	CHECK(strstr(w.dir, "/Wizard XD88") != NULL);
	vm_wizard_set_dir(&w, "/tmp/my-custom-dir");
	CHECK(w.dir_custom && strcmp(w.dir, "/tmp/my-custom-dir") == 0);
	vm_wizard_set_dir(&w, "");
	CHECK(w.dir_custom && strcmp(w.dir, "") == 0);
	vm_wizard_set_dir(&w, NULL);
	CHECK(!w.dir_custom && strstr(w.dir, "/Wizard XD88") != NULL);
	w.disk_mb = 2;
	CHECK(vm_wizard_create(&w, &json_path, &err));
	CHECK(err == NULL && json_path != NULL);
	free(err);
	err = NULL;
	c = machine_config_load(json_path, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	err = NULL;
	if (c != NULL) {
		char *chk = machine_config_check(c);
		CHECK(chk == NULL);
		free(chk);
		CHECK(strcmp(c->name, "Wizard XD88") == 0);
		CHECK(strcmp(c->rom, "xd88_v1.4.bin") == 0);
		CHECK(strcmp(c->net_profile, "default") == 0);
		machine_config_free(c);
	}
	free(json_path);
	json_path = NULL;

	/*  4. SGI IP6: install media attaches as read-only SCSI disk ID 6:  */
	snprintf(sgi_rom, sizeof(sgi_rom), "%s/ip6prom.bin",
	    appdirs_roms_dir());
	snprintf(iso_path, sizeof(iso_path), "%s/irix405.iso", tmp_root);
	write_dummy_file(sgi_rom, "IP6PROM", 256 * 1024);
	write_dummy_file(iso_path, "IRIXISO", 4096);

	CHECK(vm_wizard_select_template(&w,
	    machine_template_by_id("sgi_ip6")));
	CHECK(w.roms[0].found);
	CHECK(vm_wizard_firmware_ready(&w));
	/*  Without install media -> 1 drive (disk ID 1):  */
	c = vm_wizard_build_config(&w, new_bytes, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK_EQ(c->n_drives, 1);
	machine_config_free(c);
	/*  With install media -> 2 drives (disk ID 1 + RO disk ID 6):  */
	machine_config_set(&w.install_media, iso_path);
	c = vm_wizard_build_config(&w, new_bytes, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK_EQ(c->n_drives, 2);
	CHECK_EQ(c->drives[1].kind, MC_DRIVE_DISK);
	CHECK_EQ(c->drives[1].id, 6);
	CHECK(c->drives[1].readonly);
	CHECK(strcmp(c->drives[1].file, iso_path) == 0);
	machine_config_free(c);

	/*  5. MVME187: Seagate ST31200N drive model sets exact sector size:  */
	CHECK(vm_wizard_select_template(&w,
	    machine_template_by_id("mvme187")));
	CHECK(strcmp(w.disk_model, "Seagate ST31200N") == 0);
	c = vm_wizard_build_config(&w, new_bytes, &err);
	CHECK(c != NULL && err == NULL);
	free(err);
	CHECK_EQ(new_bytes[0], (int64_t) 2061108 * 512);
	CHECK(strcmp(c->drives[0].vendor, "SEAGATE") == 0);
	CHECK(strcmp(c->drives[0].product, "ST31200N") == 0);
	machine_config_free(c);

	vm_wizard_free(&w);
}


int main(void)
{
	global_settings = settings_new();
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();

	setup_temp_env();
	test_unique_dir();
	test_bundle_create_and_policies();
	test_bundle_clone_and_discover();
	test_wizard_workflow();
	cleanup_temp_env();

	return unit_result();
}
