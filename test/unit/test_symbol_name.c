/*
 *  Unit test of get_symbol_name() (src/symbol/symbol.c), for names of any
 *  length.
 */

#include <stdlib.h>
#include <string.h>

#include "symbol.h"
#include "unit.h"


#define	MAX_LEN		5000


/*  Returns s without color escape sequences, in a static buffer:  */
static const char *plain(const char *s)
{
	static char buf[MAX_LEN + 100];
	size_t n = 0;

	while (*s != '\0' && n < sizeof(buf) - 1) {
		if (*s == '\e') {
			while (*s != '\0' && *s++ != 'm')
				;
			continue;
		}
		buf[n++] = *s++;
	}
	buf[n] = '\0';
	return buf;
}


int main(void)
{
	static const int lens[] = { 1, 80, 91, 92, 93, 94, 95, 96, 97, 98, 99,
	    100, 101, 127, 128, 129, 1000, MAX_LEN, 3 };
	const int n = sizeof(lens) / sizeof(lens[0]);
	struct symbol_context sc;
	char name[MAX_LEN + 1], expected[MAX_LEN + 100];
	uint64_t offset;
	int n_args;

	symbol_init(&sc);
	CHECK(get_symbol_name(&sc, 0x1000, &offset) == NULL);

	for (int i = 0; i < n; i++) {
		memset(name, 'a' + i, lens[i]);
		name[lens[i]] = '\0';
		add_symbol_name(&sc, 0x1000 * (i + 1), 0x800, name, 0, i);
	}

	for (int sorted = 0; sorted < 2; sorted++) {
		for (int i = 0; i < n; i++) {
			uint64_t addr = 0x1000 * (i + 1);
			char *s, *s2;

			memset(name, 'a' + i, lens[i]);
			name[lens[i]] = '\0';
			s = get_symbol_name_and_n_args(&sc, addr, &offset,
			    &n_args);
			CHECK(s != NULL && strcmp(plain(s), name) == 0);
			CHECK_EQ(offset, 0);
			CHECK_EQ(n_args, i);

			snprintf(expected, sizeof(expected), "%s+0x7ff", name);
			s2 = get_symbol_name(&sc, addr + 0x7ff, &offset);
			CHECK(s2 != NULL && strcmp(plain(s2), expected) == 0);
			CHECK_EQ(offset, 0x7ff);

			/*  The first name must still be there, also when
			    nothing was found in between:  */
			CHECK(get_symbol_name(&sc, addr + 0x800, NULL) == NULL);
			CHECK(s != NULL && strcmp(plain(s), name) == 0);
		}

		/*  (This changes the list of symbols to a sorted array.)  */
		if (!sorted)
			symbol_recalc_sizes(&sc);
	}

	/*  A few names can be used at the same time:  */
	char *names[4];
	for (int i = 0; i < 4; i++)
		names[i] = get_symbol_name(&sc, 0x1000 * (i + 1), NULL);
	for (int i = 0; i < 4; i++)
		CHECK(names[i] != NULL && plain(names[i])[0] == 'a' + i &&
		    strlen(plain(names[i])) == (size_t) lens[i]);

	return unit_result();
}
