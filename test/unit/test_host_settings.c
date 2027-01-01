/*
 *  Unit tests for per-host settings (folders, named network profiles,
 *  terminal defaults, VM overrides) and portable machine.json network
 *  profile resolution.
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
	char cfg_dir[600];

	snprintf(tmp_root, sizeof(tmp_root), "/tmp/gxemul-hostset-XXXXXX");
	CHECK(mkdtemp(tmp_root) != NULL);
	snprintf(cfg_dir, sizeof(cfg_dir), "%s/xdg", tmp_root);
	CHECK(mkdir(cfg_dir, 0755) == 0);
	setenv("HOME", tmp_root, 1);
	setenv("XDG_CONFIG_HOME", cfg_dir, 1);
	appdirs_reset();
}


static void cleanup_temp_env(void)
{
	char cmd[700];

	appdirs_reset();
	if (tmp_root[0] != '\0' && strncmp(tmp_root, "/tmp/gxemul-hostset-", 20) == 0) {
		int rc;
		snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmp_root);
		rc = system(cmd);
		(void) rc;
	}
}


static void test_folders(void)
{
	char expected_machines[600], expected_roms[600];

	snprintf(expected_machines, sizeof(expected_machines), "%s/GXemul",
	    tmp_root);
	snprintf(expected_roms, sizeof(expected_roms), "%s/GXemul/ROMs",
	    tmp_root);

	CHECK(strcmp(appdirs_machines_dir(), expected_machines) == 0);
	CHECK(strcmp(appdirs_roms_dir(), expected_roms) == 0);
	CHECK(appdirs_media_dir() == NULL);

	/*  Changing machines_dir updates default roms_dir too:  */
	appdirs_set_machines_dir("/tmp/custom-vms");
	CHECK(strcmp(appdirs_machines_dir(), "/tmp/custom-vms") == 0);
	CHECK(strcmp(appdirs_roms_dir(), "/tmp/custom-vms/ROMs") == 0);

	appdirs_set_media_dir("/tmp/custom-media");
	CHECK(appdirs_media_dir() != NULL);
	CHECK(strcmp(appdirs_media_dir(), "/tmp/custom-media") == 0);

	/*  Persists across reload:  */
	appdirs_reset();
	CHECK(strcmp(appdirs_machines_dir(), "/tmp/custom-vms") == 0);
	CHECK(strcmp(appdirs_roms_dir(), "/tmp/custom-vms/ROMs") == 0);
	CHECK(appdirs_media_dir() != NULL &&
	    strcmp(appdirs_media_dir(), "/tmp/custom-media") == 0);

	/*  Reverting to defaults:  */
	appdirs_set_machines_dir(NULL);
	appdirs_set_media_dir(NULL);
	appdirs_reset();
	CHECK(strcmp(appdirs_machines_dir(), expected_machines) == 0);
	CHECK(strcmp(appdirs_roms_dir(), expected_roms) == 0);
	CHECK(appdirs_media_dir() == NULL);
}


static void test_network_profiles(void)
{
	struct host_net_profile *list = NULL, p, resolved;
	char *err;
	int n;

	/*  Fresh host has built-in "nat" and "isolated", default "nat":  */
	CHECK(strcmp(appdirs_default_net_profile(), "nat") == 0);
	n = appdirs_net_profiles(&list);
	CHECK_EQ(n, 2);
	CHECK(strcmp(list[0].id, "nat") == 0);
	CHECK(list[0].builtin && list[0].net_nat && !list[0].disconnected);
	CHECK(strcmp(list[1].id, "isolated") == 0);
	CHECK(list[1].builtin && list[1].disconnected);
	appdirs_free_net_profiles(n, list);

	/*  Invalid IDs rejected:  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "");
	CHECK(!appdirs_save_net_profile(&p));
	machine_config_set(&p.id, "default");
	CHECK(!appdirs_save_net_profile(&p));
	machine_config_set(&p.id, "DEFAULT");
	CHECK(!appdirs_save_net_profile(&p));
	machine_config_set(&p.id, "bad id");
	CHECK(!appdirs_save_net_profile(&p));
	host_net_profile_free(&p);

	/*  Save custom NAT profile:  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "lab-nat");
	machine_config_set(&p.label, "Lab NAT");
	p.net_nat = true;
	machine_config_set(&p.net_nat_net, "192.168.50.0/24");
	machine_config_set(&p.net_nat_gateway, "192.168.50.1");
	machine_config_set(&p.net_nat_bootfile, "boot.img");
	err = host_net_profile_check(&p);
	CHECK(err == NULL);
	free(err);
	CHECK(appdirs_save_net_profile(&p));
	host_net_profile_free(&p);

	/*  Save custom Tap profile:  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "lan-bridge");
	machine_config_set(&p.label, "Host Bridge (br0)");
	p.net_tap = true;
	machine_config_set(&p.net_tapdev, "br0");
	err = host_net_profile_check(&p);
	CHECK(err == NULL);
	free(err);
	CHECK(appdirs_save_net_profile(&p));
	host_net_profile_free(&p);

	/*  Save custom L2TPv3 profile:  */
	host_net_profile_init(&p);
	machine_config_set(&p.id, "cluster-l2tp");
	machine_config_set(&p.label, "Cluster L2TP");
	p.net_l2tp.enabled = true;
	p.net_l2tp.local_port = 1701;
	machine_config_add_string(&p.net_l2tp.n_remotes, &p.net_l2tp.remotes,
	    "127.0.0.1:1702");
	p.net_l2tp_session = 42;
	machine_config_set(&p.net_l2tp_cookie, "0123456789abcdef");
	p.net_l2tp_counter = false;
	err = host_net_profile_check(&p);
	CHECK(err == NULL);
	free(err);
	CHECK(appdirs_save_net_profile(&p));
	host_net_profile_free(&p);

	/*  Validation rejects bad profiles:  */
	host_net_profile_init(&p);
	p.net_tap = true;
	err = host_net_profile_check(&p);
	CHECK(err != NULL);
	free(err);
	host_net_profile_free(&p);

	/*  Set default to lab-nat and reload from disk:  */
	appdirs_set_default_net_profile("lab-nat");
	appdirs_reset();

	CHECK(strcmp(appdirs_default_net_profile(), "lab-nat") == 0);
	n = appdirs_net_profiles(&list);
	CHECK_EQ(n, 5);
	CHECK(strcmp(list[0].id, "nat") == 0);
	CHECK(strcmp(list[n - 1].id, "isolated") == 0);
	appdirs_free_net_profiles(n, list);

	/*  Resolve "default" -> lab-nat:  */
	CHECK(appdirs_resolve_net_profile("default", &resolved));
	CHECK(strcmp(resolved.id, "lab-nat") == 0);
	CHECK(resolved.net_nat);
	CHECK(strcmp(resolved.net_nat_net, "192.168.50.0/24") == 0);
	CHECK(strcmp(resolved.net_nat_gateway, "192.168.50.1") == 0);
	CHECK(strcmp(resolved.net_nat_bootfile, "boot.img") == 0);
	host_net_profile_free(&resolved);

	/*  Resolve L2TPv3 profile:  */
	CHECK(appdirs_resolve_net_profile("cluster-l2tp", &resolved));
	CHECK(resolved.net_l2tp.enabled);
	CHECK_EQ(resolved.net_l2tp.local_port, 1701);
	CHECK_EQ(resolved.net_l2tp.n_remotes, 1);
	CHECK(strcmp(resolved.net_l2tp.remotes[0], "127.0.0.1:1702") == 0);
	CHECK_EQ(resolved.net_l2tp_session, 42);
	CHECK(strcmp(resolved.net_l2tp_cookie, "0123456789abcdef") == 0);
	CHECK(!resolved.net_l2tp_counter);
	host_net_profile_free(&resolved);

	/*  Resolve missing profile -> returns false and falls back to default:  */
	CHECK(!appdirs_resolve_net_profile("nonexistent-host-tap", &resolved));
	CHECK(strcmp(resolved.id, "lab-nat") == 0);
	CHECK(resolved.net_nat);
	host_net_profile_free(&resolved);

	/*  Deleting active default resets default to "nat":  */
	CHECK(appdirs_delete_net_profile("lab-nat"));
	CHECK(!appdirs_delete_net_profile("lab-nat"));
	appdirs_reset();
	CHECK(strcmp(appdirs_default_net_profile(), "nat") == 0);
	CHECK(appdirs_resolve_net_profile("default", &resolved));
	CHECK(strcmp(resolved.id, "nat") == 0);
	CHECK(resolved.net_nat);
	host_net_profile_free(&resolved);
}


static void test_terminal_defaults_and_vm_overrides(void)
{
	char *sz = NULL, *th = NULL, *ov = NULL;
	bool bs = true;
	char vm_path[600];

	/*  Defaults:  */
	appdirs_get_terminal_defaults(&sz, &th, &bs);
	CHECK(strcmp(sz, "80x25") == 0);
	CHECK(strcmp(th, "ansi") == 0);
	CHECK(!bs);
	free(sz);
	free(th);

	/*  Save and reload:  */
	appdirs_set_terminal_defaults("132x43", "amber", true);
	appdirs_reset();
	appdirs_get_terminal_defaults(&sz, &th, &bs);
	CHECK(strcmp(sz, "132x43") == 0);
	CHECK(strcmp(th, "amber") == 0);
	CHECK(bs);
	free(sz);
	free(th);

	/*  VM overrides:  */
	snprintf(vm_path, sizeof(vm_path), "%s/vm1/machine.json", tmp_root);
	CHECK(appdirs_vm_override_get(vm_path, "network_profile") == NULL);
	appdirs_vm_override_set(vm_path, "network_profile", "isolated");
	appdirs_reset();
	ov = appdirs_vm_override_get(vm_path, "network_profile");
	CHECK(ov != NULL && strcmp(ov, "isolated") == 0);
	free(ov);

	/*  Delete override:  */
	appdirs_vm_override_set(vm_path, "network_profile", NULL);
	appdirs_reset();
	CHECK(appdirs_vm_override_get(vm_path, "network_profile") == NULL);
}


static void test_machine_config_profiles(void)
{
	char cwd[512], load_abs[700], json[1600];
	char vm_json[600];
	char *err = NULL, *req = NULL;
	struct machine_config *c, *c2;
	struct host_net_profile eff;
	bool fallback = false;
	FILE *f;
	char buf[4096];
	size_t nr;

	CHECK(getcwd(cwd, sizeof(cwd)) != NULL);
	snprintf(load_abs, sizeof(load_abs), "%s/test/FileLoader_ELF_MIPS",
	    cwd);
	snprintf(json, sizeof(json),
	    "{\n"
	    "  \"gxemul\": 1,\n"
	    "  \"name\": \"Portable VM\",\n"
	    "  \"machine\": { \"type\": \"testmips\" },\n"
	    "  \"boot\": { \"load\": [ \"%s\" ] },\n"
	    "  \"network\": {\n"
	    "    \"enabled\": true,\n"
	    "    \"mac\": \"08:00:2b:11:22:33\",\n"
	    "    \"profile\": \"default\"\n"
	    "  }\n"
	    "}\n", load_abs);

	c = machine_config_parse(json, NULL, &err);
	CHECK(c != NULL);
	if (err != NULL) {
		fprintf(stderr, "parse error: %s\n", err);
		free(err);
	}
	CHECK(c->net);
	CHECK(strcmp(c->net_profile, "default") == 0);
	CHECK(!c->net_nat && !c->net_tap && !c->net_udp.enabled &&
	    !c->net_l2tp.enabled);

	/*  Resolves to host default ("nat"):  */
	machine_config_effective_network(c, &eff, &fallback, &req);
	CHECK(!fallback);
	CHECK(req != NULL && strcmp(req, "default") == 0);
	CHECK(eff.net_nat && !eff.disconnected);
	host_net_profile_free(&eff);
	free(req);

	/*  Validation succeeds:  */
	err = machine_config_check_ex(c, true);
	CHECK(err == NULL);
	free(err);

	/*  Save and verify saved JSON stays portable (has "profile", no inline "nat"):  */
	snprintf(vm_json, sizeof(vm_json), "%s/portable.json", tmp_root);
	CHECK(machine_config_save(c, vm_json, &err));
	free(err);
	err = NULL;

	f = fopen(vm_json, "rb");
	CHECK(f != NULL);
	nr = fread(buf, 1, sizeof(buf) - 1, f);
	buf[nr] = '\0';
	fclose(f);
	CHECK(strstr(buf, "\"profile\"") != NULL);
	CHECK(strstr(buf, "\"default\"") != NULL);
	CHECK(strstr(buf, "\"nat\"") == NULL);

	/*  Reload saved file:  */
	c2 = machine_config_load(vm_json, &err);
	CHECK(c2 != NULL && err == NULL);
	free(err);
	err = NULL;
	CHECK(strcmp(c2->net_profile, "default") == 0);

	/*  Per-host VM override switches effective profile without editing machine.json:  */
	appdirs_vm_override_set(vm_json, "network_profile", "isolated");
	machine_config_effective_network(c2, &eff, &fallback, &req);
	CHECK(!fallback);
	CHECK(req != NULL && strcmp(req, "isolated") == 0);
	CHECK(eff.disconnected && !eff.net_nat);
	host_net_profile_free(&eff);
	free(req);
	appdirs_vm_override_set(vm_json, "network_profile", NULL);

	/*  Missing profile falls back to default and sets fallback=true:  */
	machine_config_set(&c2->net_profile, "other-host-bridge");
	machine_config_effective_network(c2, &eff, &fallback, &req);
	CHECK(fallback);
	CHECK(req != NULL && strcmp(req, "other-host-bridge") == 0);
	CHECK(eff.net_nat && !eff.disconnected);
	host_net_profile_free(&eff);
	free(req);

	/*  Apply profile-backed config to a real emul/machine (isolated & NAT):  */
	{
		struct emul *emul = emul_new(NULL);
		struct machine *m1 = emul_add_machine(emul, "test1");
		struct machine *m2 = emul_add_machine(emul, "test2");
		machine_config_set(&c2->net_profile, "isolated");
		CHECK(machine_config_apply(c2, emul, m1));
		CHECK(emul->net != NULL);
		if (emul->net != NULL)
			CHECK(!emul->net->gateway);

		emul->net = NULL;
		machine_config_set(&c2->net_profile, "default");
		CHECK(machine_config_apply(c2, emul, m2));
		CHECK(emul->net != NULL);
		if (emul->net != NULL)
			CHECK(emul->net->gateway);
	}

	/*  Inline backward compatibility: explicit "nat" overrides/clears profile:  */
	{
		const char *inline_json =
		    "{\n"
		    "  \"gxemul\": 1,\n"
		    "  \"machine\": { \"type\": \"testmips\" },\n"
		    "  \"boot\": { \"load\": [ \"test/FileLoader_ELF_MIPS\" ] },\n"
		    "  \"network\": {\n"
		    "    \"enabled\": true,\n"
		    "    \"nat\": { \"net\": \"10.1.0.0/16\", \"gateway\": \"10.1.0.1\" }\n"
		    "  }\n"
		    "}\n";
		struct machine_config *ci =
		    machine_config_parse(inline_json, NULL, &err);
		CHECK(ci != NULL && err == NULL);
		free(err);
		CHECK(ci->net_profile[0] == '\0');
		CHECK(ci->net_nat);
		machine_config_effective_network(ci, &eff, &fallback, NULL);
		CHECK(!fallback);
		CHECK(eff.net_nat);
		CHECK(strcmp(eff.net_nat_net, "10.1.0.0/16") == 0);
		CHECK(strcmp(eff.net_nat_gateway, "10.1.0.1") == 0);
		host_net_profile_free(&eff);
		machine_config_free(ci);
	}

	machine_config_free(c2);
	machine_config_free(c);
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
	test_folders();
	test_network_profiles();
	test_terminal_defaults_and_vm_overrides();
	test_machine_config_profiles();
	cleanup_temp_env();

	return unit_result();
}
