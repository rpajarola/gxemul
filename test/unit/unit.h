#ifndef	UNIT_H
#define	UNIT_H

/*
 *  A minimal unit test helper.
 *
 *  Each test/unit/test_*.c file is a program of its own, which "make check"
 *  (test/check.sh) compiles, links with all of the emulator's object files,
 *  and runs. It calls the CHECK macros, and ends with "return unit_result();".
 *  A failed check is printed, and the test continues with the next one.
 */

#include <inttypes.h>
#include <stdio.h>

static int unit_n_checks = 0;
static int unit_n_failed = 0;

/*  Check that a condition is true:  */
#define	CHECK(cond)	do {						\
		unit_n_checks ++;					\
		if (!(cond)) {						\
			unit_n_failed ++;				\
			printf("%s:%i: failed: %s\n",			\
			    __FILE__, __LINE__, #cond);			\
		}							\
	} while (0)

/*  Check that an unsigned integer expression has the expected value:  */
#define	CHECK_EQ(expr, expected)	do {				\
		uint64_t unit_a = (expr), unit_b = (expected);		\
		unit_n_checks ++;					\
		if (unit_a != unit_b) {					\
			unit_n_failed ++;				\
			printf("%s:%i: failed: %s is 0x%" PRIx64	\
			    ", expected 0x%" PRIx64 "\n",		\
			    __FILE__, __LINE__, #expr, unit_a, unit_b);	\
		}							\
	} while (0)

/*  Returns the exit code for main(). A test without checks is a failure.  */
static inline int unit_result(void)
{
	printf("%i checks, %i failed\n", unit_n_checks, unit_n_failed);
	return unit_n_failed != 0 || unit_n_checks == 0;
}

#endif	/*  UNIT_H  */
