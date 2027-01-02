#ifndef	DOWN_COUNTER_H
#define	DOWN_COUNTER_H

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
 *  A timer's counter, which counts down in the host's time.
 *
 *  Guests read these counters to get the time between two timer interrupts, so
 *  a counter and its interrupt must agree: the interrupt comes from nothing but
 *  the counter.  The device brings the counter up to date whenever the guest
 *  reads it, and in its tick function.
 *
 *  That may be some time after the counter should have reached its end, since
 *  an idle CPU sleeps, and the host may be busy.  Then the counter stops at the
 *  end, and the guest gets the interrupt at that time.  The rest is not lost,
 *  but the counter catches up at twice its speed, so that the guest neither
 *  sees that the interrupt was late nor misses one.  If it is more than 100 ms
 *  behind, the host is too slow for the guest, and the counter gets the rest at
 *  once.  (This is how mips_count_update() in cpu_mips_coproc.c does it, too.)
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/time.h>

struct down_counter {
	uint32_t	value;
	int64_t		updated;	/*  host time, in us  */
	uint64_t	remainder;	/*  in 1/1000000 of a clock  */
	int64_t		behind;		/*  counts still to be done  */
};


static inline int64_t down_counter_host_time(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (int64_t) tv.tv_sec * 1000000 + tv.tv_usec;
}


/*  Starts counting from a new value, or from the current one:  */
static inline void down_counter_start(struct down_counter *c, uint32_t value)
{
	c->value = value;
	c->updated = down_counter_host_time();
	c->remainder = 0;
	c->behind = 0;
}


/*
 *  down_counter_update():
 *
 *  Brings a running counter up to date. It counts at 1/divider of clock_hz.
 *  After each end, it runs for another period counts, or stays 0 if period
 *  is 0.
 *
 *  Returns true if the counter reached its end.
 */
static inline bool down_counter_update(struct down_counter *c,
	uint32_t clock_hz, uint32_t divider, uint64_t period)
{
	int64_t now = down_counter_host_time(), us = now - c->updated;
	uint64_t left = c->value != 0? c->value : period, n = 0;
	int64_t too_late = clock_hz / divider / 10;	/*  100 ms  */
	bool end = false;

	c->updated = now;

	/*  A running guest gets here much more often than once per second. If
	    it didn't, the emulator was paused, or the host's clock was
	    changed.  */
	if (us > 0 && us <= 1000000) {
		uint64_t t = (uint64_t) us * clock_hz + c->remainder;
		uint64_t one = (uint64_t) 1000000 * divider;
		n = t / one;
		c->remainder = t % one;
	}

	if (left == 0)
		return false;

	c->behind += n;
	n *= 2;
	if (n > (uint64_t) c->behind || c->behind > too_late)
		n = c->behind;

	if (n >= left) {
		end = true;
		if (period == 0) {
			c->value = 0;
			c->behind = 0;
			return true;
		}
		if (c->behind <= too_late)
			n = left;
		left = period - (n - left) % period;
	} else
		left -= n;

	c->behind -= n;

	/*  (A full period of 2^32 is stored as 0.)  */
	c->value = left;
	return end;
}


#endif	/*  DOWN_COUNTER_H  */
