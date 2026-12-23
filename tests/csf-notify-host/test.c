// SPDX-License-Identifier: GPL-2.0
/*
 * The rules of dxgkrnl's scheduler, for each node by itself:
 *
 *   - a fence completes once, in order, on its own node;
 *   - DMA_PREEMPTED names the last fence completed. What was submitted
 *     before the request and is newer than that fence is handed back: it is
 *     submitted again under a new fence, and its old one never completes;
 *   - a request is answered, once, and nothing is submitted while it waits;
 *   - in the end everything submitted is done.
 *
 * Another processor (SubmitCommand, PreemptCommand, the GPU) gets in at every
 * place of the worker's round where it lets go of something or calls out.
 */
#include <stdio.h>
#include <stdlib.h>
#include "maliwddm.h"
#include "wddm2.h"

void MwRing(ULONG Code, ULONG64 A, ULONG64 B) { }
#include "cmd.inc"

MW_CSF *WkNew(const MW_CSF_HOOKS *Hooks);
void WkRound(MW_CSF *c);
int WkLeft(MW_CSF *c);
extern unsigned GpuMay[2];

static MW_ADAPTER *Ad;
static unsigned failures, seed;
static const char *what;

static void Fail(const char *why, unsigned node, unsigned fence)
{
    if (failures++ < 8)
        printf("FAIL %s, seed %u: node %u fence %u: %s\n", what, seed, node, fence, why);
}

/* ---- dxgkrnl ---- */
#define FLY 256
static struct node {
    unsigned fly[FLY], n;       /* submitted, neither done nor handed back */
    unsigned back[FLY], nback;  /* old fences of what was handed back */
    unsigned again;             /* to be submitted again */
    unsigned request;           /* the preemption fence waited for */
    unsigned next, done, answered, handed;
} N[2];

static void cbNotify(HANDLE h, DXGKARGCB_NOTIFY_INTERRUPT_DATA *n)
{
    unsigned ord, f, k = 0;
    struct node *s;

    if (n->InterruptType == DXGK_INTERRUPT_DMA_COMPLETED) {
        ord = n->DmaCompleted.NodeOrdinal ? 1 : 0;
        s = &N[ord];
        f = n->DmaCompleted.SubmissionFenceId;
        for (unsigned i = 0; i < s->nback; i++)
            if (s->back[i] == f)
                Fail("done after DMA_PREEMPTED handed it back: it runs twice", ord, f);
        if (f <= s->done)
            Fail("completed out of order", ord, f);
        for (unsigned i = 0; i < s->n; i++)
            if (s->fly[i] > f)
                s->fly[k++] = s->fly[i];
        s->n = k;
        s->done = f;
        return;
    }
    if (n->InterruptType != DXGK_INTERRUPT_DMA_PREEMPTED)
        return;
    ord = n->DmaPreempted.NodeOrdinal ? 1 : 0;
    s = &N[ord];
    if (!s->request || n->DmaPreempted.PreemptionFenceId != s->request)
        Fail("an answer nobody asked for", ord, n->DmaPreempted.PreemptionFenceId);
    for (unsigned i = 0; i < s->n; i++)
        if (s->fly[i] > n->DmaPreempted.LastCompletedFenceId) {
            s->back[s->nback++ % FLY] = s->fly[i];
            s->again++;
            s->handed++;
        }
    if (s->nback > FLY)
        s->nback = FLY;
    s->n = 0;
    s->request = 0;
    s->answered++;
}

static BOOLEAN cbDpc(HANDLE h) { return TRUE; }
static NTSTATUS cbSync(HANDLE h, PKSYNCHRONIZE_ROUTINE r, PVOID c, ULONG m, BOOLEAN *ret)
{
    *ret = r(c);
    return STATUS_SUCCESS;
}

static void Submit(unsigned k)
{
    MW_SUBMISSION sub = {0};
    struct node *s = &N[k];

    if (s->request || s->n >= 16)
        return;
    if (s->again)
        s->again--;
    sub.FenceId = ++s->next;
    s->fly[s->n++] = sub.FenceId;
    if (!NT_SUCCESS(CsfSubmit(Ad, Ad->Csf, &sub, k ? MW_DESKTOP_NODE : 0)))
        Fail("refused", k, sub.FenceId);
}

/* MwPreemptCommand's CSF part. */
static void Preempt(unsigned k)
{
    struct node *s = &N[k];

    if (s->request)
        return;
    s->request = ++s->next;
    if (k) {
        MW_DESK_ONE d = {Ad, s->request};
        (void)Synchronize(Ad, SyncDeskPreempt, &d);
    } else {
        MW_PREEMPT p = {Ad, s->request, 0};
        (void)Synchronize(Ad, SyncCsfPreempt, &p);
    }
}

static int inside, racing;
static unsigned long long rng;
static unsigned Rnd(unsigned n)
{
    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
    return (unsigned)(rng >> 33) % n;
}

static void Other(void)
{
    unsigned k = Rnd(2);

    switch (Rnd(4)) {
    case 0: Submit(k); break;
    case 1: Preempt(k); break;
    case 2: GpuMay[k] += 1 + Rnd(3); break;
    default: break;
    }
}

void Between(void)
{
    if (!racing || inside)
        return;
    inside = 1;
    Other();
    inside = 0;
}

static void OnTick(void *o, ULONG64 t) { Between(); }
static void OnCompleted(void *o, ULONG node, ULONG f) { CsfCompleted(o, node, f); Between(); }
static void OnIdle(void *o) { Between(); CsfIdle(o); }

static void Start(void)
{
    MW_CSF_HOOKS h = {0};

    free(Ad);
    Ad = calloc(1, sizeof(*Ad));
    memset(N, 0, sizeof(N));
    Ad->Dxgk.DxgkCbNotifyInterrupt = cbNotify;
    Ad->Dxgk.DxgkCbQueueDpc = cbDpc;
    Ad->Dxgk.DxgkCbSynchronizeExecution = cbSync;
    Ad->DeskNode = TRUE;
    h.Owner = Ad;
    h.Completed = OnCompleted;
    h.Idle = OnIdle;
    h.Tick = (void *)OnTick;
    Ad->Csf = WkNew(&h);
}

/* Everything finishes: nothing may be left or unanswered. */
static void End(void)
{
    racing = 0;
    for (int i = 0; i < 200; i++) {
        for (unsigned k = 0; k < 2; k++) {
            GpuMay[k] = 16;
            while (N[k].again && !N[k].request && N[k].n < 16)
                Submit(k);
        }
        WkRound(Ad->Csf);
    }
    for (unsigned k = 0; k < 2; k++) {
        if (N[k].n || N[k].again)
            Fail("never done", k, N[k].n ? N[k].fly[0] : 0);
        if (N[k].request)
            Fail("a preemption request never answered", k, N[k].request);
        if (N[k].handed)
            Fail("handed back, though the driver hands nothing back here", k, N[k].handed);
        if (MwCsfBusyNode(Ad->Csf, k ? MW_DESKTOP_NODE : 0))
            Fail("the busy count is off", k, MwCsfBusyNode(Ad->Csf, k ? MW_DESKTOP_NODE : 0));
    }
    if (WkLeft(Ad->Csf))
        Fail("the worker has something left", 0, WkLeft(Ad->Csf));
}

int main(void)
{
    unsigned answered = 0, done = 0;

    /* One buffer, done; the request comes in the round that finds it done,
     * before dxgkrnl is told (the clock governor's turn is there). */
    for (unsigned k = 0; k < 2; k++) {
        what = k ? "one buffer of the desktop node" : "one buffer";
        for (seed = 0; seed < 64; seed++) {
            Start();
            Submit(k);
            GpuMay[k] = 1;
            racing = 1;
            rng = seed * 7919ull + 1;
            WkRound(Ad->Csf);
            End();
        }
    }
    what = "random";
    for (seed = 1; seed <= 600; seed++) {
        Start();
        rng = seed * 0x9E3779B97F4A7C15ull;
        for (int i = 0; i < 60; i++) {
            racing = 0;
            Other();
            racing = 1;
            WkRound(Ad->Csf);
        }
        End();
        answered += N[0].answered + N[1].answered;
        done += N[0].done + N[1].done;
    }
    free(Ad);
    printf("csf-notify-host: %u fences, %u preemption requests, %u failures\n", done, answered, failures);
    return failures != 0;
}
