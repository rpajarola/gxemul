/*
 *  Unit test of settings_access() (src/core/settings.c): only subsettings have
 *  other settings below them, and only ordinary settings have a value.
 */

#include <string.h>

#include "settings.h"
#include "unit.h"


int main(void)
{
	struct settings *top = settings_new(), *sub = settings_new();
	uint64_t big[20], x = 0x1234, value;

	/*  (As a pointer to subsettings, this would point to garbage.)  */
	memset(big, 1, sizeof(big));

	settings_add(top, "big", 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, big);
	settings_add(top, "sub", 1, SETTINGS_TYPE_SUBSETTINGS, 0, sub);
	settings_add(sub, "x", 1, SETTINGS_TYPE_UINT64,
	    SETTINGS_FORMAT_HEX64, &x);

	/*  Settings which exist:  */
	CHECK_EQ(settings_access(top, "big", 0, &value), SETTINGS_OK);
	CHECK_EQ(value, 0x0101010101010101ULL);
	CHECK_EQ(settings_access(top, "sub.x", 0, &value), SETTINGS_OK);
	CHECK_EQ(value, 0x1234);
	value = 0x55;
	CHECK_EQ(settings_access(top, "settings.sub.x", 1, &value),
	    SETTINGS_OK);
	CHECK_EQ(x, 0x55);

	for (int writeflag = 0; writeflag < 2; writeflag++) {
		/*  Subsettings of an ordinary setting:  */
		CHECK_EQ(settings_access(top, "big.x", writeflag, &value),
		    SETTINGS_NAME_NOT_FOUND);
		CHECK_EQ(settings_access(top, "big.", writeflag, &value),
		    SETTINGS_NAME_NOT_FOUND);
		CHECK_EQ(settings_access(top, "sub.x.y", writeflag, &value),
		    SETTINGS_NAME_NOT_FOUND);

		/*  The value of subsettings:  */
		CHECK_EQ(settings_access(top, "sub", writeflag, &value),
		    SETTINGS_NAME_NOT_FOUND);
		CHECK_EQ(settings_access(top, "sub.", writeflag, &value),
		    SETTINGS_NAME_NOT_FOUND);
	}

	CHECK_EQ(big[0], 0x0101010101010101ULL);
	CHECK_EQ(x, 0x55);

	return unit_result();
}
