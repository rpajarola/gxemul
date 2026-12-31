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
 *  Core terminal screen model (cell grid, attributes, scrollback, dirty
 *  tracking, and personality registry).  Has no SDL or display dependencies.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "misc.h"
#include "term.h"


static const struct term_personality *const personality_list[] = {
	&term_personality_vt220,
	&term_personality_vt220_arc,
	&term_personality_dasher
};

static const struct {
	const char	*name;
	const char	*label;
} theme_info[TERM_THEME_COUNT] = {
	{ "ansi",  "ANSI Color" },
	{ "green", "Green Phosphor" },
	{ "amber", "Amber Phosphor" },
	{ "white", "White Phosphor" }
};


static bool str_ieq(const char *a, const char *b)
{
	while (*a != '\0' && *b != '\0') {
		if (tolower((unsigned char) *a) != tolower((unsigned char) *b))
			return false;
		a++;
		b++;
	}
	return *a == '\0' && *b == '\0';
}


const struct term_personality *term_find_personality(const char *name)
{
	size_t n = sizeof(personality_list) / sizeof(personality_list[0]);

	if (name == NULL || name[0] == '\0')
		return &term_personality_vt220;

	/*  Accept common aliases:  */
	if (str_ieq(name, "vt100") || str_ieq(name, "ansi"))
		return &term_personality_vt220;
	if (str_ieq(name, "arc"))
		return &term_personality_vt220_arc;
	if (str_ieq(name, "d210") || str_ieq(name, "d210-dg") ||
	    str_ieq(name, "dg200") || str_ieq(name, "dg"))
		return &term_personality_dasher;

	for (size_t i = 0; i < n; i++)
		if (str_ieq(name, personality_list[i]->name))
			return personality_list[i];

	return NULL;
}


const struct term_personality *const *term_personalities(int *countp)
{
	if (countp != NULL)
		*countp = (int) (sizeof(personality_list) /
		    sizeof(personality_list[0]));
	return personality_list;
}


enum term_theme term_theme_from_name(const char *name)
{
	if (name == NULL || name[0] == '\0')
		return TERM_THEME_ANSI;
	for (int i = 0; i < TERM_THEME_COUNT; i++)
		if (str_ieq(name, theme_info[i].name))
			return (enum term_theme) i;
	return TERM_THEME_ANSI;
}


const char *term_theme_name(enum term_theme theme)
{
	if ((int) theme < 0 || theme >= TERM_THEME_COUNT)
		return theme_info[TERM_THEME_ANSI].name;
	return theme_info[theme].name;
}


const char *term_theme_label(enum term_theme theme)
{
	if ((int) theme < 0 || theme >= TERM_THEME_COUNT)
		return theme_info[TERM_THEME_ANSI].label;
	return theme_info[theme].label;
}


bool term_parse_size(const char *s, int *colsp, int *rowsp)
{
	char *end1, *end2;
	long cols, rows;

	if (s == NULL || s[0] == '\0' || str_ieq(s, "default")) {
		if (colsp != NULL)
			*colsp = 0;
		if (rowsp != NULL)
			*rowsp = 0;
		return true;
	}

	if (!isdigit((unsigned char) s[0]))
		return false;
	cols = strtol(s, &end1, 10);
	if (end1 == s || (*end1 != 'x' && *end1 != 'X') ||
	    !isdigit((unsigned char) end1[1]))
		return false;
	rows = strtol(end1 + 1, &end2, 10);
	if (end2 == end1 + 1 || *end2 != '\0')
		return false;
	if (cols < 1 || cols > TERM_MAX_COLS ||
	    rows < 1 || rows > TERM_MAX_ROWS)
		return false;

	if (colsp != NULL)
		*colsp = (int) cols;
	if (rowsp != NULL)
		*rowsp = (int) rows;
	return true;
}


struct term_cell term_blank_cell(const struct term_screen *ts)
{
	struct term_cell c;

	c.glyph = ' ';
	c.fg = ts->fg;
	c.bg = ts->bg;
	c.attr = 0;
	return c;
}


static struct term_cell default_blank_cell(void)
{
	struct term_cell c;

	c.glyph = ' ';
	c.fg = TERM_COLOR_DEFAULT_FG;
	c.bg = TERM_COLOR_DEFAULT_BG;
	c.attr = 0;
	return c;
}


static void clear_range(struct term_cell *cells, int start, int end,
	struct term_cell blank)
{
	for (int i = start; i < end; i++)
		cells[i] = blank;
}


void term_mark_dirty(struct term_screen *ts, int c1, int r1, int c2, int r2)
{
	if (c1 < 0)
		c1 = 0;
	if (r1 < 0)
		r1 = 0;
	if (c2 >= ts->cols)
		c2 = ts->cols - 1;
	if (r2 >= ts->rows)
		r2 = ts->rows - 1;
	if (c2 < c1 || r2 < r1)
		return;

	if (!ts->dirty) {
		ts->dirty = true;
		ts->dirty_c1 = c1;
		ts->dirty_r1 = r1;
		ts->dirty_c2 = c2;
		ts->dirty_r2 = r2;
	} else {
		if (c1 < ts->dirty_c1)
			ts->dirty_c1 = c1;
		if (r1 < ts->dirty_r1)
			ts->dirty_r1 = r1;
		if (c2 > ts->dirty_c2)
			ts->dirty_c2 = c2;
		if (r2 > ts->dirty_r2)
			ts->dirty_r2 = r2;
	}
}


void term_mark_all_dirty(struct term_screen *ts)
{
	term_mark_dirty(ts, 0, 0, ts->cols - 1, ts->rows - 1);
}


static void init_default_tabs(struct term_screen *ts)
{
	memset(ts->tab_stops, 0, sizeof(ts->tab_stops));
	for (int c = 8; c < TERM_MAX_COLS; c += 8)
		ts->tab_stops[c] = true;
}


static void push_scrollback_line(struct term_screen *ts,
	const struct term_cell *row_cells)
{
	struct term_sb_line *line;

	if (ts->sb_lines == NULL)
		return;

	line = &ts->sb_lines[ts->sb_head];
	line->cols = ts->cols;
	memcpy(line->cells, row_cells,
	    (size_t) ts->cols * sizeof(struct term_cell));

	ts->sb_head = (ts->sb_head + 1) % TERM_SCROLLBACK_LINES;
	if (ts->sb_count < TERM_SCROLLBACK_LINES)
		ts->sb_count++;

	/*  If the user is viewing history, keep their view anchored unless
	    it hit the buffer limit:  */
	if (ts->view_offset > 0 && ts->view_offset < ts->sb_count)
		ts->view_offset++;
}


static struct term_cell *active_cells(struct term_screen *ts)
{
	return ts->using_alt ? ts->alt_cells : ts->cells;
}


static const struct term_cell *active_cells_const(const struct term_screen *ts)
{
	return ts->using_alt ? ts->alt_cells : ts->cells;
}


struct term_screen *term_screen_new(const struct term_personality *p)
{
	struct term_screen *ts;

	if (p == NULL)
		p = &term_personality_vt220;

	CHECK_ALLOCATION(ts = (struct term_screen *) calloc(1, sizeof(*ts)));
	CHECK_ALLOCATION(ts->sb_lines = (struct term_sb_line *) calloc(
	    TERM_SCROLLBACK_LINES, sizeof(*ts->sb_lines)));

	ts->personality = p;
	ts->cols = p->default_cols > 0 ? p->default_cols : 80;
	ts->rows = p->default_rows > 0 ? p->default_rows : 24;
	if (ts->cols > TERM_MAX_COLS)
		ts->cols = TERM_MAX_COLS;
	if (ts->rows > TERM_MAX_ROWS)
		ts->rows = TERM_MAX_ROWS;

	size_t n = (size_t) ts->cols * (size_t) ts->rows;
	CHECK_ALLOCATION(ts->cells = (struct term_cell *)
	    calloc(n, sizeof(struct term_cell)));
	CHECK_ALLOCATION(ts->alt_cells = (struct term_cell *)
	    calloc(n, sizeof(struct term_cell)));

	if (p->init != NULL)
		ts->pstate = p->init(ts);

	term_screen_reset(ts);
	return ts;
}


void term_screen_free(struct term_screen *ts)
{
	if (ts == NULL)
		return;
	if (ts->personality != NULL && ts->personality->free != NULL)
		ts->personality->free(ts->pstate);
	free(ts->cells);
	free(ts->alt_cells);
	free(ts->sb_lines);
	free(ts);
}


void term_screen_reset(struct term_screen *ts)
{
	struct term_cell blank = default_blank_cell();
	int def_cols = ts->base_cols > 0 ? ts->base_cols :
	    (ts->personality->default_cols > 0 ?
	    ts->personality->default_cols : 80);
	int def_rows = ts->base_rows > 0 ? ts->base_rows :
	    (ts->personality->default_rows > 0 ?
	    ts->personality->default_rows : 24);

	if (ts->cols != def_cols || ts->rows != def_rows)
		term_resize(ts, def_cols, def_rows);

	ts->using_alt = false;
	ts->fg = TERM_COLOR_DEFAULT_FG;
	ts->bg = TERM_COLOR_DEFAULT_BG;
	ts->attr = 0;
	ts->cx = 0;
	ts->cy = 0;
	ts->pending_wrap = false;
	ts->cursor_visible = true;
	ts->origin_mode = false;
	ts->autowrap = true;
	ts->insert_mode = false;
	ts->screen_reverse = false;
	ts->roll_mode = true;
	ts->scroll_top = 0;
	ts->scroll_bottom = ts->rows - 1;
	ts->saved_main.valid = false;
	ts->saved_alt.valid = false;
	ts->view_offset = 0;

	init_default_tabs(ts);

	clear_range(ts->cells, 0, ts->cols * ts->rows, blank);
	clear_range(ts->alt_cells, 0, ts->cols * ts->rows, blank);

	if (ts->personality != NULL && ts->personality->reset != NULL)
		ts->personality->reset(ts, ts->pstate);

	term_mark_all_dirty(ts);
}


void term_screen_set_personality(struct term_screen *ts,
	const struct term_personality *p)
{
	if (ts == NULL || p == NULL || p == ts->personality)
		return;

	if (ts->personality != NULL && ts->personality->free != NULL)
		ts->personality->free(ts->pstate);
	ts->pstate = NULL;
	ts->personality = p;
	if (p->init != NULL)
		ts->pstate = p->init(ts);

	term_screen_reset(ts);
}


void term_screen_set_reply(struct term_screen *ts, term_reply_fn fn, void *ctx)
{
	ts->reply_fn = fn;
	ts->reply_ctx = ctx;
}


void term_reply(struct term_screen *ts, const uint8_t *buf, size_t len)
{
	if (ts->reply_fn != NULL && len > 0)
		ts->reply_fn(ts->reply_ctx, buf, len);
}


void term_screen_put_byte(struct term_screen *ts, uint8_t ch)
{
	if (ts->personality != NULL && ts->personality->put_byte != NULL)
		ts->personality->put_byte(ts, ts->pstate, ch);
}


void term_screen_write(struct term_screen *ts, const uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; i++)
		term_screen_put_byte(ts, buf[i]);
}


size_t term_screen_encode_key(struct term_screen *ts, enum term_key key,
	int mods, uint8_t *out, size_t cap)
{
	if (ts->view_offset > 0) {
		ts->view_offset = 0;
		term_mark_all_dirty(ts);
	}
	if (ts->personality != NULL && ts->personality->encode_key != NULL)
		return ts->personality->encode_key(ts, ts->pstate, key, mods,
		    out, cap);
	return 0;
}


size_t term_screen_encode_char(struct term_screen *ts, int ch, int mods,
	uint8_t *out, size_t cap)
{
	if (ts->view_offset > 0) {
		ts->view_offset = 0;
		term_mark_all_dirty(ts);
	}
	if (ts->personality != NULL && ts->personality->encode_char != NULL)
		return ts->personality->encode_char(ts, ts->pstate, ch, mods,
		    out, cap);
	if (cap >= 1 && ch >= 0 && ch <= 0xff) {
		out[0] = (uint8_t) ch;
		return 1;
	}
	return 0;
}


void term_screen_set_backspace_del(struct term_screen *ts, bool del)
{
	ts->backspace_del = del;
}


bool term_screen_get_backspace_del(const struct term_screen *ts)
{
	return ts->backspace_del;
}


void term_screen_scroll_view(struct term_screen *ts, int delta_lines)
{
	int target = ts->view_offset + delta_lines;

	if (ts->using_alt)
		target = 0;
	if (target < 0)
		target = 0;
	if (target > ts->sb_count)
		target = ts->sb_count;
	if (target != ts->view_offset) {
		ts->view_offset = target;
		term_mark_all_dirty(ts);
	}
}


void term_screen_clear_scrollback(struct term_screen *ts)
{
	ts->sb_head = 0;
	ts->sb_count = 0;
	if (ts->view_offset != 0) {
		ts->view_offset = 0;
		term_mark_all_dirty(ts);
	}
}


struct term_cell term_screen_cell_at(const struct term_screen *ts,
	int col, int row)
{
	if (col < 0 || col >= ts->cols || row < 0 || row >= ts->rows)
		return default_blank_cell();

	if (ts->view_offset > 0 && !ts->using_alt) {
		int virtual_row = row - ts->view_offset;
		if (virtual_row < 0) {
			/*  From scrollback: -1 is most recent pushed line.  */
			int from_end = -virtual_row;
			if (from_end > ts->sb_count)
				return default_blank_cell();
			int idx = (ts->sb_head - from_end +
			    TERM_SCROLLBACK_LINES) % TERM_SCROLLBACK_LINES;
			const struct term_sb_line *line = &ts->sb_lines[idx];
			if (col >= line->cols)
				return default_blank_cell();
			return line->cells[col];
		}
		row = virtual_row;
	}

	return active_cells_const(ts)[row * ts->cols + col];
}


static char glyph_to_ascii(uint16_t glyph)
{
	if (glyph >= 0x20 && glyph < 0x7f)
		return (char) glyph;
	if (glyph >= 0xa0 && glyph <= 0xff)
		return (char) glyph;
	if (glyph >= TERM_GLYPH_DEC_SG_BASE &&
	    glyph < TERM_GLYPH_DEC_SG_BASE + 32) {
		switch (glyph - TERM_GLYPH_DEC_SG_BASE + 0x5f) {
		case 'j': case 'k': case 'l': case 'm':
		case 'n': case 't': case 'u': case 'v': case 'w':
			return '+';
		case 'q': case 'o': case 'p': case 'r': case 's':
			return '-';
		case 'x':
			return '|';
		case 'a':
			return '#';
		default:
			return ' ';
		}
	}
	if (glyph >= TERM_GLYPH_CP437_BASE &&
	    glyph < TERM_GLYPH_CP437_BASE + 48) {
		uint8_t b = (uint8_t) (0xb0 + (glyph - TERM_GLYPH_CP437_BASE));
		switch (b) {
		case 0xb0: case 0xb1: case 0xb2: case 0xdb:
			return '#';
		case 0xb3: case 0xba:
			return '|';
		case 0xc4: case 0xcd:
			return '-';
		default:
			return '+';
		}
	}
	return ' ';
}


size_t term_screen_copy_visible(const struct term_screen *ts,
	char *buf, size_t cap)
{
	size_t out = 0;

	if (buf == NULL || cap == 0)
		return 0;

	for (int r = 0; r < ts->rows; r++) {
		int last = -1;
		for (int c = 0; c < ts->cols; c++) {
			struct term_cell cell = term_screen_cell_at(ts, c, r);
			if (cell.glyph != ' ' && cell.glyph != 0)
				last = c;
		}
		for (int c = 0; c <= last && out + 1 < cap; c++) {
			struct term_cell cell = term_screen_cell_at(ts, c, r);
			buf[out++] = glyph_to_ascii(cell.glyph);
		}
		if (r + 1 < ts->rows && out + 1 < cap)
			buf[out++] = '\n';
	}

	buf[out] = '\0';
	return out;
}


/*  --- Screen editing primitives ---  */

void term_scroll_up(struct term_screen *ts, int n)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);
	int top = ts->scroll_top;
	int bot = ts->scroll_bottom;
	int region_h = bot - top + 1;

	if (n <= 0 || region_h <= 0)
		return;
	if (n > region_h)
		n = region_h;

	if (!ts->using_alt && top == 0 && bot == ts->rows - 1) {
		for (int i = 0; i < n; i++)
			push_scrollback_line(ts, &cells[i * ts->cols]);
	}

	if (n < region_h) {
		memmove(&cells[top * ts->cols],
		    &cells[(top + n) * ts->cols],
		    (size_t) (region_h - n) * (size_t) ts->cols *
		    sizeof(struct term_cell));
	}

	clear_range(cells, (bot - n + 1) * ts->cols, (bot + 1) * ts->cols,
	    blank);
	term_mark_dirty(ts, 0, top, ts->cols - 1, bot);
}


void term_scroll_down(struct term_screen *ts, int n)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);
	int top = ts->scroll_top;
	int bot = ts->scroll_bottom;
	int region_h = bot - top + 1;

	if (n <= 0 || region_h <= 0)
		return;
	if (n > region_h)
		n = region_h;

	if (n < region_h) {
		memmove(&cells[(top + n) * ts->cols],
		    &cells[top * ts->cols],
		    (size_t) (region_h - n) * (size_t) ts->cols *
		    sizeof(struct term_cell));
	}

	clear_range(cells, top * ts->cols, (top + n) * ts->cols, blank);
	term_mark_dirty(ts, 0, top, ts->cols - 1, bot);
}


void term_newline(struct term_screen *ts)
{
	ts->pending_wrap = false;
	if (ts->cy == ts->scroll_bottom) {
		if (ts->roll_mode)
			term_scroll_up(ts, 1);
		else
			ts->cy = ts->scroll_top;
	} else if (ts->cy < ts->rows - 1) {
		ts->cy++;
	}
}


void term_reverse_index(struct term_screen *ts)
{
	ts->pending_wrap = false;
	if (ts->cy == ts->scroll_top)
		term_scroll_down(ts, 1);
	else if (ts->cy > 0)
		ts->cy--;
}


void term_put_glyph(struct term_screen *ts, uint16_t glyph)
{
	struct term_cell *cells = active_cells(ts);

	if (ts->pending_wrap) {
		ts->pending_wrap = false;
		if (ts->autowrap) {
			ts->cx = 0;
			term_newline(ts);
		}
	}

	if (ts->insert_mode && ts->cx < ts->cols - 1) {
		struct term_cell *row = &cells[ts->cy * ts->cols];
		memmove(&row[ts->cx + 1], &row[ts->cx],
		    (size_t) (ts->cols - 1 - ts->cx) *
		    sizeof(struct term_cell));
		term_mark_dirty(ts, ts->cx, ts->cy, ts->cols - 1, ts->cy);
	}

	struct term_cell *c = &cells[ts->cy * ts->cols + ts->cx];
	c->glyph = glyph;
	c->fg = ts->fg;
	c->bg = ts->bg;
	c->attr = ts->attr;
	term_mark_dirty(ts, ts->cx, ts->cy, ts->cx, ts->cy);

	if (ts->cx < ts->cols - 1) {
		ts->cx++;
	} else if (ts->autowrap) {
		ts->pending_wrap = true;
	}
}


void term_move_cursor(struct term_screen *ts, int col, int row)
{
	int min_row = ts->origin_mode ? ts->scroll_top : 0;
	int max_row = ts->origin_mode ? ts->scroll_bottom : ts->rows - 1;

	if (ts->origin_mode)
		row += ts->scroll_top;

	if (col < 0)
		col = 0;
	if (col >= ts->cols)
		col = ts->cols - 1;
	if (row < min_row)
		row = min_row;
	if (row > max_row)
		row = max_row;

	ts->cx = col;
	ts->cy = row;
	ts->pending_wrap = false;
}


void term_move_rel(struct term_screen *ts, int dc, int dr)
{
	int col = ts->cx + dc;
	int row = ts->cy + dr;

	if (col < 0)
		col = 0;
	if (col >= ts->cols)
		col = ts->cols - 1;

	/*  CUU/CUD stay within the scroll region when starting inside it:  */
	int min_row = (ts->cy >= ts->scroll_top &&
	    ts->cy <= ts->scroll_bottom) ? ts->scroll_top : 0;
	int max_row = (ts->cy >= ts->scroll_top &&
	    ts->cy <= ts->scroll_bottom) ? ts->scroll_bottom : ts->rows - 1;
	if (row < min_row)
		row = min_row;
	if (row > max_row)
		row = max_row;

	ts->cx = col;
	ts->cy = row;
	ts->pending_wrap = false;
}


void term_erase_display(struct term_screen *ts, int mode)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);
	int total = ts->cols * ts->rows;
	int pos = ts->cy * ts->cols + ts->cx;

	ts->pending_wrap = false;

	switch (mode) {
	case 0:		/*  cursor to end of screen  */
		clear_range(cells, pos, total, blank);
		term_mark_dirty(ts, 0, ts->cy, ts->cols - 1, ts->rows - 1);
		break;
	case 1:		/*  start of screen to cursor (inclusive)  */
		clear_range(cells, 0, pos + 1, blank);
		term_mark_dirty(ts, 0, 0, ts->cols - 1, ts->cy);
		break;
	case 2:		/*  entire screen  */
		clear_range(cells, 0, total, blank);
		term_mark_all_dirty(ts);
		break;
	case 3:		/*  entire screen + scrollback  */
		clear_range(cells, 0, total, blank);
		term_screen_clear_scrollback(ts);
		term_mark_all_dirty(ts);
		break;
	}
}


void term_erase_line(struct term_screen *ts, int mode)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);
	int row_start = ts->cy * ts->cols;

	ts->pending_wrap = false;

	switch (mode) {
	case 0:		/*  cursor to end of line  */
		clear_range(cells, row_start + ts->cx, row_start + ts->cols,
		    blank);
		term_mark_dirty(ts, ts->cx, ts->cy, ts->cols - 1, ts->cy);
		break;
	case 1:		/*  start of line to cursor (inclusive)  */
		clear_range(cells, row_start, row_start + ts->cx + 1, blank);
		term_mark_dirty(ts, 0, ts->cy, ts->cx, ts->cy);
		break;
	case 2:		/*  entire line  */
		clear_range(cells, row_start, row_start + ts->cols, blank);
		term_mark_dirty(ts, 0, ts->cy, ts->cols - 1, ts->cy);
		break;
	}
}


void term_erase_chars(struct term_screen *ts, int n)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);

	if (n <= 0)
		return;
	if (ts->cx + n > ts->cols)
		n = ts->cols - ts->cx;

	clear_range(cells, ts->cy * ts->cols + ts->cx,
	    ts->cy * ts->cols + ts->cx + n, blank);
	term_mark_dirty(ts, ts->cx, ts->cy, ts->cx + n - 1, ts->cy);
}


void term_insert_lines(struct term_screen *ts, int n)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);

	if (n <= 0 || ts->cy < ts->scroll_top || ts->cy > ts->scroll_bottom)
		return;

	int avail = ts->scroll_bottom - ts->cy + 1;
	if (n > avail)
		n = avail;

	if (n < avail) {
		memmove(&cells[(ts->cy + n) * ts->cols],
		    &cells[ts->cy * ts->cols],
		    (size_t) (avail - n) * (size_t) ts->cols *
		    sizeof(struct term_cell));
	}
	clear_range(cells, ts->cy * ts->cols, (ts->cy + n) * ts->cols, blank);
	ts->cx = 0;
	ts->pending_wrap = false;
	term_mark_dirty(ts, 0, ts->cy, ts->cols - 1, ts->scroll_bottom);
}


void term_delete_lines(struct term_screen *ts, int n)
{
	struct term_cell *cells = active_cells(ts);
	struct term_cell blank = term_blank_cell(ts);

	if (n <= 0 || ts->cy < ts->scroll_top || ts->cy > ts->scroll_bottom)
		return;

	int avail = ts->scroll_bottom - ts->cy + 1;
	if (n > avail)
		n = avail;

	if (n < avail) {
		memmove(&cells[ts->cy * ts->cols],
		    &cells[(ts->cy + n) * ts->cols],
		    (size_t) (avail - n) * (size_t) ts->cols *
		    sizeof(struct term_cell));
	}
	clear_range(cells, (ts->scroll_bottom - n + 1) * ts->cols,
	    (ts->scroll_bottom + 1) * ts->cols, blank);
	ts->cx = 0;
	ts->pending_wrap = false;
	term_mark_dirty(ts, 0, ts->cy, ts->cols - 1, ts->scroll_bottom);
}


void term_insert_chars(struct term_screen *ts, int n)
{
	struct term_cell *row = &active_cells(ts)[ts->cy * ts->cols];
	struct term_cell blank = term_blank_cell(ts);
	int avail = ts->cols - ts->cx;

	if (n <= 0 || avail <= 0)
		return;
	if (n > avail)
		n = avail;

	if (n < avail) {
		memmove(&row[ts->cx + n], &row[ts->cx],
		    (size_t) (avail - n) * sizeof(struct term_cell));
	}
	clear_range(row, ts->cx, ts->cx + n, blank);
	ts->pending_wrap = false;
	term_mark_dirty(ts, ts->cx, ts->cy, ts->cols - 1, ts->cy);
}


void term_delete_chars(struct term_screen *ts, int n)
{
	struct term_cell *row = &active_cells(ts)[ts->cy * ts->cols];
	struct term_cell blank = term_blank_cell(ts);
	int avail = ts->cols - ts->cx;

	if (n <= 0 || avail <= 0)
		return;
	if (n > avail)
		n = avail;

	if (n < avail) {
		memmove(&row[ts->cx], &row[ts->cx + n],
		    (size_t) (avail - n) * sizeof(struct term_cell));
	}
	clear_range(row, ts->cols - n, ts->cols, blank);
	ts->pending_wrap = false;
	term_mark_dirty(ts, ts->cx, ts->cy, ts->cols - 1, ts->cy);
}


void term_resize(struct term_screen *ts, int new_cols, int new_rows)
{
	struct term_cell *new_cells, *new_alt;
	struct term_cell blank = default_blank_cell();

	if (new_cols < 1)
		new_cols = 1;
	if (new_cols > TERM_MAX_COLS)
		new_cols = TERM_MAX_COLS;
	if (new_rows < 1)
		new_rows = 1;
	if (new_rows > TERM_MAX_ROWS)
		new_rows = TERM_MAX_ROWS;

	if (new_cols == ts->cols && new_rows == ts->rows)
		return;

	size_t n = (size_t) new_cols * (size_t) new_rows;
	CHECK_ALLOCATION(new_cells = (struct term_cell *)
	    malloc(n * sizeof(struct term_cell)));
	CHECK_ALLOCATION(new_alt = (struct term_cell *)
	    malloc(n * sizeof(struct term_cell)));
	clear_range(new_cells, 0, (int) n, blank);
	clear_range(new_alt, 0, (int) n, blank);

	int copy_cols = new_cols < ts->cols ? new_cols : ts->cols;
	int copy_rows = new_rows < ts->rows ? new_rows : ts->rows;
	for (int r = 0; r < copy_rows; r++) {
		memcpy(&new_cells[r * new_cols], &ts->cells[r * ts->cols],
		    (size_t) copy_cols * sizeof(struct term_cell));
		memcpy(&new_alt[r * new_cols], &ts->alt_cells[r * ts->cols],
		    (size_t) copy_cols * sizeof(struct term_cell));
	}

	free(ts->cells);
	free(ts->alt_cells);
	ts->cells = new_cells;
	ts->alt_cells = new_alt;
	ts->cols = new_cols;
	ts->rows = new_rows;
	ts->scroll_top = 0;
	ts->scroll_bottom = new_rows - 1;
	if (ts->cx >= new_cols)
		ts->cx = new_cols - 1;
	if (ts->cy >= new_rows)
		ts->cy = new_rows - 1;
	ts->pending_wrap = false;
	ts->resized = true;
	term_mark_all_dirty(ts);
}


void term_use_alt_screen(struct term_screen *ts, bool alt)
{
	if (ts->using_alt == alt)
		return;
	ts->using_alt = alt;
	ts->view_offset = 0;
	if (alt) {
		struct term_cell blank = default_blank_cell();
		clear_range(ts->alt_cells, 0, ts->cols * ts->rows, blank);
	}
	term_mark_all_dirty(ts);
}


void term_save_cursor(struct term_screen *ts)
{
	struct term_saved_cursor *s = ts->using_alt ?
	    &ts->saved_alt : &ts->saved_main;

	s->cx = ts->cx;
	s->cy = ts->cy;
	s->fg = ts->fg;
	s->bg = ts->bg;
	s->attr = ts->attr;
	s->origin_mode = ts->origin_mode;
	s->autowrap = ts->autowrap;
	s->valid = true;
}


void term_restore_cursor(struct term_screen *ts)
{
	struct term_saved_cursor *s = ts->using_alt ?
	    &ts->saved_alt : &ts->saved_main;

	if (!s->valid) {
		ts->cx = 0;
		ts->cy = 0;
		ts->fg = TERM_COLOR_DEFAULT_FG;
		ts->bg = TERM_COLOR_DEFAULT_BG;
		ts->attr = 0;
		ts->origin_mode = false;
		ts->autowrap = true;
		ts->pending_wrap = false;
		return;
	}

	ts->cx = s->cx < ts->cols ? s->cx : ts->cols - 1;
	ts->cy = s->cy < ts->rows ? s->cy : ts->rows - 1;
	ts->fg = s->fg;
	ts->bg = s->bg;
	ts->attr = s->attr;
	ts->origin_mode = s->origin_mode;
	ts->autowrap = s->autowrap;
	ts->pending_wrap = false;
}


void term_tab(struct term_screen *ts)
{
	ts->pending_wrap = false;
	for (int c = ts->cx + 1; c < ts->cols; c++) {
		if (ts->tab_stops[c]) {
			ts->cx = c;
			return;
		}
	}
	ts->cx = ts->cols - 1;
}


void term_set_tab_stop(struct term_screen *ts)
{
	if (ts->cx >= 0 && ts->cx < TERM_MAX_COLS)
		ts->tab_stops[ts->cx] = true;
}


void term_clear_tab_stop(struct term_screen *ts)
{
	if (ts->cx >= 0 && ts->cx < TERM_MAX_COLS)
		ts->tab_stops[ts->cx] = false;
}


void term_clear_all_tab_stops(struct term_screen *ts)
{
	memset(ts->tab_stops, 0, sizeof(ts->tab_stops));
}


void term_set_scroll_region(struct term_screen *ts, int top, int bottom)
{
	if (top < 0)
		top = 0;
	if (bottom >= ts->rows)
		bottom = ts->rows - 1;
	if (top >= bottom)
		return;

	ts->scroll_top = top;
	ts->scroll_bottom = bottom;
	term_move_cursor(ts, 0, 0);
}
