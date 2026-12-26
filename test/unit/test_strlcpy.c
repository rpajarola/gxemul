/*
 *  Unit test of mystrlcpy() and mystrlcat() (src/core/misc.c), the
 *  replacements for strlcpy() and strlcat() where libc doesn't have them.
 *
 *  They are called by their own names here, so that they are tested on all
 *  hosts, also those where the emulator uses libc's functions.
 */

#include <string.h>

#include "misc.h"

#include "unit.h"

/*  What the bytes of buf that shouldn't be written to contain:  */
#define	FILL	'#'

/*  Larger than all sizes used, so that writing past the size is seen as a
    failed check, instead of overflowing the buffer:  */
static char buf[32];


/*  Fill buf, and put a string (if any) first in it:  */
static void setup(const char *s)
{
	memset(buf, FILL, sizeof(buf));
	if (s != NULL)
		memcpy(buf, s, strlen(s) + 1);
}


/*  Does buf contain these n bytes, and nothing else than FILL after them?  */
static int buf_is(const char *expected, size_t n)
{
	if (memcmp(buf, expected, n) != 0)
		return 0;
	for (size_t i = n; i < sizeof(buf); i++)
		if (buf[i] != FILL)
			return 0;
	return 1;
}


static void test_strlcpy(void)
{
	/*  Fits, with room to spare:  */
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "hello", 10), 5);
	CHECK(buf_is("hello", 6));

	/*  Fits exactly:  */
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "hello", 6), 5);
	CHECK(buf_is("hello", 6));

	/*  Truncated, by one character and by more:  */
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "hello", 5), 5);
	CHECK(buf_is("hell", 5));
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "hello, world", 4), 12);
	CHECK(buf_is("hel", 4));

	/*  Only room for the terminator:  */
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "hello", 1), 5);
	CHECK(buf_is("", 1));

	/*  Size 0: nothing is written.  */
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "hello", 0), 5);
	CHECK(buf_is("", 0));

	/*  An empty string:  */
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "", 10), 0);
	CHECK(buf_is("", 1));
	setup(NULL);
	CHECK_EQ(mystrlcpy(buf, "", 0), 0);
	CHECK(buf_is("", 0));
}


static void test_strlcat(void)
{
	/*  Fits, with room to spare:  */
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "def", 10), 6);
	CHECK(buf_is("abcdef", 7));

	/*  Fits exactly:  */
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "def", 7), 6);
	CHECK(buf_is("abcdef", 7));

	/*  Truncated, by one character and by more:  */
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "def", 6), 6);
	CHECK(buf_is("abcde", 6));
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "defghijkl", 5), 12);
	CHECK(buf_is("abcd", 5));

	/*  Appending to, and with, an empty string:  */
	setup("");
	CHECK_EQ(mystrlcat(buf, "def", 10), 3);
	CHECK(buf_is("def", 4));
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "", 10), 3);
	CHECK(buf_is("abc", 4));

	/*  Already full, with the terminator in the last byte:  */
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "def", 4), 6);
	CHECK(buf_is("abc", 4));

	/*  Already full, without a terminator within the size. The length of
	    the old string then counts as the size, and nothing is written:  */
	setup("abcdef");
	CHECK_EQ(mystrlcat(buf, "gh", 4), 6);
	CHECK(buf_is("abcdef", 7));

	/*  Size 0: likewise.  */
	setup("abc");
	CHECK_EQ(mystrlcat(buf, "def", 0), 3);
	CHECK(buf_is("abc", 4));
}


int main(void)
{
	test_strlcpy();
	test_strlcat();

	return unit_result();
}
