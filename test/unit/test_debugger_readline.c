/*
 *  Unit test of line editing at the debugger's prompt (src/debugger/debugger.c),
 *  with lines of any length.
 *
 *  Keys are put in the console's input queue, and what the debugger prints is
 *  shown on a simulated terminal with 80 columns, where "\b" stops at the first
 *  column. The edited line isn't a valid command, so that the error message
 *  tells what it was.
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "console.h"
#include "cpu.h"
#include "debugger.h"
#include "device.h"
#include "emul.h"
#include "machine.h"
#include "misc.h"
#include "settings.h"
#include "timer.h"

#include "unit.h"


#define	OUTPUT		"test/out/unit/readline.txt"
#define	PROMPT		"GXemul> "
#define	UNKNOWN		"Unknown command '"
#define	COLUMNS		80
#define	MAXLEN		3000

extern struct settings *global_settings;

static char output[200000];
static char row[COLUMNS + 1];		/*  the row above the cursor  */


/*  Runs the debugger with some keys as its input, until "continue".  */
static void run_debugger(const char *keys)
{
	int old_stdout, fd;
	ssize_t len;

	for (; *keys; keys++)
		console_makeavail(MAIN_CONSOLE, *keys);
	for (keys = "\ncontinue\n"; *keys; keys++)
		console_makeavail(MAIN_CONSOLE, *keys);

	fflush(stdout);
	old_stdout = dup(1);
	fd = open(OUTPUT, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (old_stdout < 0 || fd < 0) {
		perror(OUTPUT);
		exit(1);
	}
	dup2(fd, 1);

	debugger();

	fflush(stdout);
	dup2(old_stdout, 1);
	close(old_stdout);
	lseek(fd, 0, SEEK_SET);
	len = read(fd, output, sizeof(output) - 1);
	output[len < 0 ? 0 : len] = '\0';
	close(fd);
}


/*  Shows len characters on the terminal, and sets row.  */
static void terminal(const char *s, size_t len)
{
	char cur[COLUMNS + 1];
	int col = 0;

	memset(cur, ' ', COLUMNS);
	cur[COLUMNS] = '\0';
	row[0] = '\0';

	for (; len > 0; len--, s++) {
		if (*s == '\b') {
			if (col > 0)
				col --;
		} else if (*s == '\n' || (*s != '\a' && col == COLUMNS)) {
			memcpy(row, cur, sizeof(row));
			memset(cur, ' ', COLUMNS);
			col = 0;
		}
		if (*s != '\b' && *s != '\n' && *s != '\a')
			cur[col++] = *s;
	}

	for (col = COLUMNS; col > 0 && row[col - 1] == ' '; col--)
		row[col - 1] = '\0';
}


/*
 *  Types keys. The result should be line, which should be visible if it isn't
 *  too long; otherwise a part of it should be.
 */
static void test(const char *keys, const char *line)
{
	char expected[MAXLEN + 100], *p;
	int failed = unit_n_failed;
	size_t len = strlen(line);

	run_debugger(keys);
	p = strstr(output, UNKNOWN);
	snprintf(expected, sizeof(expected), UNKNOWN "%s'.", line);
	CHECK(p != NULL && strncmp(p, expected, strlen(expected)) == 0);

	terminal(output, p == NULL ? strlen(output) : (size_t) (p - output));
	CHECK(strncmp(row, PROMPT, strlen(PROMPT)) == 0);
	if (len <= COLUMNS - strlen(PROMPT) - 1)
		CHECK(strcmp(row + strlen(PROMPT), line) == 0);
	else {
		CHECK(strlen(row) > strlen(PROMPT));
		CHECK(strstr(line, row + strlen(PROMPT)) != NULL);
	}

	if (unit_n_failed != failed)
		printf("    ^ expected (%i characters): %.200s\n"
		    "      row: %s\n", (int) len, line, row);
}


/*  Random editing, compared with a simple model of the line:  */
static void test_random(int n_keys, int max_len)
{
	static const char chars[] = "xzXZ \b\001\002\004\005\006\013\027";
	static uint32_t r = 1;
	char keys[MAXLEN + 1], line[MAXLEN + 2];
	int len = 0, pos = 0, n, start;

	for (n = 0; n < n_keys; n++) {
		r = r * 1103515245 + 12345;
		/*  Mostly visible characters:  */
		int i = (r >> 16) % 100;
		char ch = chars[i < 13 ? i : i % 5];
		if (ch >= ' ' && len >= max_len)
			ch = 6;
		/*  Not too many which delete a lot:  */
		if ((ch == 11 || ch == 23) && (r >> 24) % 4)
			ch = 2;
		/*  Never an empty line:  */
		if (n == n_keys - 1)
			ch = 'z';
		keys[n] = ch;

		start = pos;
		switch (ch) {
		case 1:	pos = 0; break;
		case 2:	pos -= pos > 0; break;
		case 5:	pos = len; break;
		case 6:	pos += pos < len; break;
		case 11:
			len = pos;
			break;
		case 4:
			start += pos < len;
			break;
		case '\b':
			pos -= pos > 0;
			break;
		case 23:
			while (pos > 0 && line[pos - 1] == ' ')
				pos --;
			while (pos > 0 && line[pos - 1] != ' ')
				pos --;
			break;
		default:
			memmove(line + pos + 1, line + pos, len - pos);
			line[pos++] = ch;
			len ++;
		}
		if (ch == 4 || ch == '\b' || ch == 23) {
			memmove(line + pos, line + start, len - start);
			len -= start - pos;
		}
	}
	keys[n] = '\0';
	line[len] = '\0';

	/*  The debugger removes spaces, but only after the line was shown:  */
	if (line[0] == ' ' || line[len - 1] == ' ')
		return;
	test(keys, line);
}


int main(void)
{
	static char type[] = "baremips";
	static char program[] = "test/FileLoader_ELF_MIPS";
	char *files[1] = { program };
	char keys[MAXLEN + 100], line[MAXLEN + 1], line2[MAXLEN + 100];
	struct emul *emul;
	struct machine *m;

	debugmsg_init();
	global_settings = settings_new();
	debugmsg_set_verbosity_level(SUBSYS_ALL, VERBOSITY_ERROR);
	console_init();
	cpu_init();
	device_init();
	machine_init();
	timer_init();
	emul = emul_new(NULL);
	m = emul_add_machine(emul, NULL);
	if (!machine_name_to_type(type, NULL, &m->machine_type,
	    &m->machine_subtype) ||
	    !emul_machine_setup(m, 1, files, 0, NULL)) {
		CHECK(!"machine setup failed");
		return unit_result();
	}
	debugger_init(emul);

	/*
	 *  Editing of short lines. (Not with the cursor keys, and not with a
	 *  completed command: they add keys after those already in the queue.)
	 */
	test("xyz", "xyz");
	test("xyz\b\bq", "xq");
	test("xyz\001\004", "yz");
	test("xyz\002\002_\006-", "x_y-z");
	test("yz\001x\005!", "xyz!");
	test("xyz 123\002\002\013", "xyz 1");
	test("xyz abc  def\027\027q", "xyz q");
	test("abc\003xyz", "xyz");
	test("xyz\002\024_", "xy_z");
	test("xy\tz", "xyz");
	test("q\t\001x", "xq");

	/*  The history. ("continue" is there after each line.)  */
	test("xyzzy", "xyzzy");
	test("x1", "x1");
	test("\020\020\020\020", "xyzzy");
	test("xx\020\020\020\020\016\016?", "xyzzy?");
	test("xx\020\020\020\016\016\016\016xq", "xq");

	/*  Lines around the longest which fits on a row, and longer ones:  */
	for (int len = 65; len <= MAXLEN; len += len < 160 ? 1 : 355) {
		for (int i = 0; i < len; i++)
			line[i] = "xz0123456789-_"[i < 1 ? 0 : (i * i + i / 9) %
			    14];
		line[len] = '\0';
		test(line, line);

		/*  From the history, with changes at the start and the end:  */
		snprintf(keys, sizeof(keys), "\020\020\001z\005!");
		snprintf(line2, sizeof(line2), "z%s!", line);
		test(keys, line2);

		/*  Back to the start, one step at a time:  */
		snprintf(keys, sizeof(keys), "%s", line);
		for (int i = 0; i < 65; i++)
			strcat(keys, "\b");
		snprintf(line2, sizeof(line2), "%.*sx", len - 65, line);
		strcat(keys, "x");
		test(keys, line2);

		/*  Shorter again:  */
		snprintf(keys, sizeof(keys), "%s\001\006\013", line);
		test(keys, "x");
	}

	for (int i = 0; i < 300; i++)
		test_random(60, 71);
	for (int i = 0; i < 300; i++)
		test_random(100 + i * 5, MAXLEN);

	return unit_result();
}
