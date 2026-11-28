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
- [ ] **P0.1 Asset layout.** ROMs, disk images, install media live outside the repo
      under `$GXEMUL_ASSETS`. Document the expected tree in `docs/assets.md`
      (names + checksums, no files).
- [ ] **P0.2 Headless boot harness.** `test/boot.sh <guest>`: runs the emulator with
      serial console on stdout, no framebuffer, matches expected strings with a
      timeout, exits 0/1, saves the console log on failure.
- [ ] **P0.3 Guest definitions.** One file per guest in `test/guests/` (machine,
      disk, expected milestones such as kernel banner, `/etc/rc`, `login:`).
      Cover every machine/OS combination that boots today.
- [ ] **P0.4 Fast check.** `make check` (unit + quick tests) under ~2 minutes.
- [ ] **P0.5 CI.** Build with `-Wall -Wextra -Werror`, ASan+UBSan build, `make check`,
      and the boot suite (nightly if too slow per-commit; boot jobs skip cleanly when
      assets are absent).
- [ ] **P0.6 Trace output.** Optional instruction trace and device-access trace in a
      stable, diffable text format (cycle/time, PC, op; or device, offset, size, value).
- [ ] **P0.7 Reference docs.** `docs/ref/` (git-ignored if copyrighted): datasheets
      and hardware manuals converted with `pdftotext`, so they can be grepped.

**Done when:** `make check && test/boot.sh --all` runs unattended and reports
pass/fail per guest.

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

---

## Ways of working

- **One task = one branch = one git worktree.** Name branches after task IDs (`p2.4-pmax`).
- **Definition of done:** `make check` green, boot suite green (or explained,
  pre-existing failures listed), task box ticked here, design notes updated.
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
