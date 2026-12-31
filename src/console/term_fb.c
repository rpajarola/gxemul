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
 *  Framebuffer bridge for the built-in serial terminal emulator.
 *
 *  Renders a struct term_screen into a struct fb_window (display.c) using
 *  the 8x16 Spleen bitmap font (display_font.h) plus clean-room procedural
 *  DEC Special Graphics and CP437 box-drawing glyphs.  Handles cursor blink,
 *  color/phosphor themes, paced clipboard paste, and console I/O routing.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console.h"
#include "display.h"
#include "display_font.h"
#include "machine.h"
#include "misc.h"
#include "term.h"


#define	CELL_W			8
#define	CELL_H			16
#define	BLINK_INTERVAL_MS	500
#define	PASTE_BYTES_PER_TICK	8


/*  Standard 16-color ANSI palette (0x00RRGGBB):  */
static const uint32_t ansi_palette[16] = {
	0x000000, 0xaa0000, 0x00aa00, 0xaa5500,
	0x0000aa, 0xaa00aa, 0x00aaaa, 0xaaaaaa,
	0x555555, 0xff5555, 0x55ff55, 0xffff55,
	0x5555ff, 0xff55ff, 0x55ffff, 0xffffff
};

struct theme_colors {
	uint32_t	bg;
	uint32_t	fg;
	uint32_t	fg_bold;
	uint32_t	fg_dim;
	bool		use_ansi_colors;
};

static const struct theme_colors theme_palettes[TERM_THEME_COUNT] = {
	[TERM_THEME_ANSI]  = { 0x101014, 0xd8d8d8, 0xffffff, 0x808080, true },
	[TERM_THEME_GREEN] = { 0x081408, 0x33ff66, 0x88ffaa, 0x1c8838, false },
	[TERM_THEME_AMBER] = { 0x140d04, 0xffb000, 0xffd866, 0x8c5e00, false },
	[TERM_THEME_WHITE] = { 0x101012, 0xe6e6e6, 0xffffff, 0x808080, false }
};

struct term_fb {
	struct machine		*machine;
	int			console_handle;
	struct fb_window	*win;
	struct term_screen	*ts;
	enum term_theme		theme;

	/*  Cursor blink & previous drawn position:  */
	bool			blink_on;
	uint32_t		last_blink_ms;
	int			prev_cx;
	int			prev_cy;
	bool			prev_cursor_drawn;

	/*  Paced clipboard paste queue:  */
	char			*paste_buf;
	size_t			paste_len;
	size_t			paste_pos;
};


/*  Bit flags for CP437 box-drawing lines (0xb3..0xda):  */
#define	BX_U1	(1u << 0)
#define	BX_U2	(1u << 1)
#define	BX_D1	(1u << 2)
#define	BX_D2	(1u << 3)
#define	BX_L1	(1u << 4)
#define	BX_L2	(1u << 5)
#define	BX_R1	(1u << 6)
#define	BX_R2	(1u << 7)

static const uint8_t cp437_box[0xda - 0xb3 + 1] = {
	[0xb3 - 0xb3] = BX_U1 | BX_D1,
	[0xb4 - 0xb3] = BX_U1 | BX_D1 | BX_L1,
	[0xb5 - 0xb3] = BX_U1 | BX_D1 | BX_L2,
	[0xb6 - 0xb3] = BX_U2 | BX_D2 | BX_L1,
	[0xb7 - 0xb3] = BX_D2 | BX_L1,
	[0xb8 - 0xb3] = BX_D1 | BX_L2,
	[0xb9 - 0xb3] = BX_U2 | BX_D2 | BX_L2,
	[0xba - 0xb3] = BX_U2 | BX_D2,
	[0xbb - 0xb3] = BX_D2 | BX_L2,
	[0xbc - 0xb3] = BX_U2 | BX_L2,
	[0xbd - 0xb3] = BX_U2 | BX_L1,
	[0xbe - 0xb3] = BX_U1 | BX_L2,
	[0xbf - 0xb3] = BX_D1 | BX_L1,
	[0xc0 - 0xb3] = BX_U1 | BX_R1,
	[0xc1 - 0xb3] = BX_U1 | BX_L1 | BX_R1,
	[0xc2 - 0xb3] = BX_D1 | BX_L1 | BX_R1,
	[0xc3 - 0xb3] = BX_U1 | BX_D1 | BX_R1,
	[0xc4 - 0xb3] = BX_L1 | BX_R1,
	[0xc5 - 0xb3] = BX_U1 | BX_D1 | BX_L1 | BX_R1,
	[0xc6 - 0xb3] = BX_U1 | BX_D1 | BX_R2,
	[0xc7 - 0xb3] = BX_U2 | BX_D2 | BX_R1,
	[0xc8 - 0xb3] = BX_U2 | BX_R2,
	[0xc9 - 0xb3] = BX_D2 | BX_R2,
	[0xca - 0xb3] = BX_U2 | BX_L2 | BX_R2,
	[0xcb - 0xb3] = BX_D2 | BX_L2 | BX_R2,
	[0xcc - 0xb3] = BX_U2 | BX_D2 | BX_R2,
	[0xcd - 0xb3] = BX_L2 | BX_R2,
	[0xce - 0xb3] = BX_U2 | BX_D2 | BX_L2 | BX_R2,
	[0xcf - 0xb3] = BX_U1 | BX_L2 | BX_R2,
	[0xd0 - 0xb3] = BX_U2 | BX_L1 | BX_R1,
	[0xd1 - 0xb3] = BX_D1 | BX_L2 | BX_R2,
	[0xd2 - 0xb3] = BX_D2 | BX_L1 | BX_R1,
	[0xd3 - 0xb3] = BX_U2 | BX_R1,
	[0xd4 - 0xb3] = BX_U1 | BX_R2,
	[0xd5 - 0xb3] = BX_D1 | BX_R2,
	[0xd6 - 0xb3] = BX_D2 | BX_R1,
	[0xd7 - 0xb3] = BX_U2 | BX_D2 | BX_L1 | BX_R1,
	[0xd8 - 0xb3] = BX_U1 | BX_D1 | BX_L2 | BX_R2,
	[0xd9 - 0xb3] = BX_U1 | BX_L1,
	[0xda - 0xb3] = BX_D1 | BX_R1
};


static void build_box_glyph(uint8_t mask, uint8_t rows[CELL_H])
{
	memset(rows, 0, CELL_H);

	/*  Center columns: single = col 3 (0x10), double = cols 2 & 4 (0x28).
	    Center rows: single = row 7, double = rows 6 & 8.  */
	if (mask & BX_U1) {
		for (int y = 0; y <= 7; y++)
			rows[y] |= 0x10;
	}
	if (mask & BX_U2) {
		for (int y = 0; y <= 6; y++)
			rows[y] |= 0x28;
		if (!(mask & (BX_L2 | BX_R2)))
			rows[7] |= 0x28;
		if ((mask & BX_R2) && !(mask & BX_L2)) {
			rows[7] |= 0x20;
			rows[8] |= 0x20;
		}
		if ((mask & BX_L2) && !(mask & BX_R2)) {
			rows[7] |= 0x08;
			rows[8] |= 0x08;
		}
	}
	if (mask & BX_D1) {
		for (int y = 7; y < CELL_H; y++)
			rows[y] |= 0x10;
	}
	if (mask & BX_D2) {
		if (!(mask & (BX_L2 | BX_R2)))
			rows[7] |= 0x28;
		for (int y = 8; y < CELL_H; y++)
			rows[y] |= 0x28;
		if ((mask & BX_R2) && !(mask & BX_L2)) {
			rows[6] |= 0x20;
			rows[7] |= 0x20;
		}
		if ((mask & BX_L2) && !(mask & BX_R2)) {
			rows[6] |= 0x08;
			rows[7] |= 0x08;
		}
	}
	if (mask & BX_L1) {
		rows[7] |= (mask & BX_U2) || (mask & BX_D2) ? 0xe0 : 0xf0;
	}
	if (mask & BX_L2) {
		uint8_t bits = (mask & BX_U2) || (mask & BX_D2) ? 0xe0 : 0xf0;
		rows[6] |= bits;
		rows[8] |= bits;
		if ((mask & BX_D2) && !(mask & BX_U2))
			rows[6] |= 0x08;
		if ((mask & BX_U2) && !(mask & BX_D2))
			rows[8] |= 0x08;
	}
	if (mask & BX_R1) {
		rows[7] |= (mask & BX_U2) || (mask & BX_D2) ? 0x0f : 0x1f;
	}
	if (mask & BX_R2) {
		uint8_t bits = (mask & BX_U2) || (mask & BX_D2) ? 0x0f : 0x1f;
		rows[6] |= bits;
		rows[8] |= bits;
		if ((mask & BX_D2) && !(mask & BX_U2))
			rows[6] |= 0x20;
		if ((mask & BX_U2) && !(mask & BX_D2))
			rows[8] |= 0x20;
	}
}


static void glyph_bitmap(uint16_t glyph, uint8_t rows[CELL_H])
{
	/*  Silence unused-variable warning on the 16x32 menu font array:  */
	(void) display_font_16x32;

	if (glyph >= DISPLAY_FONT_FIRST && glyph <= DISPLAY_FONT_LAST) {
		memcpy(rows, display_font_8x16[glyph - DISPLAY_FONT_FIRST],
		    CELL_H);
		return;
	}

	memset(rows, 0, CELL_H);

	/*  DEC Special Graphics (0x5f .. 0x7e):  */
	if (glyph >= TERM_GLYPH_DEC_SG_BASE &&
	    glyph < TERM_GLYPH_DEC_SG_BASE + 32) {
		uint8_t c = (uint8_t) (0x5f + (glyph - TERM_GLYPH_DEC_SG_BASE));
		switch (c) {
		case '`':	/*  diamond  */
			rows[5] = 0x10; rows[6] = 0x38; rows[7] = 0x7c;
			rows[8] = 0x38; rows[9] = 0x10;
			return;
		case 'a':	/*  checkerboard  */
			for (int y = 0; y < CELL_H; y++)
				rows[y] = (y & 1) ? 0x55 : 0xaa;
			return;
		case 'f':	/*  degree  */
			memcpy(rows, display_font_8x16[0xb0 - DISPLAY_FONT_FIRST],
			    CELL_H);
			return;
		case 'g':	/*  plus/minus  */
			memcpy(rows, display_font_8x16[0xb1 - DISPLAY_FONT_FIRST],
			    CELL_H);
			return;
		case 'j': build_box_glyph(BX_U1 | BX_L1, rows); return;
		case 'k': build_box_glyph(BX_D1 | BX_L1, rows); return;
		case 'l': build_box_glyph(BX_D1 | BX_R1, rows); return;
		case 'm': build_box_glyph(BX_U1 | BX_R1, rows); return;
		case 'n': build_box_glyph(BX_U1 | BX_D1 | BX_L1 | BX_R1, rows);
			  return;
		case 'o': rows[1] = 0xff; return;
		case 'p': rows[4] = 0xff; return;
		case 'q': rows[7] = 0xff; return;
		case 'r': rows[10] = 0xff; return;
		case 's': rows[14] = 0xff; return;
		case 't': build_box_glyph(BX_U1 | BX_D1 | BX_R1, rows); return;
		case 'u': build_box_glyph(BX_U1 | BX_D1 | BX_L1, rows); return;
		case 'v': build_box_glyph(BX_U1 | BX_L1 | BX_R1, rows); return;
		case 'w': build_box_glyph(BX_D1 | BX_L1 | BX_R1, rows); return;
		case 'x': build_box_glyph(BX_U1 | BX_D1, rows); return;
		case '~':	/*  centered dot  */
			rows[7] = 0x18; rows[8] = 0x18;
			return;
		default:
			return;
		}
	}

	/*  CP437 box drawing & block elements (0xb0 .. 0xdf):  */
	if (glyph >= TERM_GLYPH_CP437_BASE &&
	    glyph < TERM_GLYPH_CP437_BASE + 48) {
		uint8_t b = (uint8_t) (0xb0 + (glyph - TERM_GLYPH_CP437_BASE));
		if (b >= 0xb3 && b <= 0xda) {
			build_box_glyph(cp437_box[b - 0xb3], rows);
			return;
		}
		switch (b) {
		case 0xb0:	/*  light shade  */
			for (int y = 0; y < CELL_H; y++)
				rows[y] = (y & 3) == 0 ? 0x88 :
				    (y & 3) == 2 ? 0x22 : 0x00;
			return;
		case 0xb1:	/*  medium shade  */
			for (int y = 0; y < CELL_H; y++)
				rows[y] = (y & 1) ? 0x55 : 0xaa;
			return;
		case 0xb2:	/*  dark shade  */
			for (int y = 0; y < CELL_H; y++)
				rows[y] = (y & 1) ? 0xdd : 0x77;
			return;
		case 0xdb:	/*  full block  */
			memset(rows, 0xff, CELL_H);
			return;
		case 0xdc:	/*  lower half block  */
			for (int y = CELL_H / 2; y < CELL_H; y++)
				rows[y] = 0xff;
			return;
		case 0xdd:	/*  left half block  */
			memset(rows, 0xf0, CELL_H);
			return;
		case 0xde:	/*  right half block  */
			memset(rows, 0x0f, CELL_H);
			return;
		case 0xdf:	/*  upper half block  */
			for (int y = 0; y < CELL_H / 2; y++)
				rows[y] = 0xff;
			return;
		default:
			return;
		}
	}
}


static uint32_t dim_rgb(uint32_t rgb)
{
	return ((rgb >> 1) & 0x7f7f7f);
}


static void resolve_colors(const struct term_fb *tf, struct term_cell cell,
	bool cursor_here, uint32_t *fgp, uint32_t *bgp)
{
	const struct theme_colors *th = &theme_palettes[tf->theme];
	uint32_t fg, bg;

	if (th->use_ansi_colors) {
		if (cell.fg < 16) {
			uint8_t idx = cell.fg;
			if ((cell.attr & TERM_ATTR_BOLD) && idx < 8)
				idx = (uint8_t) (idx + 8);
			fg = ansi_palette[idx];
		} else {
			fg = (cell.attr & TERM_ATTR_BOLD) ? th->fg_bold :
			    th->fg;
		}
		if (cell.bg < 16)
			bg = ansi_palette[cell.bg];
		else
			bg = th->bg;
		if (cell.attr & TERM_ATTR_DIM)
			fg = dim_rgb(fg);
	} else {
		fg = (cell.attr & TERM_ATTR_BOLD) ? th->fg_bold :
		    (cell.attr & TERM_ATTR_DIM) ? th->fg_dim : th->fg;
		bg = th->bg;
	}

	bool invert = ((cell.attr & TERM_ATTR_REVERSE) != 0) ^
	    tf->ts->screen_reverse ^ cursor_here;
	if (invert) {
		uint32_t tmp = fg;
		fg = bg;
		bg = tmp;
	}

	if ((cell.attr & TERM_ATTR_INVISIBLE) ||
	    ((cell.attr & TERM_ATTR_BLINK) && !tf->blink_on))
		fg = bg;

	*fgp = fg;
	*bgp = bg;
}


static void draw_cell(struct term_fb *tf, int col, int row, bool cursor_here)
{
	struct fb_window *win = tf->win;
	struct term_cell cell = term_screen_cell_at(tf->ts, col, row);
	uint8_t rows[CELL_H];
	uint32_t fg, bg;

	if (win == NULL || col < 0 || row < 0 ||
	    col * CELL_W + CELL_W > win->xsize ||
	    row * CELL_H + CELL_H > win->ysize)
		return;

	resolve_colors(tf, cell, cursor_here, &fg, &bg);
	glyph_bitmap(cell.glyph, rows);

	bool bold_strike = (cell.attr & TERM_ATTR_BOLD) != 0 &&
	    !theme_palettes[tf->theme].use_ansi_colors;
	bool underline = (cell.attr & TERM_ATTR_UNDERLINE) != 0;

	int px0 = col * CELL_W;
	int py0 = row * CELL_H;
	for (int y = 0; y < CELL_H; y++) {
		uint8_t bits = rows[y];
		if (bold_strike)
			bits |= (uint8_t) (bits >> 1);
		if (underline && y == CELL_H - 2)
			bits = 0xff;
		uint32_t *dst = &win->pixels[(py0 + y) * win->xsize + px0];
		for (int x = 0; x < CELL_W; x++)
			dst[x] = (bits & (0x80u >> x)) ? fg : bg;
	}
}


static void term_fb_render(struct term_fb *tf)
{
	struct term_screen *ts = tf->ts;
	struct fb_window *win = tf->win;

	if (win == NULL)
		return;

	if (ts->resized) {
		ts->resized = false;
		int new_w = ts->cols * CELL_W;
		int new_h = ts->rows * CELL_H;
		if (win->xsize != new_w || win->ysize != new_h)
			display_fb_resize(win, new_w, new_h);
		term_mark_all_dirty(ts);
		tf->prev_cursor_drawn = false;
	}

	bool cursor_now = ts->cursor_visible && ts->view_offset == 0 &&
	    tf->blink_on;

	if (tf->prev_cursor_drawn &&
	    (!cursor_now || tf->prev_cx != ts->cx || tf->prev_cy != ts->cy))
		term_mark_dirty(ts, tf->prev_cx, tf->prev_cy,
		    tf->prev_cx, tf->prev_cy);
	if (cursor_now &&
	    (!tf->prev_cursor_drawn || tf->prev_cx != ts->cx ||
	    tf->prev_cy != ts->cy))
		term_mark_dirty(ts, ts->cx, ts->cy, ts->cx, ts->cy);

	if (!ts->dirty)
		return;

	int c1 = ts->dirty_c1;
	int r1 = ts->dirty_r1;
	int c2 = ts->dirty_c2;
	int r2 = ts->dirty_r2;
	ts->dirty = false;

	for (int r = r1; r <= r2; r++) {
		for (int c = c1; c <= c2; c++) {
			bool cur = cursor_now && c == ts->cx && r == ts->cy;
			draw_cell(tf, c, r, cur);
		}
	}

	tf->prev_cursor_drawn = cursor_now;
	tf->prev_cx = ts->cx;
	tf->prev_cy = ts->cy;

	display_update(win, c1 * CELL_W, r1 * CELL_H,
	    (c2 + 1) * CELL_W - 1, (r2 + 1) * CELL_H - 1);
	display_flush(win);
}


static void term_fb_output_cb(void *ctx, int ch)
{
	struct term_fb *tf = (struct term_fb *) ctx;

	term_screen_put_byte(tf->ts, (uint8_t) (ch & 0xff));
}


static void term_fb_send_bytes(struct term_fb *tf, const uint8_t *buf,
	size_t len)
{
	for (size_t i = 0; i < len; i++)
		console_makeavail_direct(tf->console_handle, (char) buf[i]);
}


static void term_fb_reply_cb(void *ctx, const uint8_t *buf, size_t len)
{
	struct term_fb *tf = (struct term_fb *) ctx;

	term_fb_send_bytes(tf, buf, len);
}


static void update_window_title(struct term_fb *tf)
{
	char title[256];
	const char *mname = tf->machine->name != NULL &&
	    tf->machine->name[0] != '\0' ? tf->machine->name :
	    tf->machine->machine_name != NULL ? tf->machine->machine_name :
	    "GXemul";

	snprintf(title, sizeof(title), "%s - %s", mname,
	    tf->ts->personality->label);
	display_set_name(tf->win, title);
}


struct term_fb *term_fb_create(struct machine *m, int console_handle,
	const char *personality_name, const char *theme_name,
	int cols, int rows, bool backspace_del, bool suppress_stdout)
{
	const struct term_personality *p =
	    term_find_personality(personality_name);
	if (p == NULL)
		p = &term_personality_vt220;

	struct term_screen *ts = term_screen_new(p);
	if (cols > 0 && rows > 0) {
		ts->base_cols = cols > TERM_MAX_COLS ? TERM_MAX_COLS : cols;
		ts->base_rows = rows > TERM_MAX_ROWS ? TERM_MAX_ROWS : rows;
		term_resize(ts, ts->base_cols, ts->base_rows);
		ts->resized = false;
	}
	term_screen_set_backspace_del(ts, backspace_del);

	int xsize = ts->cols * CELL_W;
	int ysize = ts->rows * CELL_H;
	char title[256];
	const char *mname = m->name != NULL && m->name[0] != '\0' ? m->name :
	    m->machine_name != NULL ? m->machine_name : "GXemul";

	snprintf(title, sizeof(title), "%s - %s", mname, p->label);

	struct fb_window *win = display_fb_init(xsize, ysize, title, 1, m);
	if (win == NULL) {
		term_screen_free(ts);
		return NULL;
	}

	struct term_fb *tf;
	CHECK_ALLOCATION(tf = (struct term_fb *) calloc(1, sizeof(*tf)));
	tf->machine = m;
	tf->console_handle = console_handle;
	tf->win = win;
	tf->ts = ts;
	tf->theme = term_theme_from_name(theme_name);
	tf->blink_on = true;
	tf->last_blink_ms = display_ticks();

	win->is_terminal = true;
	win->console_handle = console_handle;
	win->term = tf;

	term_screen_set_reply(ts, term_fb_reply_cb, tf);
	console_set_output_sink(console_handle, term_fb_output_cb, tf,
	    suppress_stdout);

	term_fb_render(tf);
	return tf;
}


void term_fb_destroy(struct term_fb *tf)
{
	if (tf == NULL)
		return;
	console_set_output_sink(tf->console_handle, NULL, NULL, false);
	if (tf->win != NULL) {
		tf->win->term = NULL;
		tf->win->is_terminal = false;
	}
	free(tf->paste_buf);
	term_screen_free(tf->ts);
	free(tf);
}


void term_fb_tick(struct term_fb *tf)
{
	if (tf == NULL)
		return;

	/*  Drain paced clipboard paste queue:  */
	if (tf->paste_buf != NULL && tf->paste_pos < tf->paste_len) {
		int sent = 0;
		while (tf->paste_pos < tf->paste_len &&
		    sent < PASTE_BYTES_PER_TICK &&
		    console_input_room(tf->console_handle) > 64) {
			console_makeavail_direct(tf->console_handle,
			    tf->paste_buf[tf->paste_pos++]);
			sent++;
		}
		if (tf->paste_pos >= tf->paste_len) {
			free(tf->paste_buf);
			tf->paste_buf = NULL;
			tf->paste_len = 0;
			tf->paste_pos = 0;
		}
	}

	uint32_t now = display_ticks();
	if ((uint32_t) (now - tf->last_blink_ms) >= BLINK_INTERVAL_MS) {
		tf->last_blink_ms = now;
		tf->blink_on = !tf->blink_on;
		/*  Force repaint if cursor is live or any cell blinks:  */
		term_mark_all_dirty(tf->ts);
	}

	term_fb_render(tf);
}


void term_fb_key(struct term_fb *tf, enum term_key key, int mods)
{
	uint8_t buf[32];
	size_t n;

	if (tf == NULL)
		return;
	n = term_screen_encode_key(tf->ts, key, mods, buf, sizeof(buf));
	if (n > 0)
		term_fb_send_bytes(tf, buf, n);
}


void term_fb_char(struct term_fb *tf, int ch, int mods)
{
	uint8_t buf[16];
	size_t n;

	if (tf == NULL)
		return;
	n = term_screen_encode_char(tf->ts, ch, mods, buf, sizeof(buf));
	if (n > 0)
		term_fb_send_bytes(tf, buf, n);
}


void term_fb_scroll(struct term_fb *tf, int delta_lines)
{
	if (tf == NULL)
		return;
	term_screen_scroll_view(tf->ts, delta_lines);
	term_fb_render(tf);
}


void term_fb_paste(struct term_fb *tf, const char *text)
{
	if (tf == NULL || text == NULL || text[0] == '\0')
		return;

	size_t raw_len = strlen(text);
	char *norm;
	CHECK_ALLOCATION(norm = (char *) malloc(raw_len + 1));

	/*  Normalize CRLF and LF to CR for serial terminals:  */
	size_t out = 0;
	for (size_t i = 0; i < raw_len; i++) {
		char c = text[i];
		if (c == '\r') {
			norm[out++] = '\r';
			if (i + 1 < raw_len && text[i + 1] == '\n')
				i++;
		} else if (c == '\n') {
			norm[out++] = '\r';
		} else {
			norm[out++] = c;
		}
	}

	if (tf->paste_buf != NULL && tf->paste_pos < tf->paste_len) {
		size_t rem = tf->paste_len - tf->paste_pos;
		char *merged;
		CHECK_ALLOCATION(merged = (char *) malloc(rem + out + 1));
		memcpy(merged, tf->paste_buf + tf->paste_pos, rem);
		memcpy(merged + rem, norm, out);
		free(tf->paste_buf);
		free(norm);
		tf->paste_buf = merged;
		tf->paste_len = rem + out;
		tf->paste_pos = 0;
	} else {
		free(tf->paste_buf);
		tf->paste_buf = norm;
		tf->paste_len = out;
		tf->paste_pos = 0;
	}
}


void term_fb_copy_screen(struct term_fb *tf)
{
	if (tf == NULL)
		return;

	size_t cap = (size_t) (tf->ts->cols + 2) * (size_t) tf->ts->rows + 1;
	char *buf;
	CHECK_ALLOCATION(buf = (char *) malloc(cap));
	term_screen_copy_visible(tf->ts, buf, cap);
	display_backend_clipboard_set(buf);
	free(buf);
	display_message(tf->machine, "Copied terminal screen to clipboard");
}


void term_fb_reset(struct term_fb *tf)
{
	if (tf == NULL)
		return;
	term_screen_reset(tf->ts);
	term_fb_render(tf);
}


void term_fb_clear_scrollback(struct term_fb *tf)
{
	if (tf == NULL)
		return;
	term_screen_clear_scrollback(tf->ts);
	term_fb_render(tf);
}


void term_fb_set_personality(struct term_fb *tf,
	const struct term_personality *p)
{
	if (tf == NULL || p == NULL)
		return;
	term_screen_set_personality(tf->ts, p);
	update_window_title(tf);
	term_fb_render(tf);
}


const struct term_personality *term_fb_get_personality(
	const struct term_fb *tf)
{
	return tf != NULL ? tf->ts->personality : NULL;
}


void term_fb_set_size(struct term_fb *tf, int cols, int rows)
{
	if (tf == NULL)
		return;
	if (cols > 0 && rows > 0) {
		tf->ts->base_cols = cols > TERM_MAX_COLS ? TERM_MAX_COLS : cols;
		tf->ts->base_rows = rows > TERM_MAX_ROWS ? TERM_MAX_ROWS : rows;
		term_resize(tf->ts, tf->ts->base_cols, tf->ts->base_rows);
	} else {
		tf->ts->base_cols = 0;
		tf->ts->base_rows = 0;
		term_resize(tf->ts, tf->ts->personality->default_cols,
		    tf->ts->personality->default_rows);
	}
	term_fb_render(tf);
}


void term_fb_get_size(const struct term_fb *tf, int *colsp, int *rowsp)
{
	if (tf == NULL) {
		if (colsp != NULL)
			*colsp = 0;
		if (rowsp != NULL)
			*rowsp = 0;
		return;
	}
	if (colsp != NULL)
		*colsp = tf->ts->cols;
	if (rowsp != NULL)
		*rowsp = tf->ts->rows;
}


void term_fb_set_theme(struct term_fb *tf, enum term_theme theme)
{
	if (tf == NULL || (int) theme < 0 || theme >= TERM_THEME_COUNT)
		return;
	tf->theme = theme;
	term_mark_all_dirty(tf->ts);
	term_fb_render(tf);
}


enum term_theme term_fb_get_theme(const struct term_fb *tf)
{
	return tf != NULL ? tf->theme : TERM_THEME_ANSI;
}


void term_fb_set_backspace_del(struct term_fb *tf, bool del)
{
	if (tf != NULL)
		term_screen_set_backspace_del(tf->ts, del);
}


bool term_fb_get_backspace_del(const struct term_fb *tf)
{
	return tf != NULL && term_screen_get_backspace_del(tf->ts);
}


struct fb_window *term_fb_window(struct term_fb *tf)
{
	return tf != NULL ? tf->win : NULL;
}
