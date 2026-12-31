# Built-in GUI Serial Terminal Emulator (Design Note)

Status: **Approved** (all design decisions settled; see Section 9).

## 1. Motivation

GXemul already has an SDL2 display backend (`src/console/display_sdl.c`), a
menu bar and status line (`src/console/display_menu.c`), and a VNC server
(`src/console/vnc.c`), all built around `struct fb_window`
(`src/console/display.c`). However, machines without an emulated graphics
adapter — or graphics-capable machines running in serial-console mode — open
no window at all:

- **GUI usability gap:** Starting a serial-only machine (MVME181/187/188,
  TP881V, AViiON 4600, XD88/01, TC2000, Jensen in firmware/serial mode,
  DECstation 3100, etc.) from the configuration window (`--ui`,
  `src/console/config_ui.c`) leaves the user with no window, and no access
  to the menu bar (**Send Break**, **DIP Switches**, **Media Load/Eject**,
  **Reset**, **Edit Configuration**, **Screenshots**, **Video Recording**)
  or `--vnc`.
- **Non-VT100 serial terminals:** Relying on the host's terminal emulator
  assumes 7-bit VT100/xterm compatibility. Several classic workstations and
  firmware consoles break that assumption:
  - **Digital ARC Multiboot** (Jensen, Avanti) emits 8-bit DEC C1 controls
    (`0x9b` CSI) mixed with CP437 box-drawing bytes and expects 8-bit CSI
    arrow keys (`\x9bA`..`\x9bD`). Today this uses a lossy `-7` / `--vt100`
    ASCII translation in `src/console/console.c`.
  - **Data General Dasher** (`d210-dg` / `dg200` / `d410`, used by AViiON
    SCM and DG/UX `sysadm`/`vi`) is completely non-ANSI (`^H` = home,
    `^P col row` = cursor position, `^W/^X/^Y/^Z` = arrow keys, `^L` =
    clear, `^K` = erase EOL, `0x1e` extended attributes/function keys).
  - Future machines (Tektronix 4014/410x, HP 264x, ADM-3A, Wyse, Sun
    console) bring additional non-VT100 wire protocols.

Adding a built-in terminal emulator inside `src/console/` solves both
problems at once, with zero new external dependencies and without changing
any UART or machine hardware devices.

---

## 2. Goals and Non-Goals

### Goals
1. Render any serial `console_handle` into a standard `struct fb_window`,
   automatically inheriting the SDL2 window, menu bar, status line,
   screenshots, video recording, and VNC support.
2. Separate the **screen model & pixel renderer** from pluggable **terminal
   personalities** (wire-protocol parser + key encoder + query responder),
   making non-VT100 terminals first-class citizens.
3. Ship initially with:
   - `vt220` (default): full 7-bit and native 8-bit C1 VT100/VT220/ANSI +
     DEC Special Graphics.
   - `vt220-arc` (or ARC mode): VT220 8-bit C1 + CP437 box drawing + 8-bit
     CSI arrow encoding for Jensen/Avanti ARC without lossy translation.
   - `dasher` (Data General Dasher D210/D200 DG mode) for AViiON / DG/UX.
4. Keep headless CLI runs, `test/boot.sh`, `--control`, MCP
   `console_read`/`console_write`, and `--disable-sdl` builds completely
   unaffected.
5. Stay pure C11, BSD/GPLv3-compatible, `-Wall -Wextra -Werror` and
   ASan/UBSan clean, with headless unit tests in `test/unit/` (no SDL needed
   to test parsers, screen operations, or key encoding).
6. Remain compatible with Phase 1 (virtual time & `--deterministic`):
   terminal state transitions and query replies are strictly synchronous
   with guest bytes; only host presentation (blink, SDL present throttling)
   uses host ticks.

### Non-Goals (initial version)
- Full modern xterm (UTF-8 wide/combining chars, 24-bit truecolor, SIXEL,
  ReGIS). Classic 1980s/90s workstations are 7/8-bit single-width.
- Replacing `-x` (telnet) or host stdin/stdout for headless operation.
- Mouse-drag text selection in Milestone 1 (Menu **Copy Screen** and
  **Paste** come first; drag-select can follow cleanly in Milestone 3).

---

## 3. Architecture Overview

All new code lives in `src/console/` and `src/include/term.h`. No emulated
serial controller (`dev_duart`, `dev_scc`, `dev_z8030`, `dev_ns16550`,
`dev_dz`, `dev_tc2000`, etc.) changes, preserving the `AGENTS.md` rule that
devices never depend on UI or CPU internals.

```
Emulated UART (dev_duart, dev_scc, dev_z8030, ...)
        │  console_putchar(handle, ch) / console_readchar(handle)
        ▼
src/console/console.c      console_handle output sink + input FIFO
        │                  (outlog still captures raw bytes for --control/MCP)
        ▼
src/console/term.c         struct term_screen: cell grid, attributes,
        │                  scroll margins, scrollback, cursor, dirty bounds
        ├── struct term_personality (pluggable):
        │     • src/console/term_vt220.c   (VT100/VT220/ANSI + 8-bit C1 + ARC)
        │     • src/console/term_dasher.c  (DG Dasher D210/D200 DG mode)
        │     • (future: term_tek410x.c, term_adm3a.c, term_wyse.c, ...)
        ▼
src/console/term_fb.c      Renders dirty cells into fb_window->pixels using
        │                  Spleen 8x16 + procedural box/DEC Special Graphics;
        │                  translates window keys/paste/scrollback
        ▼
src/console/display.c  ──► display_sdl.c (SDL2 window + menus)
                       ──► vnc.c         (RFB server)
```

### Why render into `struct fb_window`?
- `display_fb_init()` (`src/console/display.c:115`) already owns the
  `0x00RRGGBB` pixel buffer, SDL2 window creation/scaling/HiDPI/menus,
  PNG screenshots (`display_screenshot`), MP4 recording (`display_video_*`),
  and VNC dirty-tile streaming (`vnc_update`).
- It works over `--vnc` even in a `--disable-sdl` build.
- Because the terminal renders into an RGB pixel buffer, future graphics-
  capable serial terminals (such as Tektronix 4014/410x vector overlays)
  can draw directly onto the same `fb_window` without changing the display
  backend.
- `term.c` and every `term_*.c` personality have **zero** SDL or `display.h`
  dependencies, so they compile and run directly in `test/unit/`.

---

## 4. Core Interfaces

### 4.1 Screen Model (`src/include/term.h`, `src/console/term.c`)

```c
/* Cell attributes (bitmask): */
#define TERM_ATTR_BOLD          (1u << 0)
#define TERM_ATTR_DIM           (1u << 1)
#define TERM_ATTR_UNDERLINE     (1u << 2)
#define TERM_ATTR_REVERSE       (1u << 3)
#define TERM_ATTR_BLINK         (1u << 4)
#define TERM_ATTR_INVISIBLE     (1u << 5)

/* Palette indices: 0..15 = standard/bright ANSI colors;
   TERM_COLOR_DEFAULT_FG / BG use the active theme's foreground/background. */
#define TERM_COLOR_DEFAULT_FG   16
#define TERM_COLOR_DEFAULT_BG   17

/* Internal glyph codes:
   0x0020..0x00ff : Latin-1 (rendered from Spleen display_font_8x16)
   0x0100..0x011f : DEC Special Graphics (0x5f..0x7e in G0/G1 line set)
   0x0120..0x014f : CP437 box-drawing & block elements (0xb0..0xdf) */
struct term_cell {
	uint16_t	glyph;
	uint8_t		fg;
	uint8_t		bg;
	uint8_t		attr;
};
```

`struct term_screen` holds:
- Dimensions: `cols`, `rows` (default 80×24; 80×25 for ARC; 132×24 via
  DECCOLM), plus `max_cols` (132) / `max_rows` (50).
- Active buffer `cells[rows * cols]` and optional alternate buffer (for
  VT/xterm `?47`/`?1049`).
- Cursor: `cx`, `cy`, `pending_wrap`, `visible`, `origin_mode`, `autowrap`,
  `insert_mode`, `screen_reverse` (DECSCNM), `saved` cursor/attrs state.
- Scroll region: `scroll_top`, `scroll_bottom` (inclusive, 0-based).
- Tab stops: `bool tab_stops[132]` (initialized every 8 columns).
- Scrollback ring buffer: fixed capacity (e.g. 1000 lines × current width,
  stored as compact line records), `sb_count`, `sb_head`, `view_offset`
  (0 = live bottom).
- Dirty tracking: `dirty` flag + dirty cell rectangle
  (`dirty_c1`, `dirty_r1`, `dirty_c2`, `dirty_r2`), plus `resized` flag
  (e.g. 80 ↔ 132 column switch).
- Reply callback for terminal-to-host responses (DA, DSR, CPR, etc.):
  ```c
  typedef void (*term_reply_fn)(void *ctx, const uint8_t *buf, size_t len);
  ```
- Active personality pointer `const struct term_personality *personality`
  and opaque `void *pstate`.

Helper primitives provided by `term.c` to all personalities:
- `term_put_glyph(ts, glyph)` (handles autowrap, insert mode, dirty marking)
- `term_move_cursor(ts, col, row)` / `term_move_rel(ts, dc, dr)`
- `term_newline(ts)` / `term_reverse_index(ts)` / `term_scroll_up(ts, n)` /
  `term_scroll_down(ts, n)`
- `term_erase_display(ts, mode)` / `term_erase_line(ts, mode)`
- `term_insert_lines(ts, n)` / `term_delete_lines(ts, n)` /
  `term_insert_chars(ts, n)` / `term_delete_chars(ts, n)`
- `term_resize(ts, new_cols, new_rows)`
- `term_reply(ts, buf, len)`
- `term_copy_visible_text(ts, buf, cap)` (for Copy Screen and unit tests)

### 4.2 Personality Interface (`struct term_personality`)

```c
/* Special keys beyond enum display_key (display.h): */
enum term_key {
	TERM_KEY_F1 = 0,	/* .. TERM_KEY_F20 */
	TERM_KEY_UP = 20,
	TERM_KEY_DOWN,
	TERM_KEY_RIGHT,
	TERM_KEY_LEFT,
	TERM_KEY_HOME,
	TERM_KEY_END,
	TERM_KEY_PAGE_UP,
	TERM_KEY_PAGE_DOWN,
	TERM_KEY_INSERT,
	TERM_KEY_DELETE,
	TERM_KEY_BACKSPACE,
	TERM_KEY_RETURN,
	TERM_KEY_TAB,
	TERM_KEY_ESCAPE
};

struct term_personality {
	const char	*name;		/* config/CLI id: "vt220", "dasher" */
	const char	*label;		/* menu label: "DEC VT220" */
	int		default_cols;
	int		default_rows;
	bool		use_8bit_c1;	/* native 8-bit C1 controls */

	void		*(*init)(struct term_screen *ts);
	void		(*reset)(struct term_screen *ts, void *pstate);
	void		(*free)(void *pstate);

	/* Consume one byte emitted by the guest UART: */
	void		(*put_byte)(struct term_screen *ts, void *pstate,
			    uint8_t ch);

	/* Encode a special key or printable/control char to wire bytes
	   sent to the guest UART. Returns number of bytes written to out. */
	size_t		(*encode_key)(struct term_screen *ts, void *pstate,
			    enum term_key key, int mods,
			    uint8_t *out, size_t cap);
	size_t		(*encode_char)(struct term_screen *ts, void *pstate,
			    int ch, int mods,
			    uint8_t *out, size_t cap);
};
```

Personalities are looked up from a small static registry (`term_find_personality(name)`
and `term_personalities(&count)`), so the CLI, `machine.json`, `config_ui.c`,
and the runtime `Terminal` menu all stay automatically in sync.

---

## 5. Initial Terminal Personalities

### 5.1 `vt220` — DEC VT100 / VT220 / ANSI (`src/console/term_vt220.c`)
- Uses a clean DEC VT500-style state machine (`GROUND`, `ESCAPE`,
  `ESC_INTERMEDIATE`, `CSI_ENTRY`, `CSI_PARAM`, `CSI_INTERMEDIATE`,
  `CSI_IGNORE`, `OSC_STRING`, `DCS_IGNORE`), which handles both 7-bit
  (`ESC [`, `ESC O`, `ESC ]`, `ESC P`) and 8-bit C1 (`0x80`–`0x9f`, e.g.
  `0x9b` CSI, `0x8f` SS3, `0x9d` OSC) cleanly without timeouts.
- Control characters: `BEL` (visual bell flash or ignore), `BS`, `HT`,
  `LF`/`VT`/`FF`, `CR`, `SO`/`SI` (G1/G0 shift), `CAN`/`SUB` (abort escape).
- CSI sequences: `CUU`/`CUD`/`CUF`/`CUB`/`CNL`/`CPL`/`CHA`/`CUP`/`HVP`/`VPA`,
  `ED`/`EL`/`ECH`, `IL`/`DL`/`ICH`/`DCH`, `SU`/`SD`, `DECSTBM` (`r`),
  `SGR` (`m`: 0, 1, 2, 4, 5, 7, 8, 22–28, 30–37, 39, 40–47, 49, 90–97,
  100–107), `SM`/`RM` (`h`/`l`), `DECSET`/`DECRST` (`?1` DECCKM, `?3`
  DECCOLM 80/132, `?5` DECSCNM, `?6` DECOM, `?7` DECAWM, `?25` DECTCEM,
  `?47`/`?1049` alt screen), `DA1` (`c` → `ESC [ ? 6 2 ; 1 ; 6 c`),
  `DSR`/`CPR` (`5 n` → `ESC [ 0 n`, `6 n` → `ESC [ row ; col R`).
- ESC sequences: `DECSC`/`DECRC` (`7`/`8`), `IND` (`D`), `NEL` (`E`),
  `HTS` (`H`), `RI` (`M`), `RIS` (`c`), `DECPAM`/`DECPNM` (`=`/`>`),
  G0/G1 charset selection (`( B` ASCII, `( 0` DEC Special Graphics,
  `) B`, `) 0`).
- Key encoding: honors DECCKM (`ESC [` vs `ESC O` for arrows), sends VT220
  editing/F-key sequences (`F1`–`F12`, Home/End/Insert/Delete/PgUp/PgDn),
  and sends `BS` (`0x08`) for Backspace by default (matching `display_sdl.c`
  today), with a `Backspace sends DEL` toggle (`0x7f`) in the `Terminal`
  menu for guests such as OpenVMS or OpenBSD that expect `DEL`.

### 5.2 `vt220-arc` — Digital ARC Multiboot 8-bit (`term_vt220.c` variant)
- Same VT220 core, configured for Digital ARC firmware (Jensen, Avanti):
  - Default size **80×25**.
  - Decodes 8-bit C1 (`0x80`–`0x9f`) natively, and maps `0xb0`–`0xdf` to
    CP437 box-drawing/block glyphs instead of Latin-1.
  - Encodes cursor keys as 8-bit CSI (`0x9b A`..`0x9b D`), matching what
    ARC Multiboot expects (documented in `doc/machine_jensen.html`).
  - Completely eliminates the lossy `-7` / `--vt100` translation when using
    the GUI terminal window.

### 5.3 `dasher` — Data General Dasher D210 / D200 (`src/console/term_dasher.c`)
- Directly targets Data General AViiON 4600 (SCM and DG/UX `TERM=d210-dg` /
  `dg200`).
- Wire protocol (verified from the `d210-dg` / `dg200` terminfo entries;
  to be cross-checked against the DG Dasher D210/D211 User's Manual during
  implementation):
  - `0x07` (`^G`): Bell
  - `0x08` (`^H`): Cursor Home (0, 0)
  - `0x0a` (`^J`): Newline (LF + CR in DG mode, `nel=\n`)
  - `0x0b` (`^K`): Erase to end of line
  - `0x0c` (`^L`): Clear screen & home
  - `0x0d` (`^M`): Carriage return
  - `0x0e` / `0x0f` (`^N` / `^O`): Blink on / off
  - `0x10 col row` (`^P`): Direct cursor addressing (`col` = byte & 0x7f,
    `row` = byte & 0x7f, 0-based)
  - `0x14` / `0x15` (`^T` / `^U`): Underline on / off
  - `0x17` (`^W`): Cursor up
  - `0x18` (`^X`): Cursor right
  - `0x19` (`^Y`): Cursor left
  - `0x1a` (`^Z`): Cursor down
  - `0x1c` / `0x1d` (`^\` / `^]`): Dim on / off
  - `0x1e` (`^^`) extended commands:
    - `^^D` / `^^E`: Reverse video on / off
    - `^^FF`: Erase to end of screen
    - `^^C`: Model / ID query (if requested by host; verify exact reply
      bytes against the D210 manual before enabling)
- Key encoding:
  - Arrows: Up `^W`, Down `^Z`, Right `^X`, Left `^Y`
  - Home: `^H`; Clear/Delete: `^L` / `0x7f`
  - Function keys F1–F10: `^^q`..`^^z` (`0x1e` + `'q'`..`'z'`),
    F11–F14: `^^{`..`^^~`, F15: `^^p`

### 5.4 Future Personalities (extension path)
Because every personality implements the same 6-function vtable, adding
future terminals requires one self-contained `src/console/term_<name>.c`
file and one entry in the registry:
- `d410-ansi`: DG Dasher D410 ANSI/8-bit mode (`\233` CSI + `\233001z`
  function keys).
- `tek410x` / `tek4014`: Tektronix serial graphics terminal for XD88/UTekV
  (alpha mode on `term_screen`, plus an optional vector canvas callback onto
  the `fb_window` pixel buffer).
- `adm3a`, `wyse50`, `hp264x`, `sun`: for upcoming Phase 5 machines.

---

## 6. Integration with Existing Subsystems

### 6.1 Console Layer (`src/include/console.h`, `src/console/console.c`)
Add a minimal output-sink hook on `struct console_handle`:

```c
typedef void (*console_output_fn)(void *ctx, int ch);

void console_set_output_sink(int handle, console_output_fn fn, void *ctx,
	bool suppress_stdout);
```

In `console_putchar_raw()` (`src/console/console.c:1012`):
1. Always append to `outlog` when `outlog_enabled` (so `--control`, MCP
   `console_read`, and `test/boot.sh` are unaffected).
2. If `chp->output_sink != NULL`, call `chp->output_sink(chp->output_sink_ctx, ch)`.
3. Write to `stdout` (or `telnet_output` if `using_telnet`) unless
   `chp->suppress_stdout` is set.

Notice that when a terminal window is attached to a handle, `chp->vt100`
(the 7-bit translation hack) is **not** applied to bytes going to/from the
terminal emulator — the terminal emulator receives the raw UART byte stream
directly. (If telnet `-x` is *also* enabled on the same handle, telnet keeps
its existing behavior.)

### 6.2 Display & Input Layer (`display.h`, `display.c`, `display_sdl.c`, `vnc.c`)

Extend `struct fb_window` (`src/include/display.h`) with three small fields:

```c
	bool		is_terminal;	/* no relative mouse grab; terminal input */
	int		console_handle;	/* -1 = machine->main_console_handle */
	struct term_fb	*term;		/* non-NULL when is_terminal is true */
```

Small, localized changes in the display layer:
1. **No mouse grab (`display_sdl.c`):** In `SDL_MOUSEBUTTONDOWN` /
   `SDL_MOUSEBUTTONUP`, if `win->is_terminal` is true, clicks only interact
   with the menu bar and focus the window — they never call `grab(win)` or
   `console_mouse_*()`.
2. **Mouse wheel (`display_sdl.c`):** In `SDL_MOUSEWHEEL`, if
   `win->is_terminal`, call `term_fb_scroll(win->term, ev->wheel.y * 3)`.
3. **Keyboard routing (`display_sdl.c`, `display.c`, `vnc.c`):**
   - When `win->is_terminal` is true, `key_down()`, `text_input()`, and
     `display_keysym()` (for VNC) route events to `term_fb_key(win->term, ...)`
     and `term_fb_char(win->term, ...)` instead of `display_key()` /
     `console_key_hold()`.
   - `Shift+PageUp` / `Shift+PageDown` scroll the terminal's scrollback
     buffer locally without sending bytes to the guest.
   - `Ctrl+Shift+V` (or `Cmd+V` on macOS) pastes clipboard text via
     `SDL_GetClipboardText()`; `Ctrl+Shift+C` (or `Cmd+C`) copies the
     visible screen.
   - `console_key_hold()` / `CONSOLE_KEY_UP` are never emitted for terminal
     windows (those are only for graphics keyboards such as LK201).
4. **Periodic refresh & paste pacing (`display.c`):**
   - `display_check_event()` calls `term_fb_tick(win->term)` for each
     terminal window, which:
     - toggles the cursor blink every ~500 ms (host ticks via
       `display_ticks()`),
     - drains any queued clipboard paste buffer into
       `console_makeavail(handle, ...)` while respecting
       `console_input_room(handle)` and a small per-tick byte cap (e.g.
       4–8 bytes per display poll) so slow/small-FIFO firmware (such as
       DEC 3000 SRM's 16-byte buffer or XD88 SCC) does not drop pasted
       characters,
     - repaints dirty cells into `win->pixels` and calls `display_update()`
       and `display_flush()`.
5. **Menu bar (`display_menu.c`):**
   - When `m` has at least one terminal window, add a **Terminal** submenu
     to the menu bar (between `View` and `Media`):
     - `Paste` (calls `term_fb_paste()` using SDL clipboard)
     - `Copy Screen`
     - `Clear Scrollback`
     - `Reset Terminal`
     - `Backspace sends DEL` (check item; default unchecked = `BS` `0x08`,
       matching `display_sdl.c`)
     - Separator
     - `Personality` submenu (check items for each registered personality)
     - `Theme` submenu (`ANSI Color`, `Green Phosphor`, `Amber Phosphor`,
       `White Phosphor`)
   - Existing `Machine` menu items (`Save Screenshot`, `Record Video`,
     `Enter Debugger`, `Send Break`, board actions like `DIP Switches`,
     `Reset`, `Edit Configuration...`, `Quit`) and `Media` menu items work
     immediately with zero changes.

### 6.3 Fonts, Glyphs, and Themes (`src/console/term_fb.c`)

- **Cell size:** 8×16 pixels (640×384 for 80×24, 640×400 for 80×25,
  1056×384 for 132×24). This matches VGA text mode (`dev_vga.c`, 640×400),
  keeps VNC/PNG captures compact, and scales cleanly at 200% (1280×768)
  under `display_sdl.c`'s "Fit the Screen" nearest-neighbor zoom.
- **Font license safety:**
  - `0x20`–`0xff`: Spleen 8×16 from `src/console/display_font.h`
    (2-clause BSD, already in tree).
  - DEC Special Graphics (`0x0100`–`0x011f`) and CP437 box/block characters
    (`0x0120`–`0x014f`): drawn procedurally into the 8×16 cell in
    `term_fb.c` (clean-room geometric lines/shading, ~60 lines of C),
    avoiding the 4-clause BSD advertising clause in
    `src/devices/fonts/vt220l.816`.
- **Bold & underline:** Bold either brightens palette indices 0–7 → 8–15
  (in ANSI theme) or uses a brighter phosphor shade + optional 1-pixel
  horizontal overstrike; dim halves intensity; underline draws row 14;
  reverse swaps fg/bg; blink toggles visibility on the ~500 ms blink phase.
- **Themes:**
  - `ansi`: standard 16-color VGA/ANSI palette on `#101014` background,
    `#d8d8d8` default foreground.
  - `green`: P31 green phosphor (`#33ff66` normal, `#88ffaa` bold,
    `#1c8838` dim, `#081408` background).
  - `amber`: P3 amber phosphor (`#ffb000` normal, `#ffd866` bold,
    `#8c5e00` dim, `#140d04` background).
  - `white`: P4 paper-white (`#e6e6e6` normal, `#ffffff` bold, `#808080`
    dim, `#101012` background).

---

## 7. Activation, Configuration, and CLI

Crucially, the terminal window is **decoupled** from `machine->display_md.in_use`
(`"display": { "enabled": true }` / `-X`), because `display_md.in_use`
controls emulated graphics hardware and switches firmware/OS consoles off
the serial port on machines like DECstation, DEC 3000, SGI, Avanti,
LUNA-88K, and NCD88k.

### 7.1 `machine.json` (`src/include/machine_config.h`, `src/core/machine_config.c`)

Extend the existing `"serial"` object (all new fields optional, backwards
compatible):

```json
"serial": {
  "telnet": false,
  "vt100": false,
  "window": false,
  "terminal": "vt220",
  "theme": "ansi"
}
```

- `window` (bool, default `false`): open a GUI terminal window for the
  machine's main serial console.
- `terminal` (string, default `"vt220"`): personality name (`"vt220"`,
  `"vt220-arc"`, `"dasher"`).
- `theme` (string, default `"ansi"`): color theme (`"ansi"`, `"green"`,
  `"amber"`, `"white"`).

### 7.2 CLI Options (`src/core/main.c`)
- `--terminal` or `--terminal=<type>`: enable the terminal window (with the
  given personality, default `vt220`).
- `--terminal-theme=<theme>`: select the color theme.
- `--no-terminal`: suppress automatic terminal window creation (even when
  launched from `--ui`).

### 7.3 Automatic Window Creation from `-X` and `--ui` (`src/core/main.c`, `src/core/emul.c`)
After `machine_setup()` completes in `emul_machine_setup()` (or right before
`emul_run()` in `main.c`), we check whether to open a terminal window for
machine `m`:
- Open a terminal window if:
  1. `display_backend_available() || vnc_active()`, **and**
  2. `!no_terminal`, **and**
  3. Any of:
     - `m->serial_term_window` was explicitly requested (`--terminal` or
       `"serial": { "window": true }`), **or**
     - `m->display_md.in_use` (`-X` or `"display": { "enabled": true }`) is
       set and `m->display_md.n_fb_windows == 0` (so specifying graphics on
       a serial-only machine opens a graphical terminal window), **or**
     - GXemul was started from the GUI launcher (`want_ui`) and
       `m->display_md.n_fb_windows == 0`.
- When a machine *has* graphics hardware (DECstation, DEC 3000, SGI, Jensen
  with QVision, Avanti with TGA, LUNA-88K, NCD88k) and `-X` is passed,
  `machine_setup()` creates the hardware framebuffer first so
  `n_fb_windows > 0` and only the graphics window opens — unless `--terminal`
  or `"serial": { "window": true }` is *also* set, in which case both windows
  open.
- When `--vnc` is specified, `main.c`'s check (`any_display`, line 1179)
  also accepts machines with `m->serial_term_window` enabled, so
  `gxemul --terminal --vnc tcp:5900 ...` (or `-X --vnc ...` on a serial-only
  machine) works over VNC.
- **Presets (`src/core/machine_presets.c`):** serial-only presets keep
  `"window": false` (so CLI runs stay in the user's host terminal while
  `--ui` and `-X` auto-open the terminal window), and set `"terminal"` to
  the machine's native serial terminal type (e.g., `"vt220-arc"` for Jensen,
  `"dasher"` for AViiON 4600, `"vt220"` for MVME181/187/188, TP881V,
  XD88/01, TC2000, DECstation 3100, Avanti).
- **Headless / test guarantee:** Verified against `test/boot.sh` and
  `test/check.sh` — no boot test passes `-X` or `"display": { "enabled": true }`
  (in fact `test/boot.sh` explicitly refuses both). Running `gxemul` from the
  CLI without `-X`, `--ui`, `--terminal`, or `"serial": { "window": true }`
  never opens a terminal window. `test/boot.sh` and CI remain 100% headless.

### 7.4 Host Stdin / Stdout Policy
When a terminal window is attached to `m->main_console_handle`:
- **Stdout:** suppressed by default (`suppress_stdout = true`) so escape
  sequences (especially non-VT100 Dasher or 8-bit ARC bytes!) do not corrupt
  the user's host terminal. `outlog` still records every byte for
  `--control` / MCP.
- **Stdin:** if GXemul was launched interactively from a host tty, host
  termios + `SIGINT` (Ctrl-C to enter the debugger) continue to work; host
  stdin bytes can still feed the console (or be ignored when `want_ui` /
  not a tty). When launched as a desktop app (no tty), `console_init_main()`
  does not touch stdin/stdout at all.

### 7.5 Configuration UI (`src/console/config_ui.c`)
Under the **Display & Serial** section (near `config_ui.c:2405`), add:
- Checkbox: `Show serial console in a window` (`c->serial_window`)
- Dropdown: `Terminal type` (`VT220`, `VT220 (ARC 8-bit)`, `DG Dasher D210`)
- Dropdown: `Terminal theme` (`ANSI Color`, `Green Phosphor`,
  `Amber Phosphor`, `White Phosphor`)

---

## 8. Phased Implementation Plan

### Milestone 1 — Core terminal, VT220 + ARC, `fb_window` integration, CLI & JSON
- **New files:** `src/include/term.h`, `src/console/term.c`,
  `src/console/term_vt220.c`, `src/console/term_fb.c`,
  `test/unit/test_term_vt220.c`.
- **Modified files:** `src/console/Makefile.skel`, `src/include/console.h`,
  `src/console/console.c`, `src/include/display.h`, `src/console/display.c`,
  `src/console/display_sdl.c`, `src/console/vnc.c`,
  `src/include/machine.h`, `src/include/machine_config.h`,
  `src/core/machine_config.c`, `src/core/main.c`, `src/core/emul.c`.
- **Verification:**
  - Unit tests (`make check`, normal + ASan/UBSan): cursor motion, wrapping,
    scrolling, DECSTBM scroll regions, SGR attributes, DEC Special Graphics,
    7-bit and 8-bit C1 sequences, ARC CP437 glyphs, DA/DSR replies, key
    encoding (normal + DECCKM + ARC 8-bit), scrollback, and resize
    (80 ↔ 132).
  - Manual SDL2 + VNC smoke tests on serial-only guests (e.g. MVME187,
    Jensen ARC with `vt220-arc`, XD88/01).
  - Full `test/boot.sh --all` unchanged and green.

### Milestone 2 — DG Dasher personality, Terminal menu, Paste, and Config UI
- **New files:** `src/console/term_dasher.c`,
  `test/unit/test_term_dasher.c`.
- **Modified files:** `src/console/Makefile.skel`, `src/console/term.c`,
  `src/console/display_menu.c`, `src/console/display_sdl.c`,
  `src/console/config_ui.c`, `doc/configfiles.html`, `HISTORY`.
- **Verification:**
  - Unit tests covering all Dasher D210/D200 control codes, `^P` addressing,
    attributes, `^^` sequences, and key encodings.
  - Live test with AViiON 4600 running DG/UX 5.4R3.00 (`TERM=d210-dg`,
    `sysadm` and `vi`), plus paced clipboard paste on DEC 3000 SRM and
    XD88/01.

### Milestone 3 — Polish & Future Personalities (follow-up tasks)
- Mouse-drag text selection & copy in `display_sdl.c` / `term_fb.c`.
- Optional multi-console windows (opening a terminal window for secondary
  serial ports when `-x` is not used).
- Additional personalities (`d410-ansi`, `tek410x`/`tek4014` with vector
  drawing onto `fb_window->pixels`, `adm3a`, `wyse50`, `hp264x`, `sun`).
- Optional HiDPI 16×32 font rendering for crisp native 2× text.

---

## 9. Decisions (Resolved)

1. **First non-VT100 personality:** **DG Dasher (`d210-dg`, `"dasher"`)**
   for AViiON 4600, alongside `vt220` and `vt220-arc`.
2. **Auto-open policy:** Auto-open whenever `-X` (`display.enabled`) or
   `--ui` is used and the machine created no hardware framebuffer
   (`n_fb_windows == 0`), plus whenever `--terminal` or
   `"serial": { "window": true }` is explicitly set (unless `--no-terminal`).
   Confirmed not to affect any existing tests (`test/boot.sh` and
   `test/check.sh` never pass `-X` or `"display": { "enabled": true }`).
3. **Presets:** Keep `"window": false` in serial-only presets (relying on
   `-X` and `--ui` auto-open) and set `"terminal"` per machine (`"vt220-arc"`
   for Jensen, `"dasher"` for AViiON 4600, `"vt220"` for the remaining
   serial-console machines).
4. **VT220 Backspace key:** Default to `BS` (`0x08`), matching
   `display_sdl.c`, with a `Backspace sends DEL` (`0x7f`) check toggle in
   the `Terminal` menu.
