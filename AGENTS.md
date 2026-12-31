# AGENTS.md

Rules for any coding agent (Claude, Codex, Gemini, …) working in this repo.
The roadmap is in `PLAN.md`; pick tasks from there.

## Build & test

```sh
./configure && make -j          # build
make check                      # builds, then fast tests; must stay < ~2 min
test/boot.sh <guest>            # one guest, headless; see test/guests/README.md
test/boot.sh --all              # full boot suite
```

`make check` (`test/check.sh`) runs the unit tests, loader smoke tests, and
source lint, without assets. To add a unit test, add a `test/unit/test_*.c`
(a program using `unit.h`); it is found, built, and run automatically.

CI (`.github/workflows/check.yml`) runs on Linux for every pull request:

- **check**: a default build, which must use `-Werror`, and `make check`, with
  gcc 13, gcc 14 and clang 18 (`CC=clang-18 ./configure` selects a compiler).
- **sanitizers**: the same with ASan and UBSan, with gcc 14 and clang 18.
- **boot suite**: `test/boot.sh --all`. The assets aren't on GitHub, so all
  guests are skipped there; run it locally before a PR.

To run the sanitizer check locally (`make clean` first if the tree was built
with other flags):

```sh
export ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=halt_on_error=1
CFLAGS="-fsanitize=address,undefined" ./configure
make -j && make -j check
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
  `HISTORY` updated for user-visible changes (new machines, devices, bug fixes,
  CLI/UI changes), notes for `PLAN.md` in the PR (don't tick boxes there; the
  maintainer does on merge), relevant `docs/arch/` notes updated.
- Don't touch unrelated machines or devices in the same change.

## Orchestration

One session (the orchestrator) hands out jobs from `PLAN.md` and checks the
results; workers do one job each. State lives in the repo (specs in `PLAN.md`,
results in branches and PRs), never only in a chat.

**Orchestrator**
- Starts only the jobs the maintainer asked for, at most 4 at once, and only
  jobs whose "May touch" lists don't conflict.
- Gives each worker its own worktree next to the main one (`../gx-<id>`) on a
  new branch `<id>-<short-name>` (e.g. `p0.4-make-check`) from the current
  `origin/master`. The prompt names the job ID, worktree and branch; anything
  else the worker needs belongs in `PLAN.md`, so fix the spec there.
- Doesn't take a report on trust: reads the diff, merges the current
  `origin/master` into the branch, and reruns the job's "Done when" checks on
  the result. Problems go back to the same worker.
- Then pushes the branch and opens a PR that says what was and wasn't tested.
  CI must pass.

**Worker**
- Works only in its worktree and commits only to its branch. Doesn't push, open
  PRs, or start other agents.
- Stops and reports instead of guessing when the spec is unclear, or when the
  job needs files outside "May touch" or an interface change.
- Reports: branch and last commit; each "Done when" item with the command run
  and its result; what wasn't tested; guesses made; notes for `PLAN.md`.

**Maintainer**
- Picks the jobs, decides design questions, and merges PRs (or tells the
  orchestrator to), with a merge commit. `PLAN.md` boxes are ticked on merge.
