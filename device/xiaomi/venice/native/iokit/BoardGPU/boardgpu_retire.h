/* SPDX-License-Identifier: APSL-2.0 */
/* The wait key is process-independent and never points into a surface or BO.
 * gGPULock is never held across these wait/wakeup operations. The existing
 * compositor leaf lock has a separate event for background handoff. */
#ifndef BOARDGPU_RETIRE_H
#define BOARDGPU_RETIRE_H
#include <stdint.h>
#include <stdbool.h>

enum { SHOWN_STOP = 0, SHOWN_ONLINE = 1, SHOWN_RELEASE = 2 };

struct BoardShownEvent {
	uint64_t epoch;
	uint32_t waiters;
	uint32_t mode; /* 0 unregistered, 1 running, 2 quiescing */
};

static inline uint64_t
shownObserve(struct BoardShownEvent *e)
{
	if (__atomic_load_n(&e->mode, __ATOMIC_ACQUIRE) != 1u) {
		return 0;
	}
	/* A nonzero token taken before the caller scans all candidate writers. */
	return 1u + __atomic_load_n(&e->epoch, __ATOMIC_SEQ_CST);
}

static inline void
shownEvent(struct BoardShownEvent *e, IOLock *lock, unsigned event)
{
	if (event == SHOWN_STOP) {
		/* Quiesce can run with preemption disabled. No locks or callouts.
		 * A sleeping waiter has a bounded fallback deadline. */
		__atomic_store_n(&e->mode, 2u, __ATOMIC_RELEASE);
		return;
	}
	if (event == SHOWN_ONLINE) {
		uint32_t expected = 0;
		(void)__atomic_compare_exchange_n(&e->mode, &expected, 1u, false,
		    __ATOMIC_RELEASE, __ATOMIC_RELAXED);
		return;
	}
	if (event != SHOWN_RELEASE || __atomic_load_n(&e->mode, __ATOMIC_ACQUIRE) != 1u) {
		return;
	}
	/* Publish after shownReading is decremented. The SC pair here and the
	 * opposite pair in shownSleep prevent both sides missing each other. */
	(void)__atomic_add_fetch(&e->epoch, 1u, __ATOMIC_SEQ_CST);
	if (lock != NULL && __atomic_load_n(&e->waiters, __ATOMIC_SEQ_CST) != 0u) {
		IOLockLock(lock);
		IOLockWakeup(lock, &e->epoch, false);
		IOLockUnlock(lock);
	}
}

static inline void
shownSleep(struct BoardShownEvent *e, IOLock *lock, uint64_t observed, uint64_t until)
{
	IOLockLock(lock);
	(void)__atomic_add_fetch(&e->waiters, 1u, __ATOMIC_SEQ_CST);
	if (observed != 0u && shownObserve(e) == observed) {
		/* Sleep atomically releases lock. Neither a wake nor a timeout grants
		 * permission to write. The caller must revalidate every handle. */
		(void)IOLockSleepDeadline(lock, &e->epoch, until, THREAD_UNINT);
	}
	(void)__atomic_sub_fetch(&e->waiters, 1u, __ATOMIC_SEQ_CST);
	IOLockUnlock(lock);
}
#endif
