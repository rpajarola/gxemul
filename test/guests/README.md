# Guest file format

This directory contains guest definitions for the headless boot test harness (`test/boot.sh`).
Each guest definition specifies a machine configuration, required assets, and a scripted sequence
of console milestones (`expect`) and user inputs (`send`).

Guest definition files are named following the `<machine>-<os>-<version>` convention, e.g.:
`decstation-4.4bsd` or `luna88k-openbsd-liveimage`.

---

## File Format

Guest files are written in POSIX shell syntax. They set configuration variables and then list
the step commands to execute in order.

### Configuration Variables

| Variable | Description | Example |
|---|---|---|
| `NAME` | Optional descriptive label for the guest. | `NAME="DECstation 5000/200 - 4.4BSD"` |
| `MACHINE` | GXemul machine type or subtype flags. | `MACHINE="-e 3max"` or `MACHINE="-E landisk"` |
| `MACHINE_JSON` | Alternative to `MACHINE`: path to a `machine.json` configuration file. Relative paths are resolved against `test/guests/`, `$GXEMUL_ASSETS`, or the current directory. | `MACHINE_JSON="decstation_5000_200.json"` |
| `ASSETS` | Space- or newline-separated list of required asset files relative to `$GXEMUL_ASSETS`. If `$GXEMUL_ASSETS` is not set or any listed file is missing, the test skips cleanly with exit code 77. | `ASSETS="media/decstation/bsd44-pmax.img"` |
| `DISKS` | Space- or newline-separated disk specifications passed to GXemul via `-d`. Relative paths are resolved against `$GXEMUL_ASSETS`. Prefixes like `r:`, `R:`, `bc:`, `c:` are supported; if no prefix is given, `R:` is automatically prepended to enforce temporary copy-on-write overlay mode. | `DISKS="R:media/decstation/bsd44-pmax.img"` |
| `EXTRA_FLAGS` | Additional options to pass to GXemul (e.g., kernel bootname `-j`, memory `-M`, CPU `-C`). | `EXTRA_FLAGS="-j vmunix -M 64"` |
| `ARGS` | Additional arguments passed at the end of the GXemul command line (e.g. raw binary or ROM paths). | `ARGS=""` |

### Step Commands

The step commands define the interaction between the test harness and the guest serial console:

- **`expect <pattern> [timeout_seconds]`**
  Waits for the guest serial console to output `<pattern>` within `timeout_seconds` (default: 60 seconds).
  - Plain string patterns are matched natively by GXemul's control socket (`run_until`).
  - Patterns containing regular expression metacharacters (`*+?{}()[]^$|\`) are matched as extended regular expressions (`grep -E`).
  - If `<pattern>` is not observed within the timeout, the test halts GXemul, preserves the full console output under `test/out/<guest>.log`, and exits with code 1.

- **`send <text>`**
  Types `<text>` into the guest serial console.
  - Standard escape sequences such as `\r` (carriage return), `\n` (newline), and `\t` (tab) are supported.
  - Characters are queued safely into GXemul's console FIFO.

---

## Safety & Disk Overlays

Assets in `$GXEMUL_ASSETS` are reference files and must **never** be modified.

`test/boot.sh` ensures this by requiring all disk images to use either:
- The `R:` prefix (temporary copy-on-write overlay): GXemul creates a temporary overlay file with `mkstemp()` and unlinks it immediately on POSIX systems. Guest writes go to the overlay and are discarded when GXemul exits.
- The `r:` or `c:` prefix: read-only disks and CD-ROM images.

If a disk image path is specified without an explicit prefix in `DISKS`, `test/boot.sh` automatically prepends `R:` to guarantee non-destructive execution.

---

## Exit Codes

`test/boot.sh` returns standard test exit codes:

- `0`: PASS — All `expect` and `send` milestones succeeded.
- `1`: FAIL — A timeout occurred or the emulator exited prematurely. Console log is saved under `test/out/<guest>.log`.
- `77`: SKIP — One or more assets listed in `ASSETS` are missing or `$GXEMUL_ASSETS` is unset.

---

## Example Guest Definition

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
