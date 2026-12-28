/*
 *  Unit test of symbol_demangle_cplusplus() (src/symbol/symbol_demangle.c).
 *  Names can come from any symbol file, so they may be malformed.
 */

#include <stdlib.h>
#include <string.h>

#include "symbol.h"
#include "unit.h"


/*
 *  Demangles a copy of name of exactly the right size, so that the address
 *  sanitizer finds reads past its end. expected is NULL for names which should
 *  not be demangled.
 */
static void test(const char *name, const char *expected)
{
	char *copy = strdup(name);
	char *result = symbol_demangle_cplusplus(copy);
	bool ok = expected == NULL ? result == NULL :
	    result != NULL && strcmp(result, expected) == 0;

	if (!ok)
		printf("%.60s: got %.60s, expected %.60s\n", name,
		    result == NULL ? "(null)" : result,
		    expected == NULL ? "(null)" : expected);
	CHECK(ok);

	free(result);
	free(copy);
}


int main(void)
{
	char name[2100], expected[2001];

	test("", NULL);
	test("monkey", NULL);
	test("_Z", NULL);
	test("_ZQ5abcde", NULL);
	test("_ZN3abc5defghE", "abc::defgh");
	test("_ZN05defghEv", "::defgh{}");
	test("_ZN3abc5defghEv", "abc::defgh{}");
	test("_ZN3abc5defghEc", "abc::defgh{char}");
	test("_ZN1a2bcEjij", "a::bc{unsigned int,int,unsigned int}");

	/*  Pointers and references, which belong to one argument only:  */
	test("_ZN1aEPi", "a{int*}");
	test("_ZN1aEPiPi", "a{int*,int*}");
	test("_ZN1aEPPcicRlRl", "a{char**,int,char,long&,long&}");
	test("_ZN1aEiPiiRi", "a{int,int*,int,int&}");
	test("_ZN1aEPvi", "a{void*,int}");

	/*  No name:  */
	test("_ZNE", NULL);
	test("_ZNEv", NULL);
	test("_ZN0E", NULL);

	/*  The name ends too early:  */
	test("_ZN", NULL);
	test("_ZN3", NULL);
	test("_ZN3ab", NULL);
	test("_ZN3abc", NULL);
	test("_ZN3abc5defg", NULL);
	test("_ZN4abcE", NULL);
	test("_ZN999foo", NULL);
	test("_ZN999fooE", NULL);

	/*  No length:  */
	test("_ZNfooE", NULL);
	test("_ZN\xe5\xe4\xf6" "E", NULL);

	/*  Lengths which don't fit in 32 or 64 bits (2^32 + 3, 2^64 + 3):  */
	test("_ZN4294967299fooE", NULL);
	test("_ZN18446744073709551619fooE", NULL);
	test("_ZN99999999999999999999999999999999fooE", NULL);

	/*  Names around the maximum length, and a much longer one:  */
	for (int len = 990; len <= 2000; len += len < 1010 ? 1 : 990) {
		memset(expected, 'x', len);
		expected[len] = '\0';
		snprintf(name, sizeof(name), "_ZN%i%sE", len, expected);
		test(name, len < 1000 ? expected : NULL);
	}

	return unit_result();
}
