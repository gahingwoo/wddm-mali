/* SPDX-License-Identifier: GPL-2.0 */
/*
 * One work item for several reasons (adapter.c, ClkLogWork): who queues it,
 * and when it may be freed. One word holds the reasons asked for and
 * whether the item is taken, so that the worker's last touch of the
 * adapter is the exchange that gives the item back. The Interlocked
 * functions come from the includer: the WDK, or tests/wddm2-host.
 */
#pragma once

#define MW_DEFER_TAKEN  0x40000000L     /* queued, running, or closed for good */

/* Why is to be done. Nonzero: the caller queues the item. */
static __inline int MwDeferAsk(volatile LONG *W, LONG Why)
{
    return (InterlockedOr(W, Why | MW_DEFER_TAKEN) & MW_DEFER_TAKEN) == 0;
}

/* The worker: what to do now. */
static __inline LONG MwDeferTake(volatile LONG *W)
{
    return InterlockedExchange(W, MW_DEFER_TAKEN) & ~MW_DEFER_TAKEN;
}

/* The worker, done with that. Nonzero: nothing more was asked for, and the
 * item and the adapter must not be touched again. Zero: MwDeferTake again. */
static __inline int MwDeferEnd(volatile LONG *W)
{
    return InterlockedCompareExchange(W, 0, MW_DEFER_TAKEN) == MW_DEFER_TAKEN;
}

/* Stopping: what was asked for and not begun is dropped. Nonzero: the item
 * is idle and nobody queues it any more, so it may be freed. */
static __inline int MwDeferClose(volatile LONG *W)
{
    InterlockedAnd(W, MW_DEFER_TAKEN);
    return InterlockedCompareExchange(W, MW_DEFER_TAKEN, 0) == 0;
}
