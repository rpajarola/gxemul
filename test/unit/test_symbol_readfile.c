/*
 *  Unit test of symbol_readfile() (src/symbol/symbol.c), which reads
 *  "nm -S" style symbols from a file. Names can have any length.
 */

#include <stdlib.h>
#include <string.h>

#include "symbol.h"
#include "unit.h"


#define	LONG_LEN	5000
#define	FILENAME	"test/out/unit/symbols.txt"


int main(void)
{
	struct symbol_context sc;
	char name[LONG_LEN + 1];
	uint64_t addr;
	FILE *f;

	CHECK((f = fopen(FILENAME, "w")) != NULL);
	if (f == NULL)
		return unit_result();

	fprintf(f, "0000000000001000 0000000000000010 T with_size\n");
	fprintf(f, "0000000000002000 D without_size\n");
	fprintf(f, "0000000000003000 t skipped\n");

	/*  Lengths around the sizes of buffers, and a much longer one:  */
	memset(name, 'x', sizeof(name));
	for (int len = 70; len <= 330; len++)
		fprintf(f, "%x 10 T %.*s\n", 0x10000 + len * 16, len, name);
	fprintf(f, "%0200x 10 T %.*s\n", 0x5000, LONG_LEN, name);

	/*  An incomplete last line:  */
	fprintf(f, "0000000000006000 T");
	fclose(f);

	symbol_init(&sc);
	symbol_readfile(&sc, (char *) FILENAME);
	CHECK_EQ(symbol_nsymbols(&sc), 2 + 261 + 1);

	for (int sorted = 0; sorted < 2; sorted++) {
		addr = 0;
		CHECK(get_symbol_addr(&sc, "with_size", &addr));
		CHECK_EQ(addr, 0x1000);
		CHECK(get_symbol_addr(&sc, "without_size", &addr));
		CHECK_EQ(addr, 0x2000);
		CHECK(!get_symbol_addr(&sc, "skipped", NULL));

		for (int len = 70; len <= 330; len++) {
			name[len] = '\0';
			CHECK(get_symbol_addr(&sc, name, &addr));
			CHECK_EQ(addr, 0x10000 + len * 16);
			name[len] = 'x';
		}

		name[LONG_LEN] = '\0';
		CHECK(get_symbol_addr(&sc, name, &addr));
		CHECK_EQ(addr, 0x5000);

		/*  (This changes the list of symbols to a sorted array.)  */
		if (!sorted)
			symbol_recalc_sizes(&sc);
	}

	return unit_result();
}
