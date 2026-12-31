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
 *  DEC VT100 / VT220 / ANSI terminal personality, plus the "vt220-arc"
 *  variant for Digital ARC Multiboot (80x25, native 8-bit DEC C1 controls
 *  with CP437 box-drawing glyphs and 8-bit CSI cursor keys).
 *
 *  Implements a clean VT500-style state machine so 7-bit ESC sequences and
 *  8-bit C1 controls (0x80..0x9f) share the same dispatch paths.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "display.h"
#include "misc.h"
#include "term.h"


#define	VT_MAX_PARAMS		16
#define	VT_MAX_INTERM		4

enum vt_state {
	VT_GROUND = 0,
	VT_ESCAPE,
	VT_ESC_INTERM,
	VT_CSI_ENTRY,
	VT_CSI_PARAM,
	VT_CSI_INTERM,
	VT_CSI_IGNORE,
	VT_OSC_STRING,
	VT_DCS_IGNORE,
	VT_STRING_ESC		/*  ESC inside OSC/DCS waiting for '\'  */
};

enum vt_charset {
	VT_CS_ASCII = 0,
	VT_CS_DEC_SG = 1	/*  DEC Special Graphics (line drawing)  */
};

struct vt_state_data {
	bool		arc_mode;	/*  CP437 0xb0..0xdf + 8-bit keys  */
	enum vt_state	state;
	enum vt_state	string_return;

	int		params[VT_MAX_PARAMS];
	int		n_params;
	bool		param_has_digits;
	uint8_t		private_prefix;	/*  '?', '>', '=', or 0  */
	uint8_t		interm[VT_MAX_INTERM];
	int		n_interm;

	enum vt_charset	g0, g1;
	int		gl;		/*  0 = G0 (SI), 1 = G1 (SO)  */
	enum vt_charset	saved_g0, saved_g1;
	int		saved_gl;

	bool		app_cursor_keys;	/*  DECCKM (?1)  */
	bool		app_keypad;		/*  DECPAM/DECPNM  */
	bool		newline_mode;		/*  LNM (20)  */
};


static void vt_clear_params(struct vt_state_data *v)
{
	v->n_params = 0;
	v->param_has_digits = false;
	v->private_prefix = 0;
	v->n_interm = 0;
	memset(v->params, 0, sizeof(v->params));
}


static int vt_param(const struct vt_state_data *v, int idx, int def)
{
	if (idx >= v->n_params || v->params[idx] == 0)
		return def;
	return v->params[idx];
}


static int vt_param_zero_ok(const struct vt_state_data *v, int idx, int def)
{
	if (idx >= v->n_params)
		return def;
	return v->params[idx];
}


static void *vt_init_common(struct term_screen *ts, bool arc_mode)
{
	struct vt_state_data *v;

	(void) ts;
	CHECK_ALLOCATION(v = (struct vt_state_data *) calloc(1, sizeof(*v)));
	v->arc_mode = arc_mode;
	return v;
}


static void *vt220_init(struct term_screen *ts)
{
	return vt_init_common(ts, false);
}


static void *vt220_arc_init(struct term_screen *ts)
{
	return vt_init_common(ts, true);
}


static void vt_reset(struct term_screen *ts, void *pstate)
{
	struct vt_state_data *v = (struct vt_state_data *) pstate;

	(void) ts;
	v->state = VT_GROUND;
	vt_clear_params(v);
	v->g0 = VT_CS_ASCII;
	v->g1 = VT_CS_ASCII;
	v->gl = 0;
	v->saved_g0 = VT_CS_ASCII;
	v->saved_g1 = VT_CS_ASCII;
	v->saved_gl = 0;
	v->app_cursor_keys = false;
	v->app_keypad = false;
	v->newline_mode = false;
}


static void vt_free(void *pstate)
{
	free(pstate);
}


static void vt_apply_sgr(struct term_screen *ts, const struct vt_state_data *v)
{
	int count = v->n_params;

	if (count == 0) {
		ts->fg = TERM_COLOR_DEFAULT_FG;
		ts->bg = TERM_COLOR_DEFAULT_BG;
		ts->attr = 0;
		return;
	}

	for (int i = 0; i < count; i++) {
		int p = v->params[i];
		switch (p) {
		case 0:
			ts->fg = TERM_COLOR_DEFAULT_FG;
			ts->bg = TERM_COLOR_DEFAULT_BG;
			ts->attr = 0;
			break;
		case 1:
			ts->attr |= TERM_ATTR_BOLD;
			break;
		case 2:
			ts->attr |= TERM_ATTR_DIM;
			break;
		case 4:
			ts->attr |= TERM_ATTR_UNDERLINE;
			break;
		case 5:
		case 6:
			ts->attr |= TERM_ATTR_BLINK;
			break;
		case 7:
			ts->attr |= TERM_ATTR_REVERSE;
			break;
		case 8:
			ts->attr |= TERM_ATTR_INVISIBLE;
			break;
		case 22:
			ts->attr &= (uint8_t) ~(TERM_ATTR_BOLD | TERM_ATTR_DIM);
			break;
		case 24:
			ts->attr &= (uint8_t) ~TERM_ATTR_UNDERLINE;
			break;
		case 25:
			ts->attr &= (uint8_t) ~TERM_ATTR_BLINK;
			break;
		case 27:
			ts->attr &= (uint8_t) ~TERM_ATTR_REVERSE;
			break;
		case 28:
			ts->attr &= (uint8_t) ~TERM_ATTR_INVISIBLE;
			break;
		case 39:
			ts->fg = TERM_COLOR_DEFAULT_FG;
			break;
		case 49:
			ts->bg = TERM_COLOR_DEFAULT_BG;
			break;
		default:
			if (p >= 30 && p <= 37)
				ts->fg = (uint8_t) (p - 30);
			else if (p >= 40 && p <= 47)
				ts->bg = (uint8_t) (p - 40);
			else if (p >= 90 && p <= 97)
				ts->fg = (uint8_t) (p - 90 + 8);
			else if (p >= 100 && p <= 107)
				ts->bg = (uint8_t) (p - 100 + 8);
			break;
		}
	}
}


static void vt_set_dec_mode(struct term_screen *ts, struct vt_state_data *v,
	int mode, bool on)
{
	switch (mode) {
	case 1:		/*  DECCKM: application cursor keys  */
		v->app_cursor_keys = on;
		break;
	case 3:		/*  DECCOLM: 132 / 80 column mode  */
		term_resize(ts, on ? 132 : 80, ts->rows);
		term_erase_display(ts, 2);
		term_move_cursor(ts, 0, 0);
		break;
	case 5:		/*  DECSCNM: reverse video screen  */
		if (ts->screen_reverse != on) {
			ts->screen_reverse = on;
			term_mark_all_dirty(ts);
		}
		break;
	case 6:		/*  DECOM: origin mode  */
		ts->origin_mode = on;
		term_move_cursor(ts, 0, 0);
		break;
	case 7:		/*  DECAWM: autowrap mode  */
		ts->autowrap = on;
		break;
	case 25:	/*  DECTCEM: cursor visibility  */
		if (ts->cursor_visible != on) {
			ts->cursor_visible = on;
			term_mark_dirty(ts, ts->cx, ts->cy, ts->cx, ts->cy);
		}
		break;
	case 47:
	case 1047:
		term_use_alt_screen(ts, on);
		break;
	case 1048:
		if (on)
			term_save_cursor(ts);
		else
			term_restore_cursor(ts);
		break;
	case 1049:
		if (on) {
			term_save_cursor(ts);
			term_use_alt_screen(ts, true);
		} else {
			term_use_alt_screen(ts, false);
			term_restore_cursor(ts);
		}
		break;
	default:
		break;
	}
}


static void vt_set_ansi_mode(struct term_screen *ts, struct vt_state_data *v,
	int mode, bool on)
{
	switch (mode) {
	case 4:		/*  IRM: insert/replace mode  */
		ts->insert_mode = on;
		break;
	case 20:	/*  LNM: automatic newline  */
		v->newline_mode = on;
		break;
	default:
		break;
	}
}


static void vt_dispatch_csi(struct term_screen *ts, struct vt_state_data *v,
	uint8_t final)
{
	if (v->param_has_digits && v->n_params < VT_MAX_PARAMS)
		v->n_params++;

	if (v->private_prefix == '?') {
		if (final == 'h' || final == 'l') {
			for (int i = 0; i < v->n_params; i++)
				vt_set_dec_mode(ts, v, v->params[i],
				    final == 'h');
		}
		return;
	}

	if (v->private_prefix == '>') {
		if (final == 'c') {
			/*  DA2: Secondary Device Attributes (VT220):  */
			static const uint8_t da2[] = "\033[>1;10;0c";
			term_reply(ts, da2, sizeof(da2) - 1);
		}
		return;
	}

	if (v->private_prefix != 0)
		return;

	switch (final) {
	case '@':	/*  ICH: insert blank characters  */
		term_insert_chars(ts, vt_param(v, 0, 1));
		break;
	case 'A':	/*  CUU: cursor up  */
		term_move_rel(ts, 0, -vt_param(v, 0, 1));
		break;
	case 'B':	/*  CUD: cursor down  */
		term_move_rel(ts, 0, vt_param(v, 0, 1));
		break;
	case 'C':	/*  CUF: cursor forward  */
		term_move_rel(ts, vt_param(v, 0, 1), 0);
		break;
	case 'D':	/*  CUB: cursor backward  */
		term_move_rel(ts, -vt_param(v, 0, 1), 0);
		break;
	case 'E':	/*  CNL: cursor next line  */
		term_move_rel(ts, 0, vt_param(v, 0, 1));
		ts->cx = 0;
		break;
	case 'F':	/*  CPL: cursor previous line  */
		term_move_rel(ts, 0, -vt_param(v, 0, 1));
		ts->cx = 0;
		break;
	case 'G':	/*  CHA: cursor horizontal absolute  */
	case '`':	/*  HPA  */
		term_move_cursor(ts, vt_param(v, 0, 1) - 1,
		    ts->origin_mode ? ts->cy - ts->scroll_top : ts->cy);
		break;
	case 'H':	/*  CUP: cursor position  */
	case 'f':	/*  HVP  */
		term_move_cursor(ts, vt_param(v, 1, 1) - 1,
		    vt_param(v, 0, 1) - 1);
		break;
	case 'J':	/*  ED: erase in display  */
		term_erase_display(ts, vt_param_zero_ok(v, 0, 0));
		break;
	case 'K':	/*  EL: erase in line  */
		term_erase_line(ts, vt_param_zero_ok(v, 0, 0));
		break;
	case 'L':	/*  IL: insert lines  */
		term_insert_lines(ts, vt_param(v, 0, 1));
		break;
	case 'M':	/*  DL: remove lines  */
		term_delete_lines(ts, vt_param(v, 0, 1));
		break;
	case 'P':	/*  DCH: remove characters  */
		term_delete_chars(ts, vt_param(v, 0, 1));
		break;
	case 'S':	/*  SU: scroll up  */
		term_scroll_up(ts, vt_param(v, 0, 1));
		break;
	case 'T':	/*  SD: scroll down  */
		term_scroll_down(ts, vt_param(v, 0, 1));
		break;
	case 'X':	/*  ECH: erase characters  */
		term_erase_chars(ts, vt_param(v, 0, 1));
		break;
	case 'c':	/*  DA1: Primary Device Attributes (VT220)  */
		if (vt_param_zero_ok(v, 0, 0) == 0) {
			static const uint8_t da1[] = "\033[?62;1;6c";
			term_reply(ts, da1, sizeof(da1) - 1);
		}
		break;
	case 'd':	/*  VPA: vertical position absolute  */
		term_move_cursor(ts, ts->cx, vt_param(v, 0, 1) - 1);
		break;
	case 'g': {	/*  TBC: tabulation clear  */
		int m = vt_param_zero_ok(v, 0, 0);
		if (m == 0)
			term_clear_tab_stop(ts);
		else if (m == 3)
			term_clear_all_tab_stops(ts);
		break;
	}
	case 'h':
	case 'l':
		for (int i = 0; i < v->n_params; i++)
			vt_set_ansi_mode(ts, v, v->params[i], final == 'h');
		break;
	case 'm':	/*  SGR  */
		vt_apply_sgr(ts, v);
		break;
	case 'n': {	/*  DSR: Device Status Report  */
		int m = vt_param_zero_ok(v, 0, 0);
		if (m == 5) {
			static const uint8_t ok[] = "\033[0n";
			term_reply(ts, ok, sizeof(ok) - 1);
		} else if (m == 6) {
			char reply[32];
			int r = (ts->origin_mode ?
			    ts->cy - ts->scroll_top : ts->cy) + 1;
			int len = snprintf(reply, sizeof(reply),
			    "\033[%d;%dR", r, ts->cx + 1);
			if (len > 0)
				term_reply(ts, (const uint8_t *) reply,
				    (size_t) len);
		}
		break;
	}
	case 'r':	/*  DECSTBM: set top and bottom scroll margins  */
		term_set_scroll_region(ts, vt_param(v, 0, 1) - 1,
		    vt_param(v, 1, ts->rows) - 1);
		break;
	case 's':	/*  SCOSC: save cursor  */
		term_save_cursor(ts);
		break;
	case 'u':	/*  SCORC: restore cursor  */
		term_restore_cursor(ts);
		break;
	default:
		break;
	}
}


static void vt_dispatch_esc(struct term_screen *ts, struct vt_state_data *v,
	uint8_t ch)
{
	if (v->n_interm > 0) {
		uint8_t i0 = v->interm[0];
		if (i0 == '(')
			v->g0 = (ch == '0') ? VT_CS_DEC_SG : VT_CS_ASCII;
		else if (i0 == ')')
			v->g1 = (ch == '0') ? VT_CS_DEC_SG : VT_CS_ASCII;
		else if (i0 == '#' && ch == '8') {
			/*  DECALN: fill screen with 'E'  */
			struct term_cell *cells = ts->using_alt ?
			    ts->alt_cells : ts->cells;
			for (int i = 0; i < ts->cols * ts->rows; i++) {
				cells[i].glyph = 'E';
				cells[i].fg = TERM_COLOR_DEFAULT_FG;
				cells[i].bg = TERM_COLOR_DEFAULT_BG;
				cells[i].attr = 0;
			}
			term_mark_all_dirty(ts);
		}
		return;
	}

	switch (ch) {
	case '7':	/*  DECSC  */
		term_save_cursor(ts);
		v->saved_g0 = v->g0;
		v->saved_g1 = v->g1;
		v->saved_gl = v->gl;
		break;
	case '8':	/*  DECRC  */
		term_restore_cursor(ts);
		v->g0 = v->saved_g0;
		v->g1 = v->saved_g1;
		v->gl = v->saved_gl;
		break;
	case '=':	/*  DECPAM  */
		v->app_keypad = true;
		break;
	case '>':	/*  DECPNM  */
		v->app_keypad = false;
		break;
	case 'D':	/*  IND  */
		term_newline(ts);
		break;
	case 'E':	/*  NEL  */
		ts->cx = 0;
		term_newline(ts);
		break;
	case 'H':	/*  HTS  */
		term_set_tab_stop(ts);
		break;
	case 'M':	/*  RI  */
		term_reverse_index(ts);
		break;
	case 'c':	/*  RIS: full reset  */
		term_screen_reset(ts);
		break;
	default:
		break;
	}
}


static void vt_exec_c0(struct term_screen *ts, struct vt_state_data *v,
	uint8_t ch)
{
	switch (ch) {
	case 0x07:	/*  BEL  */
		break;
	case 0x08:	/*  BS  */
		ts->pending_wrap = false;
		if (ts->cx > 0)
			ts->cx--;
		break;
	case 0x09:	/*  HT  */
		term_tab(ts);
		break;
	case 0x0a:	/*  LF  */
	case 0x0b:	/*  VT  */
	case 0x0c:	/*  FF  */
		if (v->newline_mode)
			ts->cx = 0;
		term_newline(ts);
		break;
	case 0x0d:	/*  CR  */
		ts->cx = 0;
		ts->pending_wrap = false;
		break;
	case 0x0e:	/*  SO: shift out to G1  */
		v->gl = 1;
		break;
	case 0x0f:	/*  SI: shift in to G0  */
		v->gl = 0;
		break;
	default:
		break;
	}
}


static void vt_print_byte(struct term_screen *ts, const struct vt_state_data *v,
	uint8_t ch)
{
	uint16_t glyph = ch;

	if (ch >= 0x5f && ch <= 0x7e) {
		enum vt_charset cs = v->gl ? v->g1 : v->g0;
		if (cs == VT_CS_DEC_SG)
			glyph = (uint16_t) (TERM_GLYPH_DEC_SG_BASE +
			    (ch - 0x5f));
	} else if (v->arc_mode && ch >= 0xb0 && ch <= 0xdf) {
		glyph = (uint16_t) (TERM_GLYPH_CP437_BASE + (ch - 0xb0));
	}

	term_put_glyph(ts, glyph);
}


static void vt_put_byte(struct term_screen *ts, void *pstate, uint8_t ch)
{
	struct vt_state_data *v = (struct vt_state_data *) pstate;

	/*  Anywhere-transitions per DEC VT500 state diagram:  */
	if (ch == 0x18 || ch == 0x1a) {		/*  CAN / SUB  */
		v->state = VT_GROUND;
		return;
	}
	if (ch == 0x1b) {			/*  ESC  */
		if (v->state == VT_OSC_STRING || v->state == VT_DCS_IGNORE) {
			v->string_return = v->state;
			v->state = VT_STRING_ESC;
		} else {
			vt_clear_params(v);
			v->state = VT_ESCAPE;
		}
		return;
	}
	/*  Native 8-bit C1 controls (0x80..0x9f):  */
	if (ch >= 0x80 && ch <= 0x9f) {
		switch (ch) {
		case 0x84:	/*  IND  */
			v->state = VT_GROUND;
			term_newline(ts);
			return;
		case 0x85:	/*  NEL  */
			v->state = VT_GROUND;
			ts->cx = 0;
			term_newline(ts);
			return;
		case 0x88:	/*  HTS  */
			v->state = VT_GROUND;
			term_set_tab_stop(ts);
			return;
		case 0x8d:	/*  RI  */
			v->state = VT_GROUND;
			term_reverse_index(ts);
			return;
		case 0x90:	/*  DCS  */
			v->state = VT_DCS_IGNORE;
			return;
		case 0x9b:	/*  CSI  */
			vt_clear_params(v);
			v->state = VT_CSI_ENTRY;
			return;
		case 0x9c:	/*  ST  */
			v->state = VT_GROUND;
			return;
		case 0x9d:	/*  OSC  */
			v->state = VT_OSC_STRING;
			return;
		default:
			return;
		}
	}

	/*  Inside string states, consume until BEL / ST:  */
	if (v->state == VT_STRING_ESC) {
		if (ch == '\\') {
			v->state = VT_GROUND;
		} else {
			vt_clear_params(v);
			v->state = VT_ESCAPE;
			vt_put_byte(ts, pstate, ch);
		}
		return;
	}
	if (v->state == VT_OSC_STRING) {
		if (ch == 0x07)
			v->state = VT_GROUND;
		return;
	}
	if (v->state == VT_DCS_IGNORE)
		return;

	/*  C0 controls execute in ground, escape, and CSI states:  */
	if (ch < 0x20) {
		vt_exec_c0(ts, v, ch);
		return;
	}
	if (ch == 0x7f)
		return;

	switch (v->state) {
	case VT_GROUND:
		vt_print_byte(ts, v, ch);
		break;

	case VT_ESCAPE:
		if (ch == '[') {
			vt_clear_params(v);
			v->state = VT_CSI_ENTRY;
		} else if (ch == ']') {
			v->state = VT_OSC_STRING;
		} else if (ch == 'P' || ch == '^' || ch == '_') {
			v->state = VT_DCS_IGNORE;
		} else if (ch >= 0x20 && ch <= 0x2f) {
			if (v->n_interm < VT_MAX_INTERM)
				v->interm[v->n_interm++] = ch;
			v->state = VT_ESC_INTERM;
		} else if (ch >= 0x30 && ch <= 0x7e) {
			vt_dispatch_esc(ts, v, ch);
			v->state = VT_GROUND;
		} else {
			v->state = VT_GROUND;
		}
		break;

	case VT_ESC_INTERM:
		if (ch >= 0x20 && ch <= 0x2f) {
			if (v->n_interm < VT_MAX_INTERM)
				v->interm[v->n_interm++] = ch;
		} else if (ch >= 0x30 && ch <= 0x7e) {
			vt_dispatch_esc(ts, v, ch);
			v->state = VT_GROUND;
		} else {
			v->state = VT_GROUND;
		}
		break;

	case VT_CSI_ENTRY:
		if (ch >= 0x3c && ch <= 0x3f) {	/*  < = > ?  */
			v->private_prefix = ch;
			v->state = VT_CSI_PARAM;
		} else if (ch >= '0' && ch <= '9') {
			v->params[0] = ch - '0';
			v->param_has_digits = true;
			v->state = VT_CSI_PARAM;
		} else if (ch == ';') {
			v->params[0] = 0;
			v->n_params = 1;
			v->param_has_digits = true;
			v->state = VT_CSI_PARAM;
		} else if (ch >= 0x20 && ch <= 0x2f) {
			if (v->n_interm < VT_MAX_INTERM)
				v->interm[v->n_interm++] = ch;
			v->state = VT_CSI_INTERM;
		} else if (ch >= 0x40 && ch <= 0x7e) {
			vt_dispatch_csi(ts, v, ch);
			v->state = VT_GROUND;
		} else {
			v->state = VT_CSI_IGNORE;
		}
		break;

	case VT_CSI_PARAM:
		if (ch >= '0' && ch <= '9') {
			if (v->n_params < VT_MAX_PARAMS) {
				int val = v->params[v->n_params];
				if (val < 100000)
					val = val * 10 + (ch - '0');
				v->params[v->n_params] = val;
				v->param_has_digits = true;
			}
		} else if (ch == ';') {
			if (v->n_params < VT_MAX_PARAMS) {
				v->n_params++;
				if (v->n_params < VT_MAX_PARAMS)
					v->params[v->n_params] = 0;
				v->param_has_digits = true;
			}
		} else if (ch >= 0x20 && ch <= 0x2f) {
			if (v->n_interm < VT_MAX_INTERM)
				v->interm[v->n_interm++] = ch;
			v->state = VT_CSI_INTERM;
		} else if (ch >= 0x40 && ch <= 0x7e) {
			vt_dispatch_csi(ts, v, ch);
			v->state = VT_GROUND;
		} else {
			v->state = VT_CSI_IGNORE;
		}
		break;

	case VT_CSI_INTERM:
		if (ch >= 0x20 && ch <= 0x2f) {
			if (v->n_interm < VT_MAX_INTERM)
				v->interm[v->n_interm++] = ch;
		} else if (ch >= 0x40 && ch <= 0x7e) {
			vt_dispatch_csi(ts, v, ch);
			v->state = VT_GROUND;
		} else {
			v->state = VT_CSI_IGNORE;
		}
		break;

	case VT_CSI_IGNORE:
		if (ch >= 0x40 && ch <= 0x7e)
			v->state = VT_GROUND;
		break;

	default:
		v->state = VT_GROUND;
		break;
	}
}


static size_t emit_str(uint8_t *out, size_t cap, const char *s)
{
	size_t len = strlen(s);

	if (len > cap)
		len = cap;
	memcpy(out, s, len);
	return len;
}


static size_t vt_encode_key(struct term_screen *ts, void *pstate,
	enum term_key key, int mods, uint8_t *out, size_t cap)
{
	const struct vt_state_data *v = (const struct vt_state_data *) pstate;
	static const char *const f5_f12[] = {
		"15", "17", "18", "19", "20", "21", "23", "24"
	};
	char seq[16];
	char final = 0;
	const char *n = NULL;

	(void) mods;

	switch (key) {
	case TERM_KEY_RETURN:
		return emit_str(out, cap, v->newline_mode ? "\r\n" : "\r");
	case TERM_KEY_BACKSPACE:
		if (cap < 1)
			return 0;
		out[0] = ts->backspace_del ? 0x7f : 0x08;
		return 1;
	case TERM_KEY_TAB:
		return emit_str(out, cap, "\t");
	case TERM_KEY_ESCAPE:
		return emit_str(out, cap, "\033");
	case TERM_KEY_UP:	final = 'A'; break;
	case TERM_KEY_DOWN:	final = 'B'; break;
	case TERM_KEY_RIGHT:	final = 'C'; break;
	case TERM_KEY_LEFT:	final = 'D'; break;
	case TERM_KEY_HOME:	final = 'H'; break;
	case TERM_KEY_END:	final = 'F'; break;
	case TERM_KEY_INSERT:	n = "2"; final = '~'; break;
	case TERM_KEY_DELETE:	n = "3"; final = '~'; break;
	case TERM_KEY_PAGE_UP:	n = "5"; final = '~'; break;
	case TERM_KEY_PAGE_DOWN: n = "6"; final = '~'; break;
	default:
		if (key >= TERM_KEY_F1 && key < TERM_KEY_F1 + 4) {
			final = (char) ('P' + (key - TERM_KEY_F1));
			snprintf(seq, sizeof(seq), "\033O%c", final);
			return emit_str(out, cap, seq);
		}
		if (key >= TERM_KEY_F1 + 4 && key < TERM_KEY_F1 + 12) {
			n = f5_f12[key - (TERM_KEY_F1 + 4)];
			final = '~';
			break;
		}
		return 0;
	}

	if (v->arc_mode && final >= 'A' && final <= 'D' && n == NULL) {
		/*  Digital ARC Multiboot expects 8-bit CSI cursor keys:  */
		if (cap < 2)
			return 0;
		out[0] = 0x9b;
		out[1] = (uint8_t) final;
		return 2;
	}

	if (n != NULL) {
		snprintf(seq, sizeof(seq), "\033[%s~", n);
	} else if (v->app_cursor_keys && final >= 'A' && final <= 'D') {
		snprintf(seq, sizeof(seq), "\033O%c", final);
	} else {
		snprintf(seq, sizeof(seq), "\033[%c", final);
	}
	return emit_str(out, cap, seq);
}


static size_t vt_encode_char(struct term_screen *ts, void *pstate,
	int ch, int mods, uint8_t *out, size_t cap)
{
	(void) ts;
	(void) pstate;

	if (ch < 0 || ch > 0xff || cap == 0)
		return 0;

	if ((mods & DISPLAY_MOD_ALT) && cap >= 2) {
		out[0] = 0x1b;
		out[1] = (uint8_t) ch;
		return 2;
	}

	out[0] = (uint8_t) ch;
	return 1;
}


const struct term_personality term_personality_vt220 = {
	.name		= "vt220",
	.label		= "DEC VT220 / ANSI",
	.default_cols	= 80,
	.default_rows	= 24,
	.init		= vt220_init,
	.reset		= vt_reset,
	.free		= vt_free,
	.put_byte	= vt_put_byte,
	.encode_key	= vt_encode_key,
	.encode_char	= vt_encode_char
};

const struct term_personality term_personality_vt220_arc = {
	.name		= "vt220-arc",
	.label		= "DEC VT220 (ARC 8-bit)",
	.default_cols	= 80,
	.default_rows	= 25,
	.init		= vt220_arc_init,
	.reset		= vt_reset,
	.free		= vt_free,
	.put_byte	= vt_put_byte,
	.encode_key	= vt_encode_key,
	.encode_char	= vt_encode_char
};
