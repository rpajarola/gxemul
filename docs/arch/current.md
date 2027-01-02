# Current architecture (survey, P0.0)

State of the tree at `928e5f3` (release 1.0.35), surveyed for `PLAN.md` P0.0;
updated for `e16537d` (after release 1.0.36).
Facts only; each item names the file/function it comes from. Paths are
relative to the repository root. Line numbers are approximate and will drift.

---

## 1. Build system

- **Hand-written `configure`** (POSIX sh, no autotools). It probes the C
  compiler (`CC`, default `cc`), picks flags, and writes `config.h` plus each
  `Makefile` from its `Makefile.skel` (prefixed with a generated header holding
  `CC`, `CWARNINGS`, `COPTIM`, `DINCLUDE`, …).
  - Options: `--disable-sdl` (alias `--disable-x`), `--debug`,
    `--no-werror`.
    Cross-compiling: `CC`, `CC_FOR_BUILD`, `CROSS_RUN`, `SDL2_CONFIG`.
  - Optional host libs: SDL2 (framebuffer windows), zlib (`WITH_ZLIB`, PNG
    screenshots), `-lrt`, `-lresolv`, `-lm`.
  - Default warnings: `-Wshadow -Wcast-align -Wstrict-aliasing -Wall -Wextra
    -Wno-unused-parameter -Wno-cast-align -Wno-format-zero-length`.
    **`-Werror` is added by default**; `--no-werror` leaves it out
    (`configure` ~line 467).
    No `-std=` flag is passed; the compiler default applies.
  - Default optimisation: `-O3 -fstrict-aliasing -fomit-frame-pointer
    -fpeephole -DNDEBUG`.
- **Recursive make.** `Makefile.skel` → `src/Makefile.skel` → one make per
  subdirectory; the top-level link is `$(CC) src/*/*.o … -o gxemul`.
  `make check` builds, then runs `test/check.sh` (§11). `make clean_all` removes generated Makefiles.
- **Generated sources** (built by host tools compiled with `CC_FOR_BUILD`):
  - `src/cpus/generate_*.c` → `tmp_<arch>_head.c`, `tmp_<arch>_tail.c` and
    instruction-variant files (`tmp_arm_dpi.c`, `tmp_mips_loadstore.c`,
    `tmp_m88k_bcnd.c`, …). See `src/cpus/Makefile.skel`.
  - `src/devices/makeautodev.sh` → `autodev.c`: greps every `dev_*.c` for
    `DEVINIT(name)` and `bus_pci.c` for `PCIINIT(name)` and emits
    registration calls.
  - `src/machines/makeautomachine.sh` → `automachine.c`: same idea for
    `MACHINE_REGISTER(name)`.
  - `src/devices/fonts/` → `font8x8.c`, `font8x10.c`, `font8x16.c`.
- The 4 gcc warnings that the survey found in a default build, and those of
  gcc 14 and of the Windows build, are fixed. clang 18 has no warnings.
- CI (`.github/workflows/`): `build.yml` builds a Windows zip (MSYS2) and
  runs one smoke test (load `test/FileLoader_ELF_MIPS`, step 2 instrs, grep
  output). `release.yml` builds deb/pkg/zip. `docs.yml` publishes `doc/`.
  `check.yml` builds on Linux and runs `make check` with gcc 13, gcc 14 and
  clang 18, and with ASan+UBSan with gcc 14 and clang 18. It also runs
  `test/boot.sh --all`, but without assets, so all guests are skipped.

## 2. Source layout

| Dir | Contents |
|---|---|
| `src/core/` | `main.c` (CLI), `emul.c` (setup + main loop), `machine_config.c` (JSON machine files), `memory.c`, `interrupt.c`, `timer.c`, `settings.c`, `debugmsg.c`, `cJSON.c` (third-party), Win32 compat |
| `src/cpus/` | One dyntrans core per family: alpha, arm, i960, m88k, mips, ppc, riscv, sh. Shared `cpu.c`, `cpu_dyntrans.c`, `memory_rw.c` (both `#include`d per arch), `memory_<arch>.c` (v2p) |
| `src/devices/` | 122 `dev_*.c`, plus `device.c` (registry), `bus_isa.c`, `bus_pci.c`, `lk201.c` |
| `src/machines/` | `machine.c` (registry, run loop step, ticks, events), one `machine_*.c` per family (≈30) |
| `src/promemul/` | PROM/firmware emulation: ARCBIOS, DEC PROM, OpenFirmware, YAMON, MVME PROM, LUNA88K PROM, PS2 BIOS, Dreamcast, SH IPL |
| `src/disk/` | Disk images, SCSI command emulation (`diskimage_scsicmd.c`), boot blocks |
| `src/file/` | Executable loaders (ELF, a.out, ECOFF, Mach-O, S-rec, raw), gunzip |
| `src/net/` | Emulated Ethernet segment, NAT gateway, UDP / L2TPv3 / tap links |
| `src/console/` | Serial console/terminal, SDL display, VNC, config UI (microui) |
| `src/debugger/` | Interactive debugger, control socket (`control.c`), MCP server (`mcp.c`) |
| `src/symbol/` | Symbol tables, demangling |
| `src/include/` | All headers; `thirdparty/` holds BSD-licensed register headers (NetBSD/OpenBSD-derived) |
| `test/` | `check.sh` (`make check`) and `unit/`, `boot.sh` and `guests/` (boot tests), file-loader sample binaries, `expect` install scripts, `alpha/` and `floatingpoint/` test programs |
| `doc/` | HTML user docs (GitHub Pages) and machine-specific plans (`*-plan.md`) |

## 3. Language status

- **All C.** 305 `.c` files, **0 `.cc` files**.
- Uses C99 features (declarations in `for`, `stdbool.h`). GCC computed goto
  is not used; the dyntrans "threaded code" is function pointers (§8).
- Templates-by-preprocessor: `cpu_dyntrans.c` and `memory_rw.c` are included
  multiple times with different `DYNTRANS_*`/`MEM_*` macros set by
  `tmp_<arch>_head.c`/`tail.c`.
- Endianness: mostly explicit byte assembly or `memory_readmax64()` /
  `memory_writemax64()` (`src/core/memory.c`) using `cpu->byte_order`; no
  `be32()`/`le32()` helper set exists yet.
- License headers: original gxemul code is 3-clause BSD (Anders Gavare).

## 4. Program flow

1. `main()` (`src/core/main.c`): `cpu_init()`, `device_init()` (runs
   `autodev_init()`), `machine_init()` (runs `automachine_init()`), parses
   options or a `machine.json` (`machine_config_load()`), creates
   `struct emul` + `struct machine`s.
2. `emul_machine_setup()` (`src/core/emul.c` ~375):
   `machine_memsize_fix()` → `memory_new()` → `cpu_new()` per CPU
   (`machine_default_cputype()` if none) → `device_add()` for each `-d`
   device string → **`machine_setup()`** → load files (`file_load()`,
   or ROM via e.g. `dec3000_load_rom()`) → set PC/byte order → breakpoints →
   ARC component tree (`add_arc_components()`) for ARC/SGI.
3. `emul_run()` (`src/core/emul.c` ~882): `cpu_run_init()`, `timer_start()`,
   then the main loop (§7) until `emul_shutdown`.

Key structs: `struct emul` (`include/emul.h`) holds machines and the network;
`struct machine` (`include/machine.h`) holds memory, CPUs, tick functions,
events, display, machine-dependent `md` union; `struct cpu`
(`include/cpu.h`) holds generic CPU state, function pointers and the
per-arch `cd` union.

## 5. Machine setup

- **Registration:** each `machine_*.c` has `MACHINE_REGISTER(x)` which calls
  `machine_entry_new()` / `MR_DEFAULT()`, adds aliases and subtypes
  (`machine_entry_add_alias()`, `machine_entry_add_subtype()`), and sets
  `set_default_cpu` / `set_default_ram`. `automachine.c` calls them all.
  Types/subtypes are integer constants in `include/machine.h`
  (`MACHINE_PMAX`, `MACHINE_DEC_3MAX_5000`, …).
- **Setup:** `machine_setup()` (`src/machines/machine.c` ~665) finds the entry
  for `machine->machine_type` and calls its `MACHINE_SETUP(x)`
  function. Setup is imperative C, typically a `switch` on
  `machine_subtype` that:
  - sets `machine->machine_name`, `emulated_hz`, RAM sanity checks;
  - creates devices either with **`device_add(machine, "name addr=… irq=…")`**
    (string-parsed, §6; e.g. `machine_sgi.c` 29×, `machine_test.c` 13×,
    `machine_pmax.c` 7×) or by **calling `dev_xxx_init(...)` directly**
    (prototypes in `include/devices.h`), e.g. `dev_turbochannel_init()` in
    `machine_pmax.c` ~198;
  - pokes CPU internals where needed (e.g. `cpu->cd.mips.coproc[3] =
    mips_coproc_new(cpu, 3)` in `machine_pmax.c`);
  - then, if `machine->prom_emulation`, sets up PROM emulation data
    (callback vectors, memory maps, argv) in guest memory.
- Machine-specific shared state: the `machine->md` union (`arc`, `pmax`,
  `of_data`, `dec3000`, `jensen`, `avanti`, `mvme187`) and the legacy
  `machine->isa_pic_data` ("TODO: Remove!").
- **Config files:** `src/core/machine_config.c` reads/writes `machine.json`
  (type, model, cpu, memory, ROM, drives, display, network, slots, extra
  devices) and maps it onto the same `struct machine` fields as the CLI;
  presets in `machine_presets.c`.

## 6. Devices and the memory map

### Registry
- `DEVINIT(name)` defines `int devinit_name(struct devinit *)`
  (`include/device.h`). `autodev.c` registers all of them via
  `device_register()`. 75 of 122 `dev_*.c` files have a `DEVINIT`; the rest
  are only reachable through direct `dev_xxx_init()` calls.
- `device_add()` (`src/devices/device.c` ~249) parses
  `"name addr=… addr2=… len=… addr_mult=… irq=<path> pci_little_endian=…
  in_use=… name2=…"` into a `struct devinit` and calls the init function.
  Default `irq` path is `"<machine path>.cpu[<bootstrap cpu>]"`.
- PCI devices: `PCIINIT(name)` in `bus_pci.c`, registered via
  `pci_register()`; `bus_pci_add()` wires config space.
- There is no common device struct: each device has its own private struct,
  passed around as `void *extra`. No reset, save/restore, or ops table.

### Memory-mapped I/O (one global physical space per machine)
- `struct memory` (`include/memory.h`): `physical_max`, a sparse RAM
  page table, and a **sorted array** of `struct memory_device`
  (`baseaddr`, `endaddr`, `length`, `flags`, `name`, access fn `f`, `extra`,
  `dyntrans_data`, write-range tracking).
- `memory_device_register(mem, name, base, len, f, extra, flags,
  dyntrans_data)` (`src/core/memory.c` ~340) inserts in order and
  `fatal_error()`s on overlap. 252 calls in `src/devices/`.
- Access function signature: `DEVICE_ACCESS(x)` →
  `int dev_x_access(cpu, mem, relative_addr, data, len, writeflag, extra)`;
  returns non-zero for success; data is a byte buffer the device fills/reads
  in guest byte order (usually via `memory_readmax64()`/`writemax64()`).
- Flags: `DM_DYNTRANS_OK` / `DM_DYNTRANS_WRITE_OK` (pages of the device's
  `dyntrans_data` may be mapped straight into the dyntrans fast path, e.g.
  framebuffers), `DM_READS_HAVE_NO_SIDE_EFFECTS` (debugger may read),
  `DM_EMULATED_RAM` (RAM mirrors, `dev_ram.c`). Device writes through the fast
  path are tracked in `dyntrans_write_low/high` and collected with
  `memory_device_dyntrans_access()`, which also re-protects those pages.
- RAM: `memory_paddr_to_hostaddr()` — 2-level table, `MAX_BITS` 40,
  1 MB memblocks (`BITS_PER_MEMBLOCK` 20) allocated on first write via
  anonymous `mmap`; reads of never-written RAM return zeros without
  allocating.
- Lookup order in `memory_rw()` (`src/cpus/memory_rw.c`):
  1. `translate_v2p()` unless `PHYSICAL`;
  2. if `mmap_dev_minaddr <= paddr < mmap_dev_maxaddr`: binary search the
     device array starting from `last_accessed_device`; call `f`;
     on `f` returning ≤ 0, raise an arch bus error
     (`mips_cpu_exception(EXCEPTION_DBE/IBE)`, `ev4_machine_check()`,
     `m88k_bus_error()`); other arches just fail the access;
  3. MIPS R3000 cache emulation (`memory_cache_R3000()`);
  4. if `paddr >= physical_max` (**unmapped**): MIPS PROM window silently
     ok; Alpha EV4-PAL → machine check; M88K with CMMU → bus error;
     otherwise `memory_warn_about_unimplemented_addr()` and **reads return
     0, writes are dropped** (no exception);
  5. else RAM: install the page into the dyntrans TLB
     (`update_translation_table()`), invalidate code translations on write,
     `memcpy`. On a board that sets its R2000/R3000 cache sizes (SGI IP6),
     `memory_r3000_stale()` comes first: it models data cache words that
     differ from memory, and can keep the page out of the TLB or read-only.
- A device access that spans past the device end is truncated
  (`len = length - paddr`); an access starting *below* a device but
  overlapping it is not routed to it (TODO in code).
- **Device ↔ CPU coupling:** 109 of the device sources include `cpu.h`;
  11 touch `cpu->cd.<arch>` directly (`dev_avanti`, `dev_dec3000`,
  `dev_i80321`, `dev_jensen`, `dev_luna88k`, `dev_mp`, `dev_m8820x`,
  `dev_mvme187`, `dev_sgi_ip32`, `dev_pvr`, `dev_sh4`). The M88K CMMU
  (`dev_m8820x.c`) and SH4 on-chip peripherals (`dev_sh4.c`) are devices
  with CPU-internal access.

## 7. Time: main loop, ticks, events, host timers

There are **four** time mechanisms in use at once.

### 7.1 Main loop (`emul_run()`, `src/core/emul.c` ~965)
Per iteration: if all running CPUs `wants_to_idle` → poll display/console,
then either `emul_idle_realtime()` (machines with `realtime_hz`) or
`usleep(500)`; flush console/display every 2^19 instrs of the bootstrap CPU;
`control_poll()`; enter debugger on single-step/breakpoint/fatal error;
then `machine_run()` for each machine.

### 7.2 `machine_run()` (`src/machines/machine.c` ~985)
- Calls `cpus[i]->run_instr()` for each running CPU **in turn**, each for
  up to one chunk (§8). No other CPU interleaving; SMP CPUs run whole chunks
  sequentially.
- Then runs due **events** (§7.4), then **tick functions** (§7.3) using the
  chunk length of `cpus[0]` as elapsed time.

### 7.3 Tick functions (instruction-count driven)
- `machine_add_tickfunction(machine, f, extra, tickshift)`: `f` is called
  every `1 << tickshift` instructions (of CPU 0). `tickshift` must be ≥
  `N_SAFE_DYNTRANS_LIMIT_SHIFT` (14), i.e. period ≥ 16384 instrs.
  Prototype macro `DEVICE_TICK(x)`. Used in 61 source files.
- Granularity is the chunk: ticks run after `run_instr()` returns, possibly
  several times in a row (`while ticks_till_next <= 0`).

### 7.4 Events (precise instruction count)
- `machine_add_event(machine, when, f, extra)`: call `f` when CPU 0's
  `ninstrs` reaches `when`; at most `MAX_MACHINE_EVENTS` (8), one per
  `(f, extra)`. Shortens the current dyntrans chunk
  (`cpu->dyntrans_chunk`) so the run stops on time; near the target the
  dyntrans loop runs one instruction at a time (`cpu_dyntrans.c` ~360).
- `machine_shift_events()` moves all events closer (wait-state accounting).
- Only user today: `dev_mvme187.c` (~408, ~426).

### 7.5 Host-clock timers (`src/core/timer.c`)
- `timer_add(freq, cb, extra)`, `timer_update_frequency()`,
  `timer_remove()`. Driven by **`SIGALRM` / `setitimer(ITIMER_REAL)`** at
  `TIMER_BASE_FREQUENCY` 65 Hz (a thread on Windows); time is re-synced to
  `gettimeofday()` every ~1.65 s. Callbacks run **in signal context**,
  asynchronously to the CPU loop; typically they just bump a
  "pending interrupts" counter that a tick function later turns into an
  `INTERRUPT_ASSERT`.
- Users: `dev_8253`, `dev_footbridge`, `dev_gt`, `dev_i80321`, `dev_jazz`,
  `dev_luna88k`, `dev_pvr`, `dev_rtc` (test machine), `dev_sh4`,
  `dev_vr41xx`.

### 7.6 Other host-time reads
- Wall-clock in devices: `dev_mc146818` (periodic-interrupt catch-up via
  `gettimeofday()`, seconds via `time()`), `dev_mk48txx`, `dev_rs5c313`,
  `dev_luna88k`, `dev_dreamcast_rtc`, `dev_8253` (counter readback),
  `dev_rtc`, `dev_sgi_ip32`, `dev_vr41xx`, `dev_adb`, `dev_mvme187`,
  `lk201.c`, `dev_dp8573`, `dev_sgi_ip6` (8254 and refresh counter),
  `dev_sgi_gr1` (vertical retrace), `dev_sgi_kbd`, `dev_asc` (selection
  timeout); flash/NVRAM write-back
  debounce via `time()` in `dev_avanti`, `dev_jensen`, `dev_mc146818`,
  `dev_dp8573`. Between two ticks, `dev_sgi_ip6`'s 8254 advances by CPU
  instruction count instead (`pit_advance()`).
- **`realtime_hz` / `realtime_us`** (`struct machine`): for machines whose
  time is counted in instructions; when idle, the dyntrans loop skips ahead
  to the next tick/event (`cpu_dyntrans.c` ~414) and `emul_idle_realtime()`
  sleeps so emulated time leads wall time by ≤ 100 ms. Only `dev_mvme187.c`
  sets it (`BCLK_HZ`).
- MIPS `COUNT` follows `gettimeofday()` at `emulated_hz` (or half of it, with
  `count_half_speed`), when that is set, `realtime_hz` isn't, and the CPU isn't
  an R3000 (`mips_count_is_host_time()`). `mips_count_update()`
  (`cpu_mips_coproc.c` ~451) brings it up to date before each `run_instr()` and
  when the guest reads it, and asserts the timer interrupt when it reaches
  `COMPARE`. If that is late, `COUNT` stops at `COMPARE`, and then catches up.
- Other CPU-internal counters advance by instruction count at the end of each
  `run_instr()`: MIPS `COUNT` otherwise, with the compare check
  (`cpu_dyntrans.c` ~485; not on an R3000), and PPC `DEC`/`TBL`/`TBU`
  (`ppc_timers()` in `cpu_ppc.c`); Alpha EV4 cycle counter uses `emulated_hz`
  (`cpu_alpha_ev4.c` ~727).
- `emulated_hz` is a per-machine nominal clock (CLI `-I`, setup default),
  used by a handful of devices to scale periods (`dev_bt459`, `dev_sfb`,
  `dev_tga`, `dev_pckbc`, `dev_sym53c810`, `dev_footbridge`).

Consequence: guest-visible timing depends on host speed and wall clock in
most machines; runs are not reproducible.

## 8. Interrupts (`src/core/interrupt.c`, `include/interrupt.h`)

- `struct interrupt { assert_fn, deassert_fn, line, extra, name }`.
  Handlers (CPUs, interrupt controllers, buses) call
  `interrupt_handler_register(&templ)` with a **string path**, e.g.
  `"machine[0].cpu[0].2"` or `"machine[0].cpu[0].2.kn02.5"`.
- Sources call `INTERRUPT_CONNECT(path, d->irq)` (lookup by name, copy the
  template, count users; exclusive variant exists) and then
  `INTERRUPT_ASSERT(d->irq)` / `INTERRUPT_DEASSERT(d->irq)`, which call the
  handler's function directly with `line` and `extra`.
- Cascading is by path nesting: a controller device (e.g. `dev_kn02.c`
  ~221/235) connects to its parent path and registers its own child paths;
  its assert function updates its status register and asserts/deasserts its
  parent line depending on the mask. Level semantics: each source asserts or
  deasserts; there is no edge/level object, no line state query, no
  wired-OR counting beyond what each controller implements.
- 56 `interrupt_handler_register()` call sites. Every CPU family registers
  its pins in `cpu_<arch>.c` (e.g. `mips_cpu_interrupt_assert()` ORs
  `line` into CP0 `CAUSE`, `cpu_mips.c` ~1707).
- CPU-side delivery is **polled once per `run_instr()` call** (i.e. per
  chunk), at the top of `DYNTRANS_RUN_INSTR_DEF` in `cpu_dyntrans.c`
  ~205–256 (per-arch `#ifdef`s: ARM `irq_asserted`, M88K `irq_asserted`,
  MIPS `STATUS & CAUSE`, PPC `irq_asserted`/`dec_intr_pending`, SH
  `int_to_assert`, Alpha `ev4_check_interrupts()`). An interrupt asserted
  mid-chunk is therefore seen at the next `run_instr()` call unless an
  instruction ends the chunk early. No interrupts are taken while
  single-stepping.

## 9. Dyntrans (`src/cpus/cpu_dyntrans.c`, `include/cpu.h`, `src/cpus/README_DYNTRANS`)

### Structure
- Per arch: `cpu_<arch>.c` includes `tmp_<arch>_head.c` (macros:
  `DYNTRANS_ARCH`, `DYNTRANS_IC`, page size, …), `cpu_<arch>_instr.c`
  (instruction implementations `X(name)` and `to_be_translated`),
  `cpu_dyntrans.c` (generic run loop, TLB, translation cache) and
  `tmp_<arch>_tail.c`. MIPS/PPC/ARM/M88K also have generated load/store
  variants. 32-bit arches use `VPH32` flat tables (1 M entries);
  64-bit ones use 3-level `VPH64` tables (`DYNTRANS_L1N` 17).
  ARM has two sets of them, for user mode and for the privileged modes, and
  pointers to the current one (`arm_select_vph()`), since the permissions of a
  page depend on the mode.
- **Instruction call:** `struct <arch>_instr_call { void (*f)(cpu, ic);
  uintptr_t arg[N]; }`. A **physpage** (`struct <arch>_tc_physpage`) holds
  one ic per instruction slot in a page plus 2 end-of-page slots
  (the second for delay-slot nullification), `next_ofs` (hash chain),
  `translations_bitmap` (32 bits, 1/32-page granularity),
  `translation_ranges_ofs`, `physaddr`.
- **Translation cache:** one contiguous buffer per CPU,
  `DEFAULT_DYNTRANS_CACHE_SIZE` 96 MB (+ margin; CLI override in `main.c`
  ~407). Starts with a 65536-entry hash table of physpage offsets
  (`PAGENR_TO_TABLE_INDEX`), then physpages allocated bump-style
  (`DYNTRANS_TC_ALLOCATE_DEFAULT_PAGE_DEF`), each initialised from
  `physpage_template` with every slot = `to_be_translated`.
  **When full, the whole cache is reset** (`cpu_create_or_reset_tc()`,
  `cpu.c` ~309, triggered at `cpu_dyntrans.c` ~828) and all code
  translations invalidated.
- **Lazy translation:** executing a `to_be_translated` slot decodes that
  instruction, writes the real `f`/args into the slot, sets the page's
  `translations_bitmap` bit, optionally runs `combination_check` (fuses
  common sequences; disabled while tracing/single-stepping), then executes
  it. Read-ahead translation (`translation_readahead`, up to
  `MAX_DYNTRANS_READAHEAD` 128).
- **Run loop** (`DYNTRANS_RUN_INSTR_DEF`, ~177): `PC_TO_POINTERS` (find or
  create the physpage for the current PC via the vph tables / `translate_v2p`)
  → interrupt check (§8) → set `dyntrans_chunk` (≤ `N_SAFE_DYNTRANS_LIMIT`,
  8191, shortened for events) → execute `I` (`ic = next_ic++; ic->f(cpu,
  ic)`) unrolled 120× until `n_translated_instrs >= dyntrans_chunk`.
  Separate slow paths for single-step/trace (one instruction, with
  disassembly) and statistics. Instructions adjust `n_translated_instrs`
  for multi-instruction combos or early exits ("nothing" instruction).
  After the loop: idle skip-ahead (§7.6), PC resync from `next_ic`,
  MIPS COUNT update (unless it follows the host's clock, §7.6),
  `cpu->ninstrs += n`. PPC's DEC and time base are updated after that.
- Branches within a page jump `next_ic` directly; cross-page branches go
  through `PC_TO_POINTERS`. Delay slots are handled per arch
  (`DYNTRANS_DELAYSLOT`, `end_of_page2`).
- ARM Thumb is interpreted, not translated (`arm_cpu_interpret_thumb_SLOW`).

### Load/store fast path (virtual→host TLB)
- `host_load[]`, `host_store[]`, `phys_addr[]`, `phys_page[]`,
  `vaddr_to_tlbindex[]` indexed by virtual page; backed by a per-arch
  `vph_tlb_entry[]` array. Loads/stores whose page has a host pointer
  access host memory directly; otherwise they call `cpu->memory_rw()`
  (§6), which may install the page with `update_translation_table()`.
- Pages are installed only for RAM and `DM_DYNTRANS_OK` devices, never for
  normal MMIO. Writable mapping (`host_store`) is withheld for pages that
  contain translated code.

### Invalidation
- `cpu->invalidate_translation_caches(cpu, addr, flags)`
  (`DYNTRANS_INVALIDATE_TC`, ~1286): drop vph/TLB entries by
  `INVALIDATE_VADDR`, `INVALIDATE_PADDR`, `INVALIDATE_ALL`
  (`INVALIDATE_VADDR_UPPER4` for PPC segment regs);
  `JUST_MARK_AS_NON_WRITABLE` only clears `host_store`.
  Called by arch MMU code on TLB writes, ASID/context changes
  (e.g. MIPS `ENTRYHI` write, `cpu_mips_coproc.c` ~826), segment/BAT
  updates, CMMU changes, and from `memory_device_dyntrans_access()`.
- `cpu->invalidate_code_translation(cpu, addr, flags)`
  (`DYNTRANS_INVALIDATE_TC_CODE`, ~1395): resets translated slots of a
  physical page (using `translations_bitmap` to clear only touched 1/32ths)
  back to `to_be_translated`, or all pages.
- **Self-modifying code:** code pages are mapped read-only in the store
  fast path; a store to one falls into `memory_rw()`, which calls
  `invalidate_code_translation(paddr, INVALIDATE_PADDR)` on any write (and
  when mapping a data page writable). The first new translation on a page
  whose bitmap was cleared re-marks it non-writable
  (`DYNTRANS_TO_BE_TRANSLATED_TAIL`, ~1890).
- MMU code is per arch and machine-specific bits live in CPU code or in
  devices with CPU access (M88K CMMU in `dev_m8820x.c`; MIPS R3000 cache
  isolation hack in `memory_rw.c`; M88K user/supervisor tables via
  `VPH32EXTENDED`).

## 10. Console, debugger, control

- Serial ports attach to consoles via `console_start_slave()` /
  `console_*` (`src/console/console.c`): stdin/stdout or xterm/telnet.
  Framebuffers: `dev_fb.c` → `display.c` → SDL window or VNC (`vnc.c`).
- Debugger (`src/debugger/`): entered on Ctrl-C, breakpoints, fatal errors,
  `-V`. Instruction trace `-i` (disassembly per instruction, slow path),
  register dump `-r`, call-trace `-t`, statistics `-s`.
- Control socket (`debugger/control.c`, `--control unix:…|tcp:…`):
  JSON-lines protocol polled from the main loop; can watch device accesses
  (`control_device_access()` from `memory_rw()`). MCP bridge in
  `debugger/mcp.c`. See `doc/control.html`.
- Logging: `debugmsg(SUBSYS_x, name, VERBOSITY_y, …)` (`core/debugmsg.c`);
  subsystem breakpoints can stop on a message.

## 11. Tests present today

- `make check` → `test/check.sh`: fast tests without assets; also run in CI.
  Runs the unit tests, loader smoke tests on `test/FileLoader_*`, and
  `test/check_delete_calls.sh`.
- `test/unit/`: unit tests, one program per `test_*.c`, with the macros in
  `unit.h`. Only `test_memory_max64.c` so far.
- `test/boot.sh <guest>` / `--all`: headless boot tests through the control
  socket; exits with 77 (skip) if assets are missing. Guest files are in
  `test/guests/` (format in its `README.md`); only `decstation-4.4bsd` so far.
  Not in `make check`. CI runs `--all`, but has no assets, so it only checks
  the harness and the guest files.
- `test/FileLoader_*`: sample binaries per loader/arch (used by `make check`
  and the smoke test in `build.yml`).
- `test/test_*_install.sh` + `.expect`: `expect`-driven NetBSD/OpenBSD
  installs (pmax R3000/R4400, arc, hpcmips, landisk, mvme88k, luna88k
  boot). They need ISOs at hard-coded relative paths (`../../emul/…`),
  run interactively with `time`, and are not wired into make or CI.
- `test/alpha/`: Alpha instruction tests (assembler + Python runner).
- `test/floatingpoint/`: host FP comparison program.
- `test/check_delete_calls.sh`: source lint.

## 12. Gaps relative to `PLAN.md` (observations, not proposals)

- No virtual-time scheduler: time comes from instruction counts (ticks,
  events, CPU counters), the host `SIGALRM` timer, and direct
  `gettimeofday()`/`time()` in devices (§7).
- One global physical address space per machine; devices register directly
  in it; unmapped accesses mostly read 0 without a guest bus error (§6).
- No common device struct, reset, or save/restore; devices reach into CPU
  state in several places (§6).
- Interrupt delivery is checked once per dyntrans chunk (§8).
