#ifndef	MT_H
#define	MT_H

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
 *  Multithreaded SMP CPU execution pool, I/O lock, and deferred cross-CPU
 *  translation invalidation.
 */

#include <stdbool.h>
#include <stdint.h>

#include "machine.h"

struct cpu;
struct machine_mt;

/*  Default host thread count (auto-detected host CPUs, clamped to [1, 64]):  */
int mt_default_threads(void);

/*  Worker pool lifecycle (called from cpu_run_init / cpu_run_deinit /
    machine_destroy):  */
void machine_mt_init(struct machine *m);
void machine_mt_deinit(struct machine *m);

/*  Execute one dyntrans round across all running CPUs in machine m.
    Returns true if at least one CPU ran in this round.  */
bool machine_mt_run_cpus(struct machine *m);

/*  Per-machine recursive I/O mutex for non-DM_THREAD_SAFE MMIO devices.
    Zero-overhead inline check when multithreading is not active.  */
void machine_io_lock_slow(struct machine *m);
void machine_io_unlock_slow(struct machine *m);

static inline void machine_io_lock(struct machine *m)
{
	if (m != NULL && __atomic_load_n(&m->mt_active, __ATOMIC_RELAXED))
		machine_io_lock_slow(m);
}

static inline void machine_io_unlock(struct machine *m)
{
	if (m != NULL && __atomic_load_n(&m->mt_active, __ATOMIC_RELAXED))
		machine_io_unlock_slow(m);
}

/*  32 KB lock-free bitmap of 4 KB physical pages with translated code:  */
#define	MACHINE_CODE_BITMAP_BITS	(1U << 18)
#define	MACHINE_CODE_BITMAP_WORDS	(MACHINE_CODE_BITMAP_BITS / 32U)

static inline void machine_mark_code_paddr(struct machine *m, uint64_t paddr)
{
	if (m != NULL && m->code_page_bitmap != NULL) {
		uint32_t bit = (uint32_t)((paddr >> 12) &
		    (MACHINE_CODE_BITMAP_BITS - 1U));
		uint32_t mask = 1U << (bit & 31U);
		if ((__atomic_load_n(&m->code_page_bitmap[bit >> 5],
		    __ATOMIC_RELAXED) & mask) == 0)
			__atomic_fetch_or(&m->code_page_bitmap[bit >> 5],
			    mask, __ATOMIC_RELEASE);
	}
}

static inline bool machine_paddr_has_code(struct machine *m, uint64_t paddr)
{
	uint32_t bit;

	if (m == NULL || m->code_page_bitmap == NULL)
		return true;
	bit = (uint32_t)((paddr >> 12) & (MACHINE_CODE_BITMAP_BITS - 1U));
	return (__atomic_load_n(&m->code_page_bitmap[bit >> 5],
	    __ATOMIC_ACQUIRE) & (1U << (bit & 31U))) != 0;
}

/*  Cross-CPU translation invalidation: applies immediately if single-threaded
    or src == dst, otherwise queues on dst for drain at the round barrier.
    flags == 0 means invalidate_code_translation(dst, paddr, INVALIDATE_PADDR);
    flags == JUST_MARK_AS_NON_WRITABLE means
    invalidate_translation_caches(dst, paddr, JUST_MARK_AS_NON_WRITABLE |
    INVALIDATE_PADDR).  */
void cpu_queue_remote_invalidation(struct cpu *src, struct cpu *dst,
	uint64_t paddr, int flags);
void machine_drain_pending_invalidations(struct machine *m);

/*  Thread-safe logging guard for debugmsg.c:  */
void debugmsg_lock(void);
void debugmsg_unlock(void);

#endif	/*  MT_H  */
