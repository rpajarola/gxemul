# Config Editor Revamp, VM Bundles & Runtime Menus — Design Note

Status: **Approved (Phases 1–4 implemented)**

## 1. Motivation & Goals

GXemul's current configuration window (`src/console/config_ui.c`) works well as
an editor for tweaking an existing `machine.json`, but creating a new virtual
machine from scratch is awkward:

- Every setting is spread across six tabs (`General`, `Firmware`, `Drives`,
  `Display`, `Network`, `Advanced`), forcing the user to know which ROMs,
  option ROMs, NVRAM seeds, SCSI IDs, drive models, and disk sizes each
  machine needs.
- Saving a new machine defaults to picking a path at the end without
  automatically assembling a self-contained VM directory (ROMs, option ROMs,
  and seed NVRAM remain scattered unless manually run through `Export...`).
- Host-specific settings (like bridged `tap0`/`en0` vs. NAT vs. UDP/L2TPv3
  networking, or default terminal preferences) are mixed into per-VM
  `machine.json`, so moving a VM folder to another host requires editing the
  VM config.
- Several host-side bindings that users want to change while a guest is
  running — how the guest NIC connects to the host network, serial-port TCP
  mappings, and floppy media — currently require editing `machine.json` and
  restarting.

This design revamps the workflow along the lines of VMware / VirtualBox while
keeping GXemul's lightweight, self-contained C11 + SDL2 + `microui` stack and
cleanly structuring the C backend so future features (Guest Manager,
detachable/reattachable graphics, Clone and Cluster helpers, or an external
front-end over `--control`) plug straight in.

### Design Principles

1. **Templates first, Expert Mode always one click away:** Creating a new VM
   starts with a guided wizard built on curated machine templates; clicking
   *Customize (Expert Mode)...* opens the full tabbed editor at any time.
2. **Self-contained VM directories by default:** New machines are created as a
   directory (`<machines_dir>/<vm-name>/`) containing `machine.json`, small
   per-VM assets (ROMs, option ROMs, seed NVRAM, floppies), and newly created
   disk images. Large read-only installation media (ISOs, tapes) stay
   referenced by path by default, with an opt-in copy toggle.
3. **Separate guest hardware from host bindings:** `machine.json` describes
   the *virtual hardware* (portable across hosts) and can reference named
   per-host network/display profiles stored in `~/.config/gxemul/settings.json`.
4. **Runtime-changeable host bindings live in regular menus:** Removable media
   (CD-ROM, tape, floppy), board DIP switches, terminal appearance/personality,
   host network attachment, and serial-to-TCP port mappings are all live menu
   items (and control-socket commands) that take effect immediately without
   restarting the guest.
5. **100% backward compatible:** Existing `machine.json` files, CLI flags, and
   `test/boot.sh` guest configs continue to work unchanged.

---

## 2. Architecture Overview

```
                    +-------------------------------------------+
                    |       UI Layer (SDL2 + microui)           |
                    |  - Machine List / Future Guest Manager    |
                    |  - New Machine Wizard (4 steps)           |
                    |  - Expert Mode Editor (6 tabs)            |
                    |  - Host Settings (Paths, Net Profiles)    |
                    |  - Live Window Menus (display_menu.c)     |
                    +---------------------+---------------------+
                                          |
                          clean C APIs (also callable via
                            --control / future front-end)
                                          |
        +--------------------+------------+------------+--------------------+
        |                    |                         |                    |
        v                    v                         v                    v
+---------------+   +------------------+     +------------------+   +---------------+
| Templates     |   | Host Settings    |     | VM Bundle Store  |   | Live Runtime  |
| machine_      |   | appdirs.c        |     | vm_bundle.c      |   | Hooks         |
| presets.c     |   | settings.json:   |     | - create bundle  |   | - net_switch_ |
| - curated     |   |  machines_dir    |     | - copy small     |   |   backend()   |
|   workstation |   |  media_dir       |     |   assets         |   | - console_    |
|   templates   |   |  rom_dirs        |     | - create disks   |   |   tcp_bind()  |
| - ROM/media   |   |  network_profiles|     | - clone /        |   | - floppy      |
|   metadata    |   |  terminal_def    |     |   cluster (fut.) |   |   media swap  |
+---------------+   +------------------+     +------------------+   +---------------+
```

All logic for templates, host settings, VM directory creation/cloning, and live
network/serial switching lives in core C modules (`src/core/`, `src/net/`,
`src/console/console.c`) with zero SDL dependency, so every operation is unit-
testable under `make check` and accessible from both the GUI and `--control`.

---

## 3. Per-Host Global Settings (`settings.json`)

Extend `src/core/appdirs.c` (persisted in `~/.config/gxemul/settings.json`,
`~/Library/Application Support/gxemul/settings.json`, or `%APPDATA%\gxemul\settings.json`):

```json
{
  "last_dir": "/home/user/isos",
  "machines_dir": "/home/user/GXemul",
  "media_dir": "/home/user/GXemul/Media",
  "roms_dir": "/home/user/GXemul/ROMs",
  "rom_dirs": [ "/mnt/assets/roms" ],
  "default_network_profile": "nat",
  "network_profiles": {
    "nat": {
      "label": "NAT (Simulated Gateway)",
      "nat": { "net": "10.0.0.0/8", "gateway": "10.0.0.254" }
    },
    "lan-bridge": {
      "label": "Host Bridge (br0)",
      "tap": { "tapdev": "br0" }
    },
    "cluster": {
      "label": "Local Cluster (UDP)",
      "udp": { "local_port": 15000, "remotes": [ "127.0.0.1:15001" ] }
    },
    "isolated": {
      "label": "Isolated (No External Network)",
      "disconnected": true
    }
  },
  "terminal_defaults": {
    "size": "80x25",
    "theme": "ansi",
    "backspace_del": false
  },
  "vm_overrides": {
    "/home/user/GXemul/xd88-10/machine.json": {
      "network_profile": "lan-bridge"
    }
  }
}
```

### Key Properties

- **Portable `machine.json`:** A VM's `"network"` section separates hardware
  presence & MAC address from the host transport:
  ```json
  "network": {
    "enabled": true,
    "mac": "08:00:11:42:1a:09",
    "profile": "default"
  }
  ```
  - `"profile": "default"` resolves via the current host's
    `default_network_profile` in `settings.json` (falling back to standard NAT
    `10.0.0.0/8` on an unconfigured host).
  - `"profile": "<name>"` resolves that named profile in `settings.json`
    (with a warning + fallback to `default_network_profile` if missing on a
    different host).
  - Inline `"nat"`, `"tap"`, `"udp"`, `"l2tpv3"` fields continue to work
    verbatim with highest precedence when `"profile"` is absent, preserving
    100% compatibility with existing configs and `test/boot.sh`.
- **Non-destructive per-host runtime overrides:** When a user switches a
  running VM's network profile via the live `Network` menu, GXemul can persist
  the choice in `settings.json`'s `vm_overrides` (when the VM uses a profile)
  or update `machine.json` if the user explicitly saves in Expert Mode, so
  moving a VM directory across hosts never breaks host-specific tap interface
  names.
- **Built-in virtual profiles:** `"nat"` (standard NAT) and `"isolated"`
  (disconnected / link down) are always available even on a brand-new host
  with no `settings.json`.

### New C APIs in `src/core/appdirs.c` / `src/include/machine_config.h`

```c
struct host_net_profile {
    char *id;               /* e.g. "nat", "lan-bridge" */
    char *label;            /* human-readable menu label */
    bool disconnected;      /* NIC present, host link unplugged */
    bool net_nat;
    char *net_nat_net;
    char *net_nat_gateway;
    char *net_nat_tftp;
    char *net_nat_bootfile;
    bool net_tap;
    char *net_tapdev;
    struct mc_net_link net_udp;
    struct mc_net_link net_l2tp;
    uint32_t net_l2tp_session;
    char *net_l2tp_cookie;
    bool net_l2tp_counter;
};

const char *appdirs_machines_dir(void);
void appdirs_set_machines_dir(const char *dir);
const char *appdirs_media_dir(void);
void appdirs_set_media_dir(const char *dir);

const char *appdirs_default_net_profile(void);
void appdirs_set_default_net_profile(const char *id);
int appdirs_net_profiles(struct host_net_profile **listp);
void appdirs_free_net_profiles(int n, struct host_net_profile *list);
bool appdirs_save_net_profile(const struct host_net_profile *p);
bool appdirs_delete_net_profile(const char *id);
bool appdirs_resolve_net_profile(const char *id, struct host_net_profile *out);

void appdirs_get_terminal_defaults(char **size, char **theme, bool *bs_del);
void appdirs_set_terminal_defaults(const char *size, const char *theme, bool bs_del);
```

---

## 4. Machine Templates (`src/core/machine_presets.c`)

Evolve the flat `machine_preset` array into structured **machine templates**.
A template represents a concrete, ready-to-use workstation configuration (such
as *"Tektronix XD88/10 (Redwing)"*, *"Tektronix XD88/01 (Blackbird)"*, *"SGI
Personal IRIS 4D/20 (IP6)"*, *"DECstation 5000/200 (Real ROM)"*, *"DECstation
5000/200 (PROM Emulation)"*, *"Motorola MVME187 (SYSTEM V/88)"*, *"IBM RS/6000
Model 860 (AIX 4.1.5)"*). Multiple templates may share the same `(type, model)`.

```c
struct mc_template_rom {
    const char *label;      /* e.g. "System Boot EPROM v1.4", "SCSI Option ROM (slot 5)" */
    const char *filename;   /* expected filename in ROM search path, e.g. "xd88_v1.4.bin" */
    int slot;               /* -1 = system ROM, -2 = seed NVRAM, 0..7 = TURBOchannel slot */
    bool required;          /* blocks Create/Start unless present or PROM emulation on */
};

struct machine_template {
    const char *id;                 /* stable ID, e.g. "xd88_10" */
    const char *name;               /* display name, e.g. "Tektronix XD88/10 (Redwing)" */
    const char *vendor;             /* grouping: "DEC", "SGI", "Tektronix", "Motorola", ... */
    const char *arch;               /* "MIPS", "Alpha", "Motorola 88K", "PowerPC", ... */
    const char *type;               /* machine type alias */
    const char *model;              /* machine subtype alias, or "" */
    const char *description;        /* 1-3 sentence summary shown in wizard */
    const char *default_os_hint;    /* e.g. "UTekV 3.2d", "IRIX 4.0.5", "Ultrix / NetBSD" */

    /* Primary disk defaults: */
    bool has_primary_disk;
    int default_disk_mb;            /* e.g. 300 (XD88), 1000 (SGI), 2048 (DECstation) */
    int default_disk_id;            /* SCSI ID / IDE unit */
    const char *default_disk_model; /* optional mc_drive_model name, e.g. "Seagate ST31200N" */

    /* Optional installation medium slot: */
    int install_media_kind;         /* MC_DRIVE_CDROM / TAPE / FLOPPY / DISK, or -1 */
    int install_media_id;           /* e.g. 4 (CD), 2 (XD88 tape), 5 (MVME tape), 6 (SGI CD-as-disk) */
    bool install_media_readonly;    /* true for ISO/tape/SGI CD-as-disk */
    const char *install_media_hint; /* e.g. "UTekV 3.2d distribution or miniroot .tap" */

    /* Expected ROM / option ROM / seed NVRAM descriptors: */
    int n_roms;
    const struct mc_template_rom *roms;

    /* Base machine.json (sets CPUs, RAM, graphics/terminal, boot flags, network profile): */
    const char *json;
};
```

### Template Highlights

- Every existing preset in `src/core/machine_presets.c` is promoted to a
  `machine_template` with accurate disk size defaults, drive models, ROM lists,
  and install media slots (e.g., XD88/01 defaults to 300 MB disk ID 0 + tape
  ID 2 + `xd88_v1.4.bin`; SGI IP6 defaults to 1000 MB disk ID 1 + read-only
  CD-as-disk ID 6 + `ip6prom.bin`; MVME187 defaults to Seagate ST31200N disk
  ID 0 + tape ID 5 + `187bug2.2.bin`).
- Templates with `"network": { "enabled": true, "profile": "default" }`
  automatically pick up the host's default network profile at creation time.
- Existing `machine_presets()` continues to work (or delegates to the template
  table) so unit tests and existing callers stay green.

---

## 5. Self-Contained VM Directories (`src/core/vm_bundle.c`)

When a new machine is created through the wizard (or `Save As`), GXemul
creates a self-contained directory `<machines_dir>/<slug>/`:

```
~/GXemul/Tektronix XD88-01/
  machine.json          # relative paths for bundled files; portable network profile
  xd88_v1.4.bin         # copied from ROM search path (small asset)
  nvram.bin             # copied seed NVRAM (if provided) or created on boot
  disk.img              # newly created sparse disk image
```

### Asset Placement Policy

| Asset Class | Default Behavior in Wizard | User Override |
|---|---|---|
| **System ROMs & Option ROMs** (typically 32 KB – 2 MB) | Auto-found via `appdirs_rom_search_path()` and **copied into the VM directory** (`"rom": "xd88_v1.4.bin"`) | Uncheck *"Copy ROMs into VM folder"* to reference by name from shared ROM folders |
| **Seed NVRAM / Floppy images** (small mutable files, ≤ 16 MB) | **Copied into the VM directory** (so each VM has its own writable NVRAM/floppy) | Optional reference |
| **New hard disk images** | **Created sparse** inside the VM directory (`disk.img`) | Choose custom size / drive model |
| **Existing hard disk image** (if user picks one instead of creating blank) | Prompt choice: **Copy into VM folder** (default), **Use via temporary overlay**, or **Use in place** | Explicit radio option |
| **Large read-only install media** (CD-ROM ISOs, tapes, SGI install disk) | **Referenced by path** (avoids duplicating 600 MB ISOs per VM) | Optional *"Copy install media into VM folder"* checkbox |

Small-file threshold constant: `VM_BUNDLE_SMALL_BYTES = 16 * 1024 * 1024`
(16 MB). Copying reuses the sparse-aware file copy logic already written for
`machine_config_export_*` in `src/core/machine_config.c`.

### Bundle C API (`src/core/vm_bundle.c`)

```c
struct vm_bundle_spec {
    struct machine_config *cfg;     /* desired config (template + wizard inputs) */
    const char *dir;                /* target VM directory path */
    int64_t new_disk_bytes[64];     /* size for any non-existent disk drive */
    bool copy_roms;                 /* default true */
    bool copy_nvram;                /* default true */
    bool copy_existing_disks;       /* default true when user picks existing disk */
    bool copy_install_media;        /* default false */
};

/* Creates directory, copies selected assets, creates sparse disks,
   generates MAC if unset, writes machine.json, adds to recent list. */
bool vm_bundle_create(const struct vm_bundle_spec *spec, char **out_json_path,
    char **errp);

/* Future hooks (Phase 5): */
struct vm_clone_opts {
    const char *new_name;
    bool linked_overlay;    /* true = overlay on source disk; false = sparse copy */
    bool copy_nvram;        /* default true */
};
bool vm_bundle_clone(const char *src_json, const char *dst_dir,
    const struct vm_clone_opts *opts, char **out_json_path, char **errp);
```

---

## 6. New Machine Wizard & Expert Mode UI (`src/console/config_ui.c`)

### Machine List (`SCREEN_LIST`)

- Displays known VMs (scanning `machines_dir` for `*/machine.json` merged with
  `recent.json`, deduplicated by canonical path).
- Buttons:
  - **New Machine...** → launches the **New Machine Wizard** (`SCREEN_WIZARD`)
  - **Open...** → opens an existing `machine.json` or VM directory
  - **Edit** → opens **Expert Mode** (`SCREEN_EDITOR`) directly for the selected VM
  - **Clone...** (replaces awkward `Duplicate` that left disk paths pointing
    at the original VM's disk!) → creates a proper cloned VM directory with a
    fresh MAC address and copied/overlay disk
  - **Export...**, **Forget**, **Settings...**, **Start**

### New Machine Wizard (`SCREEN_WIZARD`)

A clean 4-step guided flow with a step indicator bar across the top
(`1. Template  >  2. Firmware  >  3. Storage & Media  >  4. Summary`):

1. **Step 1 — Choose Template & Name**
   - Left pane: filter/search box + architecture/vendor filter pills (`All`,
     `DEC`, `SGI`, `Tektronix`, `Motorola`, `IBM`, `Other`) + scrollable
     template list.
   - Right pane: selected template description, hardware defaults summary
     (CPU, RAM, display/terminal, boot method), and recommended OS hint.
   - Bottom fields: **Machine Name** (pre-filled from template, auto-deduped
     like `Tektronix XD88/10 2` if folder exists) and **Folder** (defaults to
     `<machines_dir>/<slug>`, with Browse).
   - Quick toggle: *"Expert Mode (all machines & raw editor)..."* link for
     users who want a non-templated machine (`testmips`, `evbarm`, etc.).

2. **Step 2 — Firmware & ROMs**
   - Lists each `mc_template_rom` (system ROM, option ROMs, seed NVRAM).
   - Automatically searches `appdirs_rom_search_path()` and displays status per
     ROM:
     - `Found: /path/to/xd88_v1.4.bin` (green) with Browse to pick another
     - `Missing (required)` (red) with Browse + link to *Settings...* to add a
       ROM folder
   - For templates supporting both real ROM and PROM emulation (e.g.
     DECstation, LUNA-88K), offers a clear radio toggle: *Use real ROM* vs.
     *Use built-in PROM emulation (no ROM needed)*.
   - Checkbox: **Copy ROMs and NVRAM into VM folder** (checked by default).
   - If the template needs no ROMs (e.g. `xd88_10` PROM emulation), Step 2 is
     auto-skipped (or shown as a one-line "Uses built-in PROM emulation" note
     in Summary).

3. **Step 3 — Storage & Installation Media**
   - **Primary Disk** (when `has_primary_disk`):
     - Radio: **(o) Create a new disk image** (`disk.img` inside VM folder;
       size pre-filled from template, e.g. `300 MB` / `1024 MB`, plus drive
       model dropdown for DEC/MVME templates).
     - Radio: **( ) Use an existing disk image** (Browse + Copy into VM
       folder / Use via temporary overlay / Use in place).
   - **Installation Media** (when `install_media_kind >= 0`):
     - Labelled specifically for the template (e.g. *"Installation Tape
       (.tap, SCSI ID 2)"* or *"Installation CD-ROM (.iso, SCSI ID 4)"*).
     - Optional file picker (starts in `media_dir` if configured, or `last_dir`),
       with *"Leave empty (insert later from Media menu)"* as default and
       optional *"Copy into VM folder"* checkbox (unchecked by default).

4. **Step 4 — Review & Create**
   - Clean summary card: Template, Folder, Memory & CPUs (with inline quick
     RAM / CPU tweak right here for convenience!), Firmware, Primary Disk,
     Install Media, Display/Terminal (inheriting host terminal defaults), and
     **Network** dropdown (pre-selected to host default profile, e.g.
     `Default (NAT)` — changeable right here to any host profile or
     `Disconnected`).
   - Action bar: **Back**, **Customize (Expert Mode)...** (hands the
     constructed `machine_config` to `SCREEN_EDITOR` without saving yet),
     **Create**, **Create and Start**.

### Expert Mode (`SCREEN_EDITOR`)

Retains the existing 6-tab editor (`General`, `Firmware`, `Drives`, `Display`,
`Network`, `Advanced`) with two improvements:
- **Network tab:** adds a **Connection** selector at the top: *Host Profile
  (`default`, `nat`, `lan-bridge`, ...)* vs. *Custom (inline NAT / UDP /
  L2TPv3 / Tap)* vs. *Disconnected*.
- **Display tab:** shows serial port TCP mapping defaults alongside built-in
  terminal settings.

### Host Settings (`SCREEN_SETTINGS`)

Reorganized into three sections (or tabs):
- **Folders:** Default Machines folder (`machines_dir`), Default Install Media
  folder (`media_dir`), Common ROM folder & extra ROM search folders.
- **Network Profiles:** List of named profiles (`nat`, `isolated`, plus
  user-defined Tap/BPF, UDP, L2TPv3, custom NAT subnet/TFTP profiles), with
  Add / Edit / Delete and *"Set as Default"* button.
- **Terminal & Display:** Default terminal size, theme, Backspace-sends-DEL.

---

## 7. Runtime-Changeable Settings as Regular Menus

Everything that changes how a running guest attaches to the host (without
adding/removing virtual hardware on the guest bus) becomes a live menu item in
`src/console/display_menu.c`, mirrored as debugger & `--control` commands.

### 7.1 Media Menu (Extend Existing)

- Already supports live `Load...` and `Eject` for CD-ROM and tape drives via
  `diskimage_is_removable()`.
- **Change:** Include **floppy drives** (`d->is_a_floppy`) in
  `diskimage_is_removable()` so floppies (e.g. Jensen ECU floppy, RS/6000
  Model 860 1.44 MB floppy) can also be inserted/ejected live from the
  `Media` menu and `media load` / `media eject`.

### 7.2 Network Menu (New Live Menu + Backend Switching)

Shown in the menu bar whenever `m->emul->net != NULL` (i.e. the guest has an
emulated NIC):

```
Network
  NIC: 08:00:11:42:1a:09  [disabled status line]
  Link: NAT (10.0.0.0/8)  [disabled status line]
  -----------------------------------------------
  [x] NAT (Simulated Gateway)
  [ ] Host Bridge (br0)
  [ ] Local Cluster (UDP)
  [ ] Isolated (Unplugged / Link Down)
  -----------------------------------------------
  Host Interface / Tap...  >  [detected host interfaces]
```

#### Backend Architecture (`src/net/net.c`)

Add `net_switch_backend(struct net *net, const struct host_net_profile *p, char **errp)`:

1. **Tear down active host transport** (while preserving `net->nic_data[]`,
   `net->n_nics`, guest MAC addresses, and any pending guest RX queue):
   - Close all open `net->tcp_connections[]` sockets and `net->udp_connections[]`
     sockets; clear `net->udp_reassemblies[]` and active `net->tftp_sessions[]`.
   - Close `net->forwards[]` listening sockets (or re-bind if staying in NAT).
   - Close `net->tap_fd` / `net->tap_pcap` if TAP/BPF was active (`net_tap_close()`).
   - Close `net->local_port_socket` and free `net->remote_nets` if UDP/L2TPv3
     was active.
   - Reset `net->gateway = false`, `net->tapdev = NULL`, `net->l2tp = false`.
2. **Initialize new host transport** from `*p`:
   - If `p->disconnected`: leave all transports off (`net_ethernet_tx()` drops
     outgoing external packets silently; multi-NIC internal traffic still works).
   - If `p->net_nat`: configure `netmask_ipv4`, `gateway_ipv4_addr`, TFTP root,
     set `net->gateway = true`, re-initialize gateway & DNS.
   - If `p->net_tap`: call `net_tap_init(net, p->net_tapdev)`. On failure
     (e.g. permissions), return error message in `*errp`, display it in the
     status bar, and fall back safely to disconnected (or previous backend).
   - If `p->net_udp.enabled` or `p->net_l2tp.enabled`: bind local port, add
     remotes, and call `net_l2tp_init()` if L2TPv3.
3. **Persist choice:** If launched from a `machine.json` that uses a named
   profile, save the selected profile in `settings.json`'s `vm_overrides`
   (keeping `machine.json` portable); show a brief status-line confirmation.
4. **Control/debugger command:** `net status`, `net profile <id>`,
   `net disconnect`, `net tap <dev>`, `net nat [cidr]`.

### 7.3 Serial Port TCP Mapping Menu (New Live Menu + Console Hook)

Shown under a `Serial` submenu (inside `Terminal` when the built-in terminal
is open, or as a top-level `Serial` menu when a graphical machine has serial
ports):

```
Serial
  Port 0 (Console): Built-in Window     >
      [x] Local Window / Stdio
      [ ] Listen on TCP (auto port)
      [ ] Listen on TCP :2000
      [ ] Listen on TCP :2001
      ---
      Disconnect TCP Client             [enabled only when client connected]
  Port 1 (SCC B): TCP :2001 (listening) >
      [ ] Unconnected
      [x] Listen on TCP :2001
      ...
```

#### Backend Architecture (`src/console/console.c`)

Currently `telnet_listen(handle)` in `src/console/console.c` only runs at
startup when `use_telnet` is set globally. Refactor into clean per-handle
runtime functions:

```c
struct console_port_info {
    int handle;
    const char *name;       /* e.g. "console", "scc_b", "duart_b" */
    bool tcp_listening;
    int tcp_port;           /* bound localhost port, or 0 */
    bool tcp_connected;
};

int console_list_ports(struct machine *m, struct console_port_info *out, int max);
int console_tcp_bind(int handle, int port, char **errp);   /* port=0 -> auto */
void console_tcp_unbind(int handle);
void console_tcp_disconnect_client(int handle);
```

- When a port is bound to a TCP port while a built-in terminal window is also
  attached, **tee output** to both the window and the connected TCP client and
  accept input from either (or detach stdio when TCP is bound on headless
  runs). That way binding a serial port to TCP never blanks the user's window.
- `console_tcp_unbind()` closes both `client_fd` and `listen_fd` cleanly.
- Control/debugger commands: `serial list`, `serial bind <handle> [port]`,
  `serial unbind <handle>`.
- Optional persistence: per-port TCP mapping saved in `settings.json`
  `vm_overrides` or `machine.json` `"serial": { "ports": [...] }`.

### 7.4 Existing Live Menus (Kept & Unified)

- `Machine → DIP Switches` (XD88 and any future board registering toggle
  actions via `machine_add_toggle_action()`)
- `Terminal` (Personality, Size, Theme, Backspace sends DEL, Paste, Copy,
  Clear Scrollback, Reset)
- `View` (Zoom / Fit)

---

## 8. Future Roadmap Alignment

This architecture intentionally lays the groundwork for the follow-on features
without bloating the initial implementation:

1. **Guest Manager:**
   - Because VMs live as directories under `machines_dir` with `machine.json`,
     a `vm_catalog` module can scan `machines_dir`, inspect running status via
     a per-VM control socket (`<vm>/.gxemul.sock`) + lockfile/PID, and let
     one manager window start, stop, pause, clone, or focus multiple VMs.
2. **Detachable & Reattachable Graphics:**
   - GXemul already has `--control`, headless framebuffer rendering, VNC
     (`src/console/vnc.c`), and `term_fb` for serial-only machines.
   - Keeping all runtime actions (`media`, `net`, `serial`, `dip_switches`,
     `terminal`) behind `--control` commands means a future `gxemul --attach
     unix:<vm>/.gxemul.sock` SDL2 viewer can attach to / detach from a
     long-running headless VM with full menu bar parity.
3. **Clone & Cluster Helpers:**
   - **Clone VM:** `vm_bundle_clone()` copies `machine.json` + small assets,
     either sparse-copies disks or sets `"overlay"` / CoW backing disk,
     generates a new MAC address and serial number, and registers the clone.
   - **Create Cluster:** `vm_bundle_create_cluster(template_or_vm, N)` creates
     `N` VM directories (`node1`..`nodeN`), assigns sequential MACs, names,
     and local UDP/L2TPv3 ports (`15001`..`1500N`) in a full mesh (plus
     optional NAT on `node1` or all nodes), and writes a `cluster.json`
     manifest so the Guest Manager can start/stop the whole cluster together.

---

## 9. Phased Implementation Plan

Each phase is a self-contained branch/worktree that keeps `make check` and the
boot suite green:

### Phase 1 — Host Settings & Network Profiles
- Extend `src/core/appdirs.c` with `machines_dir`, `media_dir`,
  `network_profiles`, `default_network_profile`, `terminal_defaults`, and
  `vm_overrides` in `settings.json`.
- Extend `src/core/machine_config.c` to parse/save/resolve `"network": {
  "profile": "..." }` while keeping 100% backward compatibility with inline
  `nat`/`tap`/`udp`/`l2tpv3` and `test/boot.sh`.
- Expand `SCREEN_SETTINGS` in `src/console/config_ui.c` to edit Folders,
  Network Profiles, and Terminal Defaults.
- **Tests:** `test/unit/test_host_settings.c` (profile round-trip, default
  fallback, portable `machine.json` resolution).

### Phase 2 — Machine Templates & VM Bundle Layer
- Upgrade `src/core/machine_presets.c` to structured `machine_template`
  entries covering all supported workstations (with ROM lists, default disk
  sizes/models, install media hints, and `"profile": "default"`).
- Add `src/core/vm_bundle.c` implementing `vm_bundle_create()` (create VM
  directory, auto-copy ROMs/NVRAM ≤ 16 MB, create sparse disk, link or copy
  install media, write relative `machine.json`, register in recent list).
- **Tests:** `test/unit/test_vm_bundle.c` (bundle creation, asset copy vs.
  reference rules, sparse disk creation, unique folder naming,
  `test_machine_presets` updated).

### Phase 3 — New Machine Wizard & Expert Mode Refresh
- Implement the 4-step `SCREEN_WIZARD` in `src/console/config_ui.c` (or split
  into `src/console/wizard_ui.c` to keep `config_ui.c` manageable!):
  Template & Name → Firmware & ROMs (with auto-discovery) → Storage & Install
  Media → Review & Create / *Customize (Expert Mode)...*.
- Update `SCREEN_EDITOR` (`Network` tab profile selector) and `SCREEN_LIST`
  (auto-discover `<machines_dir>/*/machine.json` + clean `Clone...` button
  using `vm_bundle_clone()`).
- **Tests:** headless unit tests for wizard state transitions and template
  auto-discovery; manual SDL2 UI verification across multiple templates
  (XD88/01, XD88/10, SGI IP6, DECstation 5000/200, MVME187).

### Phase 4 — Live Runtime Menus (Network, Serial TCP, Floppy Media)
- **Floppy media:** mark floppy drives removable in `src/disk/diskimage.c` so
  `Media` menu + `media load`/`eject` work for floppies.
- **Live Network switching:** implement `net_switch_backend()` and
  `net_tap_close()` in `src/net/`, add the live `Network` menu in
  `src/console/display_menu.c`, and add `net` debugger/`--control` commands.
- **Live Serial TCP binding:** refactor `src/console/console.c` for per-handle
  `console_tcp_bind()` / `console_tcp_unbind()` / `console_tcp_disconnect_client()`,
  add the live `Serial` menu in `src/console/display_menu.c`, and add `serial`
  debugger/`--control` commands.
- **Tests:** unit tests in `test/unit/test_net_switch.c` (NAT ↔ UDP ↔
  L2TPv3 ↔ Disconnected while preserving `nic_data[]`) and
  `test/unit/test_console_tcp.c` (live TCP bind/connect/unbind on loopback).

### Phase 5 — Future (Separate Design Notes When Ready)
- Guest Manager (`vm_catalog` + multi-VM lifecycle over `--control`).
- Detachable/reattachable graphics viewer (`gxemul --attach`).
- Cluster creation wizard (`vm_bundle_create_cluster()`).

---

## 10. Files Expected to Be Touched (Phases 1–4)

| Phase | Files |
|---|---|
| 1 | `src/core/appdirs.c`, `src/core/machine_config.c`, `src/include/machine_config.h`, `src/console/config_ui.c`, `test/unit/test_host_settings.c` |
| 2 | `src/core/machine_presets.c`, `src/core/vm_bundle.c`, `src/core/Makefile.skel`, `src/include/machine_config.h`, `test/unit/test_vm_bundle.c`, `test/unit/test_machine_presets.c` |
| 3 | `src/console/config_ui.c`, `src/console/wizard_ui.c` (optional split), `src/console/Makefile.skel` |
| 4 | `src/disk/diskimage.c`, `src/net/net.c`, `src/net/net_tap.c`, `src/include/net.h`, `src/console/console.c`, `src/include/console.h`, `src/console/display_menu.c`, `src/debugger/debugger_cmds.c`, `test/unit/test_net_switch.c`, `test/unit/test_console_tcp.c` |
| Docs | `doc/configfiles.html`, `doc/control.html`, `HISTORY` |
