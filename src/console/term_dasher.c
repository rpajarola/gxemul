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
 *  Data General DASHER D200 / D210 (DG native mode, TERM=d210-dg / dg200)
 *  terminal personality for Data General AViiON / DG/UX.
 *
 *  Control codes verified against the standard d210-dg and dg200 terminfo
 *  descriptions:
 *    0x07 (^G)          Bell
 *    0x08 (^H)          Cursor Home (0, 0)
 *    0x09 (^I)          Tab
 *    0x0a (^J)          Newline (CR + LF, rolling or wrapping per ^R/^S)
 *    0x0b (^K)          Erase to end of line
 *    0x0c (^L)          Erase page (clear screen and home)
 *    0x0d (^M)          Carriage return
 *    0x0e (^N) / 0x0f   Blink on / off
 *    0x10 col row (^P)  Direct cursor addressing (0-based col, then row)
 *    0x12 (^R) / 0x13   Roll enable / disable
 *    0x14 (^T) / 0x15   Underline on / off
 *    0x17 (^W)          Cursor up
 *    0x18 (^X)          Cursor right
 *    0x19 (^Y)          Cursor left (wraps to previous line end)
 *    0x1a (^Z)          Cursor down
 *    0x1c (^\) / 0x1d   Dim on / off
 *    0x1e (^^)          Extended prefix:
 *                         ^^D / ^^E : Reverse video on / off
 *                         ^^F F     : Erase to end of screen
 */

#include <stdio.h>
#include <stdlib.h>

#include "misc.h"
#include "term.h"


enum dasher_state {
	DG_GROUND = 0,
	DG_CUP_COL,		/*  after ^P: waiting for column byte  */
	DG_CUP_ROW,		/*  after ^P col: waiting for row byte  */
	DG_EXT,			/*  after 0x1e (^^)  */
	DG_EXT_F		/*  after 0x1e 'F'  */
};

struct dasher_state_data {
	enum dasher_state	state;
	int			cup_col;
};


static void *dasher_init(struct term_screen *ts)
{
	struct dasher_state_data *d;

	(void) ts;
	CHECK_ALLOCATION(d = (struct dasher_state_data *)
	    calloc(1, sizeof(*d)));
	return d;
}


static void dasher_reset(struct term_screen *ts, void *pstate)
{
	struct dasher_state_data *d = (struct dasher_state_data *) pstate;

	(void) ts;
	d->state = DG_GROUND;
	d->cup_col = 0;
}


static void dasher_free(void *pstate)
{
	free(pstate);
}


static void dasher_put_byte(struct term_screen *ts, void *pstate, uint8_t ch)
{
	struct dasher_state_data *d = (struct dasher_state_data *) pstate;

	switch (d->state) {
	case DG_CUP_COL:
		d->cup_col = ch & 0x7f;
		d->state = DG_CUP_ROW;
		return;

	case DG_CUP_ROW: {
		int row = ch & 0x7f;
		d->state = DG_GROUND;
		term_move_cursor(ts, d->cup_col, row);
		return;
	}

	case DG_EXT:
		d->state = DG_GROUND;
		switch (ch) {
		case 'D':	/*  ^^D: reverse video on  */
			ts->attr |= TERM_ATTR_REVERSE;
			break;
		case 'E':	/*  ^^E: reverse video off  */
			ts->attr &= (uint8_t) ~TERM_ATTR_REVERSE;
			break;
		case 'F':	/*  ^^F <subcmd>  */
			d->state = DG_EXT_F;
			break;
		default:
			break;
		}
		return;

	case DG_EXT_F:
		d->state = DG_GROUND;
		if (ch == 'F')	/*  ^^FF: erase to end of display  */
			term_erase_display(ts, 0);
		return;

	case DG_GROUND:
		break;
	}

	switch (ch) {
	case 0x00:
	case 0x03:	/*  ^C: cursor on (sent by is1=^R^C)  */
	case 0x07:	/*  ^G: bell  */
	case 0x7f:	/*  DEL: pad/ignore  */
		break;

	case 0x08:	/*  ^H: cursor home  */
		term_move_cursor(ts, 0, 0);
		break;

	case 0x09:	/*  ^I: tab  */
		term_tab(ts);
		break;

	case 0x0a:	/*  ^J: newline (CR + LF in Dasher DG mode)  */
		ts->cx = 0;
		term_newline(ts);
		break;

	case 0x0b:	/*  ^K: erase to end of line  */
		term_erase_line(ts, 0);
		break;

	case 0x0c:	/*  ^L: clear screen & home  */
		term_erase_display(ts, 2);
		term_move_cursor(ts, 0, 0);
		break;

	case 0x0d:	/*  ^M: carriage return  */
		ts->cx = 0;
		ts->pending_wrap = false;
		break;

	case 0x0e:	/*  ^N: blink on  */
		ts->attr |= TERM_ATTR_BLINK;
		break;

	case 0x0f:	/*  ^O: blink off  */
		ts->attr &= (uint8_t) ~TERM_ATTR_BLINK;
		break;

	case 0x10:	/*  ^P: direct cursor address (col, row)  */
		d->state = DG_CUP_COL;
		break;

	case 0x12:	/*  ^R: roll enable  */
		ts->roll_mode = true;
		break;

	case 0x13:	/*  ^S: roll disable (wrap to top)  */
		ts->roll_mode = false;
		break;

	case 0x14:	/*  ^T: underline on  */
		ts->attr |= TERM_ATTR_UNDERLINE;
		break;

	case 0x15:	/*  ^U: underline off  */
		ts->attr &= (uint8_t) ~TERM_ATTR_UNDERLINE;
		break;

	case 0x17:	/*  ^W: cursor up  */
		ts->pending_wrap = false;
		if (ts->cy > 0)
			ts->cy--;
		else
			ts->cy = ts->rows - 1;
		break;

	case 0x18:	/*  ^X: cursor right  */
		ts->pending_wrap = false;
		if (ts->cx < ts->cols - 1) {
			ts->cx++;
		} else {
			ts->cx = 0;
			if (ts->cy < ts->rows - 1)
				ts->cy++;
			else
				ts->cy = 0;
		}
		break;

	case 0x19:	/*  ^Y: cursor left (bw: wraps to previous line end)  */
		ts->pending_wrap = false;
		if (ts->cx > 0) {
			ts->cx--;
		} else if (ts->cy > 0) {
			ts->cy--;
			ts->cx = ts->cols - 1;
		} else {
			ts->cy = ts->rows - 1;
			ts->cx = ts->cols - 1;
		}
		break;

	case 0x1a:	/*  ^Z: cursor down  */
		ts->pending_wrap = false;
		if (ts->cy < ts->rows - 1)
			ts->cy++;
		else
			ts->cy = 0;
		break;

	case 0x1c:	/*  ^\: dim on  */
		ts->attr |= TERM_ATTR_DIM;
		break;

	case 0x1d:	/*  ^]: dim off  */
		ts->attr &= (uint8_t) ~TERM_ATTR_DIM;
		break;

	case 0x1e:	/*  ^^: extended command prefix  */
		d->state = DG_EXT;
		break;

	default:
		if (ch >= 0x20 && ch != 0x7f)
			term_put_glyph(ts, ch);
		break;
	}
}


static size_t dasher_encode_key(struct term_screen *ts, void *pstate,
	enum term_key key, int mods, uint8_t *out, size_t cap)
{
	(void) pstate;
	(void) mods;

	if (cap == 0)
		return 0;

	switch (key) {
	case TERM_KEY_RETURN:
		out[0] = '\r';
		return 1;
	case TERM_KEY_BACKSPACE:
		out[0] = ts->backspace_del ? 0x7f : 0x08;
		return 1;
	case TERM_KEY_TAB:
		out[0] = '\t';
		return 1;
	case TERM_KEY_ESCAPE:
		out[0] = 0x1b;
		return 1;
	case TERM_KEY_UP:
		out[0] = 0x17;		/*  ^W  */
		return 1;
	case TERM_KEY_RIGHT:
		out[0] = 0x18;		/*  ^X  */
		return 1;
	case TERM_KEY_LEFT:
		out[0] = 0x19;		/*  ^Y  */
		return 1;
	case TERM_KEY_DOWN:
		out[0] = 0x1a;		/*  ^Z  */
		return 1;
	case TERM_KEY_HOME:
		out[0] = 0x08;		/*  ^H  */
		return 1;
	case TERM_KEY_DELETE:
		out[0] = 0x7f;
		return 1;
	default:
		/*  Dasher function keys F1..F10 = ^^q..^^z, F11..F14 = ^^{..^^~,
		    F15 = ^^p (d210-dg terminfo):  */
		if (key >= TERM_KEY_F1 && key < TERM_KEY_F1 + 14 && cap >= 2) {
			out[0] = 0x1e;
			out[1] = (uint8_t) ('q' + (key - TERM_KEY_F1));
			return 2;
		}
		if (key == TERM_KEY_F1 + 14 && cap >= 2) {
			out[0] = 0x1e;
			out[1] = 'p';
			return 2;
		}
		return 0;
	}
}


static size_t dasher_encode_char(struct term_screen *ts, void *pstate,
	int ch, int mods, uint8_t *out, size_t cap)
{
	(void) ts;
	(void) pstate;
	(void) mods;

	if (ch < 0 || ch > 0xff || cap == 0)
		return 0;
	out[0] = (uint8_t) ch;
	return 1;
}


const struct term_personality term_personality_dasher = {
	.name		= "dasher",
	.label		= "DG Dasher D210",
	.default_cols	= 80,
	.default_rows	= 24,
	.init		= dasher_init,
	.reset		= dasher_reset,
	.free		= dasher_free,
	.put_byte	= dasher_put_byte,
	.encode_key	= dasher_encode_key,
	.encode_char	= dasher_encode_char
};
