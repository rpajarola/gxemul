/*
 *  Unit tests for the built-in serial terminal emulator:
 *  screen model (term.c), DEC VT220 & ARC 8-bit (term_vt220.c),
 *  DG Dasher D210/D200 (term_dasher.c), and machine.json serial config.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "display.h"
#include "machine.h"
#include "machine_config.h"
#include "term.h"

#include "unit.h"


struct reply_capture {
	uint8_t		buf[128];
	size_t		len;
};

static void capture_reply(void *ctx, const uint8_t *buf, size_t len)
{
	struct reply_capture *rc = (struct reply_capture *) ctx;

	for (size_t i = 0; i < len && rc->len < sizeof(rc->buf); i++)
		rc->buf[rc->len++] = buf[i];
}

static void feed_str(struct term_screen *ts, const char *s)
{
	term_screen_write(ts, (const uint8_t *) s, strlen(s));
}

static void test_registry_and_themes(void)
{
	int count = 0;
	const struct term_personality *const *list = term_personalities(&count);

	CHECK(count >= 3);
	CHECK(list != NULL);
	CHECK(term_find_personality("vt220") == &term_personality_vt220);
	CHECK(term_find_personality("VT100") == &term_personality_vt220);
	CHECK(term_find_personality("ansi") == &term_personality_vt220);
	CHECK(term_find_personality("") == &term_personality_vt220);
	CHECK(term_find_personality("vt220-arc") == &term_personality_vt220_arc);
	CHECK(term_find_personality("arc") == &term_personality_vt220_arc);
	CHECK(term_find_personality("dasher") == &term_personality_dasher);
	CHECK(term_find_personality("d210-dg") == &term_personality_dasher);
	CHECK(term_find_personality("dg200") == &term_personality_dasher);
	CHECK(term_find_personality("nonexistent") == NULL);

	CHECK_EQ(term_theme_from_name("ansi"), TERM_THEME_ANSI);
	CHECK_EQ(term_theme_from_name("green"), TERM_THEME_GREEN);
	CHECK_EQ(term_theme_from_name("AMBER"), TERM_THEME_AMBER);
	CHECK_EQ(term_theme_from_name("white"), TERM_THEME_WHITE);
	CHECK_EQ(term_theme_from_name("unknown"), TERM_THEME_ANSI);
	CHECK(strcmp(term_theme_name(TERM_THEME_GREEN), "green") == 0);

	/*  Terminal size parser:  */
	int cols = -1, rows = -1;
	CHECK(term_parse_size("", &cols, &rows) && cols == 0 && rows == 0);
	CHECK(term_parse_size("default", &cols, &rows) &&
	    cols == 0 && rows == 0);
	CHECK(term_parse_size("80x24", &cols, &rows) &&
	    cols == 80 && rows == 24);
	CHECK(term_parse_size("132x43", &cols, &rows) &&
	    cols == 132 && rows == 43);
	CHECK(term_parse_size("132X24", &cols, &rows) &&
	    cols == 132 && rows == 24);
	CHECK(!term_parse_size("0x24", NULL, NULL));
	CHECK(!term_parse_size("133x43", NULL, NULL));
	CHECK(!term_parse_size("80x51", NULL, NULL));
	CHECK(!term_parse_size("80x", NULL, NULL));
	CHECK(!term_parse_size("big", NULL, NULL));

	/*  Explicit 132x43 base size survives term_screen_reset():  */
	struct term_screen *ts = term_screen_new(&term_personality_vt220);
	ts->base_cols = 132;
	ts->base_rows = 43;
	term_resize(ts, 132, 43);
	CHECK_EQ(ts->cols, 132);
	CHECK_EQ(ts->rows, 43);
	term_screen_reset(ts);
	CHECK_EQ(ts->cols, 132);
	CHECK_EQ(ts->rows, 43);
	term_screen_free(ts);
}

static void test_vt220_basic_and_wrap(void)
{
	struct term_screen *ts = term_screen_new(&term_personality_vt220);

	CHECK_EQ(ts->cols, 80);
	CHECK_EQ(ts->rows, 24);
	CHECK_EQ(ts->cx, 0);
	CHECK_EQ(ts->cy, 0);

	feed_str(ts, "Hello\r\nWorld");
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph, 'H');
	CHECK_EQ(term_screen_cell_at(ts, 4, 0).glyph, 'o');
	CHECK_EQ(term_screen_cell_at(ts, 0, 1).glyph, 'W');
	CHECK_EQ(term_screen_cell_at(ts, 4, 1).glyph, 'd');
	CHECK_EQ(ts->cx, 5);
	CHECK_EQ(ts->cy, 1);

	/*  Delayed autowrap (xenl): writing 80 chars on row 2 leaves cursor at
	    col 79 with pending_wrap until the 81st char arrives.  */
	feed_str(ts, "\033[3;1H");
	for (int i = 0; i < 80; i++)
		term_screen_put_byte(ts, (uint8_t) ('A' + (i % 26)));
	CHECK_EQ(ts->cy, 2);
	CHECK_EQ(ts->cx, 79);
	CHECK(ts->pending_wrap);
	term_screen_put_byte(ts, '!');
	CHECK_EQ(ts->cy, 3);
	CHECK_EQ(ts->cx, 1);
	CHECK_EQ(term_screen_cell_at(ts, 0, 3).glyph, '!');
	CHECK(!ts->pending_wrap);

	/*  Tab stop:  */
	feed_str(ts, "\033[5;1H\tX");
	CHECK_EQ(term_screen_cell_at(ts, 8, 4).glyph, 'X');

	term_screen_free(ts);
}

static void test_vt220_csi_sgr_and_scroll(void)
{
	struct term_screen *ts = term_screen_new(&term_personality_vt220);

	/*  SGR bold + red fg + blue bg + underline + reverse:  */
	feed_str(ts, "\033[1;4;7;31;44mZ\033[0mA");
	struct term_cell z = term_screen_cell_at(ts, 0, 0);
	CHECK_EQ(z.glyph, 'Z');
	CHECK_EQ(z.fg, 1);
	CHECK_EQ(z.bg, 4);
	CHECK_EQ(z.attr, TERM_ATTR_BOLD | TERM_ATTR_UNDERLINE |
	    TERM_ATTR_REVERSE);

	struct term_cell a = term_screen_cell_at(ts, 1, 0);
	CHECK_EQ(a.glyph, 'A');
	CHECK_EQ(a.fg, TERM_COLOR_DEFAULT_FG);
	CHECK_EQ(a.bg, TERM_COLOR_DEFAULT_BG);
	CHECK_EQ(a.attr, 0);

	/*  Scroll region (rows 2..4, 1-based) leaves row 1 and row 5 intact:  */
	term_screen_reset(ts);
	feed_str(ts, "ROW1\r\nROW2\r\nROW3\r\nROW4\r\nROW5");
	feed_str(ts, "\033[2;4r");	/*  margins: 0-based rows 1..3  */
	feed_str(ts, "\033[4;1H\nNEW4");
	CHECK_EQ(term_screen_cell_at(ts, 3, 0).glyph, '1');
	CHECK_EQ(term_screen_cell_at(ts, 3, 1).glyph, '3');
	CHECK_EQ(term_screen_cell_at(ts, 3, 2).glyph, '4');
	CHECK_EQ(term_screen_cell_at(ts, 0, 3).glyph, 'N');
	CHECK_EQ(term_screen_cell_at(ts, 3, 4).glyph, '5');

	/*  Insert/delete characters and erase in line:  */
	term_screen_reset(ts);
	feed_str(ts, "ABCDE\033[1;3H\033[2@12");
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph, 'A');
	CHECK_EQ(term_screen_cell_at(ts, 1, 0).glyph, 'B');
	CHECK_EQ(term_screen_cell_at(ts, 2, 0).glyph, '1');
	CHECK_EQ(term_screen_cell_at(ts, 3, 0).glyph, '2');
	CHECK_EQ(term_screen_cell_at(ts, 4, 0).glyph, 'C');

	feed_str(ts, "\033[1;3H\033[2P");
	CHECK_EQ(term_screen_cell_at(ts, 2, 0).glyph, 'C');
	CHECK_EQ(term_screen_cell_at(ts, 3, 0).glyph, 'D');

	/*  DEC Special Graphics (G0):  */
	term_screen_reset(ts);
	feed_str(ts, "\033(0lqk\033(B");
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph,
	    TERM_GLYPH_DEC_SG_BASE + ('l' - 0x5f));
	CHECK_EQ(term_screen_cell_at(ts, 1, 0).glyph,
	    TERM_GLYPH_DEC_SG_BASE + ('q' - 0x5f));
	CHECK_EQ(term_screen_cell_at(ts, 2, 0).glyph,
	    TERM_GLYPH_DEC_SG_BASE + ('k' - 0x5f));

	/*  DECCOLM 132-column switch and back to 80:  */
	feed_str(ts, "\033[?3h");
	CHECK_EQ(ts->cols, 132);
	CHECK(ts->resized);
	feed_str(ts, "\033[?3l");
	CHECK_EQ(ts->cols, 80);

	/*  Alt screen save/restore (?1049h / ?1049l):  */
	term_screen_reset(ts);
	feed_str(ts, "MAIN");
	feed_str(ts, "\033[?1049h\033[HALT");
	CHECK(ts->using_alt);
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph, 'A');
	feed_str(ts, "\033[?1049l");
	CHECK(!ts->using_alt);
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph, 'M');
	CHECK_EQ(ts->cx, 4);

	term_screen_free(ts);
}

static void test_vt220_queries_keys_and_scrollback(void)
{
	struct term_screen *ts = term_screen_new(&term_personality_vt220);
	struct reply_capture rc;
	uint8_t out[16];
	size_t n;

	memset(&rc, 0, sizeof(rc));
	term_screen_set_reply(ts, capture_reply, &rc);

	/*  DSR cursor position report:  */
	feed_str(ts, "\033[5;12H\033[6n");
	CHECK_EQ(rc.len, 7u);
	CHECK(memcmp(rc.buf, "\033[5;12R", 7) == 0);

	/*  DA1:  */
	rc.len = 0;
	feed_str(ts, "\033[c");
	CHECK(rc.len > 4);
	CHECK(memcmp(rc.buf, "\033[?62;", 6) == 0);

	/*  Cursor keys normal vs DECCKM (?1h):  */
	n = term_screen_encode_key(ts, TERM_KEY_UP, 0, out, sizeof(out));
	CHECK_EQ(n, 3u);
	CHECK(memcmp(out, "\033[A", 3) == 0);

	feed_str(ts, "\033[?1h");
	n = term_screen_encode_key(ts, TERM_KEY_UP, 0, out, sizeof(out));
	CHECK_EQ(n, 3u);
	CHECK(memcmp(out, "\033OA", 3) == 0);

	/*  Backspace default BS (0x08) vs toggle DEL (0x7f):  */
	n = term_screen_encode_key(ts, TERM_KEY_BACKSPACE, 0, out, sizeof(out));
	CHECK_EQ(n, 1u);
	CHECK_EQ(out[0], 0x08);

	term_screen_set_backspace_del(ts, true);
	n = term_screen_encode_key(ts, TERM_KEY_BACKSPACE, 0, out, sizeof(out));
	CHECK_EQ(n, 1u);
	CHECK_EQ(out[0], 0x7f);

	/*  Scrollback: push 30 lines through a 24-row screen:  */
	term_screen_reset(ts);
	for (int i = 0; i < 30; i++) {
		char line[32];
		snprintf(line, sizeof(line), "LINE-%02d%s", i,
		    i < 29 ? "\r\n" : "");
		feed_str(ts, line);
	}
	CHECK_EQ(ts->sb_count, 6);
	CHECK_EQ(term_screen_cell_at(ts, 5, 0).glyph, '0');
	CHECK_EQ(term_screen_cell_at(ts, 6, 0).glyph, '6');

	term_screen_scroll_view(ts, 6);
	CHECK_EQ(ts->view_offset, 6);
	CHECK_EQ(term_screen_cell_at(ts, 5, 0).glyph, '0');
	CHECK_EQ(term_screen_cell_at(ts, 6, 0).glyph, '0');

	/*  Typing snaps scrollback back to live view:  */
	n = term_screen_encode_char(ts, 'a', 0, out, sizeof(out));
	CHECK_EQ(n, 1u);
	CHECK_EQ(out[0], 'a');
	CHECK_EQ(ts->view_offset, 0);

	/*  Copy visible text:  */
	char text[4096];
	size_t tlen = term_screen_copy_visible(ts, text, sizeof(text));
	CHECK(tlen > 0);
	CHECK(strstr(text, "LINE-06") != NULL);
	CHECK(strstr(text, "LINE-29") != NULL);

	term_screen_free(ts);
}

static void test_vt220_arc_8bit(void)
{
	struct term_screen *ts = term_screen_new(&term_personality_vt220_arc);
	uint8_t out[16];
	size_t n;

	CHECK_EQ(ts->cols, 80);
	CHECK_EQ(ts->rows, 25);

	/*  Native 8-bit CSI (0x9b) + CP437 double box drawing:  */
	const uint8_t seq[] = {
		0x9b, '2', ';', '5', 'H',
		0xc9, 0xcd, 0xbb
	};
	term_screen_write(ts, seq, sizeof(seq));
	CHECK_EQ(term_screen_cell_at(ts, 4, 1).glyph,
	    TERM_GLYPH_CP437_BASE + (0xc9 - 0xb0));
	CHECK_EQ(term_screen_cell_at(ts, 5, 1).glyph,
	    TERM_GLYPH_CP437_BASE + (0xcd - 0xb0));
	CHECK_EQ(term_screen_cell_at(ts, 6, 1).glyph,
	    TERM_GLYPH_CP437_BASE + (0xbb - 0xb0));

	/*  ARC cursor keys emit 8-bit CSI (0x9b A..D):  */
	n = term_screen_encode_key(ts, TERM_KEY_DOWN, 0, out, sizeof(out));
	CHECK_EQ(n, 2u);
	CHECK_EQ(out[0], 0x9b);
	CHECK_EQ(out[1], 'B');

	term_screen_free(ts);
}

static void test_dasher_d210(void)
{
	struct term_screen *ts = term_screen_new(&term_personality_dasher);
	uint8_t out[16];
	size_t n;

	CHECK_EQ(ts->cols, 80);
	CHECK_EQ(ts->rows, 24);

	/*  ^P col row (direct cursor addressing, 0-based col then row):  */
	const uint8_t cup[] = { 0x10, 10, 3, 'D', 'G' };
	term_screen_write(ts, cup, sizeof(cup));
	CHECK_EQ(term_screen_cell_at(ts, 10, 3).glyph, 'D');
	CHECK_EQ(term_screen_cell_at(ts, 11, 3).glyph, 'G');

	/*  ^H is Home (0, 0), NOT Backspace:  */
	term_screen_put_byte(ts, 0x08);
	CHECK_EQ(ts->cx, 0);
	CHECK_EQ(ts->cy, 0);

	/*  ^Y (left) wraps backwards to (79, 23):  */
	term_screen_put_byte(ts, 0x19);
	CHECK_EQ(ts->cx, 79);
	CHECK_EQ(ts->cy, 23);

	/*  ^X (right) wraps forwards to (0, 0):  */
	term_screen_put_byte(ts, 0x18);
	CHECK_EQ(ts->cx, 0);
	CHECK_EQ(ts->cy, 0);

	/*  ^Z (down) and ^W (up):  */
	term_screen_put_byte(ts, 0x1a);
	CHECK_EQ(ts->cy, 1);
	term_screen_put_byte(ts, 0x17);
	CHECK_EQ(ts->cy, 0);

	/*  Attributes: ^^D reverse, ^T underline, ^N blink, ^\ dim:  */
	const uint8_t attrs[] = {
		0x1e, 'D', 0x14, 0x0e, 0x1c, 'X',
		0x1e, 'E', 0x15, 0x0f, 0x1d, 'Y'
	};
	term_screen_write(ts, attrs, sizeof(attrs));
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph, 'X');
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).attr,
	    TERM_ATTR_REVERSE | TERM_ATTR_UNDERLINE |
	    TERM_ATTR_BLINK | TERM_ATTR_DIM);
	CHECK_EQ(term_screen_cell_at(ts, 1, 0).glyph, 'Y');
	CHECK_EQ(term_screen_cell_at(ts, 1, 0).attr, 0);

	/*  ^K erase to EOL, ^^FF erase to EOS, ^L clear & home:  */
	feed_str(ts, "12345");
	term_screen_write(ts, (const uint8_t *) "\x10\x02\x00\x0b", 4);
	CHECK_EQ(term_screen_cell_at(ts, 1, 0).glyph, 'Y');
	CHECK_EQ(term_screen_cell_at(ts, 2, 0).glyph, ' ');

	/*  Row 3 still has "DG" until ^^FF from (0, 2):  */
	CHECK_EQ(term_screen_cell_at(ts, 10, 3).glyph, 'D');
	term_screen_write(ts, (const uint8_t *) "\x10\x00\x02\x1e" "FF", 6);
	CHECK_EQ(term_screen_cell_at(ts, 10, 3).glyph, ' ');

	/*  ^L clears entire screen & homes cursor:  */
	term_screen_put_byte(ts, 0x0c);
	CHECK_EQ(ts->cx, 0);
	CHECK_EQ(ts->cy, 0);
	CHECK_EQ(term_screen_cell_at(ts, 0, 0).glyph, ' ');

	/*  Dasher key encoding:  */
	n = term_screen_encode_key(ts, TERM_KEY_UP, 0, out, sizeof(out));
	CHECK_EQ(n, 1u); CHECK_EQ(out[0], 0x17);
	n = term_screen_encode_key(ts, TERM_KEY_DOWN, 0, out, sizeof(out));
	CHECK_EQ(n, 1u); CHECK_EQ(out[0], 0x1a);
	n = term_screen_encode_key(ts, TERM_KEY_LEFT, 0, out, sizeof(out));
	CHECK_EQ(n, 1u); CHECK_EQ(out[0], 0x19);
	n = term_screen_encode_key(ts, TERM_KEY_RIGHT, 0, out, sizeof(out));
	CHECK_EQ(n, 1u); CHECK_EQ(out[0], 0x18);
	n = term_screen_encode_key(ts, TERM_KEY_HOME, 0, out, sizeof(out));
	CHECK_EQ(n, 1u); CHECK_EQ(out[0], 0x08);
	n = term_screen_encode_key(ts, TERM_KEY_F1, 0, out, sizeof(out));
	CHECK_EQ(n, 2u); CHECK_EQ(out[0], 0x1e); CHECK_EQ(out[1], 'q');
	n = term_screen_encode_key(ts, TERM_KEY_F1 + 9, 0, out, sizeof(out));
	CHECK_EQ(n, 2u); CHECK_EQ(out[0], 0x1e); CHECK_EQ(out[1], 'z');

	term_screen_free(ts);
}

static void test_machine_config_serial_terminal(void)
{
	char *err = NULL;
	const char *json =
	    "{ \"gxemul\": 1,"
	    "  \"machine\": { \"type\": \"testmips\" },"
	    "  \"boot\": { \"load\": [ \"test/FileLoader_ELF_MIPS\" ] },"
	    "  \"serial\": { \"window\": true, \"terminal\": \"dasher\","
	    "                \"size\": \"132x43\", \"theme\": \"amber\","
	    "                \"backspace_del\": true } }";
	struct machine_config *c = machine_config_parse(json, NULL, &err);

	CHECK(c != NULL);
	CHECK(err == NULL);
	CHECK(c->serial_window);
	CHECK(strcmp(c->serial_terminal, "dasher") == 0);
	CHECK(strcmp(c->serial_size, "132x43") == 0);
	CHECK(strcmp(c->serial_theme, "amber") == 0);
	CHECK(c->serial_backspace_del);

	err = machine_config_check_ex(c, true);
	CHECK(err == NULL);
	free(err);

	{
		char *sum = machine_config_summary(c);
		CHECK(strstr(sum, "serial terminal") != NULL);
		free(sum);
	}

	/*  Save/load round-trip preserves size and backspace_del:  */
	{
		char tmpl[] = "/tmp/gxemul-term-cfg-XXXXXX";
		int fd = mkstemp(tmpl);
		CHECK(fd >= 0);
		if (fd >= 0) {
			close(fd);
			char *serr = NULL;
			CHECK(machine_config_save(c, tmpl, &serr));
			free(serr);
			struct machine_config *loaded =
			    machine_config_load(tmpl, &serr);
			CHECK(loaded != NULL && serr == NULL);
			free(serr);
			if (loaded != NULL) {
				CHECK(loaded->serial_window);
				CHECK(strcmp(loaded->serial_terminal,
				    "dasher") == 0);
				CHECK(strcmp(loaded->serial_size,
				    "132x43") == 0);
				CHECK(strcmp(loaded->serial_theme,
				    "amber") == 0);
				CHECK(loaded->serial_backspace_del);
				machine_config_free(loaded);
			}
			remove(tmpl);
		}
	}

	/*  Verify Jensen and AViiON presets have expected terminal types:  */
	{
		const struct machine_preset *plist;
		int np = machine_presets(&plist);
		bool saw_jensen = false, saw_aviion = false;
		for (int i = 0; i < np; i++) {
			char *perr = NULL;
			struct machine_config *pc =
			    machine_config_parse(plist[i].json, NULL, &perr);
			CHECK(pc != NULL && perr == NULL);
			free(perr);
			if (pc != NULL) {
				if (strcmp(plist[i].type, "jensen") == 0) {
					saw_jensen = true;
					CHECK(!pc->serial_window);
					CHECK(strcmp(pc->serial_terminal,
					    "vt220-arc") == 0);
				} else if (strcmp(plist[i].type, "aviion") == 0) {
					saw_aviion = true;
					CHECK(!pc->serial_window);
					CHECK(strcmp(pc->serial_terminal,
					    "dasher") == 0);
				}
				machine_config_free(pc);
			}
		}
		CHECK(saw_jensen);
		CHECK(saw_aviion);
	}

	struct machine_config *copy = machine_config_copy(c);
	CHECK(copy->serial_window);
	CHECK(strcmp(copy->serial_terminal, "dasher") == 0);
	CHECK(strcmp(copy->serial_theme, "amber") == 0);
	machine_config_free(copy);

	/*  Invalid terminal type & theme must be rejected:  */
	machine_config_set(&c->serial_terminal, "bogus");
	err = machine_config_check_ex(c, true);
	CHECK(err != NULL);
	free(err);

	machine_config_set(&c->serial_terminal, "vt220");
	machine_config_set(&c->serial_theme, "neon");
	err = machine_config_check_ex(c, true);
	CHECK(err != NULL);
	free(err);

	machine_config_set(&c->serial_theme, "ansi");
	machine_config_set(&c->serial_size, "999x99");
	err = machine_config_check_ex(c, true);
	CHECK(err != NULL);
	free(err);

	machine_config_free(c);
}

int main(void)
{
	machine_init();
	test_registry_and_themes();
	test_vt220_basic_and_wrap();
	test_vt220_csi_sgr_and_scroll();
	test_vt220_queries_keys_and_scrollback();
	test_vt220_arc_8bit();
	test_dasher_d210();
	test_machine_config_serial_terminal();
	return unit_result();
}
