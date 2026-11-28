# AGENTS.md

Rules for any coding agent (Claude, Codex, Gemini, …) working in this repo.
The roadmap is in `PLAN.md`; pick tasks from there.

## Build & test

```sh
./configure && make -j          # build
make check                      # fast tests, must stay < ~2 min   (TODO: add in P0.4)
test/boot.sh <guest>            # one guest, headless              (TODO: add in P0.2)
test/boot.sh --all              # full boot suite
```

Assets (ROMs, disk images, install media) are **not** in the repo. They live
under `$GXEMUL_ASSETS`; see `docs/assets.md`. Never commit them.

## License rules (hard)

The project must stay GPLv3-compatible.

- **Never** copy or adapt code from QEMU, lemu, or the Linux kernel
  (GPLv2-only). Reading them for behaviour is fine; reproducing code is not.
- MAME: only files whose header says **BSD-3-Clause** may be ported. Keep the
  original copyright header; add `/* ported from MAME <path> @ <version> */`.
- TME: concepts only, no code.
- Anything else: check the license first and say what it is in the PR.
- If you are unsure where a piece of code came from, don't add it.

## Architecture rules

- Devices include only the device/bus/scheduler headers — never CPU internals.
- Guest time comes from the virtual-time scheduler, never the host clock
  (only exception: RTC initial value at power-on, outside `--deterministic`).
- No device registers in the global memory space once its machine is on the
  bus layer (Phase 2).
- Interface changes (scheduler, bus, device, MMU) need a design note in
  `docs/arch/` approved by the maintainer before implementation.

## Code rules

- C11 plus GCC/Clang built-ins (likely/unlikely, computed goto). All code is C.
- Fixed-width integer types; endianness only through helpers (`be32()`, `le32()`, …),
  never by casting pointers.
- Builds clean with `-Wall -Wextra -Werror`; ASan/UBSan clean.
- Match surrounding style; no drive-by reformatting.

## Working rules

- One task from `PLAN.md` per branch/worktree; branch named after the task ID.
- Start with a test that fails (boot, trace, or unit), then fix.
- Debug emulation bugs by diffing traces against MAME and explaining the first
  divergence before changing code.
- Use datasheets in `docs/ref/` for register behaviour; cite page/section in
  comments for non-obvious behaviour. Don't guess hardware behaviour silently —
  mark guesses with `/* XXX guess: … */`.
- Done = `make check` green, boot suite green (or pre-existing failures listed),
  notes for `PLAN.md` in the PR (don't tick boxes there; the maintainer does
  on merge), relevant `docs/arch/` notes updated.
- Don't touch unrelated machines or devices in the same change.
