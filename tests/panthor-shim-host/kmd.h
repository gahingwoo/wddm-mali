/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The kernel side of the shim's test (kmd.c): csf_wddm.c on the simulated
 * G610, with what maliwddm's Render, SubmitCommand, worker and escape do
 * around it, and dxgkrnl's queue in front.
 */
#pragma once
#include <stdint.h>

int kmd_start(const char *fw_path, int client_groups);
void kmd_stop(void);
/* An allocation at a VA of its own; its CPU view. MW_ALLOC_* flags. */
uint32_t kmd_alloc(uint64_t size, uint32_t flags, uint64_t *va, void **cpu);
void kmd_free(uint32_t h);
/* MW_ESCAPE_CSF from the one WDDM device. 0 or negative (an NTSTATUS). */
int kmd_escape(void *data, uint32_t size);
/* A render of MW_CSF_COMMANDs: 0, or negative if Render refuses it. */
int kmd_render(const void *cmds, uint32_t size);
/* Renders done, in order. */
uint64_t kmd_done(void);
/* Let the GPU run for a while. */
void kmd_run(void);
void kmd_reset(void);

/* How many DMA buffers dxgkrnl gives the KMD at once: 1 is the least it
 * may do, and what one submission split over two renders must survive. */
extern uint32_t kmd_depth;
/* The next this many renders never get to the KMD; they count as done. */
extern uint32_t kmd_lose;
/* Renders dxgkrnl still holds. */
uint32_t kmd_waiting(void);
/* What was seen: renders, commands, commands marked AFTER_ALL, commands
 * for a group of its own, the most commands in one render; the PTE
 * attributes of the last uncached allocation. */
struct kmd_seen {
    uint32_t renders, cmds, after_all, own, most, uncached, drops, group_resets;
    uint32_t state;             /* commands marked MW_CSF_QUEUE_STATE */
    uint32_t skipped;           /* of those, left out by the backend (CsfSkipState) */
    uint32_t jobs;              /* jobs the backend put on its queues */
};
extern struct kmd_seen kmd_seen;
