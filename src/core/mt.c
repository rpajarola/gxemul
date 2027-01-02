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
 *
 *  Each machine_run() round runs all runnable guest CPUs in parallel across
 *  a persistent worker pool (plus the main thread) using atomic work-stealing,
 *  followed by a barrier before single-threaded hardware ticks, events, and
 *  pending remote translation invalidations run.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include "compat_win32.h"
#else
#include <unistd.h>
#endif

#include "control.h"
#include "cpu.h"
#include "machine.h"
#include "misc.h"
#include "mt.h"

#ifdef HAVE_PTHREADS
#include <pthread.h>
#endif

extern bool single_step;

#define	MT_MAX_THREADS		64
#define	MT_WORKER_SPIN_ITERS	2000
#define	MT_MAIN_SPIN_ITERS	512

static inline void mt_cpu_relax(void)
{
#if defined(__x86_64__) || defined(__i386__)
	__asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
	__asm__ __volatile__("yield" ::: "memory");
#else
	__asm__ __volatile__("" ::: "memory");
#endif
}

static inline void spin_lock(int *lock)
{
	while (__atomic_test_and_set(lock, __ATOMIC_ACQUIRE)) {
		while (__atomic_load_n(lock, __ATOMIC_RELAXED))
			mt_cpu_relax();
	}
}

static inline void spin_unlock(int *lock)
{
	__atomic_clear(lock, __ATOMIC_RELEASE);
}


#ifdef HAVE_PTHREADS

static pthread_mutex_t g_debugmsg_mutex = PTHREAD_MUTEX_INITIALIZER;

void debugmsg_lock(void)
{
	pthread_mutex_lock(&g_debugmsg_mutex);
}

void debugmsg_unlock(void)
{
	pthread_mutex_unlock(&g_debugmsg_mutex);
}

struct machine_mt {
	int		n_workers;
	pthread_t	*threads;
	struct machine	*machine;

	pthread_mutex_t	mu;
	pthread_cond_t	cv_start;
	pthread_cond_t	cv_done;

	uint64_t	round;
	int		next_cpu;
	int		active_workers;
	int		sleeping_workers;
	int		main_waiting;
	int		n_running_cpus;
	int		*round_cpus;
	int		shutdown;

	pthread_mutex_t	io_lock;
};

int mt_default_threads(void)
{
#ifdef _WIN32
	long n = win32_cpu_count();
#else
	long n = sysconf(_SC_NPROCESSORS_ONLN);
#endif
	if (n < 1)
		return 1;
	if (n > MT_MAX_THREADS)
		return MT_MAX_THREADS;
	return (int)n;
}

static void mt_run_work_steal(struct machine_mt *mt)
{
	struct machine *m = mt->machine;
	int n_run = mt->n_running_cpus;

	for (;;) {
		int idx = __atomic_fetch_add(&mt->next_cpu, 1,
		    __ATOMIC_ACQ_REL);
		if (idx >= n_run)
			break;
		struct cpu *c = m->cpus[mt->round_cpus[idx]];
		c->run_instr(c);
	}
}

static void *mt_worker_main(void *arg)
{
	struct machine_mt *mt = (struct machine_mt *)arg;
	uint64_t my_round = 0;

	for (;;) {
		int spins;
		uint64_t cur_round = __atomic_load_n(&mt->round,
		    __ATOMIC_ACQUIRE);

		/*  Short adaptive spin to avoid futex latency while active:  */
		for (spins = 0; spins < MT_WORKER_SPIN_ITERS &&
		    cur_round == my_round &&
		    !__atomic_load_n(&mt->shutdown, __ATOMIC_ACQUIRE);
		    spins++) {
			mt_cpu_relax();
			cur_round = __atomic_load_n(&mt->round,
			    __ATOMIC_ACQUIRE);
		}

		/*  Fall back to sleeping on cv_start when guest is idle:  */
		if (cur_round == my_round &&
		    !__atomic_load_n(&mt->shutdown, __ATOMIC_ACQUIRE)) {
			pthread_mutex_lock(&mt->mu);
			__atomic_add_fetch(&mt->sleeping_workers, 1,
			    __ATOMIC_SEQ_CST);
			while (__atomic_load_n(&mt->round,
			    __ATOMIC_SEQ_CST) == my_round &&
			    !__atomic_load_n(&mt->shutdown,
			    __ATOMIC_SEQ_CST)) {
				pthread_cond_wait(&mt->cv_start, &mt->mu);
			}
			__atomic_sub_fetch(&mt->sleeping_workers, 1,
			    __ATOMIC_SEQ_CST);
			pthread_mutex_unlock(&mt->mu);
		}

		if (__atomic_load_n(&mt->shutdown, __ATOMIC_ACQUIRE))
			break;

		my_round = __atomic_load_n(&mt->round, __ATOMIC_ACQUIRE);

		mt_run_work_steal(mt);

		if (__atomic_sub_fetch(&mt->active_workers, 1,
		    __ATOMIC_SEQ_CST) == 0) {
			if (__atomic_load_n(&mt->main_waiting,
			    __ATOMIC_SEQ_CST)) {
				pthread_mutex_lock(&mt->mu);
				pthread_cond_signal(&mt->cv_done);
				pthread_mutex_unlock(&mt->mu);
			}
		}
	}

	return NULL;
}

void machine_mt_init(struct machine *m)
{
	int target_threads, n_workers, i;
	struct machine_mt *mt;
	pthread_mutexattr_t mattr;

	if (m == NULL || m->mt != NULL)
		return;

	if (m->ncpus <= 1)
		return;

	target_threads = m->n_threads;
	if (target_threads == 0) {
		/*  Auto-enable multithreading on verified SMP machines
		    (TC2000); other machines stay single-threaded unless
		    --threads=auto or --threads=N is passed explicitly.  */
		if (m->machine_type == MACHINE_TC2000)
			target_threads = mt_default_threads();
		else
			return;
	} else if (target_threads < 0) {
		target_threads = mt_default_threads();
	}
	if (target_threads > m->ncpus)
		target_threads = m->ncpus;
	if (target_threads > MT_MAX_THREADS)
		target_threads = MT_MAX_THREADS;
	if (target_threads <= 1)
		return;

	n_workers = target_threads - 1;

	CHECK_ALLOCATION(mt = (struct machine_mt *)calloc(1, sizeof(*mt)));
	CHECK_ALLOCATION(mt->threads = (pthread_t *)calloc((size_t)n_workers,
	    sizeof(pthread_t)));
	CHECK_ALLOCATION(mt->round_cpus = (int *)calloc((size_t)m->ncpus,
	    sizeof(int)));

	mt->n_workers = n_workers;
	mt->machine = m;

	pthread_mutex_init(&mt->mu, NULL);
	pthread_cond_init(&mt->cv_start, NULL);
	pthread_cond_init(&mt->cv_done, NULL);

	pthread_mutexattr_init(&mattr);
	pthread_mutexattr_settype(&mattr, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&mt->io_lock, &mattr);
	pthread_mutexattr_destroy(&mattr);

	m->mt = mt;
	__atomic_store_n(&m->mt_active, false, __ATOMIC_RELEASE);

	for (i = 0; i < n_workers; i++) {
		if (pthread_create(&mt->threads[i], NULL, mt_worker_main, mt)
		    != 0) {
			/*  Shrink pool to threads that started cleanly:  */
			mt->n_workers = i;
			break;
		}
	}

	if (mt->n_workers == 0) {
		machine_mt_deinit(m);
		return;
	}

	debugmsg(SUBSYS_MACHINE, "mt", VERBOSITY_INFO,
	    "SMP multithreading enabled: %d host threads (%d workers + main) for %d CPUs",
	    mt->n_workers + 1, mt->n_workers, m->ncpus);
}

void machine_mt_deinit(struct machine *m)
{
	struct machine_mt *mt;
	int i;

	if (m == NULL || m->mt == NULL)
		return;

	mt = m->mt;
	__atomic_store_n(&m->mt_active, false, __ATOMIC_RELEASE);

	pthread_mutex_lock(&mt->mu);
	__atomic_store_n(&mt->shutdown, 1, __ATOMIC_SEQ_CST);
	pthread_cond_broadcast(&mt->cv_start);
	pthread_mutex_unlock(&mt->mu);

	for (i = 0; i < mt->n_workers; i++)
		pthread_join(mt->threads[i], NULL);

	pthread_mutex_destroy(&mt->io_lock);
	pthread_cond_destroy(&mt->cv_done);
	pthread_cond_destroy(&mt->cv_start);
	pthread_mutex_destroy(&mt->mu);

	free(mt->round_cpus);
	free(mt->threads);
	free(mt);
	m->mt = NULL;
}

void machine_io_lock_slow(struct machine *m)
{
	if (m != NULL && m->mt != NULL)
		pthread_mutex_lock(&m->mt->io_lock);
}

void machine_io_unlock_slow(struct machine *m)
{
	if (m != NULL && m->mt != NULL)
		pthread_mutex_unlock(&m->mt->io_lock);
}

#else	/*  !HAVE_PTHREADS  */

void debugmsg_lock(void) {}
void debugmsg_unlock(void) {}
int mt_default_threads(void) { return 1; }
void machine_mt_init(struct machine *m) { (void)m; }
void machine_mt_deinit(struct machine *m) { (void)m; }
void machine_io_lock_slow(struct machine *m) { (void)m; }
void machine_io_unlock_slow(struct machine *m) { (void)m; }

#endif	/*  HAVE_PTHREADS  */


void cpu_queue_remote_invalidation(struct cpu *src, struct cpu *dst,
	uint64_t paddr, int flags)
{
	uint64_t page;

	if (dst == NULL)
		return;

	if (src == dst || dst->machine == NULL ||
	    !__atomic_load_n(&dst->machine->mt_active, __ATOMIC_RELAXED)) {
		if (flags & INVALIDATE_ALL) {
			if (flags & JUST_MARK_AS_NON_WRITABLE) {
				if (dst->invalidate_translation_caches != NULL)
					dst->invalidate_translation_caches(dst,
					    0, INVALIDATE_ALL);
			} else {
				if (dst->invalidate_code_translation != NULL)
					dst->invalidate_code_translation(dst,
					    0, INVALIDATE_ALL);
			}
		} else if (flags & JUST_MARK_AS_NON_WRITABLE) {
			if (dst->invalidate_translation_caches != NULL)
				dst->invalidate_translation_caches(dst, paddr,
				    JUST_MARK_AS_NON_WRITABLE |
				    INVALIDATE_PADDR);
		} else {
			if (dst->invalidate_code_translation != NULL)
				dst->invalidate_code_translation(dst, paddr,
				    INVALIDATE_PADDR);
		}
		return;
	}

	page = paddr & ~(uint64_t)0xfffULL;
	spin_lock(&dst->pending_inval_lock);
	if (flags & INVALIDATE_ALL) {
		if (flags & JUST_MARK_AS_NON_WRITABLE)
			dst->pending_inval_all_ro = true;
		else
			dst->pending_inval_all_code = true;
	} else if (flags & JUST_MARK_AS_NON_WRITABLE) {
		if (!dst->pending_inval_all_ro) {
			uint32_t cnt = dst->pending_inval_count;
			if (cnt > 0 &&
			    dst->pending_inval[cnt - 1].paddr == page &&
			    dst->pending_inval[cnt - 1].flags == flags) {
				/*  Already queued at tail.  */
			} else if (cnt < CPU_INVAL_QUEUE_SIZE) {
				dst->pending_inval[cnt].paddr = page;
				dst->pending_inval[cnt].flags = flags;
				dst->pending_inval_count = cnt + 1;
			} else {
				dst->pending_inval_all_ro = true;
			}
		}
	} else {
		if (!dst->pending_inval_all_code) {
			uint32_t cnt = dst->pending_inval_count;
			if (cnt > 0 &&
			    dst->pending_inval[cnt - 1].paddr == page &&
			    dst->pending_inval[cnt - 1].flags == 0) {
				/*  Already queued at tail.  */
			} else if (cnt < CPU_INVAL_QUEUE_SIZE) {
				dst->pending_inval[cnt].paddr = page;
				dst->pending_inval[cnt].flags = 0;
				dst->pending_inval_count = cnt + 1;
			} else {
				dst->pending_inval_all_code = true;
			}
		}
	}
	spin_unlock(&dst->pending_inval_lock);
}

void machine_drain_pending_invalidations(struct machine *m)
{
	int i;

	if (m == NULL || m->cpus == NULL)
		return;

	for (i = 0; i < m->ncpus; i++) {
		struct cpu *c = m->cpus[i];
		uint32_t cnt, j;
		bool all_code, all_ro;

		if (c == NULL)
			continue;

		cnt = c->pending_inval_count;
		all_code = c->pending_inval_all_code;
		all_ro = c->pending_inval_all_ro;

		if (cnt == 0 && !all_code && !all_ro)
			continue;

		if (all_code && c->invalidate_code_translation != NULL)
			c->invalidate_code_translation(c, 0, INVALIDATE_ALL);
		if (all_ro && c->invalidate_translation_caches != NULL)
			c->invalidate_translation_caches(c, 0, INVALIDATE_ALL);

		for (j = 0; j < cnt; j++) {
			uint64_t pa = c->pending_inval[j].paddr;
			int fl = c->pending_inval[j].flags;
			if (fl & JUST_MARK_AS_NON_WRITABLE) {
				if (!all_ro &&
				    c->invalidate_translation_caches != NULL)
					c->invalidate_translation_caches(c, pa,
					    JUST_MARK_AS_NON_WRITABLE |
					    INVALIDATE_PADDR);
			} else {
				if (!all_code &&
				    c->invalidate_code_translation != NULL)
					c->invalidate_code_translation(c, pa,
					    INVALIDATE_PADDR);
			}
		}

		c->pending_inval_count = 0;
		c->pending_inval_all_code = false;
		c->pending_inval_all_ro = false;
	}
}

bool machine_mt_run_cpus(struct machine *m)
{
	struct cpu **cpus = m->cpus;
	int ncpus = m->ncpus;
	bool any_running = false;
	int i;

#ifdef HAVE_PTHREADS
	struct machine_mt *mt = m->mt;
	if (mt != NULL && mt->n_workers > 0 &&
	    !single_step && !m->instruction_trace && !m->register_dump &&
	    !m->statistics.enabled && !m->show_trace_tree &&
	    !control_watch_devices && !control_watch_exceptions) {
		int n_run = 0;

		for (i = 0; i < ncpus; i++) {
			if (__atomic_load_n(&cpus[i]->running,
			    __ATOMIC_ACQUIRE))
				mt->round_cpus[n_run++] = i;
		}

		if (n_run == 0)
			return false;

		if (n_run == 1) {
			cpus[mt->round_cpus[0]]->run_instr(
			    cpus[mt->round_cpus[0]]);
			return true;
		}

		mt->n_running_cpus = n_run;
		__atomic_store_n(&mt->next_cpu, 0, __ATOMIC_RELEASE);
		__atomic_store_n(&mt->active_workers, mt->n_workers,
		    __ATOMIC_RELEASE);
		__atomic_store_n(&m->mt_active, true, __ATOMIC_RELEASE);

		/*  Launch workers (Dekker-guarded wake):  */
		__atomic_store_n(&mt->round, mt->round + 1, __ATOMIC_SEQ_CST);
		if (__atomic_load_n(&mt->sleeping_workers, __ATOMIC_SEQ_CST) > 0) {
			pthread_mutex_lock(&mt->mu);
			pthread_cond_broadcast(&mt->cv_start);
			pthread_mutex_unlock(&mt->mu);
		}

		/*  Main thread participates in work-stealing:  */
		mt_run_work_steal(mt);

		/*  Wait for all workers to finish this round:  */
		for (i = 0; i < MT_MAIN_SPIN_ITERS &&
		    __atomic_load_n(&mt->active_workers,
		    __ATOMIC_ACQUIRE) > 0; i++) {
			mt_cpu_relax();
		}
		if (__atomic_load_n(&mt->active_workers,
		    __ATOMIC_ACQUIRE) > 0) {
			pthread_mutex_lock(&mt->mu);
			__atomic_store_n(&mt->main_waiting, 1,
			    __ATOMIC_SEQ_CST);
			while (__atomic_load_n(&mt->active_workers,
			    __ATOMIC_SEQ_CST) > 0) {
				pthread_cond_wait(&mt->cv_done, &mt->mu);
			}
			__atomic_store_n(&mt->main_waiting, 0,
			    __ATOMIC_RELAXED);
			pthread_mutex_unlock(&mt->mu);
		}

		__atomic_store_n(&m->mt_active, false, __ATOMIC_RELEASE);
		machine_drain_pending_invalidations(m);
		return true;
	}
#endif

	for (i = 0; i < ncpus; i++) {
		if (cpus[i]->running) {
			any_running = true;
			cpus[i]->run_instr(cpus[i]);
		}
	}

	return any_running;
}
