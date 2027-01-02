#ifndef	MACHINE_CONFIG_H
#define	MACHINE_CONFIG_H

/*
 *  Copyright (C) 2026  Rico Pajarola.  All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted provided that the following conditions are met:
 *
 *  1. Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *  2. Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in the
 *     documentation and/or other materials provided with the distribution.
 *  3. The name of the author may not be used to endorse or promote products
 *     derived from this software without specific prior written permission.
 *
 *  THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 *  ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 *  IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 *  ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 *  FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 *  OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 *  HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 *  LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 *  OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 *  SUCH DAMAGE.
 *
 *
 *  A machine configuration: everything needed to set up one emulated
 *  machine, as plain data.  It is read from and written to a JSON file
 *  (machine.json, usually in a directory of its own, with the machine's
 *  disk and ROM images), filled in from command line options, or edited
 *  in the configuration window.  machine_config_create_emul() then sets up
 *  the emulation.  See machine_config.c for the file format.
 */

#include <stdbool.h>
#include <stdint.h>

struct emul;
struct machine;


/*  Drive kinds and buses (for mc_drive):  */
#define	MC_DRIVE_DISK		0
#define	MC_DRIVE_CDROM		1
#define	MC_DRIVE_TAPE		2
#define	MC_DRIVE_FLOPPY		3

#define	MC_BUS_DEFAULT		0
#define	MC_BUS_SCSI		1
#define	MC_BUS_IDE		2

#define	MC_MAX_SLOTS		8	/*  = MACHINE_MAX_TC_SLOTS  */

/*  A UDP or L2TPv3 link to other emulators (or e.g. a bridge):  */
struct mc_net_link {
	bool		enabled;
	int		local_port;	/*  0 = any  */
	int		n_remotes;
	char		**remotes;	/*  "host:port"  */
};

struct mc_drive {
	char		*file;		/*  "" for a drive without a medium  */
	int		kind;		/*  MC_DRIVE_*  */
	int		bus;		/*  MC_BUS_*  */
	int		id;		/*  SCSI ID or IDE unit, -1 = next free  */
	bool		readonly;
	bool		overlay;	/*  writes go to a temporary overlay  */
	bool		boot;		/*  boot from this drive  */

	/*  What the drive says it is (SCSI INQUIRY), "" = the usual:  */
	char		*vendor;	/*  up to 8 characters  */
	char		*product;	/*  up to 16  */
	char		*revision;	/*  up to 4  */
};

struct machine_config {
	char		*path;		/*  the file it was read from, or NULL  */
	char		*dir;		/*  relative paths are relative to this  */

	char		*name;

	/*  Hardware:  */
	char		*type;		/*  e.g. "dec" (see gxemul -H)  */
	char		*model;		/*  e.g. "3min", or "" if none  */
	char		*cpu;		/*  "" = the machine's default  */
	int		ncpus;		/*  0 = default (1)  */
	int		n_threads;	/*  0 = machine default (auto on TC2000,
					    1 elsewhere), -1 = auto, 1..64  */
	int		memory_mb;	/*  0 = default  */
	uint64_t	emulated_hz;	/*  0 = default  */
	char		*byte_order;	/*  "", "big" or "little"  */
	bool		random_memory;
	bool		random_bootstrap_cpu;
	int		serial_nr;	/*  0 = automatic  */
	int		dip_switches;	/*  -1 = machine default, 0..255  */

	/*  Boot:  */
	bool		prom_emulation;
	char		*rom;		/*  system ROM image, "" = none  */
	int		n_load;
	char		**load;		/*  files to load, "[addr:]file"  */
	char		*bootname;	/*  "" = default  */
	char		*bootarg;	/*  NULL = default  */
	bool		force_netboot;
	bool		start_paused;
	char		*nvram;		/*  the RTC's NVRAM file, "" = none  */
	bool		skip_failing_tests;	/*  patch the ROMs' tests  */
	bool		populate_ecu;		/*  pre-populate ECU / NVRAM configuration (e.g. Jensen)  */
	char		*date;		/*  the guest's clock starts with this
					    (see guest_time.c), "" = the host's  */

	/*  Drives:  */
	int		n_drives;
	struct mc_drive	*drives;

	/*  Display and console:  */
	bool		display;
	int		scale;		/*  window size in percent, 0 = fit  */
	int		gfx_cards;	/*  -1 = default  */
	bool		serial_telnet;	/*  serial ports on telnet ports  */
	bool		serial_vt100;	/*  7-bit VT100 translation on serial console  */
	bool		serial_window;	/*  built-in GUI terminal window  */
	char		*serial_terminal; /*  "vt220", "vt220-arc", "dasher"  */
	char		*serial_theme;	/*  "ansi", "green", "amber", "white"  */
	char		*serial_size;	/*  "", "80x24", "80x25", "132x24", "132x43"  */
	bool		serial_backspace_del; /*  Backspace sends DEL (0x7f)  */

	/*  TURBOchannel option ROM images (with a system ROM only):  */
	char		*slot_rom[MC_MAX_SLOTS];	/*  NULL = built-in  */

	/*  Network.  The machine's NICs are on one network, which has any
	    of the simulated gateway (NAT), a UDP or an L2TPv3 link, or
	    else only a host interface or tap device — or else references a
	    named host network profile in settings.json ("default" or ID):  */
	bool		net;
	char		*net_mac;	/*  the first NIC's, "" = automatic  */
	char		*net_profile;	/*  "" = inline, "default" or profile ID  */
	bool		net_nat;	/*  the simulated gateway  */
	char		*net_nat_net;	/*  e.g. "10.0.0.0/8"  */
	char		*net_nat_gateway;	/*  "" = the last address  */
	char		*net_nat_tftp;	/*  read-only TFTP root dir or file  */
	char		*net_nat_bootfile;	/*  BOOTP boot filename  */
	int		n_net_forwards;	/*  host ports passed to the guest  */
	char		**net_forwards;
	struct mc_net_link net_udp;
	struct mc_net_link net_l2tp;
	uint32_t	net_l2tp_session;
	char		*net_l2tp_cookie;
	bool		net_l2tp_counter;
	bool		net_tap;
	char		*net_tapdev;	/*  a host interface or tap device  */

	/*  Extra devices, as for the debugger's device add:  */
	int		n_devices;
	char		**devices;
};


/*  machine_config.c:  */
struct machine_config *machine_config_new(void);
struct machine_config *machine_config_copy(const struct machine_config *);
void machine_config_free(struct machine_config *);
struct machine_config *machine_config_load(const char *path, char **errp);
struct machine_config *machine_config_parse(const char *text,
	const char *path, char **errp);
bool machine_config_save(struct machine_config *, const char *path,
	char **errp);
bool machine_config_is_config_file(const char *path);
char *machine_config_resolve(const struct machine_config *, const char *);
char *machine_config_absolute(const char *path);
bool machine_config_parse_mac(const char *s, unsigned char *mac);
void machine_config_generate_mac(struct machine_config *);
bool machine_config_parse_ipv4(const char *s, uint32_t *ap);
char *machine_config_parse_ipv4_net(const char *s, uint32_t *netp, int *lenp);
char *machine_config_clean_path(const char *path);
char *machine_config_resolve_rom(const struct machine_config *, const char *);
char *machine_config_find_rom(const struct machine_config *, const char *,
	char **zipp);
char *machine_config_normalize(const struct machine_config *, const char *p,
	bool rom);
char *machine_config_check(const struct machine_config *);
char *machine_config_check_ex(const struct machine_config *,
	bool missing_disks_ok);
char *machine_config_summary(const struct machine_config *);
bool machine_config_create_disk(const char *path, int64_t size,
	char **errp);
void machine_config_add_drive(struct machine_config *, const char *file,
	int kind, int id);
void machine_config_remove_drive(struct machine_config *, int i);
void machine_config_add_string(int *np, char ***listp, const char *s);
void machine_config_remove_string(int *np, char ***listp, int i);
void machine_config_set(char **field, const char *value);
bool machine_config_apply(struct machine_config *, struct emul *,
	struct machine *);
bool machine_config_persist_dip_switches(struct machine *, int switches,
	char **errp);
bool machine_config_persist_serial_terminal(struct machine *,
	const char *terminal, const char *size, const char *theme,
	int backspace_del, char **errp);
struct emul *machine_config_create_emul(struct machine_config *);
bool machine_config_make_dir(const char *path);

/*  Exporting a machine to a folder of its own, with its files:  */
#define	MC_EXPORT_COPY		0	/*  copy it into the folder  */
#define	MC_EXPORT_KEEP		1	/*  refer to it where it is  */
#define	MC_EXPORT_OMIT		2	/*  leave it out  */

struct mc_file {
	char		*label;		/*  e.g. "Drive 1 (disk)"  */
	char		*path;		/*  where it is (a clean path)  */
	bool		exists;
	int64_t		size;
	int		action;		/*  MC_EXPORT_*  */
	int		field, index;	/*  (which one it is)  */
};
struct mc_export;
int machine_config_files(const struct machine_config *,
	struct mc_file **listp);
void machine_config_free_files(int n, struct mc_file *list);
struct mc_export *machine_config_export_start(const struct machine_config *,
	const char *dir, int n, const struct mc_file *files, char **errp);
int machine_config_export_step(struct mc_export *, char **errp);
void machine_config_export_progress(const struct mc_export *,
	int64_t *done, int64_t *total, const char **current);
const char *machine_config_export_path(const struct mc_export *);
void machine_config_export_free(struct mc_export *);

/*  Machine descriptions (what the configuration window offers):  */
int machine_config_machine_type(const char *type);
bool machine_config_has_ide(const char *type);
int machine_config_default_bus(const struct machine_config *);
uint64_t machine_config_rom_address(const char *type);
bool machine_config_uses_rom(const struct machine_config *);
bool machine_config_has_prom_emulation(const struct machine_config *);
bool machine_config_has_nvram(const struct machine_config *);
bool machine_config_has_failing_tests(const struct machine_config *);
struct mc_slot {
	int		slot;		/*  TURBOchannel slot number  */
	const char	*device;	/*  e.g. "PMAZ-AA SCSI"  */
};
int machine_config_slots(const struct machine_config *, struct mc_slot *);
int machine_config_max_gfx_cards(const struct machine_config *);

/*  machine_presets.c:  */
struct machine_preset {
	const char	*type;		/*  as in machine.json  */
	const char	*model;		/*  "" for a type without models  */
	const char	*description;
	const char	*json;
};
int machine_presets(const struct machine_preset **listp);

/*  Curated workstation templates (used by the New Machine Wizard):  */
#define	MC_ROM_SLOT_SYSTEM	(-1)
#define	MC_ROM_SLOT_NVRAM	(-2)

struct mc_template_rom {
	const char	*label;		/*  e.g. "System Boot EPROM v1.4"  */
	const char	*filename;	/*  expected name in ROM search path  */
	int		slot;		/*  MC_ROM_SLOT_SYSTEM / NVRAM / 0..7  */
	bool		required;	/*  needed unless PROM emulation on  */
};

struct machine_template {
	const char	*id;		/*  stable ID, e.g. "xd88_10"  */
	const char	*name;		/*  display name  */
	const char	*vendor;	/*  "DEC", "SGI", "Tektronix", ...  */
	const char	*arch;		/*  "MIPS", "Alpha", "Motorola 88K", ...  */
	const char	*type;		/*  machine type alias  */
	const char	*model;		/*  machine subtype alias, or ""  */
	const char	*description;	/*  short summary shown in wizard  */
	const char	*default_os_hint; /*  e.g. "UTekV 3.2d", "IRIX 4.0.5"  */

	bool		has_primary_disk;
	int		default_disk_mb;	/*  default blank disk size  */
	int		default_disk_id;	/*  SCSI ID / IDE unit  */
	const char	*default_disk_model;	/*  optional mc_drive_model  */

	int		install_media_kind;	/*  MC_DRIVE_* or -1  */
	int		install_media_id;	/*  target SCSI/floppy ID  */
	bool		install_media_readonly;	/*  ISO / tape / SGI install  */
	const char	*install_media_hint;	/*  human hint for wizard  */

	int		n_roms;
	const struct mc_template_rom *roms;

	const char	*json;		/*  base machine.json  */
};

int machine_templates(const struct machine_template **listp);
const struct machine_template *machine_template_by_id(const char *id);
struct machine_config *machine_template_instantiate(
	const struct machine_template *t, char **errp);

/*  vm_bundle.c: self-contained VM directory creation, cloning & discovery:  */
#define	VM_BUNDLE_SMALL_BYTES	((int64_t) 16 * 1024 * 1024)
#define	VM_BUNDLE_MAX_DRIVES	64

struct vm_bundle_spec {
	const struct machine_config *cfg;
	const char	*dir;		/*  target VM directory path  */
	int64_t		new_disk_bytes[VM_BUNDLE_MAX_DRIVES];
	bool		copy_roms;	/*  copy system & option ROMs  */
	bool		copy_nvram;	/*  copy existing seed NVRAM  */
	bool		copy_existing_disks;	/*  copy existing hard disks  */
	bool		copy_install_media;	/*  copy CD/tape/RO media  */
	bool		register_recent;	/*  add to recent.json  */
};

struct vm_clone_opts {
	const char	*new_name;	/*  NULL -> "<name> (copy)"  */
	bool		linked_overlay;	/*  overlay source disks vs copy  */
	bool		copy_nvram;	/*  copy existing NVRAM  */
	bool		register_recent;	/*  add clone to recent.json  */
};

void vm_bundle_spec_init(struct vm_bundle_spec *spec,
	const struct machine_config *cfg, const char *dir);
char *vm_bundle_unique_dir(const char *base_dir, const char *name);
bool vm_bundle_create(const struct vm_bundle_spec *spec,
	char **out_json_path, char **errp);
bool vm_bundle_clone(const char *src_json, const char *dst_dir,
	const struct vm_clone_opts *opts, char **out_json_path, char **errp);
int vm_bundle_discover(const char *base_dir, char ***listp);

/*  Headless New Machine Wizard state (src/core/vm_bundle.c):  */
#define	VM_WIZARD_MAX_ROMS	16

enum vm_wizard_disk_mode {
	VM_DISK_CREATE = 0,
	VM_DISK_COPY = 1,
	VM_DISK_OVERLAY = 2,
	VM_DISK_INPLACE = 3
};

struct vm_wizard_rom {
	const struct mc_template_rom *desc;
	char		*path;		/*  resolved or user-picked path  */
	bool		found;		/*  exists on disk or inside zip  */
	char		*zip_source;	/*  non-NULL if extracted from zip  */
};

struct vm_wizard {
	const struct machine_template *tmpl;
	char		*name;
	char		*dir;
	bool		dir_custom;

	/*  Step 2: Firmware & ROMs (PROM emulation is automatic when an
	    optional system ROM is left empty):  */
	bool		supports_prom_emulation;
	int		n_roms;
	struct vm_wizard_rom roms[VM_WIZARD_MAX_ROMS];
	bool		copy_roms;

	/*  Step 3: Storage & Install Media:  */
	enum vm_wizard_disk_mode disk_mode;
	int		disk_mb;
	char		*disk_model;
	char		*existing_disk;
	char		*install_media;
	bool		copy_install_media;

	/*  Step 4: Quick hardware, display/console & network overrides:  */
	int		memory_mb;
	int		ncpus;
	bool		display_enabled;
	int		gfx_cards;	/*  -1 = default, 1..3 on TC  */
	int		max_gfx_cards;
	bool		serial_window;
	char		*serial_terminal;
	bool		net_enabled;
	char		*net_profile;
};

void vm_wizard_init(struct vm_wizard *w);
void vm_wizard_free(struct vm_wizard *w);
bool vm_wizard_select_template(struct vm_wizard *w,
	const struct machine_template *t);
void vm_wizard_set_name(struct vm_wizard *w, const char *name);
void vm_wizard_set_dir(struct vm_wizard *w, const char *dir);
void vm_wizard_set_rom(struct vm_wizard *w, int idx, const char *path);
void vm_wizard_rescan_roms(struct vm_wizard *w);
bool vm_wizard_needs_firmware_step(const struct vm_wizard *w);
bool vm_wizard_firmware_ready(const struct vm_wizard *w);
bool vm_wizard_uses_prom_emulation(const struct vm_wizard *w);
struct machine_config *vm_wizard_build_config(const struct vm_wizard *w,
	int64_t new_disk_bytes[VM_BUNDLE_MAX_DRIVES], char **errp);
bool vm_wizard_create(const struct vm_wizard *w, char **out_json_path,
	char **errp);

/*  Real drives, which a drive can say it is (with its size, for a disk):  */
struct mc_drive_model {
	int		kind;		/*  MC_DRIVE_*  */
	const char	*name;		/*  e.g. "RZ58"  */
	const char	*vendor, *product, *revision;
	int64_t		sectors;	/*  512-byte sectors, 0 = any  */
};
int machine_drive_models(const char *type,
	const struct mc_drive_model **listp);

/*  Per-host named network profile (settings.json "network_profiles"):  */
struct host_net_profile {
	char		*id;		/*  e.g. "nat", "lan-bridge"  */
	char		*label;		/*  human-readable label  */
	bool		builtin;	/*  built-in "nat" / "isolated"  */
	bool		disconnected;	/*  NIC present, host link unplugged  */
	bool		net_nat;
	char		*net_nat_net;
	char		*net_nat_gateway;
	char		*net_nat_tftp;
	char		*net_nat_bootfile;
	bool		net_tap;
	char		*net_tapdev;
	struct mc_net_link net_udp;
	struct mc_net_link net_l2tp;
	uint32_t	net_l2tp_session;
	char		*net_l2tp_cookie;
	bool		net_l2tp_counter;
};

void host_net_profile_init(struct host_net_profile *p);
void host_net_profile_free(struct host_net_profile *p);
void host_net_profile_copy(struct host_net_profile *dst,
	const struct host_net_profile *src);
char *host_net_profile_check(const struct host_net_profile *p);
void machine_config_effective_network(const struct machine_config *c,
	struct host_net_profile *out, bool *fallback_used,
	char **requested_profile);

/*  appdirs.c:  */
const char *appdirs_state_dir(void);
const char *appdirs_machines_dir(void);
void appdirs_set_machines_dir(const char *dir);
const char *appdirs_media_dir(void);
void appdirs_set_media_dir(const char *dir);
int appdirs_recent(char ***listp);
void appdirs_add_recent(const char *path);
void appdirs_remove_recent(const char *path);
const char *appdirs_last_dir(void);
void appdirs_set_last_dir(const char *dir);
const char *appdirs_roms_dir(void);
void appdirs_set_roms_dir(const char *dir);
int appdirs_rom_dirs(char ***listp);
void appdirs_set_rom_dirs(int n, char **list);
int appdirs_rom_search_path(char ***listp);
const char *appdirs_cache_dir(void);

const char *appdirs_default_net_profile(void);
void appdirs_set_default_net_profile(const char *id);
int appdirs_net_profiles(struct host_net_profile **listp);
void appdirs_free_net_profiles(int n, struct host_net_profile *list);
bool appdirs_save_net_profile(const struct host_net_profile *p);
bool appdirs_delete_net_profile(const char *id);
/*  Resolves id ("default", "", NULL, or profile ID) into *out.  Returns true
    if found; if missing on this host, populates *out with the host default
    (or built-in "nat") and returns false.  Caller frees with
    host_net_profile_free(out).  */
bool appdirs_resolve_net_profile(const char *id, struct host_net_profile *out);

void appdirs_get_terminal_defaults(char **size, char **theme, bool *bs_del);
void appdirs_set_terminal_defaults(const char *size, const char *theme,
	bool bs_del);

char *appdirs_vm_override_get(const char *vm_path, const char *key);
void appdirs_vm_override_set(const char *vm_path, const char *key,
	const char *value);

void appdirs_reset(void);

#endif	/*  MACHINE_CONFIG_H  */
