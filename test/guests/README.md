# Guest file format

This directory contains guest definitions for the headless boot test harness (`test/boot.sh`).
Each guest definition specifies a machine configuration, required assets, and a scripted sequence
of console milestones (`expect`) and user inputs (`send`).

Guest definition files are named following the `<machine>-<os>-<version>` convention, e.g.:
`decstation-4.4bsd` or `luna88k-openbsd-liveimage`. A guest that needs a machine configuration has
it next to the guest file, as `<guest>.json`.

---

## File Format

Guest files are written in POSIX shell syntax. They set configuration variables and then list
the step commands to execute in order.

### Configuration Variables

| Variable | Description | Example |
|---|---|---|
| `NAME` | Optional descriptive label for the guest. | `NAME="DECstation 5000/200 - 4.4BSD"` |
| `MACHINE` | GXemul machine type or subtype flags. | `MACHINE="-e 3max"` or `MACHINE="-E landisk"` |
| `MACHINE_JSON` | Instead of `MACHINE`, `DISKS` and `ARGS`: the name of a [machine configuration](#machine-configurations) in the same directory as the guest file. | `MACHINE_JSON="decstation-5000-240-ultrix-4.5.json"` |
| `NVRAM` | With `MACHINE_JSON`: the seed NVRAM, relative to `$GXEMUL_ASSETS`. Each run gets its own copy. Its name must be that of `"nvram"` in the JSON file; files with a longer name can follow, for machines that have them (`nvram.bin.flash`). | `NVRAM="disks/decstation_5000_240_ultrix-4.5/nvram.bin"` |
| `DISKS` | Space- or newline-separated disk specifications passed to GXemul via `-d`, as `prefix:file`. Files are relative to `$GXEMUL_ASSETS`. The prefix must [protect the file](#safety). | `DISKS="R:media/decstation/bsd44-pmax.img"` |
| `EXTRA_FLAGS` | Additional options to pass to GXemul (e.g., kernel bootname `-j`, memory `-M`, CPU `-C`). | `EXTRA_FLAGS="-j vmunix -M 64"` |
| `ARGS` | Files to load (kernels or ROMs), relative to `$GXEMUL_ASSETS`, with an optional `address:` prefix. | `ARGS="0xbfc00000:roms/x/rom.bin"` |
| `ASSETS` | Other files the guest needs, relative to `$GXEMUL_ASSETS`. | `ASSETS="media/x/README"` |

If `$GXEMUL_ASSETS` is not set, or a file named in any of these (or in the JSON file) is missing, the
test skips cleanly with exit code 77.

### Machine Configurations

`<guest>.json` is a `machine.json` file (see `doc/configfiles.html`), but its file names are relative
to `$GXEMUL_ASSETS`. For each run, `test/boot.sh` writes the file that the emulator uses, with the
names filled in. The files next to the disks in `$GXEMUL_ASSETS` can't be used: they write to the
originals, and some connect to other hosts.

- Every disk, tape or floppy needs `"overlay": true` (writes are discarded) or `"readonly": true`.
- `"nvram"` is a plain file name, without a directory. It is the private copy of the file in `NVRAM`;
  without `NVRAM`, the machine starts with an empty one.
- `"network"` can only have `"enabled"`, `"mac"` and `"nat"`, without `"forwards"`. Set `"mac"`, or it
  is different in each run.
- The console is serial: `"display"` and `"telnet"` can't be on, and option ROMs of framebuffers have
  to be left out of `"slots"`.
- Only the keys in `test/boot.sh` are allowed, each once, and strings can't have backslashes.

### The Date

The guest's clock starts with the same date in each run, 2026-12-26 14:00:00 UTC (`GUEST_DATE` in
`test/boot.sh`), and runs on from there, so the result doesn't depend on the host's clock. A guest
which needs another date sets it with `--date` in `EXTRA_FLAGS`, or with `"date"` in the `"boot"` part of its
JSON file (in the same format, e.g. `"2026-12-26T14:00:00"`).

The date must be one at which all guests pass. `decstation-osf1-1.0` passes only at about half of all times
(a bug in its kernel, see there); the usual date is 11 minutes after the start of a good period of 36
minutes. Before changing it, check a new date with that guest.

### Step Commands

The step commands define the interaction between the test harness and the guest serial console:

- **`expect <pattern> [timeout_seconds]`**
  Waits for the guest serial console to output `<pattern>` within `timeout_seconds` (default: 60 seconds).
  - Plain string patterns are matched natively by GXemul's control socket (`run_until`).
  - Patterns containing regular expression metacharacters (`*+?{}()[]^$|\`) are matched as extended regular expressions (`grep -E`).
    Note that this includes parentheses: `(Rev. 47)` is a regular expression.
  - The search starts where the last match ended (after a regular expression: after the output read so far).
    The guest echoes what `send` types, and that can match too.
  - If `<pattern>` is not observed within the timeout, or the emulator ends or stops first, the test preserves the full console output under `test/out/<guest>.log`, followed by the last output of the control client (`gxemul --ctl`), and exits with code 1.

- **`send <text> [timeout_seconds]`**
  Types `<text>` into the guest serial console.
  - Standard escape sequences such as `\r` (carriage return), `\n` (newline), and `\t` (tab) are supported.
  - Characters are queued in GXemul's console FIFO, which has room for 4095 of them. If the text is longer,
    the guest runs until it has read enough of them for the rest to be queued. If that takes longer than
    the timeout (default: 60 seconds), the test fails.

---

## Safety

Assets in `$GXEMUL_ASSETS` are reference files and must **never** be modified.

Each run has a private temporary directory (in `$TMPDIR`, or `/tmp`), which is removed afterwards,
also when the run is interrupted (but not after `kill -9`). The emulator runs in it, with the control
socket, the copy of the NVRAM, the disk overlays, and its home directory (settings and patched ROM
images) there. Runs at the same time don't disturb each other. (If the same guest fails in two of
them, the log is that of the last one.)

Don't run `make` or `make check` in the same build directory at the same time: that links `gxemul`
again, and the control client can't be started meanwhile.

`test/boot.sh` refuses to start the emulator (exit code 1) if:

- a disk in `DISKS` isn't protected by its prefix:
  - `R` protects it: writes go to a temporary overlay, and are discarded when GXemul exits;
  - `r` protects it: read-only;
  - `c` (CD-ROM) protects it, but not together with `t`, which makes it a tape, opened for writing;
  - `V` (a permanent overlay) is not allowed;
  - letters in the geometry or offset don't count: `g16;63R:` is not protected;
- the JSON file isn't as described [above](#machine-configurations);
- `MACHINE` or `EXTRA_FLAGS` has options for disks, windows, ports, networks or output files
  (such as `-d`, `-X`, `-x`, `-L`, `-s` or `--record`), or any option it doesn't know.

These checks don't need the assets, so they also run where the guest is skipped. They protect against
mistakes, not against malice: a guest file is a shell script.

---

## Exit Codes

`test/boot.sh` returns standard test exit codes:

- `0`: PASS — All `expect` and `send` milestones succeeded.
- `1`: FAIL — A timeout occurred or the emulator exited prematurely (the console log is saved under `test/out/<guest>.log`), or the guest was refused. With `--all`, also if there are no guest files.
- `77`: SKIP — One or more assets are missing or `$GXEMUL_ASSETS` is unset.

---

## Example Guest Definition

For one with a JSON file, see `decstation-5000-240-ultrix-4.5`.

```sh
# test/guests/decstation-4.4bsd
NAME="DECstation 5000/200 - 4.4BSD"
MACHINE="-e 3max"
EXTRA_FLAGS="-j vmunix"
ASSETS="media/decstation/bsd44-pmax.img"
DISKS="R:media/decstation/bsd44-pmax.img"

expect "4.4BSD non-Lite" 30
expect "login:" 60
send "root\r"
expect "Terminal type" 20
send "\r"
expect "# " 20
```
