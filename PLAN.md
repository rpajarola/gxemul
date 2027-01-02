# Long-term plan: evolving gxemul into a unix-workstation emulator

Target: emulate classic 1980s/90s unix workstations (Sun, DEC, SGI, HP, NeXT,
Apollo, Sony NEWS, Luna, …) well enough to install and run their original OSes.

This file is the roadmap. `AGENTS.md` holds the standing rules for every session.
Work through phases in order; inside a phase, tasks may run in parallel unless
marked otherwise. Tick boxes and add notes as work lands.

---

## Decisions (settled; don't reopen without the maintainer)

| Topic | Decision | Why |
|---|---|---|
| Base | Evolve this gxemul fork in place, rebuilding the core stage by stage | Working guests = regression suite; no "nothing boots" period |
| Not chosen | Rewrite from scratch; MAME as base; QEMU/lemu as base | No test bed / too heavy, upstream bar / GPLv2-only |
| Borrow | Concepts from MAME and TME; MAME **BSD-3** chip code when cheaper than writing | See Phases 1–5 |
| CPU execution | Keep dyntrans (threaded code, no host codegen) | Portable, fast enough for the era, readable |
| Language | C11 core with a small, stable C API | Simplicity, fast builds, easy FFI (e.g. Go front-end via cgo) |
| License | Result must stay GPLv3-compatible | Hard requirement; see license rules in `AGENTS.md` |

## Principles

1. **Always booting.** Every merge keeps every guest in the boot suite passing.
2. **Test first.** A fix or refactor starts with a test (boot, trace or unit) that
   fails before and passes after.
3. **Small tasks.** One chip, one CPU bug, or one machine conversion per task/branch.
4. **Pattern, then fan-out.** The maintainer (or agent pairing with them) converts
   one machine to a new interface; remaining machines are then ported one per task.
5. **Deterministic by default** once Phase 1 lands: same inputs → same trace.

---

## Phase 0 — Test bed

**Goal:** an agent can verify any change without a human watching a screen.

- [x] **P0.0 Survey.** Write `docs/arch/current.md`: build system, source layout,
      language status (C vs `.cc`), how machines are set up, how devices register,
      how interrupts are routed, how timers work, how dyntrans is structured and
      invalidated. Facts only, with file/function references. *(Do first.)*
      *Done (branch `p0.0-survey`, `gxemul/docs/arch/current.md`). Notes: the
      tree is pure C (0 `.cc` files), so the `.cc` rules were dropped; `-Werror`
      is only enabled by `./configure --debug` and a default gcc build has 4
      warnings.*
- [x] **P0.1 Asset layout.** ROMs, disk images, install media live outside the repo
      under `$GXEMUL_ASSETS`. Document the expected tree in `docs/assets.md`
      (names + checksums, no files).
- [x] **P0.2 Headless boot harness.** `test/boot.sh <guest>`: runs the emulator with
      serial console on stdout, no framebuffer, matches expected strings with a
      timeout, exits 0/1, saves the console log on failure.
- [ ] **P0.3 Guest definitions.** One file per guest in `test/guests/` (machine,
      disk, expected milestones such as kernel banner, `/etc/rc`, `login:`).
      Cover every machine/OS combination that boots today.
- [x] **P0.4 Fast check.** `make check` (unit + quick tests) under ~2 minutes.
- [x] **P0.5 CI.** Build with `-Wall -Wextra -Werror`, ASan+UBSan build, `make check`,
      and the boot suite (nightly if too slow per-commit; boot jobs skip cleanly when
      assets are absent).
      *Done (PR #27): `check.yml` runs on every pull request. GitHub has no assets,
      so it skips all guests; boot them locally before a PR.*
- [ ] **P0.6 Trace output.** Optional instruction trace and device-access trace in a
      stable, diffable text format (cycle/time, PC, op; or device, offset, size, value).
- [x] **P0.7 Reference docs.** `docs/ref/` (git-ignored if copyrighted): datasheets
      and hardware manuals converted with `pdftotext`, so they can be grepped.
- [x] **P0.8 Warning-clean build.** Fix the current gcc warnings and make `-Werror`
      the default, so the `AGENTS.md` rule holds. *(Do before other code tasks.)*

**Done when:** `make check && test/boot.sh --all` runs unattended and reports
pass/fail per guest.

---

## Ready to farm out

Self-contained jobs that an agent can take with no extra context. Each one gets
its own worktree and branch (named after the ID) and must follow `AGENTS.md`.
**Agents don't tick boxes in this file;** the maintainer ticks them on merge, so
parallel branches don't conflict here. Background for all of them:
`docs/arch/current.md`.

Suggested order: P0.8, then P0.2 and P0.4 in parallel, then P0.3 fanned out one
guest per job. P0.1, P0.7, X.1, X.2, X.5, X.60–X.62 and X.64–X.66 can run at any
time, but X.60 and X.64 not together, and X.62 after PR #97.

### P0.8 — Warning-clean build
- **Scope:** fix the 4 warnings in a default `./configure && make` with gcc
  (`src/cpus/memory_arm.c:253` misleading indentation, `src/core/emul.c:244`
  format truncation, a `memset` stringop-overflow in an inlined call (find the
  caller in the build log), `src/cpus/cpu_m88k_instr.c:1319` maybe-uninitialized).
  Then make `configure` add `-Werror` by default, with `--no-werror` to turn it off.
- **May touch:** the files with warnings, `configure`.
- **Not:** reformatting, unrelated cleanups, other warning flags.
- **Done when:** `./configure && make` builds with gcc and clang with zero
  warnings and `-Werror` in the flags it prints; `./configure --no-werror` leaves
  it out; the Windows build in `.github/workflows/build.yml` still passes. Each
  fix keeps behaviour unchanged (say why in the commit message).

### P0.2 — Headless boot harness
- **Scope:** `test/boot.sh <guest-file>` and `test/boot.sh --all`. It runs
  `gxemul` with no framebuffer and the guest serial console on stdout (or a
  pty/pipe), feeds optional input lines, matches the expected strings in order,
  each with a timeout, and exits 0 on success, 1 on failure, 77 when the guest's
  assets are missing (skip). On failure it keeps the console log under
  `test/out/<guest>.log` (git-ignored). `--all` runs every file in
  `test/guests/` and prints one PASS/FAIL/SKIP line per guest plus a summary.
- **Format:** define the guest file format (plain shell variables or key=value)
  in `test/guests/README.md`: machine type/model or `machine.json`, asset paths
  relative to `$GXEMUL_ASSETS`, extra flags, a list of `expect <regex> <timeout>`
  and `send <text>` steps. Disks are used read-only or as throwaway overlays,
  never changed in `$GXEMUL_ASSETS`.
- **Tools:** POSIX sh plus `expect` is fine (the old `test/*.expect` scripts
  show which emulator flags work). Driving it through the control socket
  (`--control`, `doc/control.html`) is also fine. No Python dependency.
- **May touch:** `test/boot.sh`, `test/guests/README.md`, one example guest
  file, `.gitignore`.
- **Not:** emulator source changes. If the harness needs one (e.g. a flag to
  send the console to stdout), stop and describe it in the PR instead.
- **Done when:** the example guest passes when its asset is present and is
  skipped (exit 77) when it isn't; a guest with a wrong expected string fails
  within its timeout and leaves a log; `--all` prints the summary.

### P0.3.0 — Safe `machine.json` guests in the harness (before P0.3.<guest>)
*Done (PR #30). It also fixed false passes: `expect` passed when the emulator
ended before printing the text.*
- **Why:** most installed guests in `$GXEMUL_ASSETS/disks/` need a `machine.json`
  (ROM, NVRAM, option cards). `test/boot.sh` passes such a file on as it is, and
  only protects the disks in `DISKS`. The files next to the disks open disks and
  `nvram.bin` writable, have absolute paths from another computer, and some
  connect to a real host over L2TP or forward fixed host ports.
- **Scope:** guests get their own JSON file, kept in the repo next to the guest
  file (`test/guests/<guest>.json`), in which file names are relative to
  `$GXEMUL_ASSETS`. For each run, `test/boot.sh` makes a private temporary
  directory, puts a copy of the JSON there with the paths filled in, copies the
  seed NVRAM (if the guest has one) there, runs the emulator with that, and
  removes the directory afterwards. It refuses to start (exit 1, clear message)
  if a disk or tape is neither `"overlay": true` nor `"readonly": true`, if the
  NVRAM isn't the private copy, if the network is anything but NAT without
  forwards or off, or if a disk in `DISKS` has no `R`, `r` or `c` prefix that
  really protects it. `--all` ignores `.json` files, and fails if it finds no
  guest files. Two runs at the same time don't disturb each other. On a failed
  step, the output of the control client is in the log.
- **May touch:** `test/boot.sh`, `test/guests/README.md`,
  `test/guests/decstation-5000-240-ultrix-4.5` and its `.json` (as the example),
  `test/check.sh` (tests of the refusals, without assets), `docs/assets.md`.
- **Not:** the emulator source, Python or other new dependencies.
- **Done when:** the Ultrix guest boots to `login:` 3 times in a row, headless on
  the serial console; the SHA-256 of its disk, ROM and NVRAM files are the same
  before and after, also after a run that is killed; each refusal is tested in
  `make check`; `decstation-4.4bsd` still passes.

### P0.3.<guest> — One guest definition per job (after P0.3.0)
*Done: `decstation-4.4bsd`, `decstation-5000-240-ultrix-4.5`,
`decstation-osf1-1.0` (PR #33), `decstation-osf1-2.0` (PR #34),
`dec3000-osf1-1.2` (PR #35), `decstation-ultrix-3.1d` (PR #37),
`decstation-5000-133-ultrix-4.5` (PR #38), `decstation-ultrix-4.5` (PR #40),
`dec3000-vms-1.0` (PR #41), `decstation-sprite` (PR #42; it changes one byte of the
kernel in memory, as Sprite has no serial console there), `sgi-ip6-irix-4.0.5`
(PR #43), `mvme187-sysvr4` (PR #44), `mvme187-sysvr3.2` (PR #46),
`mvme187-openbsd-5.5` (PR #47), `jensen-nt-3.1` (PR #48; it ends where the
firmware starts NT's loader). All installed guests are done.*
- **To look into:** with Ultrix 3.1D and Sprite, the PMAZ-AA's ROM prints a countdown over and
  over around the boot loader's banner, for 20 of the test's 27 seconds. OSF/1 2.0
  with the same ROMs doesn't show it; maybe an emulation bug. The 5000/133's PROM
  self-test `3/rtc/period` fails in the emulator. System V/88 R4.1 on the MVME187
  uses a whole host core at the login prompt, R4.4 doesn't: maybe its idle loop isn't
  recognised. The emulator prints `net ip UNIMPLEMENTED BROADCAST` on the console
  when a guest's `routed` starts. The Jensen's ARC console shows the year 20 years
  too early, and doesn't boot NT with a date in 2012 or before: probably the clock's
  base year (`year_base` in `dev_mc146818.c`) isn't set for it. Windows NT's kernel
  can send a message to a debugger, but only on COM2: if `expect` could read another
  console, `jensen-nt-3.1` could show that the kernel starts.
- **Dates:** `test/boot.sh` starts every guest's clock at 2026-12-26 14:00 UTC; a
  guest file can set another date (see `test/guests/README.md`). The kernel of
  `decstation-osf1-1.0` has a bug that hangs up the console in one half of every
  71.6 minutes, so check that guest before changing the date for all.
- **Hints:** a system installed with a framebuffer may need its generic kernel
  (the installed Ultrix kernel on the 5000/240 hangs without one; the cause isn't
  known) and a console login turned on in the overlay. Ultrix can "repair" a clean
  root file system and reboot, if the guest's clock is earlier than the last write
  to it; going on from single-user mode avoids the check. Parentheses make an `expect` a regular expression.
  With the real PROM, a 5000/200 needs `pmaz_aa_5.3d.bin` in slot 5 to find its
  disks. OSF/1 has the console login commented out in `/etc/inittab`, and a disk
  that wasn't shut down cleanly needs `/sbin/bcheckrc` before changes in
  single-user mode. The DEC 3000's SRM console loses characters when a command of
  16 or more, including the return, is sent at once. Try each guest at other dates
  and times of day too, with `--date` in `EXTRA_FLAGS`,
  and in other months: VMS asked for the date in February but not in December.
  A seed NVRAM can make the PROM boot by itself; without
  `NVRAM`, the 5000/200's PROM stops at `>>`. The single-user shell of Ultrix 3.1
  needs a Ctrl-D, not `exit`. If a multi-user boot ends in a single-user shell, run
  `mount -a` by hand: `/etc/rc` hides the errors.
- **Scope:** one guest file `test/guests/<machine>-<os>-<version>` (plus its
  `.json` if it needs one) for one guest that boots today, with milestones from
  power-on to `login:`, or the furthest point that works now, with the failure
  written down in the file. Serial console, no framebuffer. Update the guest's
  entry in `docs/assets.md` (what is installed, login, how it boots, SHA-256).
  If a disk wasn't shut down cleanly, the file system check at boot is part of
  the milestones; don't repair the original.
- **Installed guests to do** (dirs under `$GXEMUL_ASSETS/disks/`):
  `decstation_ultrix-4.5` (5000/200), `decstation_5000_133_ultrix-4.5`,
  `decstation_ultrix-3.1d`, `decstation_osf1-1.0`, `decstation_osf1-2.0`,
  `decstation_sprite`, `axp_dec3000_osf1-1.2`, `axp_dec3000_vms-1.0`,
  `m88k_mvme187_openbsd-5.5`, `m88k_mvme187_sysvr3.2`, `m88k_mvme187_sysvr4`,
  `sgi_ip6_irix-4.0.5`. `axp_jensen_nt-3.1` has no text console once Windows NT
  runs; its milestones end where the firmware output does.
- **Later** (no installed disk yet, see `docs/assets.md`): NetBSD/pmax R3000 and
  R4400, NetBSD/arc, NetBSD/hpcmips, OpenBSD/landisk, OpenBSD/mvme88k,
  OpenBSD/luna88k; install media boots to the installer prompt are fine.
- **May touch:** the one guest file and its `.json`, its entry in `docs/assets.md`.
- **Done when:** `test/boot.sh test/guests/<file>` passes 3 runs in a row on
  the agent's machine (with the asset present), skips cleanly without it, and
  leaves the SHA-256 of the assets unchanged.

### P0.4 — `make check`
- **Scope:** a `check` target in `Makefile.skel` that builds and runs fast tests
  and fails on any failure. Include: a tiny unit-test runner in C
  (`test/unit/`, one `main` per test file or a single runner, no external
  framework), one example unit test of an existing pure function (e.g.
  `memory_readmax64()`/`memory_writemax64()` in `src/core/memory.c`), the
  loader smoke tests from `.github/workflows/build.yml` for every
  `test/FileLoader_*` that loads today, and `test/check_delete_calls.sh`.
- **May touch:** `Makefile.skel`, `configure` (only to generate any new
  Makefile), `test/unit/`, `test/check.sh`.
- **Not:** boot tests (that's P0.2), changes to emulator source.
- **Done when:** `make check` passes on a clean tree in under 2 minutes, fails
  (non-zero) when a unit test is broken on purpose, and `make clean_all`
  removes everything it built. `AGENTS.md` "Build & test" updated (drop the TODO).

### P0.1 — Asset layout
- **Scope:** `docs/assets.md` describing the `$GXEMUL_ASSETS` tree
  (`roms/<machine>/`, `disks/<machine>/`, `media/<os>/`, …), naming rules,
  and a table of known assets: file name, SHA-256, size, what uses it, where it
  can be obtained. Draft the table from `test/*.expect`, `doc/machine_*.html`
  and `doc/*-plan.md`; leave the checksum as `TODO` where the agent doesn't have
  the file. The maintainer fills in the rest.
- **May touch:** `docs/assets.md` only.
- **Done when:** every asset named in `test/` and `doc/` is in the table or
  listed as deliberately left out.

### P0.5 — CI
- **Scope:** a new workflow `.github/workflows/check.yml` for pull requests,
  pushes to `master`, and manual runs, on `ubuntu-24.04`, with these jobs:
  - **build and check:** default `./configure`, `make -j`, `make -j check`, for
    gcc 13, gcc 14 and clang 18 (a matrix). Fail if `-Werror` isn't in the flags.
  - **sanitizers:** the same with `CFLAGS="-fsanitize=address,undefined"`,
    `ASAN_OPTIONS=detect_leaks=0` and `UBSAN_OPTIONS=halt_on_error=1`, for gcc 14
    and clang 18.
  - **boot suite:** `test/boot.sh --all` with a normal build. The assets can't be
    on GitHub (copyright), so all guests are skipped there: exit code 77 counts as
    success and is shown as a skip in the job summary; 1 is a failure. This only
    checks the harness and guest files; real boots stay a local step before a PR.
  Show the logs of failed tests. Cancel older runs of the same pull request.
  `permissions: contents: read`, no secrets, only `actions/*` actions in the
  versions that the other workflows use. Describe the jobs in `AGENTS.md` ("Build
  & test"), with the commands to run the sanitizer check locally.
- **May touch:** `.github/workflows/check.yml`, `AGENTS.md`,
  `docs/arch/current.md` (where it describes CI).
- **Not:** a self-hosted runner (unsafe for a public repo: a pull request could
  run code on it), changes to the existing workflows or the source.
- **Done when:** the commands of every job pass locally, a deliberately broken
  unit test and a new warning each make them fail, and the workflow passes on its
  pull request (the orchestrator checks that).

### P0.7 — Reference docs tooling
- **Scope:** `docs/ref/README.md` (what goes there, naming
  `<chip-or-board>-<doc-number>.txt`), a script `docs/ref/convert.sh` that runs
  `pdftotext -layout` on PDFs in `$GXEMUL_ASSETS/ref/` into `docs/ref/`, and a
  `.gitignore` rule so the converted text isn't committed.
- **May touch:** `docs/ref/`, `.gitignore`.
- **Done when:** running the script on a sample PDF gives a greppable `.txt`
  in `docs/ref/` that `git status` doesn't show.

### X.1 — Endianness helpers
- **Scope:** `src/include/endian_helpers.h` with `static inline` `be16/be32/be64`,
  `le16/le32/le64` loads from `const uint8_t *` and `put_be16…put_le64` stores,
  plus unit tests in `test/unit/` (needs P0.4; otherwise add a test program and
  say so). This only adds the header `AGENTS.md` already requires; it doesn't
  convert any callers.
- **May touch:** the new header, its unit test.
- **Done when:** tests cover every function on all lengths and alignments,
  pass under `-fsanitize=address,undefined`, and the header compiles on its
  own (`#include` it first in the test).

### X.2 — Debugger `find` command
- **Scope:** `find <start> <end> <bytes-or-"string">` in the interactive
  debugger (`src/debugger/debugger_cmds.c`): search guest memory (virtual by
  default, through `memory_rw` with `NO_EXCEPTIONS`), print each hit address,
  stop after a limit. Add it to the debugger's `help` and `doc/debugging.html`.
  (From `TODO.md` §4.)
- **May touch:** `src/debugger/debugger_cmds.c`, `doc/debugging.html`, `TODO.md`.
- **Done when:** a scripted session (`-q -E testmips … ` with debugger commands
  on stdin, as in `.github/workflows/build.yml`) finds a known byte sequence in
  `test/FileLoader_ELF_MIPS`; when P0.4 has landed, that check is in
  `make check`.

### X.3 — Sanitizer build with `-Werror` (before P0.5)
*Done (PR #24), including gcc 14, `dev_irqc.c` and the i960 shifts.*
- **Scope:** an ASan+UBSan build (`-fsanitize=address,undefined`) fails with
  `-Werror` at `src/debugger/debugger_cmds.c:733` and `src/file/file.c:348` and
  `:353`. Fix the warnings without changing behaviour.
- **May touch:** those two files.
- **Done when:** the sanitizer build has no warnings, and `make check` passes
  with it and with a normal build. If leak detection has to be off, say so.

### X.4 — i960 disassembler prints varying words
*Done (PR #23), with the same bug on RISC-V. The cause was the instruction
buffer in `cpu_dyntrans.c`.*
- **Scope:** for `test/FileLoader_B.OUT_i960` on `barei960`, the disassembler
  prints a different second instruction word on each run, though memory is
  correct. Possibly an uninitialized read; not investigated yet. Find the cause
  and fix it.
- **May touch:** the i960 CPU files in `src/cpus/`, `test/check.sh`. If the cause
  is elsewhere, stop and report.
- **Done when:** the output is the same on repeated runs and matches memory, and
  `make check` tests it.

### X.5 — Temporary file left after a failed load
- **Scope:** when a gzipped executable unpacks but then fails to load (e.g. a
  truncated ELF file), the unpacked `gxemul.*` file stays in the temp directory
  (`/tmp`). Remove it on the error path too.
- **May touch:** `src/file/`, the code that unpacks the file, `test/check.sh`.
- **Done when:** loading a gzipped, truncated copy of `test/FileLoader_ELF_MIPS`
  fails and leaves nothing behind, and `make check` tests it.

### X.6 — Outdated docs
*Done (PR #22).*
- **Scope:** `docs/arch/current.md` section 11 says there is no `make check` or
  unit-test framework; `AGENTS.md` still marks `test/boot.sh` as a TODO;
  `docs/assets.md` should point to `docs/ref/README.md` for `ref/`.
- **May touch:** those three files.
- **Done when:** they match the tree.

### X.7 — `strlcpy`/`strlcat` replacements ignore the size
*Done (PR #25).*
- **Scope:** `mystrlcpy()` and `mystrlcat()` in `src/core/misc.c`, used where libc
  has no `strlcpy` (e.g. Windows), call `strcpy`/`strcat` and ignore the size, so
  a long string overflows the buffer. Make them behave like the BSD functions:
  never write past `size`, always terminate if there is room, return the length
  they tried to make. Write them from the man page's description, don't copy code.
- **May touch:** `src/core/misc.c`, `src/include/misc.h`, `test/unit/`.
- **Done when:** a unit test covers fitting, truncated, `size` 0 and (`strlcat`)
  already full buffers, also on hosts whose libc has the functions, and passes
  with the sanitizers; the Windows build passes.

### X.8 — Undefined behaviour found by UBSan while booting
*Done (PR #26). Other guests may still reach more of it.*
- **Scope:** booting `decstation-4.4bsd` with a sanitizer build reports a shift
  into the sign bit at `src/devices/dev_asc.c:984` and
  `src/cpus/cpu_dyntrans.c:1926`, and a signed overflow at
  `src/cpus/cpu_mips_instr.c:1930`. Fix these without changing results. About 20
  other files shift a byte left by 24 as an `int` (`arcbios.c`, `dev_aha1742.c`,
  the ARM, PPC, MIPS and M88K cores, …); `be32()`/`le32()` from X.1 can replace
  those, so do them there or in later jobs.
- **May touch:** those three files, and `src/debugger/control.c` (a NULL `memchr()`
  argument in the `--ctl` client stops the boot test with `halt_on_error`).
- **Done when:** the guest boots with a sanitizer build and
  `ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1`, and with a normal
  build; `make check` passes with both.

### X.9 — MIPS integer overflow exceptions never happen
*Done (PR #29). `sub`/`dsub` were also wrong for the most negative number, and the
exception was lost when the destination was the zero register. No 64-bit guest OS
was tested.*
- **Scope:** `add`, `addi`, `dadd` and `daddi` in `src/cpus/cpu_mips_instr.c` test
  for overflow after a signed addition. Signed overflow is undefined in C, so gcc
  `-O3` removes the test and the call to `mips_cpu_exception()`. `sub` and `dsub`
  are written the same way (the call is gone from the 32-bit `dsub`), and the
  source asks "Is this correct?" there; check them against the MIPS manual. Use
  `__builtin_add_overflow()`/`__builtin_sub_overflow()`. On overflow the
  destination register must stay unchanged. This changes what guests see.
- **May touch:** `src/cpus/cpu_mips_instr.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a test that fails before the fix (in a `-O3` build) covers each
  instruction, with
  overflow in both directions and just below it, on a 32-bit and a 64-bit CPU
  (`dadd`, `daddi` and `dsub` on 64-bit only); `make check` passes with the
  normal and the sanitizer build; `test/boot.sh --all` passes.

### X.10 — Truncated and overflowing strings
*Done (PR #28). What it found on the way is in X.11 and X.12.*
- **Scope:** found while doing X.7. Confirm each one first, then fix it:
  - `debugger_assignment()` (`src/debugger/debugger.c`) cuts the command to 72
    bytes, so a long `-c "pc=0x…"` sets the wrong value (confirmed).
  - `src/machines/machine_pmax.c` ~836: `strlcat(...) > BOOTARG_BUFLEN` should be
    `>=`.
  - `src/debugger/control.c`: the client's `unix:` path (~3396) and watched device
    names (~2055) are cut without an error.
  - `gather_statistics()` (`src/cpus/cpu_dyntrans.c` ~68): `snprintf(buf +
    strlen(buf), sizeof(buf), …)` passes the size of the whole buffer, so many
    fields (`-s vpvp:file`) overflow the stack (confirmed with ASan).
  - `symbol_readfile()` (`src/symbol/symbol.c`): `fscanf("%s")` into 80-byte
    buffers without a width.
  - `configure` still writes `USE_STRLCPY_REPLACEMENTS`, which X.7 made unused.
- **May touch:** those files, `test/check.sh`, `test/unit/`.
- **Done when:** each input that went wrong now works or gives a clear error,
  shown with a sanitizer build; `make check` has a test for the ones that can be
  scripted.

### X.11 — Symbol names
*Done (PR #32). `$` and `#` were broken too. What it found is in X.13.*
- **Scope:** found while doing X.10. Confirm each one first, then fix it:
  - `src/symbol/symbol_demangle.c`: the length in a mangled C++ name isn't checked,
    so `_ZN999foo` in a symbol file reads past the end of the name (confirmed with
    ASan). Check the rest of the demangler for the same mistake.
  - `get_symbol_name()` cuts names to 99 characters, which can also lose the
    `+0x…` offset, and callers share its static buffer.
  - The debugger's `@symbol` prefix never matches: `debugger_parse_name()` passes
    the `@` on to `get_symbol_addr()`. `$` and `#` look the same in the code, but
    weren't tried.
  - `debugger_parse_name()` cuts setting names to 399 characters (only read).
- **May touch:** `src/symbol/`, `src/include/symbol.h`, the file with
  `debugger_parse_name()`, `test/unit/`; callers of `get_symbol_name()` only if its
  interface has to change.
- **Done when:** each input that went wrong now works or gives a clear error,
  shown with a sanitizer build, with unit tests; `make check` passes with the
  normal and the sanitizer build; `test/boot.sh --all` passes.

### X.12 — Remaining cut arguments
*Done (PR #31). What it found is in X.13.*
- **Scope:** found while doing X.10. Confirm each one first, then fix it:
  - `debugger_cmd_put()` (`src/debugger/debugger_cmds.c`) cuts its arguments to 199
    characters, so a long `put` writes the wrong value (confirmed).
  - `src/machines/machine_pmax.c`: the boot path is stored at argv+0x70 and the
    arguments at argv+0xe0, so a boot path of 112 characters or more is overwritten
    (confirmed). Give an error for what doesn't fit; don't move what fits today.
  - `src/debugger/control.c`: `trace_entry.name[32]` cuts device names in
    `trace_read` and in the stopped event (confirmed).
  - `--mcp` tells the MCP client only "can't connect" when the socket path is too
    long; the reason goes to stderr (`src/debugger/mcp.c`).
- **May touch:** those files, `test/check.sh`, `test/unit/`.
- **Done when:** as for X.11, with tests in `make check`.

### X.13 — Small debugger and DECstation bugs
*Done (PR #36).*
- **Scope:** found while doing X.11 and X.12. Confirm each one first, then fix it:
  - `src/machines/machine_pmax.c`: the bootinfo struct isn't cleared, so bytes of
    the host's stack get into guest memory (0x8001fc20) and differ in each run
    (confirmed). Phase 1 needs repeatable runs. Check the other structs that are
    copied to the guest there too.
  - `settings_access()` (`src/core/settings.c`): `print verbose.x` takes an ordinary
    setting for subsettings, and reads out of bounds (confirmed with ASan).
  - `add_symbol()` (`src/debugger/control.c`) adds the offset twice, so `disasm`
    returns `name+0x4+0x4` (confirmed), and its `buf[300]` cuts long names.
  - `src/debugger/debugger.c`: input over 71 characters at the prompt is dropped
    silently (`MAX_CMD_BUFLEN`, confirmed with piped input).
  - `src/debugger/debugger_cmds.c`: the hint "Try prefixing with %, $, or @" should
    say `#`, not `%` (in `print`, and twice in `put`). `verbosity` cuts subsystem
    names to 99 characters (only read).
  - `src/symbol/symbol_demangle.c`: the pointer counter isn't reset, so
    `_ZN1aEPiPi` gives `a{int*,int}`; `_ZNE` gives an empty name (confirmed).
  - Undefined left shifts at `src/cpus/cpu_mips.c:999` and
    `src/cpus/cpu_mips_instr_loadstore.c:227` (reported by UBSan).
- **Not:** the 499 character limit of the pmax `boot=` string (moves guest memory).
- **May touch:** those files, `test/check.sh`, `test/unit/`.
- **Done when:** as for X.11; two runs of the same DECstation boot have the same
  bootinfo in guest memory.

### X.14 — A fixed guest date
*Done (PR #39). OSF/1 1.0 fails because of a bug in its own kernel.*
- **Why:** `decstation-osf1-1.0` passes or fails depending on the host's date and
  time (see P0.3.<guest>), and boot tests should give the same result every day.
- **Scope:** an option, on the command line and in `machine.json`, that sets the
  date and time the guest's clock starts with. From there it runs on as it does
  now. Without the option, nothing changes. All emulated clocks that read the
  host's date have to use it: put this in one function instead of a change in
  each device. `test/boot.sh` always sets it, to a date at which all guests pass;
  a guest file can choose another. Then find out why OSF/1 1.0 fails at some
  dates: is it a bug in the emulator or in the guest? Report the cause; fix it
  only if it is a small change in a clock or timer device.
- **Not:** virtual time (Phase 1), timers, or the speed of the clock.
- **May touch:** the clock devices and other places that read the host's date,
  `src/core/` (the option and the function), `src/include/`, `test/boot.sh`,
  `test/check.sh`, `test/unit/`, `test/guests/README.md`,
  `test/guests/decstation-osf1-1.0`, `doc/configfiles.html`, the man page.
- **Done when:** a unit test covers the function; two runs with the option at
  different host times show the same date in the guest; every guest passes 3
  times with the fixed date while the host's clock is shifted; `make check`
  passes with the normal and the sanitizer build.

### X.15 — M88K: misaligned access in a delay slot
*Done (PR #45), for all precise exceptions. Found on the way, not fixed:
`1 << 31` in `cpu_dyntrans.c` (the end of the translation bitmap code) is undefined;
instruction access exceptions don't set SNIP and SFIP as the manual says; SXIP of an
interrupt is the next instruction, not the last one; `fldcr`/`fstcr` in user mode
and `div` with a negative operand don't raise the right exception.*
- **Why:** OpenBSD 5.5 on the MVME187 hangs in `/etc/rc`. For a misaligned `ld.d` or
  `st.d` in a delay slot, `m88k_exception()` (`src/cpus/cpu_m88k.c`) sets SNIP to the
  instruction itself, not to the target of the branch. The kernel emulates the
  instruction, returns to it, and gets the same exception forever.
- **Scope:** confirm it first with a small test. Then set SXIP, SNIP and SFIP as the
  MC88100 does. Check the other exceptions that share this code (traps, interrupts,
  privilege violation, integer overflow, divide, unimplemented opcode) against the
  MC88100 user's manual, and fix those that are wrong too.
- **May touch:** `src/cpus/cpu_m88k*.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a test in `make check` fails before the change and passes after it;
  the OpenBSD guest gets past "starting network"; `make check` passes with the
  normal and the sanitizer build.

### X.16 — PowerPC `fcmpu` NaN flag and `slw`/`srw`/`sraw` shift-count masking
*Done (PR #49).*
- **Scope:** found by `opcode-gym` (`testppc -C PPC750`, `macppc -e g4`):
  - `fcmpu` (`src/cpus/cpu_ppc_instr.c:932–956`) sets `c = 1` when
    `fra.nan | frb.nan`, then line 953 masks `((c & 0xe) << bf_shift)`, clearing
    bit 0 (`CR[FU]`) so unordered NaN compares report `0` instead of `1`
    (`fp.ieee.fcmpu.3`; also check `fcmpo`).
  - `slw`, `sraw`, and `srw` (`src/cpus/cpu_ppc_instr.c:2040–2069`) mask the
    shift amount with `& 31` instead of `& 63`. Per PowerPC PEM §8.2, shift
    counts `32..63` (bit 26 set) must yield `0` (or `-1` for negative `sraw`,
    updating `XER.CA` when any 1-bit is shifted out), and `srw` should shift a
    32-bit unsigned value (compare `sld` at line 2043). Reproduced by
    `int.shift.{slw,srw,sraw}.{4,5}`.
- **May touch:** `src/cpus/cpu_ppc_instr.c`, `test/unit/`, `test/check.sh`.
- **Done when:** unit tests that fail before the fix cover `fcmpu`/`fcmpo` with
  NaN and `slw`/`srw`/`sraw` with shift counts `0`, `1`, `31`, `32`, `33`
  (positive and negative, plus `XER.CA` for `sraw`); `make check` passes with
  normal and sanitizer builds; `opcode-gym` `int.shift` and `fp.ieee` pass on
  `testppc` and `macppc`; `test/boot.sh --all` passes.

### X.17 — PowerPC `tw`/Program exception, 64-bit `addc`, and `PPC601` PVR
*Done (PR #49). `opcode-gym` on the PPC601 still stops at `abs`, a POWER instruction
that isn't implemented. No PowerPC guest was booted, since there is none in the
assets. The other bugs found are in X.21.*
- **Scope:** found by `opcode-gym` (`testppc` with `-C PPC750`, `-C PPC970`,
  `-C PPC601`):
  - `tw` (e.g. `tw 31, r0, r0`, opcode `0x7fe00008`, `trap.prog.tw.0`) and
    unimplemented/illegal opcodes (`0x00000000`, `trap.prog.illegal.0`) drop
    into the debugger instead of delivering Program exception `0x0700`
    (`PPC_EXCEPTION_PRG` with appropriate `SRR1` trap/illegal bits).
  - `PPC970` (64-bit mode) hits `[ cpu: Not yet for 64-bit mode ]` /
    unimplemented on `addc` (`0x7c843014`) in `src/cpus/cpu_ppc_instr.c`.
  - `PPC601` in `src/include/cpu_ppc.h:75` has `pvr = 0` instead of a valid
    PPC601 PVR (`0x0001xxxx`, e.g. `0x00010001`), so `mfpvr` cannot detect
    PPC601.
- **May touch:** `src/cpus/cpu_ppc_instr.c`, `src/include/cpu_ppc.h`,
  `test/unit/`, `test/check.sh`.
- **Done when:** `tw`/`twi` and illegal opcodes raise `0x0700` cleanly (with
  `SRR0`/`SRR1` per PEM §6.4.7), `addc` works in 64-bit mode, `PPC601` reports
  `PVR >> 16 == 0x0001`, unit tests cover each fix, `make check` (normal +
  sanitizers) and `test/boot.sh --all` pass.

### X.18 — MC88110 `mulu.d` and `muls` instructions not decoded
*Done (PR #50), with `divu.d`, which was missing too.*
- **Scope:** found by `opcode-gym` (`testm88k -C 88110`: `int.88110.mulu_d`,
  `int.88110.muls`). In `src/cpus/cpu_m88k_instr.c:2590–2665`, opcodes `0x6d`
  (`mulu.d`) and `0x6e` (`muls`) are listed in the `r0` side-effect check at
  lines 2660–2661, but have no decode cases in the `switch` above, causing
  vector 5 (unimplemented opcode) traps on MC88110. Check the MC88110 User's
  Manual for exact register-pair (`d`/`d+1`) and overflow semantics.
- **May touch:** `src/cpus/cpu_m88k_instr.c`, `test/unit/`, `test/check.sh`.
- **Done when:** `mulu.d` and `muls` execute on MC88110 (and as `mul` on MC88100,
  which doesn't decode bits 9 and 8: MC88100 User's Manual, page 3-73), covered by a unit test and `opcode-gym` `testm88k -C 88110` passing
  all checks; `make check` (normal + sanitizers) and `test/boot.sh --all` pass.

### X.19 — M88K: integer divide and multiply exceptions (after X.18)
*Done (PR #51). `div_imm` could not crash: its immediate is never negative. OpenBSD
doesn't emulate the division, but sends SIGFPE. Found on the way, not fixed: M88K
immediate instructions with r0 as destination never trap (`div r0,rS,0`);
`PSR[SGN]` of the MC88110 isn't implemented; MIPS `ddiv` of the lowest number by -1
leaves HI = 0x8000000000000000.*
- **Why:** a guest can crash the emulator: `div` of `0x80000000` by -1 ends gxemul
  with SIGFPE. `div_imm` has the same division.
- **Scope:** found while doing X.18, in `src/cpus/cpu_m88k_instr.c`. Check each one in
  the MC88100 and MC88110 User's Manuals first:
  - `div` and `div_imm`: `0x80000000 / -1` (an integer overflow exception on the
    MC88110; look up the MC88100). Check `divu` and the other CPU families for the
    same crash; only report those.
  - `div` with a negative operand is an integer divide exception on the MC88100
    (6.8.3), but the emulator computes the result.
  - `mul`, `divu` and `div` on the MC88110, also with an immediate, trap when
    `PSR[SFD1]` is set. The manual says that they don't.
  - Other bits that the MC88100 doesn't decode still trap: `divu` 0x6a and 0x6b,
    `mul` 0x6f, `div` 0x79 to 0x7b, `cmp` 0x7d to 0x7f.
- **May touch:** `src/cpus/cpu_m88k*.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check`
  passes with the normal and the sanitizer build; the three MVME187 guests pass.

### X.20 — MIPS II immediate traps, directed FP converts, and reserved-opcode RI
*Done (PR #52). CPUs without these conversions now give an Unimplemented Operation.
What it found is in X.23.*
- **Scope:** found by `opcode-gym` (`testmips -C R3000` and `-C R4400`):
  - `tgei`, `tgeiu`, `tlti`, `tltiu`, `teqi`, and `tnei`
    (`src/cpus/cpu_mips_instr.c:4749`) check `cpu->cd.mips.cpu_type.isa_level < 32`
    instead of `< 2`. Per MIPS IV ISA rev 3.2 Table A-18 these are MIPS II
    instructions, so on MIPS II/III/IV CPUs (`R4000`, `R4400`, `R4600`, `R5000`,
    `R10000`) they erroneously raise `EXCEPTION_RI` (`mips2.core.trap_notaken.1`,
    `trap.mips2.tlti.0`).
  - `trunc.w.fmt` (and `trunc.l.fmt`) in `src/cpus/cpu_mips_coproc.c:1620–1642`
    call `FPU_OP_CVT` (using `FCSR.RM`) instead of truncating toward zero, so
    `trunc.w.d(3.5)` returns `4` instead of `3` (`mips2.core.dir_cvt_w.trunc_w_d.1`).
  - `round.w.fmt` (`0x0c`), `ceil.w.fmt` (`0x0e`), and `floor.w.fmt` (`0x0f`)
    (plus MIPS III `.l` variants `0x08`, `0x0a`, `0x0b`) are unimplemented in
    `src/cpus/cpu_mips_coproc.c` and drop into the debugger instead of executing
    (`mips2.core.dir_cvt_w.{round,ceil,floor}_w_d`).
  - Reserved `SPECIAL` opcode `0x0e` (`0x0000000e`) drops into the debugger
    (`UNIMPLEMENTED`) instead of delivering `EXCEPTION_RI` (`ExcCode 10`,
    `trap.core.ri.0`).
- **May touch:** `src/cpus/cpu_mips_instr.c`, `src/cpus/cpu_mips_coproc.c`,
  `test/unit/`, `test/check.sh`.
- **Done when:** unit tests that fail before the fix cover immediate traps on a
  MIPS III CPU (`R4400`) and `RI` on `R3000`, `round`/`trunc`/`ceil`/`floor.w.d`
  (and `.l`) with positive/negative fractional and half-way inputs independent of
  `FCSR.RM`, and `SPECIAL 0x0e` raising `EXCEPTION_RI`; `opcode-gym` passes 100%
  on `testmips -C R3000` and `-C R4400`; `make check` (normal + sanitizers) and
  `test/boot.sh --all` pass.

### X.21 — PowerPC: `divw` crash, and wrong results of other instructions
*Done (PR #53). All of them were real bugs. Exceptions are tested on seven CPU types,
but not with a PowerPC guest, since there is none in the assets. What it found is in
X.25.*
- **Why:** a guest can crash the emulator: `divw` of `0x80000000` by -1 ends gxemul
  with SIGFPE.
- **Scope:** found while doing X.16 and X.17, in `src/cpus/cpu_ppc_instr.c` unless
  noted. Do `divw` first. Check each one in the Programming Environments Manuals
  (32-bit and 64-bit) before changing it. Seen in a test:
  - `divw` `0x80000000 / -1` (also look at the division by zero)
  - `rldicl` always gives 0, and `rldimi` is wrong
  - `mullw` and `mulli` truncate the result on 64-bit CPUs
  - `mtfsf` uses the wrong mask
  - `crandc` computes nand
  - an undefined shift in `src/cpus/cpu_ppc.c` (line 626 before PR #49)

  Only read in the code, so confirm them first:
  - `crorc` computes nor
  - `ldu`, `lwa` and `stdu` are decoded wrong
  - `frsp` turns a NaN into 0
  - `update_cr0()` ignores `MSR[SF]`
  - `ppc_exception()` drops SF from SRR1, and doesn't clear IR, DR and FP
  - `wrteei` uses the wrong argument; `rlwinm` with a shift of 0
- **Not in this job:** new instructions (POWER ones of the 601, and missing 64-bit
  ones such as `srd`, `ldx`, `mulld` and `divd`), and privileged instruction
  exceptions. Report what else you find.
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/include/cpu_ppc.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check`
  passes with the normal and the sanitizer build; `opcode-gym` still passes on
  `testppc -C PPC750`, `-C PPC970` and `macppc -e g4`.

### X.22 — Jensen: the network card's power-up test sometimes fails
*Done (PR #54). The card raised its interrupt too early, while the firmware was still
using a register that its interrupt handler changes. What it found is in X.29.*
- **Why:** `test/boot.sh jensen-nt-3.1` fails now and then (1 of 112 runs under load,
  and once in a full run) with "timed out waiting for string 'System power up OK.'".
  It isn't slow: the firmware prints `Testing NI ....` and then `?05 HLT INSTR`
  (PC 0x186fc) instead of `passed`, and goes on to its menu without that line.
- **Scope:** find out why, and prove it: make it happen reliably first (for example by
  changing when interrupts or timers come), then fix the cause in the emulator. Don't
  change the test so that it accepts the failure, or tries again.
- **May touch:** `src/devices/dev_de422.c`, the Jensen's machine and devices,
  `test/unit/`, `test/check.sh`. Ask first if the cause is in the Alpha CPU, the timers
  or the network code, which other guests share.
- **Done when:** the cause is explained, with a way to trigger it that fails before the
  change and passes after it; at least 300 runs of `jensen-nt-3.1` under the same load
  pass; the two DEC 3000 guests pass; `make check` passes with the normal and the
  sanitizer build.

### X.23 — MIPS: missing `cvt.l`, and more reserved instructions
*Done (PR #56). Branch-likely instructions are reserved on MIPS I too. What it found is
in X.27.*
- **Scope:** found while doing X.20. Check each one in the manuals first:
  - `cvt.l.fmt` (COP1 function `0x25`, MIPS III) isn't implemented and stops the
    emulator.
  - Reserved SPECIAL functions (`0x05`, `0x15`, `0x28`, `0x29`, `0x35`, `0x37`,
    `0x39`, `0x3d`) stop in the debugger instead of causing a Reserved Instruction
    exception. The same goes for undefined REGIMM and COP1 functions (only read in
    the code). Some CPUs do have a few of them (the R5900 has `0x28` and `0x29`):
    an instruction that the emulated CPU has, but gxemul doesn't implement, must
    still stop with a message.
  - MIPS I CPUs accept instructions that came later: `tge`, `teq` and the other
    register traps, `sync`, `movz`, `movn` (only read in the code).
  - With `FR=0`, `fpu_store_float_value()` and `mov` in `fpu_op()`
    (`src/cpus/cpu_mips_coproc.c`) use `cp->reg[fd+1]` without `& 31`, so `fd = 31`
    is outside the array. It hits the `tlbs` pointer, which COP1 doesn't use.
- **Not in this job:** setup of the R6000 and Allegrex, and the empty disassembly of
  coprocessor instructions.
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips`
  with `-C R3000` and `-C R4400`; `test/boot.sh --all` passes.

### X.24 — MC88100: FP instructions with `rD = r0` do not raise SFU1 precise exception
*Done (PR #55). Also fixes the operand format in FPHSn and FPLSn. What it found is in
X.28.*
- **Scope:** found during `opcode-gym` MC88100 manual audit. Per the MC88100
  User's Manual (2nd ed., Table 3-4 Note and `fcmp`/`fadd`/etc. descriptions),
  specifying `r0` as the destination register on SFU1 floating-point arithmetic,
  compare, or conversion instructions must raise an SFU1 precise floating-point
  unimplemented exception (vector 114, `FPECR.FUNIMP`). In
  `src/cpus/cpu_m88k_instr.c`, `X(fpu)` does not check `d == M88K_ZERO_REG` on
  MC88100 and silently discards the result. Check the MC88110 User's Manual for
  whether MC88110 differs. (Also check the unfixed MC88100 note from X.19:
  immediate `div r0, rS, 0` / `divu r0, rS, 0` with `d == r0` skips trapping.)
- **May touch:** `src/cpus/cpu_m88k_instr.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers `rD = r0` on SFU1 FP ops (and immediate
  divide-by-zero with `rD = r0`) and fails before the fix; `make check` passes
  with normal and sanitizer builds; the MVME187 guests pass.

### X.25 — PowerPC: remaining CPU bugs
*Done (PR #58). 64-bit CPUs still start with SF=0, because the loaders and the firmware
emulation run 32-bit code on them. No PowerPC guest was booted, since there is none in
the assets.*
- **Scope:** found while doing X.21; most of them only read in the code, so confirm
  each one in the manuals and with a test first. In this order, and it can be split
  after any group:
  1. Host errors: undefined shifts in the compare instructions and `mcrf`
     (`src/cpus/cpu_ppc_instr.c`), in `lmw` and `lswi` (which also sign-extend on
     64-bit CPUs, and `lswi` fails to zero-fill unused trailing bytes in the final
     register: `opcode-gym` `mem.loadstore.lswi_stswi.0`), and in
     `src/devices/dev_gc.c`; `src/machines/machine_macppc.c`
     always copies 256 bytes of the boot argument, however short it is.
  2. Memory: `lwarx` and `stwcx.` carry on after a failed access; the translation
     caches aren't invalidated when only `MSR[PR]` changes; SRR1 has no cause bits
     for an ISI (`src/cpus/memory_ppc.c`).
  3. Wrong CPU: `sld`, `stdx`, `stdux`, `ldarx`, `stdcx.`, `cmpd`, `mtmsrd` and `rfid`
     run on 32-bit CPUs, and `wrteei` on others than the 405.
  4. 64-bit CPUs in 32-bit mode: effective addresses aren't masked, and the CTR test
     uses 64 bits. They start with SF=0, but the manual's default is 1.
  5. Floating point: arithmetic sets no exception bits and clears the sticky VXSNAN;
     single precision results (`fdivs`/`fadds`/`fsubs`/`fmuls`) aren't rounded to
     binary32 (`opcode-gym` `fp.ieee.single.fdivs`); `fmsub`/`fmadd` double-round
     instead of fused single-rounding (`fp.ieee.fma_all.fmsub_15`); the rounding
     mode (`FPSCR[RN]`) is ignored (`fp.ieee.rm_arith.*`); enabled exceptions don't
     trap; subnormals are lost.
  6. 603: `rfi` doesn't clear TGPR; `tlbli` and `tlbld` are fatal errors. 405:
     `MSR[CE]` is treated as TGPR, so it swaps r0 to r3; the cause of a program
     exception belongs in ESR; vectors should use EVPR. AltiVec: `MSR[VEC]` is neither
     checked nor cleared.
- **Not in this job:** new instructions (POWER ones of the 601, such as `abs`, and
  missing 64-bit ones such as `srd`, `ldx`, `mulld` and `divd`).
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/cpus/memory_ppc.c`,
  `src/include/cpu_ppc.h`, `src/devices/dev_gc.c`, `src/machines/machine_macppc.c`,
  `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each CPU fix, and fails before it; `make check`
  passes with the normal and the sanitizer build; `opcode-gym` passes on
  `testppc -C PPC750`, `-C PPC970` and `macppc -e g4`, also with the sanitizer build
  and `halt_on_error=1`.

### X.26 — PowerPC: missing standard 32-bit PEM instructions & traps (after X.25)
*Done (PR #62). What it found is in X.35.*
- **Scope:** found by `opcode-gym` (`testppc -C PPC750` and `macppc -e g4`; all
  pass on `qemu-ppc` and `lemu`). These standard 32-bit PEM instructions currently
  drop into the debugger (`UNIMPLEMENTED`) or fail traps instead of executing:
  - `OE=1` integer overflow forms (`addo`, `subfo`, `nego`, `mullwo`, `divwo`,
    `divwuo`, `addco`, `addeo`, `subfco`, `subfeo`, `addzeo`, `addmeo`,
    `subfzeo`, `subfmeo`, updating `XER[OV]` and sticky `XER[SO]`; `opcode-gym`
    `int.ovf`).
  - `crnand` (op 19, XO=225), `mcrxr` (op 31, XO=512), and `lswx`/`stswx`
    (op 31, XO=533/661, incl. `XER[25:31]=0`; `opcode-gym` `int.cr_strx`).
  - Floating-point & FPSCR: `fnmsub`/`fnmadd` (op 63, XO=30/31),
    `fmsubs`/`fmadds`/`fnmsubs`/`fnmadds` (op 59, XO=28–31), `fnabs` (op 63,
    XO=136), `fctiw` (op 63, XO=14, honoring `FPSCR[RN]`), `mtfsfi`/`mtfsb0`/
    `mtfsb1`/`mcrfs` (op 63, XO=134/70/38/64, incl. `mcrfs` clearing copied
    exception bits and read-only derived `FEX`/`VX`), `FPSCR` sticky flags and
    `FPRF`, FP `Rc=1` updating `CR1` from `FPSCR[0:3]` (`fadd.`/`fdiv.`), and
    FP update/indexed-update loads/stores (`lfsu`/`lfsux`/`lfdu`/`lfdux`/
    `stfsu`/`stfsux`/`stfdu`/`stfdux`; `opcode-gym` `fp.fpscr_ext`).
  - Optional 32-bit graphics group (`fsel`, `stfiwx`, `fres`, `frsqrte` on
    603/604/750/7400/970, absent on 601; `opcode-gym` `fp.opt_gfx`).
  - User-mode privilege check (`MSR[PR]=1` executing `mfmsr` and other
    supervisor instructions must raise Program exception `0x0700` with
    `SRR1[13]=1`; `opcode-gym` `trap.prog.priv.0` & `trap.prog.srr1.0` currently
    give `0x1408` instead of `0x1428`) and single-step Trace exception
    (`MSR[SE]=1` raising `0x0d00` on 603/604/750/7400, `0x2000` on 601;
    `opcode-gym` `trap.trace.se.pem`).
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/include/cpu_ppc.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** unit tests cover each instruction group and trap, and fail
  before the fix; `opcode-gym` passes 100% (`451/451` on `testppc -C PPC750`,
  `441/441` on `macppc -e g4`); `make check` passes with normal and sanitizer
  builds.

### X.27 — MIPS: remaining CPU bugs (after X.23)
*Done (PR #61). What it found is in X.34.*
- **Scope:** found while doing X.19, X.20 and X.23; most of them only read in the code,
  so confirm each one in the manuals and with a test first. In this order:
  1. `ldc1` and `sdc1` lose the high 32 bits on 32-bit CPUs (MIPS II, MIPS32) at the
     first access to a page: `reg()` is 32 bits wide in the slow path of
     `src/cpus/cpu_mips_instr_loadstore.c`. The unit test of X.23 works around it
     (a TODO there). An `ldc1` that takes an exception writes an uninitialised value
     to the FPU register.
  2. Paired-single arithmetic gives wrong values instead of stopping.
  3. One-operand COP1 functions with a nonzero ft field stop the emulator; COP1X on
     MIPS IV raises Coprocessor Unusable for coprocessor 3; `cvt.l` and `round.l` on
     release 2 CPUs don't check that FR=1.
  4. The R5900 accepts instructions which it lacks (double precision, `dmult`, `ddiv`,
     `ll`, `sc`, `lld`, `scd`: EE Core Instruction Set Manual, p. 396 to 407). The
     VR5432's rotates and the Allegrex's extras (such as `clz`) are reserved, although
     these CPUs have them.
  5. `ddiv` of the lowest number by -1 leaves HI = 0x8000000000000000; `div` gives 0.
  6. The disassembler prints nothing for coprocessor instructions (`add.d`, `mfc0`).
- **Not in this job:** setup of the R6000 and Allegrex.
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips`
  with `-C R3000` and `-C R4400`; `test/boot.sh --all` passes.

### X.28 — M88K: r0 as destination, and other exceptions (after X.24)
*Done (PR #60). SXIP is still a guess if an interrupt comes right after a taken branch.
What it found is in X.33.*
- **Scope:** found while doing X.15, X.19 and X.24, in `src/cpus/cpu_m88k*.c`. Check
  each one in the manuals first. The first four are confirmed with a test:
  1. `xcr r0,rS,crN` overwrites r0, which must always be zero. (`ldcr`, `fldcr` and
     `fxcr` use a scratch register.)
  2. `add` and `sub` immediate with r0 as destination never cause an integer overflow
     exception; the register forms do. System V/88 R3.2 and OpenBSD have such words in
     translated code (`sub r0,r9,0x636f`, `sub r0,r0,0`), so log whether the guests run
     them.
  3. `mul` immediate with r0 doesn't trap on the MC88100 when SFU1 is disabled.
  4. The MC88100 executes `fcvt`, which isn't in its table 3-4.

  Only read in the code and the manuals:
  - MC88110: a double precision operand in an odd register pair is an unimplemented
    opcode (7.5.4.1); `fpu_precise()` writes fcr1 to fcr5, which it doesn't have;
    `PSR[SGN]` (signed immediates) isn't implemented.
  - FPPT should have the upper bit of each size field cleared (MC88100 manual, page
    6-37).
  - `fldcr` and `fstcr` in user mode raise a privilege violation, not the floating
    point one.
  - Instruction access exceptions don't set SNIP and SFIP as the manual says; SXIP of
    an interrupt is the next instruction, not the last one.
- **May touch:** `src/cpus/cpu_m88k*.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testm88k`
  with `-C 88100` and `-C 88110`; the three MVME187 guests pass.

### X.29 — Jensen: spurious interrupts (after X.22)
*Done (PR #59). Both were real bugs. What it found is in X.32.*
- **Scope:** found while doing X.22, only read in the code (`jensen_inta_access()` in
  `src/devices/dev_jensen.c`), so confirm it first:
  - With no active request, it returns vector 7 instead of the first PIC's base + 7
    (0x0f). The PALcode knows only 0x0f as spurious, so 7 would end in its
    "unexpected interrupt" halt.
  - It sets the in-service bit for a spurious interrupt of the second PIC. A real 8259
    doesn't.
- **May touch:** `src/devices/dev_jensen.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers both, and fails before the fix; `make check` passes
  with the normal and the sanitizer build; `jensen-nt-3.1` passes three times.

### X.30 — PowerPC: POWER instructions of the 601, and missing 64-bit ones (after X.25)
*Done (PR #69). What it found is in X.35.*
- **Why:** `opcode-gym` can't finish on the PPC601: it stops at `abs`.
- **Scope:** `ppc_has_instruction()` in `src/cpus/cpu_ppc_instr.c` lists what the CPUs
  have but gxemul doesn't implement:
  - 601: `abs`, `nabs`, `mul`, `div`, `divs`, `doz`, `dozi`, `clcs`, `lscbx`, `maskg`,
    `maskir`, `rlmi`, `rrib`, and the shifts with MQ (`sle`, `slq`, `sre`, ...). See
    the PowerPC 601 User's Manual, chapter 10.
  - 64-bit: `ldx`, `ldux`, `lwax`, `lwaux`, `srd`, `srad`, `sradi`, `cntlzd`, `mulld`,
    `mulhd`, `mulhdu`, `divd`, `divdu`, `td`, `tdi`, `rldic`, `rldcl`, `rldcr`,
    `fcfid`, `fctid`, `fctidz`. See the 64-bit Programming Environments Manual. `divd`
    of the lowest number by -1 must not crash the emulator.
  - `fsqrt` and `fsqrts` (PPC970): `opcode-gym` stops at `fsqrt` since its commit
    `64f64c9`. First find out in the manuals which other CPUs have them.
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/include/cpu_ppc.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** unit tests cover each instruction; `opcode-gym` passes on
  `testppc -C PPC601` and `-C PPC970`; `make check` passes with the normal and the
  sanitizer build.

### X.31 — Small fixes in shared code
*Done (PR #57).*
- **Scope:**
  - Undefined shifts of `1 << 31` in `src/cpus/cpu_dyntrans.c` (`is_userpage` and
    `translations_bitmap`; one of them uses `(uint32_t)1` already).
  - `send` in `test/boot.sh` can't send 16 or more identical characters: `od` needs
    `-v`.
- **May touch:** `src/cpus/cpu_dyntrans.c`, `test/boot.sh`, `test/`.
- **Done when:** a test for `send` fails before the fix; `make check` passes with the
  normal and the sanitizer build; `test/boot.sh --all` passes.

### X.32 — 8259 interrupt controller: spurious interrupts, EOI, and priority (after X.29)
*Done (PR #63). What it found is in X.38.*
- **Scope:** found while doing X.29, only read in the code, so confirm each one in the
  Intel 8259A datasheet and with a test first:
  - `apecs_iack` in `src/devices/dev_apecs.c` (AlphaStation 200) sets the in-service bit
    for a spurious interrupt of the second PIC, as the Jensen did. Check the other
    machines that have their own acknowledge code too.
  - `isa_interrupt_common()` in `src/devices/bus_isa.c`: when the last request of the
    second PIC goes away, it clears IR2 in the first PIC's `irr` and `line`, but not in
    `latched`. First find out whether a real 8259 would keep that request.
  - A non-specific EOI (`src/devices/dev_8259.c`) clears all in-service bits, not only
    the highest.
  - The acknowledge code ignores the in-service bits: a second acknowledge before the
    EOI returns the same vector again, and an interrupt of lower priority isn't held
    back.
- **Not in this job:** level triggered mode, rotating priorities, special mask mode.
- **May touch:** `src/devices/dev_8259.c`, `src/devices/bus_isa.c`, the acknowledge code
  in `src/devices/dev_apecs.c` and `src/devices/dev_jensen.c`, `test/unit/`,
  `test/check.sh`. Ask first if it needs a change in other machines' devices, or in
  `struct pic8259_data`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `test/boot.sh --all` passes, with
  `jensen-nt-3.1` three times. List the machines that use the shared code and have no
  boot test.

### X.33 — M88K: exceptions of the MC88110, and remaining bugs (after X.28)
*Done (PR #64). What it found is in X.38.*
- **Scope:** found while doing X.28, only read in the code (`src/cpus/cpu_m88k*.c`), so
  confirm each one in the manuals and with a test first. In this order:
  1. `ld.d` and `st.d` with r31 (the pair r31/r0) stop the emulator.
  2. `fcmpu` of the MC88110 may run as `fcmp`.
  3. MC88100: `fstcr` and `fxcr` can write fcr1 to fcr8, which are read-only (manual,
     pages 3-59 and 3-61).
  4. MC88110: access to fcr1 to fcr61 in supervisor mode should be a floating point
     unimplemented exception (7.5.4.1). `xmem` with an immediate index is accepted, but
     isn't in its manual (page 10-90).
  5. MC88110: exceptions and `rte` use the shadow pointers of the MC88100. The real one
     has EXIP, with a delay slot bit, and ENIP (7.3.2 to 7.3.4).
  6. MC88100: `rte` ignores the E bits of SNIP and SFIP (6.7.2).
- **Not in this job:** the exact SXIP of an interrupt after a taken branch, which needs a
  change in `src/cpus/cpu_dyntrans.c`.
- **May touch:** `src/cpus/cpu_m88k*.c`, `src/include/cpu_m88k.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testm88k`
  with `-C 88100` and `-C 88110`; the three MVME187 guests pass.

### X.34 — MIPS: more CPU bugs (after X.27)
*Done (PR #65). What it found is in X.36.*
- **Scope:** found while doing X.27, in `src/cpus/cpu_mips*.c`; most of them only read in
  the code, so confirm each one in the manuals and with a test first. In this order:
  1. `sc $0` writes its success flag to `$0` (confirmed), and so may `scd`. `ll` and
     `lld` with `$0` stop the emulator. Unaligned `ll` and `sc` don't cause an exception.
  2. `mult` with a nonzero rd on CPUs other than the R5900 runs as a plain `mult`; this
     includes the multiply-accumulate instructions of the VR5432.
  3. Instructions that the CPU doesn't have: `ll`, `sc`, `lld`, `scd` on the VR41xx;
     `dmfc0` and `dmtc0` on the R5900 and TX79; `dext*`, `dsbh` and `dshd` on 32-bit
     release 2 CPUs; `c.cond` with a nonzero cc before MIPS IV.
  4. `pref` on the R5900 and TX79 stops the emulator. `dins*` isn't implemented.
  5. `mfc0`, `dmfc0` and `cfc0` don't check whether coprocessor 0 is usable, and skip the
     access if the destination is `$0`.
  6. `exc_model` is compared with `MMU10K`, which is an MMU model.
- **Not in this job:** the TX79's multimedia instructions, setup of the R6000 and
  Allegrex, and the Status bit that enables MIPS IV instructions in user mode.
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips`
  with `-C R3000` and `-C R4400`; `test/boot.sh --all` passes.

### X.35 — PowerPC: exceptions, MMU, and other CPU bugs (after X.30)
*Done (PR #72). What it found is in X.41.*
- **Scope:** found while doing X.26, in `src/cpus/cpu_ppc*.c` and
  `src/cpus/memory_ppc.c`; most of them only read in the code, so confirm each one in
  the manuals and with a test first. In this order:
  1. Things that stop the emulator: `cntlzw.`, `bca`, `bcla`, `bcctr` with bit 2 of BO
     clear, update forms with rA = 0, `mftb` with an unknown time base register, `dcbi`,
     `eciwx` and `ecowx`, and a misaligned access that crosses a page.
  2. Alignment exceptions are never raised; string instructions ignore alignment and
     little-endian mode.
  3. Unimplemented AltiVec instructions stop the emulator if `MSR[VEC]` is clear, instead
     of raising the AltiVec Unavailable exception.
  4. `tlbia`, `tlbsx.` and `mftb` are accepted on CPUs that lack them; `mtdcr` does
     nothing.
  5. `mtspr` to a BAT or SDR1 doesn't invalidate the cached translations. The R and C
     bits of the page table are never updated. Direct-store segments (T = 1) aren't
     handled.
  6. 405: `tlbwe` is illegal, a data storage exception doesn't set DEAR and ESR, and
     there are no debug events.
  7. The disassembler doesn't know the instructions added by X.26 and X.30. Opcode
     numbers local to `cpu_ppc_instr.c` can move to `src/include/opcodes_ppc.h`.
  8. 601: `sc` should put bits 16 to 31 of the instruction into SRR1[0-15]; `lscbx` never
     raises an alignment exception.
  9. `mfspr` and `mtspr` accept special registers which the CPU doesn't have (such as MQ
     on others than the 601). `tlbiel`, `slb*`, `mtsrd` and `mtsrdin` stop the emulator on
     64-bit CPUs.
- **Not in this job:** 64-bit address translation, the BATs of the 601, separate
  instruction and data translation caches, and the "reboot hack" for `MSR[IP]`.
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/cpus/memory_ppc.c`,
  `src/include/cpu_ppc.h`, `src/include/opcodes_ppc.h`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testppc` with
  `-C PPC601`, `-C PPC750` and `-C PPC970`, and on `macppc -e g4`.

### X.36 — MIPS: privilege checks, and more reserved instructions (after X.34)
*Done (PR #68). What it found is in X.40.*
- **Scope:** found while doing X.34, in `src/cpus/cpu_mips*.c`; most of them only read in
  the code, so confirm each one in the manuals and with a test first. In this order:
  1. `ctc0` and unknown coprocessor 0 opcodes stop the emulator, even in user mode;
     `cfc0` is accepted where it is reserved.
  2. `ei`, `di` and the BC0 branches don't check whether coprocessor 0 is usable.
  3. Opcode 0x33 stops the emulator on MIPS I to III CPUs without `pref`. `lwu` isn't
     treated as a 64-bit instruction.
  4. `ext` and `dext` have an undefined shift if lsb + size exceeds the register width.
  5. `ll` and `lld` put the virtual address into LLAddr, not the physical one. A failing
     `sc` or `scd` doesn't translate the address, so it misses TLB exceptions.
  6. SPECIAL2 is decoded wrongly for `madd` and `maddu` of the TX39, and `mad` and `mul`
     of the R4650 and RM7000.
  7. A comment in `test/unit/test_mips_mips2.c` (near line 1166) is in the wrong place.
- **Not in this job:** the TX79's multimedia instructions, setup of the R6000 and
  Allegrex, and the Status bit that enables MIPS IV instructions in user mode.
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips`
  with `-C R3000` and `-C R4400`; `test/boot.sh --all` passes.

### X.37 — Small fixes: unknown CPU name, ARM shifts, and `send`
*Done (PR #67). What it found is in X.39.*
- **Scope:**
  - An unknown CPU name (`-C 24Kc`) crashes: `cpu_new()` in `src/cpus/cpu.c` calls
    `free()` on memory that isn't from `malloc()`. It should print an error and exit.
  - Undefined shifts of `1 << 31` in `src/cpus/cpu_arm_instr.c` (near lines 2114 and
    2149) and `src/cpus/cpu_arm_instr_loadstore.c` (near line 265).
  - `console_write` in `src/debugger/control.c` returns success with a smaller `written`
    when the input queue is full. `send` in `test/boot.sh` ignores that, so characters
    get lost.
- **May touch:** `src/cpus/cpu.c`, `src/cpus/cpu_arm*.c`, `src/debugger/control.c`,
  `test/boot.sh`, `test/`.
- **Done when:** a test covers each fix, and fails before it (the shifts in the sanitizer
  build); `make check` passes with the normal and the sanitizer build;
  `test/boot.sh --all` passes.

### X.38 — 8259 and M88K: what X.32 and X.33 left
*Done (PR #73 for the 8259, PR #71 for M88K). 0x0c is the poll command after all. What
they found is in X.39, X.42 and X.43.*
- **Scope:** two independent parts, which can be two jobs. Most of it was only read in
  the code, so confirm each one in the manuals and with a test first.
  - **8259** (`src/devices/dev_8259.c`): commands 0x21 to 0x27 are handled as a specific
    EOI; a specific EOI clears `irr`; 0x0c is taken for the poll command; ICW1 doesn't
    clear the mask and the read register, and ignores its SNGL and IC4 bits; reading port
    1 advances the initialisation; `irr` is kept until the EOI. Special mask, special
    fully nested, automatic EOI and rotating modes are missing. The acknowledge code is
    copied in several files; move it to one helper. `src/devices/bus_isa.c` (near line
    68) uses `pic2` when it is NULL. `dev_footbridge.c`, `dev_gt.c` and `dev_prep.c`
    return the previous interrupt instead of the spurious one.
  - **M88K** (`src/cpus/cpu_m88k*.c`): `xmem.usr` tests the wrong bit (0x80 instead of
    0x100). MC88110: control registers it doesn't have (cr3, cr6, cr8 to cr13) should be
    unimplemented opcodes, but `opcode-gym` uses cr6 and cr10 and must be changed first;
    MMU status registers, and PSR bits 5 to 9. MC88100: SXIP is writable; `rte` with a
    valid SNIP and an invalid SFIP; the E bit in SFIP with a branch to the next
    instruction.
- **Not in this job:** the MC88110's extended registers and graphics unit, and the exact
  SXIP of an interrupt after a taken branch, which needs a change in
  `src/cpus/cpu_dyntrans.c`.
- **May touch:** 8259: `src/devices/dev_8259.c`, `src/devices/bus_isa.c`,
  `src/include/devices.h`, and the acknowledge code of the other devices. M88K:
  `src/cpus/cpu_m88k*.c`, `src/include/cpu_m88k.h`. Both: `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `test/boot.sh --all` passes, with
  `jensen-nt-3.1` three times (8259); `opcode-gym` still passes on `testm88k` with
  `-C 88100` and `-C 88110` (M88K).

### X.39 — ARM: big-endian accesses and `bfc`, and unknown machine names
*Done (PR #77). `str`, `ldm` and `stm` were wrong on big-endian CPUs, too. What it found
is in X.44 and X.41.*
- **Scope:** found while doing X.37; the ARM ones were only read in the code, so confirm
  each one in the manuals and with a test first:
  - `src/cpus/cpu_arm_instr_loadstore.c`: a big-endian `ldrd` (near line 161) has
    `data[1] << 6`, where `data[6] << 8` seems right; its second word looks little-endian.
    `strd` (near line 172) stores in host byte order.
  - `src/cpus/cpu_arm_instr.c`: `swp` (near line 1258) is always little-endian. The
    combined NetBSD copyin and copyout sequences (near lines 2737 and 2768) copy words in
    host byte order, so they are wrong for a big-endian CPU. `bfc` (`bfi` with Rm = 15,
    near line 1231) inserts bits of r15 instead of zeros.
  - `src/cpus/memory_arm.c` (near line 259): every memory fault is a `fatal_error_cpu()`,
    so OpenBSD and NetBSD on CATS stop at the first page fault.
  - `-E nosuch` prints "Sorry, multiple matches" for a machine type that doesn't exist.
  - `run_until` with `input` (`src/debugger/control.c`, near line 1750) takes only what
    fits into the queue, and reports that in `written`: document it.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`,
  `src/machines/machine.c`, `docs/`, `test/unit/`, `test/check.sh`.
- **Done when:** a test covers each fix, and fails before it; `make check` passes with the
  normal and the sanitizer build.

### X.40 — MIPS: reserved opcodes, and more privilege checks (after X.36)
*Done (PR #76). The VR5432's debug instructions were right: they are reserved outside Debug
mode, which isn't implemented. What it found is in X.45.*
- **Scope:** found while doing X.36, in `src/cpus/cpu_mips*.c`; only read in the code, so
  confirm each one in the manuals and with a test first. In this order:
  1. `cache` doesn't check whether coprocessor 0 is usable, so user mode can run it. It is
     also accepted on MIPS I, where it is reserved.
  2. Undefined SPECIAL2 functions on MIPS32/64, `lwc2`, `swc2`, `ldc2`, `sdc2`, `swc3` and
     other undefined main opcodes stop the emulator, even in user mode. So do unknown COP3
     opcodes on machines that set up a coprocessor 3.
  3. `rfe` is accepted on the R4000 and later, and `eret` and `deret` on every CPU.
  4. The coprocessor 0 function is decoded with 8 bits, but the field has 6, so `wait` with
     a nonzero code can be taken for a reserved instruction.
  5. `sc` and `scd` on machines with several CPUs compare virtual addresses to cancel the
     links of other CPUs.
  6. The VR5432's `dbreak`, `dret`, `mfdr` and `mtdr` are reserved, although it has them.
- **Not in this job:** the TX79's EIE bit and multimedia instructions, supervisor mode, the
  Status bit CH, and setup of the R6000 and Allegrex.
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips`
  with `-C R3000` and `-C R4400`; `test/boot.sh --all` passes.

### X.41 — PowerPC: BATs and RTC of the 601, timers of the 405
*Done (PR #78). `debug_spr_usage()` was right. What it found is in X.47 and X.49.*
- **Scope:** found while doing X.35; most of it only read in the code, so confirm each one
  in the manuals and with a test first. In this order:
  1. 601: its BATs are unified (SPRs 528 to 535) and have another format. They aren't
     implemented, and writes to SPRs 536 to 543, which it doesn't have, are ignored now,
     so a 601 guest can't set a data BAT at all.
  2. 601: the real-time clock (RTCU and RTCL) doesn't count.
  3. 405: the PIT, FIT and watchdog timers don't exist.
  4. `ESR_DIZ` in `src/include/thirdparty/ppc_spr.h` (near line 296) is 0x00800000, but
     should be 0x00400000; `cpu_ppc.h` has its own `PPC405_ESR_DIZ` for now.
  5. `debug_spr_usage()` in `src/cpus/cpu_ppc.c` seems to index its bitmap wrongly.
  6. `LS_GENERIC_N` in `src/cpus/cpu_ppc_instr_loadstore.c` ignores the byte order. This is
     harmless as long as little-endian mode can't be turned on.
  7. `src/cpus/cpu_ppc_instr.c` (near line 4248): a fault while translating an instruction
     is a `fatal_error()`, and the translation goes on with bytes that weren't read.
- **Not in this job:** 64-bit address translation; data address compare events and
  the external debug mode of the 405.
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/cpus/memory_ppc.c`,
  `src/include/cpu_ppc.h`, `src/include/thirdparty/ppc_spr.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testppc` with
  `-C PPC601`, `-C PPC750` and `-C PPC970`, and on `macppc -e g4`.

### X.42 — M88K: what X.38 left
*Done (PR #82; item 5 in PR #89). What it found is in X.51.*
- **Scope:** only read in the code, so confirm each one in the manuals and with a test
  first. In this order:
  1. `m88k_stcr()` in `src/cpus/cpu_m88k.c`: writing PID (cr0, read-only) stops the
     emulator. On the MC88100, so do writes to DMD0 to DMD2 and DMA0 to DMA2, and any
     access to cr21 to cr63.
  2. MC88100: PSR bits 9 to 4 should always read as one (TODO in `m88k_psr_value()`).
  3. MC88110: the PSR's value after a reset lacks SER, SRM, SFD2, SFD1, MXM and EFRZ. PSR
     bit 23 (TRACE) is writable, but reserved in the 1991 manual.
  4. MC88110: an access to memory that doesn't exist reads as zero instead of causing a
     bus error (`src/cpus/memory_rw.c`, near line 460: only with a CMMU).
  5. MC88110: remove the special case for cr6 and cr10 in `m88k_cr_exception()`.
     `opcode-gym` must be changed first (`rt/m88k/rt_gxemul.S`, lines 212 and 235).
- **Not in this job:** address translation and data breakpoints of the MC88110.
- **May touch:** `src/cpus/cpu_m88k*.c`, `src/cpus/memory_rw.c`,
  `src/include/cpu_m88k.h`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testm88k` with
  `-C 88100` and `-C 88110`; `test/boot.sh --all` passes.

### X.43 — ISA and PCI: what the 8259 job found
*Done (PR #81). The bridges ignore LTIM, so only the ELCR registers were missing. The MIPS
count register now also runs while the CPU is idle. What it found is in X.47 and X.48.*
- **Scope:** 1 and 6 were seen with guests, the others only read in the code, so confirm
  each one first. In this order:
  1. `src/devices/bus_pci.c` (near line 183): NetBSD/prep stops with "NetBSD PCI detection
     stuff not yet implemented" (for dec21143 and s3_virge).
  2. `bus_isa_init()` in `src/devices/bus_isa.c` copies the pointer to the pending timer
     interrupts before the 8253 exists, so it is always NULL, and IRQ 0 comes at every
     device tick instead of at the programmed rate.
  3. `v3_isa_interrupt_common()` in `src/devices/dev_v3.c`: for line 16, the old and the new
     state are always the same, so changes of a PIC's registers don't reach the CPU.
  4. 8259: level triggering through ICW1 (LTIM), and the ELCR registers on machines without
     `dev_isadma.c`.
  5. Unused now: `latch_in_service` (set in `dev_avanti.c`), `last_int` in `machine.h`, and
     `ptr_to_last_int` in `bus_isa.h`.
  6. Cobalt: NetBSD hangs after the IDE probe with one disk, and at "Terminal type?" with
     two.
- **May touch:** `src/devices/`, `src/include/` (not `cpu_*.h`), `src/machines/` (not
  `machine.c`), `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix where that is possible, and fails before it;
  `make check` passes with the normal and the sanitizer build; `test/boot.sh --all`
  passes, with `jensen-nt-3.1` three times.

### X.44 — ARM: Thumb faults, unaligned loads, and external aborts
*Done (PR #79), except for the external aborts (5): some devices reject accesses that real
hardware accepts. This and what it found is in X.46.*
- **Scope:** found while doing X.39; mostly only read in the code, so confirm each one in
  the manuals and with a test first. In this order:
  1. Thumb: memory faults stop the emulator (`src/cpus/cpu_arm.c`, near lines 1093, 1420,
     1461, 1489 and 1512). Fix the return address first: near line 643, 2 is added in Thumb
     state, but R14_abt must be the instruction's address + 4 for a prefetch abort, and
     + 8 for a data abort (ARM DDI 0100I, A2.6.5 and A2.6.6).
  2. Before ARMv6, an unaligned `ldr` or `swp` rotates the loaded word; here it doesn't.
     Base write-back uses the aligned address (`cpu_arm_instr_loadstore.c`, near lines 118,
     204, 207, 329 and 333), and the combined copyin and copyout differ from that.
  3. The combined NetBSD memcpy (`cpu_arm_instr.c`, near line 1916) doesn't load r3, r4, ip
     and lr, as the real loop does.
  4. A big-endian CPU doesn't have the B bit set in its control register, so a guest that
     writes back what it read gets "Trying to switch endianness"
     (`cpu_arm_coproc.c`, near line 160).
  5. Failed device accesses cause no external abort: the load or store is skipped silently
     (`src/cpus/memory_rw.c`, near line 370).
  6. `-E nosuch -e 5000/200` ignores the wrong `-E` and starts a DECstation
     (`machine_name_to_type()` in `src/machines/machine.c`).
  7. The MCP help for `run_until` (`src/debugger/mcp.c`, near line 150) doesn't mention
     `written`.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`, `src/cpus/memory_rw.c`,
  `src/include/cpu_arm.h`, `src/machines/machine.c`, `src/debugger/mcp.c`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a test covers each fix where that is possible, and fails before it; `make
  check` passes with the normal and the sanitizer build; `test/boot.sh --all` passes; the
  OpenBSD and NetBSD install kernels for CATS still reach their installers.

### X.45 — MIPS: what X.40 left
*Done (PR #80). What it found is in X.48 and X.49.*
- **Scope:** only read in the code, so confirm each one in the manuals and with a test
  first. All in `src/cpus/cpu_mips_instr.c`; in this order:
  1. Undefined BSHFL, DBSHFL and SPECIAL3 functions, and unknown `rdhwr` registers, stop the
     emulator on MIPS32/64 release 2, even in user mode (near lines 5418 to 5470).
  2. R5900 and TX79: undefined MMI functions stop the emulator, but are reserved (EE Core
     manual, p. 399; near lines 4966 to 4987). Those which are only unimplemented should
     still stop it.
  3. `wait` is reserved on the R5000 and R4650, although they have it (near line 4673;
     VR5000/VR10000 Instruction manual, p. 207; R4650 manual, p. A-151).
  4. COP3 on MIPS III causes Coprocessor Unusable, but is reserved (R4000 manual, p. A-181;
     near line 4895; `test_cop1x` expects the wrong one). COP2 is reserved on the TX79 (p.
     A-141), and with CU2 set on the R10000, too (near line 4882).
  5. `bc3f` to itself (0x4d00ffff) is a nop without checking CU3 (near line 4916). Other
     `bc3f` and `bc3t` aren't implemented.
  6. R6000: opcodes 0x37 and 0x3f are `ldc3` and `sdc3` on MIPS II (near line 5161). TX79:
     `sq` is reserved, although it has it (near line 5317).
  7. `cache` never causes address or TLB exceptions (near line 1232).
- **Not in this job:** the unimplemented MMI instructions; ordinary stores by other CPUs,
  which should break the links of `ll`; Debug mode.
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips`
  with `-C R3000` and `-C R4400`; `test/boot.sh --all` passes.

### X.46 — ARM: Thumb flags, and other things X.44 left
*Done (PR #83). All flags of the Thumb instructions that exist are tested now. What it
found is in X.50.*
- **Scope:** the first one and the VGA one were seen when run, the others only read in the
  code, so confirm each one in the manuals and with a test first. In this order:
  1. Thumb `cmp`, `adds` and `subs` (`src/cpus/cpu_arm.c`, near lines 1241, 1264, 1298 and
     1377) compare a 64-bit result with 0, so Z isn't set when the operands are equal.
  2. Thumb `asr` sets the flags from the wrong register (near line 1221), and `mov pc,rX`
     overwrites the new pc with the old address (near line 1433).
  3. The first half of a Thumb `bl` is kept in `tmp_branch`, not in LR (near lines 1679 to
     1717). If the second half faults, and other Thumb code runs in between, the branch
     goes wrong.
  4. `ldm`, `stm`, `push` and `pop` never cause alignment faults. The fast variants come from
     `src/cpus/generate_arm_multi.c`.
  5. The combined cache clean loops (`cpu_arm_instr.c`, near lines 2014 and 2035) don't leave
     the registers and flags as the real loops do.
  6. `src/devices/dev_vga.c` (near line 595) rejects accesses to the last word of its window:
     `>=` should probably be `>`.
- **Not in this job:** external aborts for failed device accesses.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`,
  `src/cpus/generate_arm_multi.c`, `src/include/cpu_arm.h`, `src/devices/dev_vga.c`,
  `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `test/boot.sh --all` passes; the OpenBSD and
  NetBSD install kernels for CATS still reach their installers.

### X.47 — Clocks: MIPS count and compare, PowerPC time base and decrementer
*Done (PR #85). With a known CPU speed, the MIPS count register always follows the host's
clock now (`mips_count_update()`). What it found is in X.52.*
- **Scope:** in this order:
  1. MIPS: with a known CPU speed (`emulated_hz`), count follows the host's clock while the
     CPU is idle, but counts instructions while it is busy (`src/cpus/cpu_dyntrans.c`). So
     Linux on Malta measures a wrong CPU frequency, and its clock is about 10 times too
     slow; CPU-bound programs in NetBSD measure wrong times.
  2. MIPS: the period of the compare timer is the new COMPARE minus the old one, not minus
     COUNT, which is wrong for one-shot use; setting COMPARE back doesn't update the timer
     at all (`src/cpus/cpu_mips_coproc.c`, `case COP0_COMPARE`).
  3. MIPS: `mips_timer_tick()` changes COUNT in a signal handler, without protection against
     the main loop.
  4. NetBSD on Malta: its clock is 2 times too fast when idle. The cause isn't known.
  5. PowerPC: TBL isn't truncated to 32 bits (near line 520 in `cpu_dyntrans.c`), so TBU
     misses the carry, also in `mftb` (`cpu_ppc_instr.c`, near line 2215).
  6. PowerPC: writing DEC so that its top bit changes from 0 to 1 should request a
     decrementer interrupt. The 601's DEC doesn't have the low 7 bits.
- **Not in this job:** machines with `realtime_hz`, and Phase 1 (virtual time). Keep to
  what these need.
- **May touch:** `src/cpus/cpu_dyntrans.c`, `src/cpus/cpu_mips*.c`,
  `src/include/cpu_mips.h`, `src/cpus/cpu_ppc*.c`, `src/include/cpu_ppc.h`,
  `src/machines/machine_evbmips.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it, whatever the host's
  load; in Linux and NetBSD on Malta and NetBSD on Cobalt, 20 seconds in the guest are 20
  seconds on the host, idle and busy; `make check` passes with the normal and the sanitizer
  build; `opcode-gym` still passes on `testmips` and `testppc`; `test/boot.sh --all` passes.

### X.48 — PCI and machines: what X.43 and X.45 left
*Done (PR #84), except for the clock chip (5 and 7), and NetBSD 9.3 on NetWinder, whose
kernel file seems to be broken: `.text` is loaded over the start code. The rest is in X.52.*
- **Scope:** 5 to 7 were seen with guests, the others only read in the code, so confirm each
  one first. In this order:
  1. `src/devices/bus_pci.c`: wrong size masks for base addresses (near lines 396 and 407),
     and those which don't exist look like small I/O ones.
  2. `bus_pci.c`: writing ones to read-only status bits clears them in the handlers of single
     devices; `vt82c586_ide_cfg_reg_write()` doesn't store the command register; leftover
     `printf`s in `symphony_82c105_cfg_reg_write()`.
  3. `bus_pci.c`: devices at fixed addresses still respond when they are switched off or
     moved.
  4. `src/devices/dev_algor.c` (near lines 98 to 143) changes the 8259s' registers without
     updating the interrupt line, so a masked request is lost.
  5. PReP: the residual data has no PCI interrupt routing, so the Ethernet card can't be used
     in NetBSD 5.1 and 9.3. NetBSD 2.1 prints "mc146818_gettime: timeout".
  6. NetBSD/arc 5.0 on `pica` stops at the floppy probe. When a guest jumps through a null
     pointer, the "no exception handler installed" stop of `src/promemul/arcbios.c` (near
     line 1946) doesn't trigger.
  7. NetBSD 9.3 GENERIC: on PReP, it panics in `uvm_page_physload`; on NetWinder, it stops at
     the start; on Malta, `date` shows the year 2126.
- **May touch:** `src/devices/` (not `dev_vga.c`), `src/machines/`, `src/promemul/`,
  `src/include/` (not `cpu_*.h`), `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix where that is possible, and fails before it;
  `make check` passes with the normal and the sanitizer build; `test/boot.sh --all` passes.

### X.49 — MIPS and PowerPC: small things X.41 and X.45 left
*Done (PR #87). Little-endian instruction fetch was already done by the RS/6000 work. What it
found is in X.53 and X.54.*
- **Scope:** only read in the code or the manuals, so confirm each one first:
  - MIPS (`src/cpus/cpu_mips_instr.c`): HWREna isn't implemented, and `rdhwr` lacks SYNCI_Step
    and CCRes; on the R4400 with CU2 set, COP2 instructions should do nothing (VR10000
    manual, p. 327); `wait` does nothing on the SB-1, according to its errata; other `cache`
    operations of the SB-1 can cause Address Errors; undefined formats of `pmfhl` and `pmthl`
    stop the emulator.
  - PowerPC: PTE_G counts as "guarded" on the 601, which doesn't have it
    (`src/cpus/memory_ppc.c`, near line 330); instructions are always fetched as big-endian
    (`cpu_ppc_instr.c`, near line 4313); code can run from a mapped 1 KB page of the 405 into
    one that isn't mapped (`memory_ppc.c`, near line 422); MSR[WE] and the reset bits in
    DBCR0 do nothing on the 405.
- **Not in this job:** the R5900's VU0 (its coprocessor 2).
- **May touch:** `src/cpus/cpu_mips*.c`, `src/include/cpu_mips.h`, `src/cpus/cpu_ppc*.c`,
  `src/cpus/memory_ppc.c`, `src/include/cpu_ppc.h`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testmips` and
  `testppc`; `test/boot.sh --all` passes.

### X.50 — ARM: missing Thumb instructions, and what X.46 left
*Done (PR #88). What it found is in X.54 and X.56.*
- **Scope:** only `bx pc` was seen when run, the others only read in the code, so confirm
  each one in the manual and with a test first. In this order:
  1. Thumb `bx pc` (`src/cpus/cpu_arm.c`, `arm_cpu_interpret_thumb_SLOW()`) uses an old r15
     instead of the instruction's address + 4. Compilers use it to switch to ARM code.
  2. These Thumb instructions stop the emulator: `lsls`, `lsrs` and `asrs` by a register;
     `adcs`, `sbcs`, `negs`, `cmn`, `bics`, `mvns`; `add` and `cmp` with high registers;
     `blx rX`; loads and stores with a register offset; `add rX,pc` and `add rX,sp`;
     `ldmia` and `stmia`.
  3. Undefined Thumb instructions, such as `blx` with its lowest bit set, should cause an
     undefined instruction exception. `blx` and `pop {pc}` to ARM code are only in ARMv5.
  4. ARM `ldm` with pc doesn't switch to Thumb on ARMv5 (`cpu_arm_instr.c`), and the fast
     variants (`generate_arm_multi.c`) don't clear the lowest bits of pc.
  5. The disassembler shows Thumb `lsr` and `asr` by 32 as `#0`.
  6. `src/devices/dev_vga.c`: with a high display start address, drawing text reads past the
     end of `charcells`; reading the graphics window in text mode, or in the 4-bit modes,
     returns undefined values.
- **Not in this job:** Thumb-2, and Thumb in the dyntrans core.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`,
  `src/cpus/generate_arm_multi.c`, `src/include/cpu_arm.h`, `src/devices/dev_vga.c`,
  `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each instruction and each fix, and fails before it;
  `make check` passes with the normal and the sanitizer build; `test/boot.sh --all` passes;
  the OpenBSD and NetBSD install kernels for CATS still reach their installers.

### X.51 — M88K: what X.42 left
*Done (PR #89), with X.42's item 5. What it found is in X.55.*
- **Scope:** only read in the code, so confirm each one first:
  1. MC88100: the PSR after a reset should have SFD1, MXM and SFRZ set (User's Manual, table
     6-8; TODO in `m88k_cpu_reset()`, `src/cpus/cpu_m88k.c`).
  2. The low 12 bits of VBR should always read as zero (MC88100 manual, p. 6-5).
  3. A guest that changes the byte order (BO in the PSR) stops the emulator
     (`m88k_stcr()`).
  4. With instruction tracing, a pc without memory probably ends in the fatal error "could
     not read the instruction" (`src/cpus/cpu_dyntrans.c`, near line 319), and tracing reads
     the delay slot without `NO_EXCEPTIONS` (near line 339), so it can cause an exception in
     the guest. This is for all CPUs.
  5. X.42's item 5, once `opcode-gym` has been changed (also lines 236 and 256 of
     `rt/m88k/rt_mvme_bug.S`).
- **May touch:** `src/cpus/cpu_m88k*.c`, `src/include/cpu_m88k.h`,
  `src/cpus/cpu_dyntrans.c`, `src/cpus/memory_rw.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testm88k` with
  `-C 88100` and `-C 88110`; `test/boot.sh --all` passes.

### X.52 — Devices and machines: what X.47 and X.48 left
*Done (PR #90). What it found is in X.53, X.56 and X.57.*
- **Scope:** 1 and 2 were seen with guests, the others only read in the code, so confirm
  each one first. In this order:
  1. `src/devices/dev_mc146818.c`: NetBSD/prep 2.1 prints "mc146818_gettime: timeout",
     because UIP is set only every 9th second (`uip_threshold`). It must not be set at the
     very first read, or NetBSD rejects the chip. MIPS CPUs whose count register counts
     instructions need the 9 seconds for Linux.
  2. `dev_mc146818.c` (near line 567): NetBSD on Malta shows the year 2126. NetBSD counts from
     1920 there; the comment says that Linux wants another value.
  3. `fatal_error()` is used for debug messages, which stops the guest:
     `src/devices/dev_pckbc.c` (near line 1278), `src/devices/dev_lca.c` (near line 302),
     `src/promemul/arcbios.c` (near line 260), `src/devices/dev_dreamcast_gdrom.c` (near line
     479) and `src/devices/dev_ram.c` (near line 73). Look for others, too.
  4. `src/machines/machine_mvmeppc.c` (near line 65) doesn't store the PCI bus, so the
     mvme1600 always stops with "pci_data == NULL".
  5. PReP: the residual data has no ISA devices, so NetBSD 5.1 and 9.3 find no clock and no
     disk (TODO in `store_residual()`, `src/machines/machine_prep.c`).
  6. Algor: an RTC interrupt would go to CPU interrupt 2, but LOCINT belongs to 4
     (`secondary_mask1` in `src/devices/dev_v3.c`).
  7. `memory_device_remove()` in `src/core/memory.c` doesn't free the device's name.
  8. `-e ip22` with a raw file aborts in `machine_setup_sgi()`.
- **Not in this job:** a real `dev_ahc.c` (the O2 has no disks).
- **May touch:** `src/devices/` (not `dev_vga.c`), `src/machines/`, `src/promemul/`,
  `src/core/memory.c`, `src/include/` (not `cpu_*.h`), `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix where that is possible, and fails before it;
  `make check` passes with the normal and the sanitizer build; `test/boot.sh --all` passes.

### X.53 — MIPS and PowerPC: what X.49 and X.52 left
*Done (PR #95). Unaligned `lwarx` was already right on the PPC601. The load delay (3) and
the devices' part of the PPC405 reset (6) aren't done. What it found is in X.60 and X.64.*
- **Scope:** 1 to 3 were seen in `opcode-gym`, the others only read in the code, so confirm
  each one in the manuals and with a test first. In this order:
  1. PPC601: an unaligned `lwarx` or `stwcx.` should perhaps cause an alignment exception.
  2. PPC970: two AltiVec checks (`vec.altivec`) get a Program exception.
  3. R2000 and R3000: the instruction after a load sees the new value instead of the old one
     (`behav.r3000_load_delay`). Describe the cost in speed before changing it.
  4. `mftb` (`src/cpus/cpu_ppc_instr.c`, near line 2276): the time base doesn't follow the
     host's time, so delays end too early. This is probably why NetBSD/mvmeppc finds no clock.
  5. MIPS: invalid 64-bit addresses in kernel mode aren't detected
     (`src/cpus/memory_mips_v2p.c`), and supervisor mode stops the emulator there.
  6. PPC405: a chip or system reset doesn't reset the devices (TODO in `ppc405_reset()`).
- **May touch:** `src/cpus/cpu_mips*.c`, `src/cpus/memory_mips*.c`, `src/include/cpu_mips.h`,
  `src/cpus/cpu_ppc*.c`, `src/cpus/memory_ppc.c`, `src/include/cpu_ppc.h`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` has no new failures on `testmips` and
  `testppc`; `test/boot.sh --all` passes.

### X.54 — ARM: what X.50 left
*Done (PR #91). It found that user mode can use kernel pages: X.58. The rest is in X.61.*
- **Scope:** only 1 was seen when run, so confirm the others in the manual and with a test
  first. In this order:
  1. ARM `ldr pc` doesn't switch to Thumb on ARMv5, and doesn't clear the lowest bits on ARMv4
     (`src/cpus/cpu_arm_instr_loadstore.c`, near line 383). `arm_load_pc()` may help.
  2. ARM `bx` and `blx` to an address whose two lowest bits are 2 stop the emulator ("ARM pc
     misaligned?", `src/cpus/cpu_arm_instr.c`).
  3. `ldm {..pc}^` in user or system mode stops the emulator (`cpu_arm_instr.c`).
  4. ARM-state `blx` and `bkpt` also work on CPUs before ARMv5.
  5. Instruction fetches ignore `MEMORY_NOT_FULL_PAGE`
     (`DYNTRANS_PC_TO_POINTERS_GENERIC` in `src/cpus/cpu_dyntrans.c`), so code in ARM
     subpages may run without permission. X.49 solved this for the PPC405.
  6. The disassembler prints TODO for Thumb `ldmia`, `stmia`, `blx rX`, `bkpt` and undefined
     instructions (`src/cpus/cpu_arm.c`).
- **Not in this job:** Thumb-2, and the Thumb instructions of ARMv6.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`,
  `src/cpus/generate_arm_*.c`, `src/include/cpu_arm.h`, `src/cpus/cpu_dyntrans.c`,
  `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `test/boot.sh --all` passes; the OpenBSD and
  NetBSD install kernels for CATS still reach their installers.

### X.55 — M88K: what X.51 left
*Done (PR #93). The CPU that TP-IX doesn't halt is a race in the guest; item 6 was already
right. Not tested with the four ROMs that are missing. What it found is in X.62.*
- **Scope:** 1 was seen with a guest, the others only read in the code, so confirm each one
  first. In this order:
  1. The guest `tp881v-tpix-1.07b2-4cpu` sometimes doesn't print "Processor 0 halted" after
     `/etc/halt -q` (13 of 120 runs on a busy computer, as often before X.51). Find out
     whether the emulator or the guest is the cause.
  2. ROMs start with the state from `m88k_cpu_new()`, not `m88k_cpu_reset()`, so SFD1, MXM
     and SFRZ are clear in the PSR at the first start. With the right value, all ROM guests
     with assets still passed. It needs `src/core/emul.c` or the machine files.
  3. `m88k_cpu_reset()` doesn't clear FPECR, FPCR, FPSR and bit 0 of DMT (MC88100 User's
     Manual, table 6-8).
  4. `m88100_data_fault_stalls_nip()` (`src/cpus/cpu_m88k.c`) and `m88k_rte_one()`
     (`src/cpus/cpu_m88k_instr.c`) may use data that was never read: with `NO_EXCEPTIONS`,
     `src/cpus/memory_rw.c` returns OK without reading most devices.
  5. The MC88110 always fetches instructions as big-endian (User's Manual, p. 2-16), but a
     little-endian program is fetched as little-endian.
  6. `src/devices/dev_tc2000.c` writes the PSR directly, which doesn't invalidate the
     translation caches.
- **Not in this job:** the MC88110's graphics instructions and extended registers.
- **May touch:** `src/cpus/cpu_m88k*.c`, `src/include/cpu_m88k.h`, `src/cpus/memory_rw.c`,
  `src/core/emul.c`, `src/devices/dev_tc2000.c`, `test/guests/tp881v*`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testm88k` with
  `-C 88100` and `-C 88110`, and on the `mvme187`; `test/boot.sh --all` passes, also on a
  computer that has the ROMs of the AViiON 4600, LUNA-88K, LUNA-88K2 and MVME181.

### X.56 — Devices: what X.50 and X.52 left
*Done (PR #92). What it found is in X.63.*
- **Scope:** 5 and 6 were seen with guests, the others only read in the code, so confirm
  each one first. In this order:
  1. `src/devices/dev_mc146818.c`: PF and IRQF in register C are set every second or every 9
     seconds, which isn't in the datasheet; the divider reset doesn't stop the updates; a
     time set by the guest is ignored except on DEC machines; NetBSD/arc on Jazz would show
     the year 2107.
  2. `src/devices/dev_v3.c`: the interrupts of the keyboard, floppy and parallel port should
     go to CPU interrupt 4, too.
  3. `src/devices/dev_lca.c`: its interrupt paths are still "TODO" strings.
  4. `src/devices/dev_vga.c`, `vga_update_textmode()`: rows below the visible screen are sent
     to the terminal. The latches and write modes of a VGA aren't emulated.
  5. Algor: NetBSD 6.1.5 and 9.3 attach a second CPU at 0x1ef00000, and find no PCI bus.
     NetBSD 4.0.1 prints nothing on the P5064.
  6. `dec3000-vms-1.0` sometimes misses the first character typed at `SYSBOOT>`.
- **Not in this job:** a real `dev_ahc.c` (the O2 has no disks), and the SGI IP20, IP22, IP24
  and Personal DECstation 5000, whose interrupt controllers must be rewritten first.
- **May touch:** `src/devices/` (not `dev_tc2000.c` and `dev_le.c`), `src/machines/`,
  `src/include/` (not `cpu_*.h`), `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix where that is possible, and fails before it;
  `make check` passes with the normal and the sanitizer build; `test/boot.sh --all` passes.

### X.57 — `fatal_error()` for harmless messages, outside the devices
*Done (PR #94). What it found is in X.59 and X.63.*
- **Scope:** `fatal_error()` stops the guest, but is also used for warnings, or for parts of a
  message. X.52 corrected the devices; these are left:
  - `src/net/net_ip.c` and `src/net/net_misc.c`, `src/disk/bootblock.c` and
    `src/disk/bootblock_iso9660.c`, `src/file/file.c`, `file_elf.c`, `file_macho.c` and
    `file_raw.c`, `src/console/console.c` (near line 1971), `src/cpus/cpu_sh_instr.c` (near
    line 3011), `src/devices/dev_le.c` (near lines 1088 and 1139).
  - `src/disk/diskimage.c`: a failed read or write of the disk image stops the guest instead
    of returning an error to it.
  - Some emulators started with `-X` or `--control` didn't exit on SIGTERM. Reproduce it first.
- **May touch:** the files above, `src/core/` (only for SIGTERM, not `emul.c`), `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers what a guest or a file can cause, and fails before the
  fix; `make check` passes with the normal and the sanitizer build; `test/boot.sh --all`
  passes.

### X.58 — ARM: user mode can use kernel pages
*Done (PR #100). Two sets of translation arrays, one for user mode. A loop of only loads and
stores was up to 19% slower; guests weren't. What it found is in X.60 and X.61.*
- **Scope:** seen with a test in X.54: user mode can read, and run code in, pages that only the
  kernel may use, once the kernel has used them. A mode change neither drops nor checks the
  translation arrays (`host_load`, `host_store`, `phys_page`), which only know the virtual
  address. Find a design that doesn't make mode changes (system calls, interrupts) slow,
  such as separate arrays for user mode, or a list of the entries that user mode may not
  use; describe it, and measure it, before choosing. `ldrt` and `strt` must check as user
  mode, too, and the 1 KB subpages and domains must still work.
- **Not in this job:** the same problem on MIPS (X.60), unless the design solves it for free.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`,
  `src/cpus/generate_arm_*.c`, `src/include/cpu_arm.h`, `src/cpus/cpu_dyntrans.c`,
  `src/include/cpu.h`, `test/unit/`, `test/check.sh`.
- **Done when:** unit tests cover loads, stores and instruction fetches by user mode after
  the kernel used the page, and the kernel's access after a user mode fault, and fail before
  the fix; the time of the CATS and IQ80321 kernels to their installers, and of a loop of
  system calls, is measured before and after; `make check` passes with the normal and the
  sanitizer build; `test/boot.sh --all` passes; the OpenBSD and NetBSD install kernels for
  CATS still reach their installers.

### X.59 — Disks: errors that the guest never sees
*Done (PR #98). SCSI writes past the end of an image are errors now, and don't make it larger.
IDE still does: see "Open questions". What it found is in X.65.*
- **Scope:** only read in the code, so confirm each one first. In this order:
  1. `src/devices/dev_wdc.c` (near lines 274, 281 and 738) ignores a failed
     `diskimage_access()`. It should set ERR, and UNC or ABRT, with an interrupt.
  2. `src/devices/dev_fdc.c` (near lines 511 to 694) ignores it, too (ST0: abnormal
     termination); also `dev_dreamcast_gdrom.c` (near line 212).
  3. SCSI WRITE and IDE writes past the end of the medium make the image larger.
  4. Writes of a part of a block to an overlay aren't implemented (`fwrite_helper()`).
  5. `src/disk/bootblock_apple.c` reads past its buffer of 0x8000 bytes with more than 62
     partitions. `bootblock_iso9660.c` ignores the later sectors of long directories.
  6. `fatal_error()` for bad files in `file_aout.c`, `file_ecoff*.c`, `file_srec.c`,
     `file_android.c`, `gunzip.c`, `unzip.c` and `ps2_bios.c`.
- **May touch:** the files above, `src/disk/`, `src/file/`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `test/boot.sh --all` passes.

### X.60 — MIPS and PowerPC: what X.53 left
- **Scope:** only read in the code, so confirm each one in the manuals and with a test
  first. In this order:
  1. MIPS: cached translations aren't dropped when KSU changes (`cpu_mips_coproc.c`, near
     line 996), so user mode may be able to use kernel pages, like the ARM in X.58. Its
     design (a second set of arrays) also works for 32-bit arrays, but needs a hook at
     each change of KSU, EXL and ERL; a check of the address may be simpler.
  2. `src/devices/dev_pmppc.c` (near line 146): the bits of the memory size are misplaced.
  3. R4300 and VR5432: "No initialization code for config0" (`cpu_mips_coproc.c`, near line
     302).
  4. R10000: 32-bit user addresses aren't sign-extended. The SB-1 has 44 bits of virtual
     address.
  5. PPC601: unaligned accesses in memory-forced segments (`memory_ppc.c`, near line 823).
  6. PPC405: the timers count instructions; tracing with pages of 1 KB
     (`ppc405_translate()` returns the dummy address with `FLAG_NOEXCEPTIONS`).
  7. `ppc_timer_hz()` knows the speeds of machines, which should be in `struct machine`.
- **Not in this job:** AltiVec (X.64); the clock of the RS/6000 850, which is wrong on
  purpose (OS/2); the devices' part of a PPC405 chip or system reset, which needs a reset
  function for each device; the load delay of the R2000 and R3000 (see "Open questions").
- **May touch:** `src/cpus/cpu_mips*.c`, `src/cpus/memory_mips*.c`, `src/include/cpu_mips.h`,
  `src/cpus/cpu_ppc*.c`, `src/cpus/memory_ppc.c`, `src/include/cpu_ppc.h`,
  `src/include/machine.h`, `src/machines/`, `src/devices/dev_pmppc.c`, `test/unit/`,
  `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` has no new failures on `testmips` and
  `testppc` (its checks of the 601's unaligned `lwarx`, and of the 970, which starts without
  MSR[VEC], are wrong); `test/boot.sh --all` passes.

### X.61 — ARM: what X.54 left
- **Scope:** only read in the code, so confirm each one in the manual and with a test
  first. In this order:
  1. Data processing instructions that write pc switch to Thumb on all versions, and keep
     bit 1 (`cpu_arm_instr_dpi.c`, near lines 201 to 241). The fast `mov pc,lr` in
     `cpu_arm_instr.c` (near line 754) has the same problem.
  2. `movs pc` in user or system mode uses an old CPSR (`cpu_arm_instr_dpi.c`, near line
     217).
  3. `bx` on an ARMv4 without Thumb, and `clz` before ARMv5, should be undefined
     (`cpu_arm_instr.c`, near lines 3355 and 3372).
  4. `ldr pc` from a device whose access fails (`cpu_arm_instr_loadstore.c`, near line 386).
  5. Fine page tables are missing, and type 3 is accepted in coarse tables
     (`memory_arm.c`, near line 267).
  6. The TODOs of the disassembler (`cpu_arm.c`, near line 884).
  7. Writes to the domain register, the TTBR, and the S, R and MMU bits of the control
     register don't drop cached translations (`cpu_arm_coproc.c`, near lines 178 to 194).
  8. The `netbsd_memset` combination is never used, because `beq_etc` overwrites it
     (`cpu_arm_instr.c`, near lines 3848 and 3912).
- **Not in this job:** Thumb-2, and the Thumb instructions of ARMv6.
- **May touch:** `src/cpus/cpu_arm*.c`, `src/cpus/memory_arm.c`,
  `src/cpus/generate_arm_*.c`, `src/include/cpu_arm.h`, `test/unit/`, `test/check.sh`.
- **Done when:** as X.54.

### X.62 — M88K and breakpoints: what X.55 left
- **Scope:** in this order:
  1. `m88k_cpu_reset()` sets SAPR and UAPR to 0, but `dev_xd88.c` (near line 3449) says that
     CI is 1 after a reset. This needs the MC88200 User's Manual.
  2. Breakpoints with several CPUs: `continue` stops again at once, with the reason "other";
     maybe because `single_step_breakpoint` is global.
  3. `m88k_spin_loop()` and the message of `X(illegal)` (`cpu_m88k_instr.c`) read
     instructions as big-endian, also if the CPU is little-endian.
- **May touch:** `src/cpus/cpu_m88k*.c`, `src/include/cpu_m88k.h`, `src/cpus/cpu_dyntrans.c`,
  `src/devices/dev_xd88.c`, `src/debugger/`, `src/core/`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes
  with the normal and the sanitizer build; `opcode-gym` still passes on `testm88k`;
  `test/boot.sh --all` passes.

### X.63 — Devices: what X.56 and X.57 left
*Done (PR #99). The Alpha interrupts (5) aren't done. The VGA graphics modes were only tested
with unit tests. What it found is in X.66.*
- **Scope:** 1 was seen with guests, the others only read in the code, so confirm each one
  first. In this order:
  1. NetBSD 8.1 on CATS and the IQ80321 sometimes prints "negative runtime; monotonic clock
     has gone backwards". Find out whether the emulator or the guest is the cause.
  2. `dev_mc146818.c`: the alarm (AF) isn't emulated; setting SET doesn't clear UIE; the
     century byte of the DS1687; the day of the week can be 0.
  3. `dev_vga.c`: a guest can't enter the graphics modes through the real registers.
  4. `dev_le.c`, `le_tx()`: a packet that never ends grows without limit.
  5. `cpu_alpha.c`: `irq_asserted` isn't used with PROM emulation.
  6. `cpu_sh_instr.c` (near line 2994): the check of SQMD looks inverted.
- **May touch:** the files above, the timers of both ARM machines in `src/devices/`,
  `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix where that is possible, and fails before it;
  `make check` passes with the normal and the sanitizer build; `test/boot.sh --all` passes.

### X.64 — PowerPC: AltiVec
- **Scope:** most of AltiVec is missing (about 160 instructions). Implement them from the
  AltiVec Technology Programming Environments Manual, with VSCR, VRSAVE, and the
  unavailable exception; denormals and NaNs as the manual says.
- **May touch:** `src/cpus/cpu_ppc*.c`, `src/include/cpu_ppc.h`,
  `src/include/thirdparty/ppc*.h`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each group of instructions; `make check` passes with
  the normal and the sanitizer build; `opcode-gym` has no new failures on `testppc`;
  `test/boot.sh --all` passes.

### X.65 — Disks: what X.59 left
- **Scope:** 1 is confirmed, the others were only read in the code, so confirm each one
  first. In this order:
  1. ATAPI: an error of `diskimage_scsicommand()` doesn't reach the guest (`dev_wdc.c`, near
     line 742).
  2. `load_32bit_word()` shifts a byte into the sign bit, which is undefined (`memory.c`,
     near line 971).
  3. `dev_wdc.c`, near line 549: DIAGNOSE sets the error register to 1 (no error), which
     shows as ERR in the status.
  4. Writes to raw tapes (not `.tap`) use the offset for disks (`diskimage_scsicmd.c`, near
     line 1826).
  5. `dev_fdc.c`, `fdc_rw()`: READ TRACK should go on after an error (data sheet, 5.1.3).
  6. READ CAPACITY of an empty SCSI image says 0xffffffff.
  7. The ELF, Mach-O and raw loaders go on after `fatal_error()` in places.
- **Not in this job:** IDE writes past the end of an image (see "Open questions").
- **May touch:** `src/disk/`, `src/devices/dev_wdc.c`, `src/devices/dev_fdc.c`, `src/file/`,
  `src/core/memory.c`, `test/unit/`, `test/check.sh`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes with
  the normal and the sanitizer build; `test/boot.sh --all` passes.

### X.66 — Devices: what X.63 left
- **Scope:** only read in the code, so confirm each one in the manual and with a test
  first. In this order:
  1. `dev_le.c`, `le_tx()`: transmit buffers over 1900 bytes (4096 on the ILACC) are never
     handed back.
  2. `dev_mc146818.c`: 12-hour mode before the guest sets the time; DSE; the century isn't
     saved in the NVRAM.
  3. `dev_i80321.c`: the memory-mapped registers of the timers (0x7e0 and up). The old timer
     code in `cpu_arm_coproc.c` (near lines 333 to 390) is unused now.
  4. `dev_footbridge.c`: timers clocked by external events, and FIQs.
  5. `dev_vga.c`: CGA modes, mode X, widths of 360 and 800, the video enable bit, the
     attribute palette in text mode, the address range of the framebuffer in modes with 480
     lines.
  6. SH: address errors aren't exceptions, so user code that breaks SQMD stops the CPU
     (`cpu_sh.c`, near line 741); writes to the store queues don't check SQMD
     (`memory_sh.c`, near line 270); `pref` with the MMU on (`cpu_sh_instr.c`).
- **Not in this job:** interrupts with the Alpha's PROM emulation. They need the interrupt
  entry of OSF/1, `rti` and `retsys` (`cpu_alpha.c`, near line 238), a job of its own.
- **May touch:** the files above, `test/unit/`, `test/check.sh`. Not at the same time as
  another ARM job, because of `cpu_arm_coproc.c`.
- **Done when:** a unit test covers each fix, and fails before it; `make check` passes with
  the normal and the sanitizer build; `test/boot.sh --all` passes; both CATS install kernels
  still reach their installers.

## Phase 1 — Virtual time *(highest leverage)*

**Goal:** guest time is driven by a deterministic virtual clock, not the host clock.

- [ ] **P1.1** Design note `docs/arch/time.md`: virtual time unit, event queue API,
      how CPU execution advances time (instruction count × nominal clock), how
      multiple CPUs interleave (fixed quantum), how host I/O (keyboard, network,
      wall-clock RTC) is injected at defined points. *Maintainer reviews before P1.2.*
- [ ] **P1.2** Implement the scheduler: `sched_add(dev, at, cb)`, `sched_cancel`,
      `vtime_now()`; run loop executes CPU slices up to the next event.
- [ ] **P1.3** Convert timers/RTCs/periodic interrupts of one machine (pattern).
- [ ] **P1.4…n** Convert remaining devices, one task per device family.
- [ ] **P1.x** Remove host-time timer paths; RTC reads host time only at power-on
      (or a fixed value under `--deterministic`).
- [ ] **P1.y** Determinism test: boot the same guest twice with `--deterministic`;
      traces must be byte-identical.

**Borrow:** MAME's scheduler concepts (device timers, quantum, perfect interleave
for specific CPU pairs).
**Done when:** all boot tests pass and the determinism test passes on every guest.

## Phase 2 — Bus layer

**Goal:** devices attach to bus objects instead of one global memory space.

- [ ] **P2.1** Design note `docs/arch/bus.md`: bus object (name, data width,
      endianness, address width), address map entries (range, handler, mirror,
      byte-lane rules), unmapped-access policy (bus error, timeout, open bus value),
      bus-to-bus bridges (e.g. VME behind a board MMU), fast path for RAM/ROM.
      *Maintainer reviews before P2.2.*
- [ ] **P2.2** Implement core bus + address-map code with unit tests (sizes,
      alignment, endianness, bridges, bus errors).
- [ ] **P2.3** Convert one machine fully (suggested: a DECstation) — the pattern.
- [ ] **P2.4…n** Convert remaining machines, one per task.
- [ ] **P2.x** Unmapped accesses raise the guest-visible bus error/timeout the real
      hardware produces (kernels probe hardware this way).

**Borrow:** TME's bus-connection model and explicit bus-fault signalling;
MAME's address-map style (ranges, mirrors, unmap handlers).
**Done when:** no device registers in the global space directly; all boots pass.

## Phase 3 — Device model and machine descriptions

**Goal:** a common device structure; machines described as data.

- [ ] **P3.1** Design note `docs/arch/device.md`: `struct device` (type, name,
      properties, reset, save/restore, ops table), IRQ lines as objects
      (`irq_set(line, level)`), bus attachment, lifecycle.
- [ ] **P3.2** Machine description format: C tables first (see sketch below); a text
      config format optional later.
- [ ] **P3.3** Convert one machine (pattern), then the rest one per task.
- [ ] **P3.4** Save/restore state per device; test: save mid-boot, restore,
      finish boot, identical trace to an uninterrupted run.
- [ ] **P3.5** Retire `machine_*.c` imperative setup.

```c
static const struct board sun3_60 = {
    .cpu   = { "m68020", 20000000 },
    .buses = { { "obio", 32, BE }, { "vme", 32, BE } },
    .devs  = {
        { "obmem", "ram",      .base = 0x0000000, .size = MB(24) },
        { "obio",  "z8530",    .base = 0x0000000, .irq = 6 },
        { "obio",  "am7990",   .base = 0x0120000, .irq = 3 },
        { "obio",  "sun3-mmu", .base = 0, .role = ROLE_MMU },
    },
};
```

**Borrow:** MAME's declarative `machine_config`, slot/bus devices, per-device save state.
**Done when:** every machine is a description; all boots pass; save/restore test passes.

## Phase 4 — MMU / TLB interface for dyntrans

**Goal:** board-level MMUs (Sun, HP, Apollo, …) plug in without CPU-specific hacks.

- [ ] **P4.1** Design note `docs/arch/mmu.md`: translation request/fill protocol
      between CPU core and an MMU device, TLB ownership, fault reporting, and when
      cached translations are thrown away (code-page writes, MMU context/map changes).
- [ ] **P4.2** Implement for one existing CPU; move its current MMU code behind
      the interface.
- [ ] **P4.3** Implement a board MMU device (suggested: Sun-3 style) as the pattern.
- [ ] **P4.4** Tests for self-modifying code and MMU remaps (translation cache
      must be invalidated correctly).

**Borrow:** TME's TLB-fill protocol.
**Done when:** CPU cores contain no machine-specific MMU code; all boots pass.

## Phase 5 — New machines and CPU families

**Goal:** adding a machine is mostly a description plus a few chips.

- [ ] New CPU families on dyntrans as needed (e.g. 68k, SPARC, PA-RISC).
- [ ] New machines; each lands with at least one boot test.
- [ ] Port chips from MAME **BSD-3** files when cheaper than writing (SCSI
      controllers, LANCE, SCC, RTCs). Keep the original copyright header and
      record the source file + MAME version in a comment.

### Tadpole TP881V (M88K, VMEbus)

Target: run the real **TP881 Multiprocessor Monitor V5.04** EPROM and boot/install
**TP-IX/88K Release 1.07 Beta 2 (UNIX System V.3.2)** on an emulated Tadpole TP881V.

Hardware summary (from TPROM-88K manual, V5.04 EPROM, and MAME's BSD-3 `tp881v.cpp`):
- MC88100 CPU + MC88200 I/D CMMUs (`0xfff00000`, `0xfff08000`)
- 256 KB EPROM at `0x00000000`, DRAM at `0x40000000` (default 32 MB)
- Zilog Z8036 CIOs: per-CPU interrupt controller & timers (`0xfff80000`, 100 Hz / 10 kHz),
  GCS0 (`0xfff56000`), GCS1 + 93C06 serial EEPROM (`0xfff58000`), VCS (`0xfff5a000`)
- Dual Zilog Z8030 SCCs in Z-bus direct-register mode (`0xfff54000`, `0xfff52000`) +
  MC68440 SCC DMAC (`0xfff70000`)
- MK48T02 Timekeeper RTC/NVRAM at stride-4 (`0xfff5e000`–`0xfff5ffff`)
- Dual NCR 53C90A SCSI (`0xfff30000`, `0xfff38000`) + SCSI DMACs (`0xfff30080`, `0xfff38080`)
- Intel 82596CA/DX Ethernet (`0xfff78000` PORT, `0xfff7c000` CA)

Milestones (branch `tp881v`, worktree `../gx-tp881v`):
- [x] **TP881V M1 — TPROM V5.04 prompt:** Z8036 CIO + 93C06 EEPROM, Z8030 Z-bus
      SCC, MK48T02 stride-4 NVRAM/RTC, TP881V board glue (ROM at `0x0`, RAM at
      `0x40000000`, CMMUs at `0xfff00000`/`0xfff08000`), `--rom` loader, boots
      `roms/m88k_tp881v/tp881v_5.04.bin` to the interactive `TP881 Multiprocessor
      Monitor V5.04` menu, with a `test/guests/` boot test and unit tests.
- [x] **TP881V M2 — SCSI + DMA & TP-IX/88K boot:** dual NCR 53C90A + TP881V
      SCSI DMAC (`0xfff30080`/`0xfff38080`, register layout derived from `scsi90.c`
      in V5.04 ROM and `tpix` kernel), boot/install TP-IX/88K Release 1.07 Beta 2
      from `media/m88k/m88k_tpix-1.07b2/tpix-1.07b2.tap` to multi-user login.
- [x] **TP881V M3 — Ethernet, preset & docs:** Intel 82596CA/DX networking,
      MC68440 SCC DMA if needed, configuration window preset, `doc/machine_tp881v.html`,
      and `test/guests/tp881v-tpix-1.07b2` boot test.

### Motorola MVME188 (M88K, Quad-CPU HYPERmodule, VMEbus)

Target: emulate a quad-CPU **Motorola MVME188** (4× MC88100, 8× MC88200 CMMUs,
SYSCON) running real **188Bug 5.2** EPROM and booting SMP **OpenBSD/mvme88k**
and/or **UNIX SYSTEM V/88** using VMEbus-level emulation of the **MVME327**
(SCSI) and **MVME374** (Ethernet) intelligent peripheral controllers.

Hardware summary (from 188Bug 5.2 EPROM and OpenBSD/mvme88k `mvme188.h`):
- 4× MC88100 CPUs + 8× MC88200 CMMUs (`0xfff7e000`, `0xfff6f000`, `0xfff7d000`,
  `0xfff5f000`, `0xfff7b000`, `0xfff3f000`, `0xfff77000`, `0xfff7f000`)
- 512 KB EPROM (`0xffc00000`, aliased at `0x0` at reset), 128 KB SRAM (`0xffe00000`)
- DRAM (`0x00000000`, default 64 MB) with 4 MB MBus/VMEbus address decoders
  (`WMAD`/`RMAD`/`WVAD`/`RVAD` at `0xfff88020`–`0xfff8802c`)
- SYSCON (`0xfff80000`–`0xfff88fff`): MK48T02 stride-4 RTC/NVRAM (`0xfff80000`),
  MC68681 DUART (`0xfff82000`), Z8536 CIO (`0xfff83000`), per-CPU interrupt
  controller (`IEN0`–`IEN3`, `IENALL`, `IST`, `SETSWI`, `CLRSWI`, `ISTATE`,
  `CLRINT` at `0xfff84000`), VME IACK (`0xfff85000`), global CSRs (`0xfff86000`),
  `UCSR`/`BASAD`/`GLBRES` (`0xfff87000`), `CCSR`/`WHOAMI` (`0xfff88000`)
- VMEbus IPC cards: MVME327 SCSI controller, MVME374 Ethernet controller

Milestones (branch `mvme188`, worktree `../gx-mvme188`):
- [x] **MVME188 M1 — Quad-CPU SYSCON & 188Bug 5.2 prompt:** Z8536 multiplexed
      CIO mode, MC68681 `IVR` + timer output, MVME188 SYSCON (`WHOAMI`, `IEN0`–`3`,
      `IST`, `SWI`, `UCSR`, `GLBRES`, `WMAD`/`RMAD`, 8× MC88200 CMMUs, 128 KB
      SRAM, MK48T02 NVRAM/RTC), boots `roms/m88k_mvme188/188bug5.2.bin` on 4 CPUs
      to `188-Bug>` with self-test & unit test coverage.
- [x] **MVME188 M2 — MVME327 VMEbus SCSI IPC & SMP OS boot:** high-level VMEbus
      MVME327A BPP IPC controller (SCSI disk + CD-ROM + tape), booting
      OpenBSD/mvme88k 5.5 multi-user on 4 CPUs and OpenBSD 4.5 `GENERIC.MP`
      SMP on 2 CPUs with unit and guest boot tests.
- [x] **MVME188 M3 — MVME376 & MVME374 VMEbus Ethernet, preset & docs:**
      MVME376 (Am7990 LANCE + 256 KB SRAM + X2444 NOVRAM for OpenBSD `le0` and
      188Bug) and MVME374 (VMEbus shared-memory IPC + Am7990 LANCE for 188Bug)
      over GXemul NAT, configuration window preset, unit & guest tests, and
      `doc/machine_mvme188.html`.

### Network Computing Devices NCD 19c / MCX (M88K X Terminals)

Target: emulate the **NCD 19c** (NCD88k base) and **NCD MCX** MC88100 X
terminals running the genuine **Boot Monitor V2.7.3** (and V2.6.0) EPROM and
booting **NCDware** X11 servers (`NCD88K_V3.2.1` Server PROMs and NCDware 3.5
`Xncd19c` over BOOTP/TFTP) with 8-bit color framebuffer, keyboard, mouse, and
Am7990 LANCE Ethernet.

Hardware summary (from Boot Monitor V2.7.3 EPROM and MAME's BSD-3 `ncd88k.cpp`
/ `ncd88k_ram.cpp`):
- Single MC88100 CPU (15 MHz on `ncd19c`, 20 MHz on `ncdmcx`), no CMMUs (flat
  physical addressing)
- 256 KB Boot PROM (`0x00000000`–`0x0003ffff`, plus optional Server PROM banks)
- Dynamic NCD88K RAM controller (`0x02000000`–`0x03ffffff`, address-encoded
  writes) mapping 2 code SIMMs (`0x04000000`–`0x07ffffff`) and 3 data SIMMs
  (`0x08000000`–`0x0dffffff`)
- AMD Am7990 LANCE Ethernet (`0x00c00000`, DMA into Data RAM at `0x08000000`)
- Signetics SCN2681 DUART (`0x01000000`, serial mouse/aux + bit-banged 93C66
  16-bit serial EEPROM on OP4–6 / IP2)
- 8-bit indexed color framebuffer (`0x0e000000`, 2 MB / 1280×1024 stride-2048
  with Bt458 RAMDAC on `ncd19c`; 4 MB / 1024×768 or 1152×900 with Bt477 RAMDAC
  and monitor ID pins on `ncdmcx`)
- Interrupt controller (`0x01d80000`), 312.5 kHz timer (`0x01dc0000`), AT/PS2
  keyboard shift register (`0x01d80001`–`0x01e00001` on `ncd19c`,
  `0x01440000`–`0x014c0000` on `ncdmcx`)

Milestones (branch `ncd88k`, worktree `../gx-ncd88k`):
- [x] **NCD88k M1 — Core board, RAM controller, NVRAM & Boot Monitor V2.7.3:**
      NCD88K dynamic RAM controller, 93C66 serial EEPROM + SCN2681 OP callback,
      interrupt controller & 312.5 kHz timer, Bt458/Bt477 RAMDAC + 8-bit
      framebuffer, AT keyboard interface, boots `roms/m88k_ncd88k/ncd88k_2.7.3.bin`
      to interactive Boot Monitor prompt on `ncd19c` and `ncdmcx`, with unit
      and guest boot tests.
- [x] **NCD88k M2 — LANCE Ethernet, Server PROMs & NCDware X11 boot:**
      wire Am7990 LANCE (`0x00c00000`, DMA at `0x08000000`) and Server PROM
      banks (`NCD88K_V3.2.1` `bp`), boot real NCDware X11 server (Server PROMs
      and/or TFTP `Xncd19c`) to graphical X11 desktop / Setup menu.
- [x] **NCD88k M3 — Input polish, MCX model, presets & docs:**
      full SDL2/VNC keyboard and serial mouse (DUART A) support in X11,
      `ncdmcx` verification, configuration window presets, guest tests, and
      `doc/machine_ncd88k.html`.

### BBN Butterfly TC2000 (M88K NUMA Supercomputer)

Target: emulate the **BBN Butterfly TC2000** MC88100/MC88200 NUMA
multiprocessor supercomputer (using PROM emulation since no Boot PROM or
switch firmware survives) to boot **BBN nX** (4.3BSD + Mach VM) from the
recovered 1989 standalone UFS1 boot image (`os/tc2000/nx_standalone.img`)
to an interactive `/bin/sh` shell and multi-node public cluster.

Hardware summary (clean-room reverse-engineered from nX `/vmunix` symbols,
stabs, and public TC2000 / Interphase 4210 / MC88100 documentation):
- 1 to N Motorola MC88100 CPUs (20 MHz) with split I/D MC88200 CMMUs
- NUMA physical address space (`[mode:31-30][node:29-23][offset:22-0]`):
  node-local (`mode 3`), interleaved (`mode 2`), per-node RAM pools,
  CMRAM/interleaver window
- Synthetic PROM bootloader (reads `/vmunix` ZMAGIC a.out directly from the
  4.3BSD UFS1 image, builds initial MC88200 segment/page tables + vectorized
  per-node page + boot parameters, enters `_start` with translation enabled)
- TCS (Test & Control System) shared-memory mailbox (console I/O, node
  discovery/state, TOY clock, slave node boot)
- Per-node timer/interrupt controller, `b2vme` VMEbus master/slave mapper,
  and Interphase V/SCSI 4210 (SHA) VMEbus SCSI host adapter

Milestones (branch `tc2000`, worktree `../gx-tc2000`):
- [x] **TC2000 M1 — Core board, NUMA memory map, synthetic loader & early boot:**
      analyze `/vmunix` boot contract, implement `machine_tc2000` + `dev_tc2000`
      (NUMA physical address decoding, CMMU layout, UFS1 `/vmunix` ZMAGIC
      loader + initial page tables, TCS mailbox console & node table, timer /
      interleaver stubs), boot nX through memory sizing, VME probe, and
      cluster startup, with unit & guest tests.
- [x] **TC2000 M2 — `b2vme`, Interphase 4210 SCSI, clock/IRQs & interactive shell:**
      implement `b2vme` VMEbus mapper, Interphase 4210 SCSI HBA (`sha`/`sd`/
      `ssmt`) backed by GXemul SCSI disks/tapes, hardware clock/TOY timer, and
      interactive console I/O so nX mounts the 4.3BSD FFS root filesystem and
      runs `/bin/sh` and userland tools (`ls`, `df`, `cat`, `date`, `newfs`),
      with unit & guest boot tests.
- [x] **TC2000 M3 — Multi-node NUMA cluster, preset & docs:**
      support multi-node (`cpus > 1`) Butterfly shared memory, slave node
      bootstrap (`_slave_start_asm`), and multi-node public cluster startup
      (`runincluster` / `fork_and_bind`), configuration window preset,
      ASan+UBSan verification, and `doc/machine_tc2000.html`.

### IBM RS/6000 Model 860 / 850 (ThinkPad Power Series, PReP)

Target: emulate the **IBM RS/6000 Model 860** (`-E prep -e ibm860`, ThinkPad
Power Series 860 / Type 7249) and **Model 850** (`-E prep -e ibm850`) running
the genuine 512 KB **Personal Power Firmware** (`P91G1671.IMG`), Personal Power
DOS, and PReP operating systems (Windows NT 4.0 PPC, AIX 4.1.5, NetBSD/prep,
OS/2 PPC), porting BSD-3-Clause hardware support from
`prozacchiwawa/gxemul-rs6000-860` to C11 while using GXemul's own BSD-3-Clause
SCSI (`dev_sym53c810.c`) and floppy (`dev_fdc.c` / `dev_isadma.c`) devices
(no QEMU-derived code).

Hardware summary:
- PowerPC 604 CPU (`PPC604`) with 512 KB firmware ROM mirrored across
  `0xfff00000`–`0xffffffff` (reset vector `0xfff00100`)
- Motorola MPC105 "Eagle" PCI host bridge (`0:0:0`), contiguous & discontiguous
  PReP 8 MB ISA I/O window (`0x80000000`–`0x807fffff`), direct PCI config space
  (`0x80800800`–`0x80ffffff`), PCI I/O (`0x81000000+`) and PCI memory
  (`0xc0000000+`) passthrough, and PCI interrupt acknowledge (`0xbffffff0`)
- PReP motherboard registers: port `0x92` (LE mode latch), `0x800`–`0x81f`
  (equipment presence, password protect, L2 cache), `0x850`–`0x853`
  (discontiguous I/O mode & system ID), `0x880`–`0x88f` (SIMM bank presence),
  `0x8a0`, `0xd00` (model ID), CS4231 audio stub (`0x830`), IBM Carrera
  (`0x4100`), Intel 82378ZB SIO (`0:13:0`), IBM ISA bridge (`0:11:0`)
- 8 KB battery-backed PReP NVRAM at ISA ports `0x74`–`0x77` (backed by
  `--nvram`) + MC146818 RTC/watchdog (`0x70`–`0x7f`)
- S3 Aurora64V+ (86CM65) PCI graphics (`0:14:0`, Model 860) and WD90C24A
  (`0:14:0`, Model 850)
- Symbios/NCR 53C810 PCI SCSI (`0:12:0`) and PC floppy/ISA DMA

Milestones (branch `rs6000-860`, worktree `../gx-rs6000-860`):
- [x] **RS/6000 860 M1 — Core board, S3 Aurora64V+, NVRAM & Personal Power Firmware:**
      add `ibm860` subtype to `machine_prep.c`, implement `dev_rs6000_860.c`
      (MPC105 Eagle contiguous/discontiguous I/O window, direct PCI config &
      passthrough, PReP system registers, IBM Carrera, 82378ZB, 8 KB NVRAM,
      ROM loading) and C11 port of BSD-3-Clause S3 Aurora64V+ (`dev_s3_aurora.c`);
      boot `roms/ppc_rs6000_860/P91G1671.IMG` + `860.nvram` into Personal Power
      Firmware Easy Setup and Personal Power DOS (`eatabug`), with unit and
      guest boot tests.
- [x] **RS/6000 860 M2 — SCSI, Floppy, LE mode & OS boot (AIX 4.1.5 / NT 4.0):**
      wire GXemul's BSD-3-Clause `dev_sym53c810.c` and `dev_fdc.c`/`dev_isadma.c`,
      implement PowerPC PReP little-endian / bytelane-swap support, LE PTE
      walks, 32-bit `SPRG2`, 53c810 `DMODE_SIOM`/`DMODE_DIOM` + `TEMP`
      preservation, and S3 `0x3da`/`0x3db` mirror; verify booting AIX 4.1.5
      (X11 CDE) and Windows NT 4.0 Workstation PPC (Build 1381) with unit and
      headless boot tests.
- [x] **RS/6000 860 M3a — Config UI preset & documentation:**
      `prep`/`ibm860` preset in `machine_presets.c`, `doc/machine_rs6000_860.html`,
      `doc/index.html`, and `docs/assets.md` (with credits to Art Yerkes and
      Anders Gavare).
- [x] **RS/6000 860 M3b — Model 850 WD90C24A + OS/2 PPC & PCMCIA Ethernet:**
      BSD-3-Clause C11 port of Western Digital Paradise WD90C24A (`dev_wd90c00.c`)
      for `ibm850`, PowerPC `icbi` + dyntrans read-ahead barriers, Symbios
      53c810 post-reset `DSTAT_DFE` handling (OS/2 Warp PowerPC Edition boots
      to 800×600 Workplace Shell desktop, `test/guests/rs6000-850-os2`), dual
      Intel 82365SL PCIC (`dev_rs6000_pcic.c`) + datasheet-derived BSD-3-Clause
      DP8390D / IBM Credit Card Adapter for Ethernet II (`dev_dp8390.c`) wired
      to GXemul's network layer, `prep`/`ibm850` Config UI preset, unit tests,
      and updated documentation (crediting Art Yerkes and Anders Gavare).

---

## Ways of working

- **One task = one branch = one git worktree.** Name branches after task IDs (`p2.4-pmax`).
- **Ticking boxes:** the maintainer ticks a task here when merging it; agents
  put their notes in the PR instead (see "Ready to farm out").
- **Definition of done:** `make check` green, boot suite green (or explained,
  pre-existing failures listed), notes for this file in the PR, design notes
  updated.
- **Design notes before code** for P1.1, P2.1, P3.1, P4.1 — the maintainer
  approves interfaces; agents implement and fan out.
- **Debugging by trace diff.** Run the same ROM/OS in MAME (`-debug`, `trace`)
  and here; diff traces; explain the first divergence before changing code.
  Never copy MAME code while doing so unless the file is BSD-3 (see `AGENTS.md`).
- **Cross-review.** Another model or the maintainer reviews every diff before merge.
- **Unattended triage** (optional): nightly boot failures are handed to a headless
  agent run with the failing log and the last good commit.

## Open questions (for the maintainer)

- First target machines after the refactor (drives Phase 5 order).
- Text config format for machines: needed, or are C tables enough?
- Front-end/UI plans (SDL, VNC, a Go front-end over the C API?).
- MIPS R2000 and R3000: should the instruction after a load see the old value
  (`behav.r3000_load_delay`)? It costs about one check for each translated load, and no
  known guest needs it.
- IDE writes past the end of an image make it larger (`dev_wdc.c`), and reads there
  succeed. An error would be right, but short images whose partition table claims more only
  work because of this.
