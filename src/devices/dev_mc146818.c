/*
 *  Copyright (C) 2003-2021  Anders Gavare.  All rights reserved.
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
 *  COMMENT: MC146818 real-time clock
 *
 *  (DS1687 as used in some other machines is also similar to the MC146818.)
 *
 *  This device contains Date/time, the machine's ethernet address (on
 *  DECstation 3100), and can cause periodic (hardware) interrupts.
 *
 *  NOTE: Many register offsets are multiplied by 4 in this code; this is
 *  because I originally wrote it for DECstation 3100 emulation, where the
 *  registered are spaced that way.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "cpu.h"
#include "devices.h"
#include "guest_time.h"
#include "machine.h"
#include "memory.h"
#include "misc.h"

#include "thirdparty/mc146818reg.h"


#define	to_bcd(x)	( ((x)/10) * 16 + ((x)%10) )
#define	from_bcd(x)	( ((x)>>4) * 10 + ((x)&15) )

/*  #define MC146818_DEBUG  */

#define	MC146818_TICK_SHIFT	14


/*  256 on DECstation, SGI uses reg at 72*4 as the Century  */
#define	N_REGISTERS	1024
/*  The second 64 bytes of a 128-byte RTC (a DS12887 style part):  */
#define	EXT_START	0x40
#define	EXT_LEN		64
/*  The time in the NVRAM file, see below:  */
#define	CLOCK_LEN	(8 + 8 + 8 + 1)

struct mc_data {
	int		access_style;
	bool		fixed_32khz;	/*  timebase is always 32.768 kHz  */
	int		last_addr;

	int		register_choice;
	int		reg[N_REGISTERS];
	int		addrdiv;

	int		use_bcd;

	int		timebase_hz;
	int		interrupt_hz;
	int		old_interrupt_hz;
	struct interrupt irq;
	double		periodic_start;	/*  host time the rate was set  */
	int64_t		periodic_count;	/*  periods counted since then  */
	int		pending_timer_interrupts;
	int		pf_tick;	/*  a period has passed  */

	int		previous_second;
	int		n_seconds_elapsed;
	int		uip_threshold;
	int64_t		uip_read;	/*  guest_time_us() of the last one  */
	int		uip_polls;	/*  ... and how many in a row without it  */

	int		ugly_netbsd_prep_hack_done;
	int		ugly_netbsd_prep_hack_sec;

	int		dec_year_done;	/*  register 63 has been set  */

	/*  The fixed year register value of the DEC access style:  */
	int		dec_year;

	/*  The PC style's year register counts from 1900 + this, if set:  */
	int		year_base;
	int		year_base_arc;	/*  instead, if CMOS byte 3Fh is 1  */

	/*  The NVRAM (registers 14..63, and 64..127 with ext_bank) is kept
	    in this file, if any:  */
	char		*nvram_file;
	bool		nvram_dirty;
	bool		nvram_have_saved;
	bool		ext_bank;
	unsigned char	nvram_saved[MC_NVRAM_SIZE + EXT_LEN];
	time_t		nvram_changed;

	/*
	 *  A time set by the guest, which then runs on from there with
	 *  clock_time().  The day of the week counts on from what was set,
	 *  like on the real chip.
	 */
	int		guest_time_set;
	time_t		guest_base;
	time_t		time_base;	/*  clock_time() then  */
	int		guest_dow;
	int		century_offset;	/*  century register - that of the
					    calendar used here (only SGI)  */
	bool		clock_saved;	/*  the above is in the NVRAM file  */

	/*  The time in the NVRAM file, which is kept as it is while the
	    clock runs from a given date (see guest_time.c):  */
	unsigned char	file_clock[CLOCK_LEN];
	bool		have_file_clock;

	time_t		last_update;	/*  for the Update-ended flag  */

	/*  The updates can be stopped, see clock_stopped():  */
	int64_t		behind_us;	/*  clock_time_us() is late by this  */
	time_t		stop_time;	/*  clock_time() when stopped  */
	bool		time_written;	/*  ... and written to since then  */
};


/*
 *  clock_time_us(), clock_time():
 *
 *  guest_time_us(), without the time for which the guest has stopped the clock.
 *  The seconds are those of the same clock as the UIP bit: time() can be some
 *  ms behind gettimeofday(), and a guest that reads the time when UIP has just
 *  been cleared must get the new one.
 */
static int64_t clock_time_us(struct mc_data *d)
{
	return guest_time_us() - d->behind_us;
}

static time_t clock_time(struct mc_data *d)
{
	return clock_time_us(d) / 1000000;
}


/*
 *  divider_reset(), clock_stopped():
 *
 *  Two values of the DV bits hold the divider chain in reset, which stops the
 *  periodic interrupts and the updates; the SET bit stops only the updates
 *  (MC146818A datasheet, pp. 12 to 15).
 */
static bool divider_reset(struct mc_data *d)
{
	return (d->reg[MC_REGA * 4] & MC_BASE_NONE) == MC_BASE_NONE;
}

static bool clock_stopped(struct mc_data *d)
{
	return divider_reset(d) || d->reg[MC_REGB * 4] & MC_REGB_SET;
}


/*
 *  update_irq():
 *
 *  IRQF is set, and the interrupt asserted, while a flag in register C and its
 *  enable bit in register B are both set (MC146818A datasheet, p. 16).
 */
static void update_irq(struct mc_data *d)
{
	int *c = &d->reg[MC_REGC * 4];

	if (*c & d->reg[MC_REGB * 4] & (MC_REGC_PF | MC_REGC_AF | MC_REGC_UF)) {
		*c |= MC_REGC_IRQF;
		INTERRUPT_ASSERT(d->irq);
	} else if (*c & MC_REGC_IRQF) {
		*c &= ~MC_REGC_IRQF;
		INTERRUPT_DEASSERT(d->irq);
	}
}


/*
 *  Ugly hack to fool NetBSD/prep to accept the clock.  (See mcclock_isa_match
 *  in NetBSD's arch/prep/isa/mcclock_isa.c for details.)
 */
#define	NETBSD_HACK_INIT		0
#define	NETBSD_HACK_FIRST_1		1
#define	NETBSD_HACK_FIRST_2		2
#define	NETBSD_HACK_SECOND_1		3
#define	NETBSD_HACK_SECOND_2		4
#define	NETBSD_HACK_DONE		5


/*
 *  periodic_catch_up():
 *
 *  Counts the periods (of d->interrupt_hz) that have passed in host time
 *  since the rate was set. This is called from the tick function, many
 *  times per period, so that the periods come at their real times: the
 *  host timers (timer.c) run at 65 Hz and delivered 1024 Hz periods in
 *  bursts of 16, and the Avanti's SRM, which counts 1024 Hz interrupts
 *  against the cycle counter, measured 158 MHz instead of 166.
 *
 *  Periods that the guest hasn't taken yet are counted, so that its
 *  clock keeps up with the host's when it falls behind for a while, but
 *  only while periodic interrupts are enabled (a real chip has none to
 *  catch up on from before), and at most a second's worth. A larger
 *  backlog came in a burst that moved the guest's clock ahead by many
 *  seconds at once: the DEC 3000's console enables periodic interrupts
 *  and never takes them, and OSF/1 V3.0's 4 second SCSI selection
 *  watchdog then expired during autoconfig, before the 53C94's 262 ms
 *  selection timeout.
 */
static double host_seconds(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec * 0.000001;
}

static void periodic_catch_up(struct mc_data *d)
{
	int64_t due, n;

	if (d->interrupt_hz <= 0 || divider_reset(d))
		return;

	due = (int64_t) ((host_seconds() - d->periodic_start) *
	    d->interrupt_hz);
	n = due - d->periodic_count;
	if (n <= 0)
		return;
	d->periodic_count = due;

	if (d->reg[MC_REGB * 4] & MC_REGB_PIE) {
		if (n > d->interrupt_hz - d->pending_timer_interrupts)
			n = d->interrupt_hz - d->pending_timer_interrupts;
		if (n > 0)
			d->pending_timer_interrupts += n;
	}
	d->pf_tick = 1;
}


/*
 *  mc146818_set_guest_time():
 *
 *  Makes the clock run on from the time in the registers.  Called when the
 *  guest has written to them, and the updates start again.  (The 5000/1xx
 *  PROM's self-test sets 1999-12-31 23:59:59 and checks that it becomes
 *  2000-01-01.)
 *
 *  The chip doesn't know what the year register counts from, only that every
 *  fourth one is a leap year.  That is different from guest to guest, but
 *  always a multiple of 4 years (1900, 1920, 1952, or 1980), so the calendar
 *  of 1970 to 2069 does for all of them.
 *
 *  A guest that counts from 1920 in binary writes values above 99.  XXX guess:
 *  they are kept, and counted on from.  They are the years from 2400 on here.
 */
#define	YEARS_ABOVE_99		2300

/*  The DS1687's century byte, in bank 1. (Elsewhere, this is NVRAM, or doesn't
    exist.)  */
#define	DS1687_CENTURY		72

static void mc146818_set_guest_time(struct mc_data *d)
{
	struct tm tm;
	int r[10], i, hour = d->reg[4 * MC_HOUR];
	int century = d->reg[4 * DS1687_CENTURY];
	bool pm = false;

	for (i = MC_SEC; i <= MC_YEAR; i++)
		r[i] = d->use_bcd? from_bcd(d->reg[4 * i]) : d->reg[4 * i];

	if (!(d->reg[MC_REGB * 4] & MC_REGB_24HR)) {
		pm = hour & 0x80;
		hour &= 0x7f;
		r[MC_HOUR] = (d->use_bcd? from_bcd(hour) : hour) % 12 +
		    (pm? 12 : 0);
	}

	memset(&tm, 0, sizeof(tm));
	tm.tm_sec  = r[MC_SEC];
	tm.tm_min  = r[MC_MIN];
	tm.tm_hour = r[MC_HOUR];
	tm.tm_mday = r[MC_DOM];
	tm.tm_mon  = r[MC_MONTH] - 1;
	if (r[MC_YEAR] > 99)
		tm.tm_year = r[MC_YEAR] + YEARS_ABOVE_99 - 1900;
	else
		tm.tm_year = r[MC_YEAR] < 70? r[MC_YEAR] + 100 : r[MC_YEAR];

	d->century_offset = (d->use_bcd? from_bcd(century) : century) -
	    (tm.tm_year + 1900) / 100;

	d->guest_base = timegm(&tm);
	d->time_base = clock_time(d);
	d->guest_dow = r[MC_DOW] >= 1 && r[MC_DOW] <= 7? r[MC_DOW] : 1;
	d->guest_time_set = 1;
	d->last_update = d->time_base;
	d->clock_saved = false;
}


/*
 *  NVRAM file:  the 50 bytes of registers 14..63, which the machine's
 *  firmware keeps its settings in (e.g. the DECstation PROM's boot and
 *  console variables).  It is read when the machine starts (if it
 *  exists), and written after changes, at most once a second, and when
 *  gxemul exits or resets the machine.
 *
 *  A time that the guest has set follows, as the battery-backed clock
 *  keeps it: "GXCLOCK1", the guest's and the host's time then (64-bit
 *  little-endian) and the day of the week.  The clock runs on while
 *  gxemul isn't running.  (Older versions read only the 50 bytes.)
 *  With a given date (see guest_time.c), that time isn't used, and stays
 *  in the file as it is.
 *
 *  With a 128-byte RTC (ext_bank), registers 64..127 follow, after
 *  "GXRTC128": the AlphaStation 200's SRM console keeps TIMER_TPS in
 *  4Fh, for one.
 */

static int nvram_len(struct mc_data *d)
{
	return MC_NVRAM_SIZE + (d->ext_bank? EXT_LEN : 0);
}

static int nvram_reg(int i)
{
	return i < MC_NVRAM_SIZE? MC_NVRAM_START + i :
	    EXT_START + i - MC_NVRAM_SIZE;
}

#define	CLOCK_MAGIC	"GXCLOCK1"
#define	EXT_MAGIC	"GXRTC128"

static void put_le64(unsigned char *p, uint64_t x)
{
	for (int i = 0; i < 8; i++)
		p[i] = x >> (8 * i);
}

static uint64_t get_le64(const unsigned char *p)
{
	uint64_t x = 0;
	for (int i = 7; i >= 0; i--)
		x = (x << 8) | p[i];
	return x;
}

#define	MAX_NVRAMS	4
static struct mc_data *nvrams[MAX_NVRAMS];
static int n_nvrams;

static bool nvram_has_changed(struct mc_data *d)
{
	int i;

	if (d->guest_time_set && !d->clock_saved && !guest_time_is_set())
		return true;
	if (!d->nvram_have_saved)
		return d->nvram_dirty;
	for (i = 0; i < nvram_len(d); i++)
		if ((unsigned char) d->reg[4 * nvram_reg(i)] !=
		    d->nvram_saved[i])
			return true;
	return false;
}

static void nvram_write(struct mc_data *d)
{
	unsigned char buf[MC_NVRAM_SIZE + CLOCK_LEN + 8 + EXT_LEN];
	unsigned char saved[MC_NVRAM_SIZE + EXT_LEN];
	size_t len = MC_NVRAM_SIZE;
	FILE *f;
	int i;

	for (i = 0; i < nvram_len(d); i++)
		saved[i] = d->reg[4 * nvram_reg(i)];
	memcpy(buf, saved, MC_NVRAM_SIZE);
	if (guest_time_is_set()) {
		if (d->have_file_clock) {
			memcpy(buf + len, d->file_clock, CLOCK_LEN);
			len += CLOCK_LEN;
		}
	} else if (d->guest_time_set) {
		/*  (guest_time_us() is the host's time here.)  */
		memcpy(buf + len, CLOCK_MAGIC, 8);
		put_le64(buf + len + 8, (uint64_t) d->guest_base);
		put_le64(buf + len + 16, (uint64_t) (d->time_base +
		    d->behind_us / 1000000));
		buf[len + 24] = d->guest_dow;
		len += CLOCK_LEN;
	}
	if (d->ext_bank) {
		memcpy(buf + len, EXT_MAGIC, 8);
		memcpy(buf + len + 8, saved + MC_NVRAM_SIZE, EXT_LEN);
		len += 8 + EXT_LEN;
	}
	f = fopen(d->nvram_file, "wb");
	if (f == NULL || fwrite(buf, 1, len, f) != len) {
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG,  "[ mc146818: could not write the NVRAM to "
		    "%s ]", d->nvram_file);
		d->nvram_file = NULL;
	} else {
		memcpy(d->nvram_saved, saved, nvram_len(d));
		d->nvram_have_saved = true;
		d->clock_saved = d->guest_time_set;
	}
	if (f != NULL)
		fclose(f);
	d->nvram_dirty = false;
}

static void nvram_read(struct mc_data *d)
{
	unsigned char buf[MC_NVRAM_SIZE + CLOCK_LEN + 8 + EXT_LEN + 1];
	FILE *f = fopen(d->nvram_file, "rb");
	size_t len, pos;
	int i;

	if (f == NULL)
		return;		/*  (A new NVRAM: it is written when set.)  */
	len = fread(buf, 1, sizeof(buf), f);
	if (len >= MC_NVRAM_SIZE) {
		for (i = 0; i < MC_NVRAM_SIZE; i++)
			d->reg[4 * (MC_NVRAM_START + i)] = buf[i];
		d->nvram_have_saved = true;
		d->dec_year_done = 1;
		for (pos = MC_NVRAM_SIZE; pos + 8 <= len; ) {
			unsigned char *p = buf + pos;
			if (memcmp(p, CLOCK_MAGIC, 8) == 0 &&
			    pos + CLOCK_LEN <= len) {
				pos += CLOCK_LEN;
				memcpy(d->file_clock, p, CLOCK_LEN);
				d->have_file_clock = true;
				if (guest_time_is_set())
					continue;
				d->guest_base = (time_t) get_le64(p + 8);
				d->time_base = (time_t) get_le64(p + 16);
				d->guest_dow = p[24];
				if (d->guest_dow < 1 || d->guest_dow > 7)
					d->guest_dow = 1;
				d->guest_time_set = 1;
				d->clock_saved = true;
			} else if (memcmp(p, EXT_MAGIC, 8) == 0 &&
			    pos + 8 + EXT_LEN <= len) {
				if (d->ext_bank)
					for (i = 0; i < EXT_LEN; i++)
						d->reg[4 * (EXT_START + i)] =
						    p[8 + i];
				pos += 8 + EXT_LEN;
			} else
				break;
		}
		for (i = 0; i < nvram_len(d); i++)
			d->nvram_saved[i] = d->reg[4 * nvram_reg(i)];
	} else
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG,  "[ mc146818: %s is too short to be an NVRAM; "
		    "ignored ]", d->nvram_file);
	fclose(f);
}


/*
 *  dev_mc146818_save_nvram():
 *
 *  Writes the NVRAMs that have changed to their files.
 */
void dev_mc146818_save_nvram(void)
{
	int i;

	for (i = 0; i < n_nvrams; i++)
		if (nvrams[i]->nvram_file != NULL &&
		    nvram_has_changed(nvrams[i]))
			nvram_write(nvrams[i]);
}


/*
 *  registers_time():
 *
 *  Returns the date and time in the registers at clock_time() t, as seconds
 *  since 1970-01-01.
 */
static time_t registers_time(struct mc_data *d, time_t t)
{
	return d->guest_time_set? d->guest_base + (t - d->time_base) : t;
}


/*
 *  alarm_matches():
 *
 *  Each update compares the three alarm bytes with the time. They are in the
 *  same format as the time, and C0h to FFh match any time (MC146818A datasheet,
 *  pp. 11 and 14).
 */
static bool alarm_matches(struct mc_data *d, time_t t)
{
	static const int alarm_regs[3] = { MC_ASEC, MC_AMIN, MC_AHOUR };
	int s = registers_time(d, t) % 86400, v[3], flag = 0;

	if (s < 0)
		s += 86400;
	v[0] = s % 60;
	v[1] = s / 60 % 60;
	v[2] = s / 3600;

	/*  (As in mc146818_update_time().)  */
	if (d->guest_time_set && !(d->reg[MC_REGB * 4] & MC_REGB_24HR)) {
		flag = v[2] >= 12? 0x80 : 0;
		v[2] = (v[2] + 11) % 12 + 1;
	}

	for (int i = 0; i < 3; i++) {
		int alarm = d->reg[4 * alarm_regs[i]];
		int x = d->use_bcd? to_bcd(v[i]) : v[i];

		if (i == 2)
			x |= flag;
		if ((alarm & 0xc0) != 0xc0 && alarm != x)
			return false;
	}
	return true;
}


DEVICE_TICK(mc146818)
{
	struct mc_data *d = (struct mc_data *) extra;
	int pti;
	time_t now = clock_time(d);

	periodic_catch_up(d);
	pti = d->pending_timer_interrupts;

	/*
	 *  Once a second (unless the updates are stopped), the time is
	 *  updated, and the Update-ended flag set, with an interrupt if
	 *  UIE is enabled.  The same goes for the alarm flag and AIE, if the
	 *  time is that of the alarm.  (If some updates have been missed, one
	 *  of them may have been the alarm's.)
	 *  Also check whether the NVRAM has changed and settled (no writes in
	 *  the current second), and persist it.
	 */
	if (now != d->last_update) {
		time_t t = d->last_update;

		if (t < now - 86400)	/*  The alarm comes once a day.  */
			t = now - 86400;
		while (!clock_stopped(d) && ++ t <= now)
			if (alarm_matches(d, t)) {
				d->reg[MC_REGC * 4] |= MC_REGC_AF;
				break;
			}

		d->last_update = now;
		if (d->nvram_file != NULL && now != d->nvram_changed) {
			if (nvram_has_changed(d))
				nvram_write(d);
			else
				d->nvram_dirty = false;
		}
		if (!clock_stopped(d))
			d->reg[MC_REGC * 4] |= MC_REGC_UF;
	}

	/*
	 *  The periodic flag is set once per period whether or not PIE is
	 *  set; PIE only makes it interrupt.  (Linux on the DECstation
	 *  polls PF with PIE off, to measure the speed of its other timer.)
	 */
	if (d->pf_tick) {
		d->pf_tick = 0;
		if (d->interrupt_hz > 0)
			d->reg[MC_REGC * 4] |= MC_REGC_PF;
	}

	if ((d->reg[MC_REGB * 4] & MC_REGB_PIE) && pti > 0) {
#if 0
		/*  For debugging, to see how much the interrupts are
		    lagging behind the real clock:  */
		{
			static int x = 0;
			if (++x == 1) {
				x = 0;
				printf("%i ", pti);
				fflush(stdout);
			}
		}
#endif

		d->reg[MC_REGC * 4] |= MC_REGC_PF;
	}

	update_irq(d);
}


/*
 *  dev_mc146818_jazz_access():
 *
 *  It seems like JAZZ machines accesses the mc146818 by writing one byte to
 *  0x90000070 and then reading or writing another byte at 0x......0004000.
 */
DEVICE_ACCESS(mc146818_jazz)
{
	struct mc_data *d = (struct mc_data *) extra;

#ifdef MC146818_DEBUG
	if (writeflag == MEM_WRITE) {
		int i;
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "[ mc146818_jazz: write to addr=0x%04x: ",
		    (int)relative_addr);
		for (i=0; i<len; i++)
			debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "%02x ", data[i]);
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "]\n");
	} else
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "[ mc146818_jazz: read from addr=0x%04x ]",
		    (int)relative_addr);
#endif

	if (writeflag == MEM_WRITE) {
		d->last_addr = data[0];
		return 1;
	} else {
		data[0] = d->last_addr;
		return 1;
	}
}


/*
 *  mc146818_update_time():
 *
 *  This function updates the MC146818 registers to the guest's
 *  time.
 */
static void mc146818_update_time(struct mc_data *d)
{
	struct tm *tmp;
	time_t timet;

	if (d->guest_time_set) {
		int days;

		timet = registers_time(d, clock_time(d));
		tmp = gmtime(&timet);

		/*  This is negative if the host's clock was set back. (The
		    guest's time is never far before 1970.)  */
		days = (timet / 86400 - d->guest_base / 86400) % 7;
		if (days < 0)
			days += 7;

		d->reg[4 * MC_SEC]   = tmp->tm_sec;
		d->reg[4 * MC_MIN]   = tmp->tm_min;
		d->reg[4 * MC_HOUR]  = tmp->tm_hour;
		d->reg[4 * MC_DOW]   = (d->guest_dow - 1 + days) % 7 + 1;
		d->reg[4 * MC_DOM]   = tmp->tm_mday;
		d->reg[4 * MC_MONTH] = tmp->tm_mon + 1;
		if (tmp->tm_year >= YEARS_ABOVE_99 + 100 - 1900)
			d->reg[4 * MC_YEAR] = (tmp->tm_year + 1900 -
			    YEARS_ABOVE_99) & 255;
		else
			d->reg[4 * MC_YEAR] = tmp->tm_year % 100;

		/*  The DS1687 counts the century, too:  */
		if (d->access_style == MC146818_SGI) {
			int c = (tmp->tm_year + 1900) / 100 + d->century_offset;
			d->reg[4 * DS1687_CENTURY] = d->use_bcd?
			    to_bcd(c) : c;
		}

		if (!(d->reg[MC_REGB * 4] & MC_REGB_24HR))
			d->reg[4 * MC_HOUR] = (tmp->tm_hour + 11) % 12 + 1;

		if (d->use_bcd) {
			static const int regs[7] = { MC_SEC, MC_MIN, MC_HOUR,
			    MC_DOW, MC_DOM, MC_MONTH, MC_YEAR };
			for (int i = 0; i < 7; i++)
				d->reg[4 * regs[i]] =
				    to_bcd(d->reg[4 * regs[i]]);
		}

		if (!(d->reg[MC_REGB * 4] & MC_REGB_24HR) && tmp->tm_hour >= 12)
			d->reg[4 * MC_HOUR] |= 0x80;
		return;
	}

	timet = clock_time(d);
	tmp = gmtime(&timet);

	d->reg[4 * MC_SEC]   = tmp->tm_sec;
	d->reg[4 * MC_MIN]   = tmp->tm_min;
	d->reg[4 * MC_HOUR]  = tmp->tm_hour;
	d->reg[4 * MC_DOW]   = tmp->tm_wday + 1;
	d->reg[4 * MC_DOM]   = tmp->tm_mday;
	d->reg[4 * MC_MONTH] = tmp->tm_mon + 1;
	d->reg[4 * MC_YEAR]  = tmp->tm_year;

	/*
	 *  Special hacks for emulating the behaviour of various machines:
	 */
	switch (d->access_style) {
	case MC146818_MALTA:
		/*
		 *  Linux and NetBSD/evbmips disagree about the year on Malta:
		 *  Linux stores the last two digits (mc146818_decode_year()),
		 *  but NetBSD counts from 1920, as on the Algor boards (see
		 *  sys/arch/evbmips/isa/mcclock_isa.c).  The real chip has
		 *  what the guest wrote the last time.  NetBSD always sets
		 *  SQWE and binary mode when it finds the chip; Linux never
		 *  changes SQWE.
		 */
		if (!(d->reg[MC_REGB * 4] & MC_REGB_SQWE)) {
			d->reg[4 * MC_YEAR] %= 100;
			break;
		}
		// fall through
	case MC146818_ALGOR:
		/*
		 *  Algorithmics' PMON counts from 1920 (NetBSD 1.6 to 3,
		 *  sys/arch/algor/dev/mcclock.c: ALGOR_YEAR_OFFSET, and
		 *  NetBSD 6 and later).  NetBSD 4 and 5 count from 1980 on
		 *  Algor, and show a year that is 60 years too late.
		 */
		d->reg[4 * MC_YEAR] -= 20;
		if (d->use_bcd)
			d->reg[4 * MC_YEAR] %= 100;
		break;
	case MC146818_ARC_NEC:
		d->reg[4 * MC_YEAR] += (0x18 - 104);
		break;
	case MC146818_ARC_JAZZ:
		/*  ARC counts from 1980 (NetBSD/arc, in mcclock_jazzio.c, and
		    NT do, too).  */
		d->reg[4 * MC_YEAR] -= 80;
		break;
	case MC146818_CATS:
	case MC146818_PC_CMOS:
		if (d->year_base_arc && d->reg[4 * 0x3f] == 1)
			d->reg[4 * MC_YEAR] -= d->year_base_arc;
		else if (d->year_base)
			d->reg[4 * MC_YEAR] -= d->year_base;
		else
			d->reg[4 * MC_YEAR] %= 100;
		break;
	case MC146818_SGI:
		/*
		 *  NetBSD/sgimips assumes data in BCD format.
		 *  Also, IRIX stores the year value in a weird
		 *  format, according to ../arch/sgimips/sgimips/clockvar.h
		 *  in NetBSD:
		 *
		 *  "If year < 1985, store (year - 1970), else
		 *   (year - 1940). This matches IRIX semantics."
		 *
		 *  Another rule: It seems that a real SGI IP32 box
		 *  uses the value 5 for the year 2005.
		 */
		d->reg[4 * MC_YEAR] =
		    d->reg[4 * MC_YEAR] >= 100 ?
			(d->reg[4 * MC_YEAR] - 100) :
		      (
			d->reg[4 * MC_YEAR] < 85 ?
			  (d->reg[4 * MC_YEAR] - 30 + 40)
			: (d->reg[4 * MC_YEAR] - 40)
		      );
		/*  Century:  */
		d->reg[4 * DS1687_CENTURY] = 19 + (tmp->tm_year / 100);
		break;
	case MC146818_DEC:
		/*
		 *  DECstations must have 72 or 73 in the Year field, or
		 *  Ultrix screems. This is also mentioned in NetBSD's
		 *  mcclock.c.  Unfortunately, this means that NetBSD cannot
		 *  know what year it actually is, so it has to deduce it
		 *  from the filesystem. (The DEC 3000's OSF/1 wants 70, see
		 *  dev_mc146818_init().)
		 */
		d->reg[4 * MC_YEAR] = d->dec_year;

		/*
		 *  On the DECstations, the time of the year is kept in a 1972
		 *  calendar (a leap year), as the PROMs, Ultrix, and NetBSD
		 *  read and set it: day n of this year is day n of 1972.
		 *  (After February of other years, that's the date of the day
		 *  before; the host's date made Ultrix a day ahead.)
		 */
		if (d->dec_year == 72) {
			static const int mdays_1972[12] = { 31, 29, 31, 30,
			    31, 30, 31, 31, 30, 31, 30, 31 };
			int yday = tmp->tm_yday, mon = 0;

			while (mon < 11 && yday >= mdays_1972[mon])
				yday -= mdays_1972[mon++];
			d->reg[4 * MC_MONTH] = mon + 1;
			d->reg[4 * MC_DOM]   = yday + 1;
		}

		/*
		 *  Linux on DECstation stores the year in register 63,
		 *  but no other DECstation OS does? (Hm.)  It is NVRAM,
		 *  though, which the 5000/1xx PROM's self-test writes
		 *  and reads back, so it's only set here at first.
		 */
		if (!d->dec_year_done) {
			d->reg[4 * 63] = tmp->tm_year - 100;
			if (d->use_bcd)
				d->reg[4 * 63] = to_bcd(d->reg[4 * 63]);
			d->dec_year_done = 1;
		}
		break;
	}

	if (d->use_bcd) {
		d->reg[4 * MC_SEC]   = to_bcd(d->reg[4 * MC_SEC]);
		d->reg[4 * MC_MIN]   = to_bcd(d->reg[4 * MC_MIN]);
		d->reg[4 * MC_HOUR]  = to_bcd(d->reg[4 * MC_HOUR]);
		d->reg[4 * MC_DOW]   = to_bcd(d->reg[4 * MC_DOW]);
		d->reg[4 * MC_DOM]   = to_bcd(d->reg[4 * MC_DOM]);
		d->reg[4 * MC_MONTH] = to_bcd(d->reg[4 * MC_MONTH]);
		d->reg[4 * MC_YEAR]  = to_bcd(d->reg[4 * MC_YEAR]);

		if (d->access_style == MC146818_SGI)
			d->reg[4 * DS1687_CENTURY] =
			    to_bcd(d->reg[4 * DS1687_CENTURY]);
	}
}


/*
 *  stop_clock(), start_clock():
 *
 *  To be called when clock_stopped() has changed.  The registers keep the time
 *  while the clock is stopped, and it runs on from there, or from what the
 *  guest has written to them.
 *
 *  SET doesn't stop the divider chain, so the updates still come at the same
 *  point of each second after it.  But the first one after a reset of the
 *  divider comes half a second later (MC146818A datasheet, p. 13).
 */
static void stop_clock(struct mc_data *d)
{
	mc146818_update_time(d);
	d->stop_time = clock_time(d);
	d->time_written = false;
}

static void start_clock(struct mc_data *d, bool was_reset)
{
	int64_t us = was_reset? 500000 : clock_time_us(d) % 1000000;

	d->behind_us = guest_time_us() - ((int64_t) d->stop_time * 1000000 +
	    us);
	d->last_update = d->stop_time;
	if (d->time_written)
		mc146818_set_guest_time(d);
}


/*
 *  update_in_progress():
 *
 *  Returns the UIP bit. Once a second, unless the updates are stopped,
 *  it is set 244 us before the update cycle, which takes 1984 us with a 32 kHz
 *  time base, and cleared when the registers have the new time (MC146818A
 *  datasheet, pp. 13 and 14, table 6).
 *
 *  Some guests poll it until it is set (NetBSD/prep 2.1, Linux). If the
 *  emulator didn't run for a moment, and the guest would have seen the bit if
 *  it had, then the guest's next read still returns it. Otherwise, e.g. Linux
 *  would measure two seconds instead of one.
 *
 *  NetBSD/prep 2.1 gives up after 1000000 reads. They take longer than a second
 *  on a real ISA bus, but not always here. So the last ones return it, too,
 *  except for a CPU whose count register the guest compares with the clock.
 */
#define	UIP_US		(244 + 1984)
#define	UIP_MAX_GAP_US	100000
#define	UIP_MAX_POLLS	900000

static bool update_in_progress(struct mc_data *d, bool limit_polls)
{
	int64_t now = clock_time_us(d), last_read = d->uip_read;
	int64_t us = now % 1000000;

	d->uip_read = now;

	if (clock_stopped(d))
		return false;
	if (us >= 1000000 - UIP_US || (last_read < now - us - UIP_US &&
	    last_read >= now - UIP_MAX_GAP_US) ||
	    (++ d->uip_polls >= UIP_MAX_POLLS && limit_polls)) {
		d->uip_polls = 0;
		return true;
	}

	return false;
}


DEVICE_ACCESS(mc146818)
{
	struct mc_data *d = (struct mc_data *) extra;
	struct tm *tmp;
	time_t timet;
	bool count_is_time;
#ifdef MC146818_DEBUG
	size_t i;
#endif

	/*  NOTE/TODO: This access function only handles 8-bit accesses!  */

	relative_addr /= d->addrdiv;

	/*  Different ways of accessing the registers:  */
	switch (d->access_style) {
	case MC146818_ALGOR:
	case MC146818_MALTA:
	case MC146818_CATS:
	case MC146818_PC_CMOS:
		if ((relative_addr & 1) == 0x00) {
			if (writeflag == MEM_WRITE) {
				d->last_addr = data[0];
				return 1;
			} else {
				data[0] = d->last_addr;
				return 1;
			}
		} else
			relative_addr = d->last_addr * 4;
		break;
	case MC146818_ARC_NEC:
		if (relative_addr == 0x01) {
			if (writeflag == MEM_WRITE) {
				d->last_addr = data[0];
				return 1;
			} else {
				data[0] = d->last_addr;
				return 1;
			}
		} else if (relative_addr == 0x00)
			relative_addr = d->last_addr * 4;
		else {
			debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "[ mc146818: not accessed as an "
			    "MC146818_ARC_NEC device! ]\n");
		}
		break;
	case MC146818_ARC_JAZZ:
		/*  See comment for dev_mc146818_jazz_access().  */
		relative_addr = d->last_addr * 4;
		break;
	case MC146818_DEC:
		/*
		 *  The registers repeat through the RTC's address range, as
		 *  on the DECstations' boards (whose PROMs copy their NVRAM
		 *  with loops that go two registers past the last one).
		 */
		relative_addr &= DEV_MC146818_LENGTH - 1;
		break;
	case MC146818_SGI:
		/*
		 *  This device was originally written for DECstation
		 *  emulation, so no changes are necessary for that access
		 *  style.
		 *
		 *  SGI access bytes 0x0..0xd at offsets 0x0yz..0xdyz, where yz
		 *  should be ignored. It works _almost_ as DEC, if offsets are
		 *  divided by 0x40.
		 */
		break;
	case MC146818_PMPPC:
		relative_addr *= 4;
		break;
	default:
		;
	}

#ifdef MC146818_DEBUG
	if (writeflag == MEM_WRITE) {
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "[ mc146818: write to addr=0x%04x (len %i): ",
		    (int)relative_addr, (int)len);
		for (i=0; i<len; i++)
			debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "0x%02x ", data[i]);
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "]\n");
	}
#endif

	/*
	 *  Linux on at least sgimips and evbmips (Malta) measures the speed of
	 *  the MIPS count register from one UIP bit to the next. Where count
	 *  follows the host's clock, as this one does, that must be the right
	 *  speed, or else the guest's clock is wrong; elsewhere, see the comment
	 *  about uip_threshold below. Other CPUs get the real UIP bit, too.
	 *
	 *  (The flags in register C are not touched here: the tick function
	 *  sets them when a second or a period has passed.  Sprite counts its
	 *  seconds only on UF, and Linux on the DECstation polls PF.)
	 */
	if (relative_addr == MC_REGA*4) {
		count_is_time = cpu->cpu_family->arch == ARCH_MIPS &&
		    mips_count_is_host_time(cpu);
		timet = clock_time(d);
		tmp = gmtime(&timet);
		if (tmp->tm_sec != d->previous_second) {
			d->n_seconds_elapsed ++;
			d->previous_second = tmp->tm_sec;
		}
		if (d->n_seconds_elapsed >
		    (count_is_time? 0 : d->uip_threshold)) {
			d->n_seconds_elapsed = 0;
			d->reg[MC_REGA * 4] |= MC_REGA_UIP;
		} else
			d->reg[MC_REGA * 4] &= ~MC_REGA_UIP;

		if (cpu->cpu_family->arch != ARCH_MIPS || count_is_time) {
			d->reg[MC_REGA * 4] &= ~MC_REGA_UIP;
			if (update_in_progress(d, !count_is_time))
				d->reg[MC_REGA * 4] |= MC_REGA_UIP;
		}
		if (clock_stopped(d))
			d->reg[MC_REGA * 4] &= ~MC_REGA_UIP;
	}

	/*  RTC data is in either BCD format or binary:  */
	if (d->use_bcd)
		d->reg[MC_REGB * 4] &= ~(1 << 2);
	else
		d->reg[MC_REGB * 4] |= (1 << 2);

	/*  RTC date/time is always Valid:  */
	d->reg[MC_REGD * 4] |= MC_REGD_VRT;

	if (writeflag == MEM_WRITE) {
		/*  WRITE:  */
		bool was_reset = divider_reset(d);
		bool was_stopped = clock_stopped(d);
		int newb;

		if (relative_addr % 4 == 0 &&
		    relative_addr >= MC_NVRAM_START * 4 && relative_addr <
		    (d->ext_bank? EXT_START + EXT_LEN : MC_NVRAM_START +
		    MC_NVRAM_SIZE) * 4 &&
		    d->reg[relative_addr] != data[0]) {
			d->nvram_dirty = true;
			d->nvram_changed = clock_time(d);
		}

		switch (relative_addr) {
		case MC_REGA*4:
			if ((data[0] & MC_REGA_DVMASK) == MC_BASE_32_KHz)
				d->timebase_hz = 32000;
			if ((data[0] & MC_REGA_DVMASK) == MC_BASE_1_MHz)
				d->timebase_hz = 1000000;
			if ((data[0] & MC_REGA_DVMASK) == MC_BASE_4_MHz)
				d->timebase_hz = 4000000;
			if (d->fixed_32khz)
				d->timebase_hz = 32000;
			switch (data[0] & MC_REGA_RSMASK) {
			case MC_RATE_NONE:
				d->interrupt_hz = 0;
				break;
			case MC_RATE_1:
				if (d->timebase_hz == 32000)
					d->interrupt_hz = 256;
				else
					d->interrupt_hz = 32768;
				break;
			case MC_RATE_2:
				if (d->timebase_hz == 32000)
					d->interrupt_hz = 128;
				else
					d->interrupt_hz = 16384;
				break;
			case MC_RATE_8192_Hz:	d->interrupt_hz = 8192;	break;
			case MC_RATE_4096_Hz:	d->interrupt_hz = 4096;	break;
			case MC_RATE_2048_Hz:	d->interrupt_hz = 2048;	break;
			case MC_RATE_1024_Hz:	d->interrupt_hz = 1024;	break;
			case MC_RATE_512_Hz:	d->interrupt_hz = 512;	break;
			case MC_RATE_256_Hz:	d->interrupt_hz = 256;	break;
			case MC_RATE_128_Hz:	d->interrupt_hz = 128;	break;
			case MC_RATE_64_Hz:	d->interrupt_hz = 64;	break;
			case MC_RATE_32_Hz:	d->interrupt_hz = 32;	break;
			case MC_RATE_16_Hz:	d->interrupt_hz = 16;	break;
			case MC_RATE_8_Hz:	d->interrupt_hz = 8;	break;
			case MC_RATE_4_Hz:	d->interrupt_hz = 4;	break;
			case MC_RATE_2_Hz:	d->interrupt_hz = 2;	break;
			default:/*  debugmsg(SUBSYS_DEVICE, "dev_mc146818", VERBOSITY_DEBUG, "[ mc146818: unimplemented "
				    "MC_REGA RS: %i ]\n",
				    data[0] & MC_REGA_RSMASK);  */
				;
			}

			if (d->interrupt_hz != d->old_interrupt_hz) {
				d->old_interrupt_hz = d->interrupt_hz;

				d->periodic_start = host_seconds();
				d->periodic_count = 0;
			}

			d->reg[MC_REGA * 4] =
			    data[0] & (MC_REGA_RSMASK | MC_REGA_DVMASK);

			if (was_reset && !divider_reset(d)) {
				d->periodic_start = host_seconds();
				d->periodic_count = 0;
			}
			if (clock_stopped(d) && !was_stopped)
				stop_clock(d);
			else if (!clock_stopped(d) && was_stopped)
				start_clock(d, true);
			break;
		case MC_REGB*4:
			/*
			 *  The clock runs on in the format (BCD or binary)
			 *  of the new value: the KN03-AA PROM's 3/rtc/regs
			 *  test writes its patterns with 0x80 (SET, BCD),
			 *  puts back the binary time, and then writes 0x06,
			 *  which clears SET and sets DM (binary) at once.
			 *
			 *  SET going high clears UIE (MC146818A datasheet,
			 *  p. 15).
			 */
			newb = data[0];
			if (newb & ~d->reg[MC_REGB*4] & MC_REGB_SET)
				newb &= ~MC_REGB_UIE;
			if (data[0] & MC_REGB_SET && !was_stopped)
				stop_clock(d);
			d->use_bcd = (data[0] & (1 << 2)) ? 0 : 1;
			if (!(d->reg[MC_REGB*4] & MC_REGB_PIE))
				d->pending_timer_interrupts = 0;
			d->reg[MC_REGB*4] = newb;
			if (!clock_stopped(d) && was_stopped)
				start_clock(d, false);
			update_irq(d);

			/*  debugmsg(SUBSYS_DEVICE, "dev_mc146818", VERBOSITY_DEBUG, "[ mc146818: write to MC_REGB, data[0] "
			    "= 0x%02x ]\n", data[0]);  */
			break;
		case MC_REGC*4:
		case MC_REGD*4:
			/*  Read-only (MC146818A datasheet, p. 16).  */
			break;
		case 0x128:
			d->reg[relative_addr] = data[0];
			if (data[0] & 8) {
				int j;

				/*  Used on SGI to power off the machine.  */
				debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "[ md146818: power off ]\n");
				for (j=0; j<cpu->machine->ncpus; j++)
					cpu->machine->cpus[j]->running = false;
			}
			break;
		case 4 * MC_SEC:
		case 4 * MC_MIN:
		case 4 * MC_HOUR:
		case 4 * MC_DOW:
		case 4 * MC_DOM:
		case 4 * MC_MONTH:
		case 4 * MC_YEAR:
		case 4 * DS1687_CENTURY:
			if (relative_addr == 4 * DS1687_CENTURY &&
			    d->access_style != MC146818_SGI) {
				d->reg[relative_addr] = data[0];
				break;
			}
			/*
			 *  A time register written while the clock runs (as
			 *  Tru64 UNIX 5.x does, without the SET bit) takes
			 *  effect at once, as on the real chip.
			 */
			if (!was_stopped)
				mc146818_update_time(d);
			d->reg[relative_addr] = data[0];
			d->time_written = true;
			if (!was_stopped)
				mc146818_set_guest_time(d);
			break;
		default:
			/*  Other registers and the NVRAM.  */
			d->reg[relative_addr] = data[0];
		}
	} else {
		/*  READ:  */
		switch (relative_addr) {
		case 0x01:	/*  Station's ethernet address (6 bytes)  */
		case 0x05:	/*  (on DECstation 3100)  */
		case 0x09:
		case 0x0d:
		case 0x11:
		case 0x15:
			break;
		case 4 * MC_SEC:
			if (d->ugly_netbsd_prep_hack_done < NETBSD_HACK_DONE) {
				d->ugly_netbsd_prep_hack_done ++;
				switch (d->ugly_netbsd_prep_hack_done) {
				case NETBSD_HACK_FIRST_1:
					d->ugly_netbsd_prep_hack_sec =
					    from_bcd(d->reg[relative_addr]);
					break;
				case NETBSD_HACK_FIRST_2:
					d->reg[relative_addr] = to_bcd(
					    d->ugly_netbsd_prep_hack_sec);
					break;
				case NETBSD_HACK_SECOND_1:
				case NETBSD_HACK_SECOND_2:
					d->reg[relative_addr] = to_bcd((1 +
					    d->ugly_netbsd_prep_hack_sec) % 60);
					break;
				}
			}
			// fall through
		case 4 * MC_MIN:
		case 4 * MC_HOUR:
		case 4 * MC_DOW:
		case 4 * MC_DOM:
		case 4 * MC_MONTH:
		case 4 * MC_YEAR:
		case 4 * 63:	/*  63 is used by Linux on DECstation  */
		case 4 * DS1687_CENTURY:
			/*
			 *  If the updates are stopped, then we don't
			 *  automatically update the values.  Otherwise, we
			 *  update them by reading clock_time():
			 */
			if (clock_stopped(d))
				break;

			if (d->ugly_netbsd_prep_hack_done >= NETBSD_HACK_DONE)
				mc146818_update_time(d);
			break;
		case 4 * MC_REGA:
			break;
		case 4 * MC_REGC:	/*  Interrupt ack.  */
			/*  NOTE: Acking is done below, _after_ the
			    register has been read.  */
			break;
		default:;
		}

		data[0] = d->reg[relative_addr];

		if (relative_addr == MC_REGC*4) {
			/*
			 *  Acknowledging an interrupt decreases the
			 *  number of pending "real world" timer ticks.
			 */
			if (d->reg[MC_REGC * 4] & MC_REGC_PF &&
			    d->pending_timer_interrupts > 0)
				d->pending_timer_interrupts --;

			d->reg[MC_REGC * 4] &= MC_REGC_IRQF;
			update_irq(d);
		}
	}

#ifdef MC146818_DEBUG
	if (writeflag == MEM_READ) {
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "[ mc146818: read from addr=0x%04x (len %i): ",
		    (int)relative_addr, (int)len);
		for (i=0; i<len; i++)
			debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "0x%02x ", data[i]);
		debugmsg(SUBSYS_DEVICE, "mc146818", VERBOSITY_DEBUG, "]\n");
	}
#endif

	return 1;
}


/*
 *  dev_mc146818_init():
 *
 *  This needs to work for both DECstation emulation and other machine types,
 *  so it contains both rtc related stuff and the station's Ethernet address.
 */
void dev_mc146818_init(struct machine *machine, struct memory *mem,
	uint64_t baseaddr, char *irq_path, int access_style, int addrdiv)
{
	unsigned char ether_address[6];
	int i, dev_len;
	struct mc_data *d;

	CHECK_ALLOCATION(d = (struct mc_data *) malloc(sizeof(struct mc_data)));
	memset(d, 0, sizeof(struct mc_data));

	d->access_style  = access_style;
	d->addrdiv       = addrdiv;

	INTERRUPT_CONNECT(irq_path, d->irq);

	d->use_bcd = 0;
	switch (access_style) {
	case MC146818_SGI:
	case MC146818_PC_CMOS:
	case MC146818_PMPPC:
		d->use_bcd = 1;
	}

	/*
	 *  The time registers always hold the time in 24-hour form,
	 *  so the battery-backed register B says so from the start, as on a
	 *  machine whose clock was set up long ago. (OSF/1 otherwise "resets
	 *  the TOY from 12-hour mode" and loses the time on every boot.)
	 */
	d->reg[MC_REGB * 4] = MC_REGB_24HR;

	/*  DEC OSes keep a fixed year in the year register and take the real
	    year from the file system: 72 on DECstations (Ultrix), 70 (YRREF)
	    on the DEC 3000 (OSF/1's kn15aa_readtodr() rejects anything else
	    as a "lost battery backup clock").  */
	d->dec_year = machine->machine_type == MACHINE_DEC3000? 70 : 72;

	/*
	 *  On the Alpha PCs, Tru64 UNIX counts the RTC's year from 1952 (its
	 *  readtodr() adds 52, and calls anything before 1996 a "preposterous
	 *  time in TOY clock"); 2026 is 74.  (Linux/alpha knows this epoch,
	 *  too.)  The ARC console (and NT) count from 1980: with CMOS byte
	 *  3Fh = 1, the DROM starts ARC, and 2026 is 46.
	 *
	 *  Register B is battery backed, and the consoles keep it in binary
	 *  mode (ARC reads the time as binary, without looking).
	 */
	if (machine->machine_type == MACHINE_AVANTI) {
		d->year_base = 52;
		d->year_base_arc = 80;
		d->reg[MC_REGB * 4] |= MC_REGB_BINARY;
		d->use_bcd = 0;
		/*  128 bytes; SRM keeps TIMER_TPS in 4Fh:  */
		d->ext_bank = true;
	}

	/*
	 *  The Jensen's RTC (in the VL82C106 combo chip) runs from its own
	 *  32.768 kHz crystal; the divider bits don't select another time
	 *  base. NT's HAL writes register A = 0x02 (divider 000, rate 2) and
	 *  expects 128 Hz; a 4 MHz time base would make that 16384 Hz, and
	 *  NT's clock would run 128 times too fast.
	 */
	d->fixed_32khz = machine->machine_type == MACHINE_JENSEN;

	if (machine->machine_type != MACHINE_PREP ||
	    machine->machine_subtype == MACHINE_PREP_IBM860 ||
	    machine->machine_subtype == MACHINE_PREP_IBM850) {
		/*  NetBSD/prep (ibm6050) has a really ugly clock detection
		    code; no other machines/OSes need this.  */
		d->ugly_netbsd_prep_hack_done = NETBSD_HACK_DONE;
	}

	if (access_style == MC146818_DEC) {
		/*  Station Ethernet Address, on DECstation 3100:  */
		for (i=0; i<6; i++)
			ether_address[i] = 0x10 * (i+1);

		d->reg[0x01] = ether_address[0];
		d->reg[0x05] = ether_address[1];
		d->reg[0x09] = ether_address[2];
		d->reg[0x0d] = ether_address[3];
		d->reg[0x11] = ether_address[4];
		d->reg[0x15] = ether_address[5];
		/*  TODO:  19, 1d, 21, 25 = checksum bytes 1,2,2,1 resp. */
		d->reg[0x29] = ether_address[5];
		d->reg[0x2d] = ether_address[4];
		d->reg[0x31] = ether_address[3];
		d->reg[0x35] = ether_address[2];
		d->reg[0x39] = ether_address[1];
		d->reg[0x3d] = ether_address[1];
		d->reg[0x41] = ether_address[0];
		d->reg[0x45] = ether_address[1];
		d->reg[0x49] = ether_address[2];
		d->reg[0x4d] = ether_address[3];
		d->reg[0x51] = ether_address[4];
		d->reg[0x55] = ether_address[5];
		/*  TODO:  59, 5d = checksum bytes 1,2 resp. */
		d->reg[0x61] = 0xff;
		d->reg[0x65] = 0x00;
		d->reg[0x69] = 0x55;
		d->reg[0x6d] = 0xaa;
		d->reg[0x71] = 0xff;
		d->reg[0x75] = 0x00;
		d->reg[0x79] = 0x55;
		d->reg[0x7d] = 0xaa;

		/*  Battery valid, for DECstations  */
		d->reg[0xf8] = 1;

		/*  The battery kept the clock running, in binary 24-hour
		    mode, as the firmware set it up; the KN02's ROM checks
		    this at power-on, and otherwise prints ?RTC and forgets
		    its settings (such as the keyboard's language):  */
		d->reg[MC_REGA * 4] = MC_BASE_32_KHz;
		d->reg[MC_REGB * 4] = MC_REGB_24HR | MC_REGB_BINARY;
	}

	/*
	 *  On MIPS CPUs whose count register counts instructions, UIP is set
	 *  for one read once every uip_threshold + 1 seconds. It should ideally
	 *  be set every second, but when Linux polls the UIP bit it looses
	 *  speed. This hack gives Linux the impression that the cpu is faster
	 *  than the slow clock it would otherwise detect. Other CPUs have the
	 *  real UIP bit (see DEVICE_ACCESS above).
	 */
	d->uip_threshold = 8;

	if (access_style == MC146818_ARC_JAZZ)
		memory_device_register(mem, "mc146818_jazz", 0x90000070ULL,
		    1, dev_mc146818_jazz_access, d, DM_DEFAULT, NULL);

	dev_len = DEV_MC146818_LENGTH;
	switch (access_style) {
	case MC146818_CATS:
	case MC146818_PC_CMOS:
		dev_len = 2;
		break;
	case MC146818_SGI:
		dev_len = 0x400;
		break;
	case MC146818_DEC:
		/*
		 *  A whole page, where the registers repeat:  otherwise, an
		 *  access beyond them would make the rest of the page RAM, for
		 *  dyntrans, and later accesses to the registers on that page
		 *  would reach that RAM instead of the device.
		 */
		dev_len = 0x1000;
		break;
	}

	memory_device_register(mem, "mc146818", baseaddr,
	    dev_len * addrdiv, dev_mc146818_access,
	    d, DM_DEFAULT, NULL);

	if (machine->nvram_filename != NULL && n_nvrams < MAX_NVRAMS) {
		d->nvram_file = machine->nvram_filename;
		nvram_read(d);
		if (n_nvrams == 0)
			atexit(dev_mc146818_save_nvram);
		nvrams[n_nvrams++] = d;
	}

	mc146818_update_time(d);

	/*  (The clock has been running, so UF is set from the start.)  */
	d->last_update = clock_time(d) - 1;

	machine_add_tickfunction(machine, dev_mc146818_tick, d,
	    MC146818_TICK_SHIFT);
}

