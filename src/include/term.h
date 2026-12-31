#ifndef	TERM_H
#define	TERM_H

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
 *  Built-in serial terminal emulator (see docs/arch/terminal.md).
 *
 *  term.c owns the character cell grid, attributes, scrollback, and dirty
 *  tracking, with zero SDL or display dependencies so it can be unit-tested
 *  headlessly.  Pluggable terminal personalities (term_vt220.c, term_dasher.c,
 *  ...) parse the guest byte stream and encode host keys into wire bytes.
 *  term_fb.c renders a term_screen into a struct fb_window.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct machine;
struct fb_window;
struct term_screen;
struct term_fb;

#define	TERM_MAX_COLS		132
#define	TERM_MAX_ROWS		50
#define	TERM_SCROLLBACK_LINES	1000

/*  Cell attribute flags:  */
#define	TERM_ATTR_BOLD		(1u << 0)
#define	TERM_ATTR_DIM		(1u << 1)
#define	TERM_ATTR_UNDERLINE	(1u << 2)
#define	TERM_ATTR_REVERSE	(1u << 3)
#define	TERM_ATTR_BLINK		(1u << 4)
#define	TERM_ATTR_INVISIBLE	(1u << 5)

/*  Palette color indices (0..15 = ANSI standard/bright colors):  */
#define	TERM_COLOR_DEFAULT_FG	16
#define	TERM_COLOR_DEFAULT_BG	17

/*
 *  Internal glyph codes stored in term_cell.glyph:
 *    0x0020 .. 0x00ff : Latin-1 (rendered from Spleen display_font_8x16)
 *    0x0100 .. 0x011f : DEC Special Graphics (0x5f .. 0x7e in G0/G1 line set)
 *    0x0120 .. 0x014f : CP437 box-drawing and block elements (0xb0 .. 0xdf)
 */
#define	TERM_GLYPH_DEC_SG_BASE	0x0100
#define	TERM_GLYPH_CP437_BASE	0x0120

struct term_cell {
	uint16_t	glyph;
	uint8_t		fg;
	uint8_t		bg;
	uint8_t		attr;
};

/*  Special keys encoded by terminal personalities:  */
enum term_key {
	TERM_KEY_F1 = 0,	/*  .. TERM_KEY_F1 + 19 for F20  */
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

/*  Color / phosphor themes for term_fb.c:  */
enum term_theme {
	TERM_THEME_ANSI = 0,
	TERM_THEME_GREEN,
	TERM_THEME_AMBER,
	TERM_THEME_WHITE,
	TERM_THEME_COUNT
};

/*  Callback invoked when the terminal answers a guest query (DA, DSR, ...):  */
typedef void (*term_reply_fn)(void *ctx, const uint8_t *buf, size_t len);

/*  Pluggable terminal personality:  */
struct term_personality {
	const char	*name;		/*  CLI / JSON id: "vt220", "dasher"  */
	const char	*label;		/*  Menu label: "DEC VT220"  */
	int		default_cols;
	int		default_rows;

	void		*(*init)(struct term_screen *ts);
	void		(*reset)(struct term_screen *ts, void *pstate);
	void		(*free)(void *pstate);

	void		(*put_byte)(struct term_screen *ts, void *pstate,
			    uint8_t ch);
	size_t		(*encode_key)(struct term_screen *ts, void *pstate,
			    enum term_key key, int mods,
			    uint8_t *out, size_t cap);
	size_t		(*encode_char)(struct term_screen *ts, void *pstate,
			    int ch, int mods,
			    uint8_t *out, size_t cap);
};

struct term_saved_cursor {
	int		cx, cy;
	uint8_t		fg, bg, attr;
	bool		origin_mode;
	bool		autowrap;
	bool		valid;
};

struct term_sb_line {
	int		cols;
	struct term_cell cells[TERM_MAX_COLS];
};

struct term_screen {
	int		cols, rows;
	int		base_cols, base_rows;	/*  0 = personality default  */
	struct term_cell *cells;
	struct term_cell *alt_cells;
	bool		using_alt;

	/*  Current pen attributes:  */
	uint8_t		fg, bg, attr;

	/*  Cursor & modes:  */
	int		cx, cy;
	bool		pending_wrap;
	bool		cursor_visible;
	bool		origin_mode;
	bool		autowrap;
	bool		insert_mode;
	bool		screen_reverse;
	bool		roll_mode;	/*  false = wrap to top (Dasher ^S)  */
	bool		backspace_del;	/*  Backspace key sends 0x7f vs 0x08  */

	int		scroll_top;	/*  inclusive, 0-based  */
	int		scroll_bottom;	/*  inclusive, 0-based  */

	bool		tab_stops[TERM_MAX_COLS];

	struct term_saved_cursor saved_main;
	struct term_saved_cursor saved_alt;

	/*  Scrollback ring buffer:  */
	struct term_sb_line *sb_lines;
	int		sb_head;	/*  next write index  */
	int		sb_count;	/*  0 .. TERM_SCROLLBACK_LINES  */
	int		view_offset;	/*  lines scrolled up (0 = live)  */

	/*  Dirty tracking (cell coordinates, inclusive):  */
	bool		dirty;
	int		dirty_c1, dirty_r1, dirty_c2, dirty_r2;
	bool		resized;

	/*  Reply hook (terminal -> guest UART):  */
	term_reply_fn	reply_fn;
	void		*reply_ctx;

	/*  Active personality:  */
	const struct term_personality *personality;
	void		*pstate;
};


/*  Built-in personalities:  */
extern const struct term_personality term_personality_vt220;
extern const struct term_personality term_personality_vt220_arc;
extern const struct term_personality term_personality_dasher;

/*  Registry & themes (term.c):  */
const struct term_personality *term_find_personality(const char *name);
const struct term_personality *const *term_personalities(int *countp);
enum term_theme term_theme_from_name(const char *name);
const char *term_theme_name(enum term_theme theme);
const char *term_theme_label(enum term_theme theme);
bool term_parse_size(const char *s, int *colsp, int *rowsp);

/*  Screen lifecycle & I/O (term.c):  */
struct term_screen *term_screen_new(const struct term_personality *p);
void term_screen_free(struct term_screen *ts);
void term_screen_reset(struct term_screen *ts);
void term_screen_set_personality(struct term_screen *ts,
	const struct term_personality *p);
void term_screen_set_reply(struct term_screen *ts, term_reply_fn fn,
	void *ctx);
void term_screen_put_byte(struct term_screen *ts, uint8_t ch);
void term_screen_write(struct term_screen *ts, const uint8_t *buf, size_t len);
size_t term_screen_encode_key(struct term_screen *ts, enum term_key key,
	int mods, uint8_t *out, size_t cap);
size_t term_screen_encode_char(struct term_screen *ts, int ch, int mods,
	uint8_t *out, size_t cap);
void term_screen_set_backspace_del(struct term_screen *ts, bool del);
bool term_screen_get_backspace_del(const struct term_screen *ts);
void term_screen_scroll_view(struct term_screen *ts, int delta_lines);
void term_screen_clear_scrollback(struct term_screen *ts);
struct term_cell term_screen_cell_at(const struct term_screen *ts,
	int col, int row);
size_t term_screen_copy_visible(const struct term_screen *ts,
	char *buf, size_t cap);

/*  Screen editing helpers for personalities (term.c):  */
struct term_cell term_blank_cell(const struct term_screen *ts);
void term_mark_dirty(struct term_screen *ts, int c1, int r1, int c2, int r2);
void term_mark_all_dirty(struct term_screen *ts);
void term_put_glyph(struct term_screen *ts, uint16_t glyph);
void term_move_cursor(struct term_screen *ts, int col, int row);
void term_move_rel(struct term_screen *ts, int dc, int dr);
void term_newline(struct term_screen *ts);
void term_reverse_index(struct term_screen *ts);
void term_scroll_up(struct term_screen *ts, int n);
void term_scroll_down(struct term_screen *ts, int n);
void term_erase_display(struct term_screen *ts, int mode);
void term_erase_line(struct term_screen *ts, int mode);
void term_erase_chars(struct term_screen *ts, int n);
void term_insert_lines(struct term_screen *ts, int n);
void term_delete_lines(struct term_screen *ts, int n);
void term_insert_chars(struct term_screen *ts, int n);
void term_delete_chars(struct term_screen *ts, int n);
void term_resize(struct term_screen *ts, int new_cols, int new_rows);
void term_use_alt_screen(struct term_screen *ts, bool alt);
void term_save_cursor(struct term_screen *ts);
void term_restore_cursor(struct term_screen *ts);
void term_tab(struct term_screen *ts);
void term_set_tab_stop(struct term_screen *ts);
void term_clear_tab_stop(struct term_screen *ts);
void term_clear_all_tab_stops(struct term_screen *ts);
void term_set_scroll_region(struct term_screen *ts, int top, int bottom);
void term_reply(struct term_screen *ts, const uint8_t *buf, size_t len);

/*  Framebuffer bridge (term_fb.c):  */
struct term_fb *term_fb_create(struct machine *m, int console_handle,
	const char *personality_name, const char *theme_name,
	int cols, int rows, bool backspace_del, bool suppress_stdout);
void term_fb_destroy(struct term_fb *tf);
void term_fb_tick(struct term_fb *tf);
void term_fb_key(struct term_fb *tf, enum term_key key, int mods);
void term_fb_char(struct term_fb *tf, int ch, int mods);
void term_fb_scroll(struct term_fb *tf, int delta_lines);
void term_fb_paste(struct term_fb *tf, const char *text);
void term_fb_copy_screen(struct term_fb *tf);
void term_fb_reset(struct term_fb *tf);
void term_fb_clear_scrollback(struct term_fb *tf);
void term_fb_set_personality(struct term_fb *tf,
	const struct term_personality *p);
const struct term_personality *term_fb_get_personality(
	const struct term_fb *tf);
void term_fb_set_size(struct term_fb *tf, int cols, int rows);
void term_fb_get_size(const struct term_fb *tf, int *colsp, int *rowsp);
void term_fb_set_theme(struct term_fb *tf, enum term_theme theme);
enum term_theme term_fb_get_theme(const struct term_fb *tf);
void term_fb_set_backspace_del(struct term_fb *tf, bool del);
bool term_fb_get_backspace_del(const struct term_fb *tf);
struct fb_window *term_fb_window(struct term_fb *tf);


#endif	/*  TERM_H  */
