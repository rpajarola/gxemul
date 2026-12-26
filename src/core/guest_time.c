/*
 *  Copyright (C) 2026  Anders Gavare.  All rights reserved.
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
 *  The date and time that the guest's clocks show.
 *
 *  This is the host's time, unless a date was given for the clock to start
 *  with (--date, or "date" in machine.json). It then runs on from that date
 *  at the speed of the host's clock.
 *
 *  Every emulated clock that gives the guest a date must take it from here,
 *  and not from the host. Intervals (timers, timeouts) can be measured with
 *  any clock.
 *
 *  Dates are in UTC, as the emulated clocks are, so the host's time zone makes
 *  no difference.
 *
 *  A clock whose time is kept in an NVRAM file neither uses the time in the
 *  file nor changes it when a date was given (guest_time_is_set()): each run
 *  starts with that date, and a later run without it finds the clock as the
 *  last run without it left it.
 */

#include <string.h>
#include <sys/time.h>

#include "guest_time.h"
#include "misc.h"


/*  Guest time minus host time, in microseconds, if a date was given:  */
static bool is_set = false;
static int64_t offset_us;


static int64_t host_time_us(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (int64_t) tv.tv_sec * 1000000 + tv.tv_usec;
}


/*  Reads n digits at *s, and moves *s past them:  */
static bool digits(const char **s, int n, int *result)
{
	*result = 0;
	while (n-- > 0) {
		if (**s < '0' || **s > '9')
			return false;
		*result = *result * 10 + *(*s)++ - '0';
	}
	return true;
}


/*
 *  guest_time_parse():
 *
 *  Converts a date (see GUEST_TIME_FORMAT), in UTC. Without a time, it is
 *  00:00:00. Returns false if it isn't a valid date.
 */
bool guest_time_parse(const char *s, time_t *t)
{
	static const int days[12] =
	    { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	int year, month, day, hour = 0, min = 0, sec = 0, max_day;
	struct tm tm;

	if (!digits(&s, 4, &year) || *s++ != '-' ||
	    !digits(&s, 2, &month) || *s++ != '-' || !digits(&s, 2, &day))
		return false;
	if (*s != '\0') {
		if (*s++ != 'T' || !digits(&s, 2, &hour) || *s++ != ':' ||
		    !digits(&s, 2, &min))
			return false;
		if (*s != '\0' && (*s++ != ':' || !digits(&s, 2, &sec)))
			return false;
		if (*s != '\0')
			return false;
	}

	if (year < 1970 || year > 2099 || month < 1 || month > 12)
		return false;
	max_day = days[month - 1];
	if (month == 2 && year % 4 == 0)	/*  (2000 is a leap year)  */
		max_day ++;
	if (day < 1 || day > max_day || hour > 23 || min > 59 || sec > 59)
		return false;

	memset(&tm, 0, sizeof(tm));
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;
	tm.tm_hour = hour;
	tm.tm_min = min;
	tm.tm_sec = sec;
	*t = timegm(&tm);
	return true;
}


/*
 *  guest_time_start_at():
 *
 *  Makes the guest's time t now, from where it runs on. Call this just before
 *  the machine is set up.
 */
void guest_time_start_at(time_t t)
{
	offset_us = (int64_t) t * 1000000 - host_time_us();
	is_set = true;
}


/*  True if a date was given, false if the guest has the host's time:  */
bool guest_time_is_set(void)
{
	return is_set;
}


/*  The guest's time, in microseconds since 1970-01-01 00:00:00 UTC:  */
int64_t guest_time_us(void)
{
	return host_time_us() + (is_set ? offset_us : 0);
}


/*  ... and in seconds, as time(NULL):  */
time_t guest_time(void)
{
	return is_set ? (time_t) (guest_time_us() / 1000000) : time(NULL);
}
