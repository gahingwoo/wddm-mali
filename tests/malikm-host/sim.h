/* SPDX-License-Identifier: GPL-2.0 */
#pragma once

struct sim_stats {
    unsigned jobs[3], writes, faults, resets, as_updates, flushes;
    unsigned tiles, soft_stops, hard_stops, stops_ignored;
    /* Each of these should stay 0. */
    unsigned bad_config, flush_without_lock, started_while_locked, started_unpowered;
    unsigned started_while_active;
};

extern ULONG sim_regs[0x20000 / 4];
extern unsigned sim_delay_us;
extern ULONG64 sim_timestamp;
extern int sim_timestamp_on;
/* Tiles a fragment job may run per start (0: all); sim_run gives more. */
extern ULONG sim_tile_budget;
void sim_run(unsigned slot, ULONG tiles);
extern struct sim_stats sim;
void sim_reset(void);
/* The GPU of a SoC (MK_SOC_RK3576, MK_SOC_RK3566): sim_reset with its
 * feature registers. */
void sim_reset_soc(ULONG soc);
/* A hibernation: the registers as after sim_reset_soc, the statistics kept. */
void sim_power_cycle(void);
extern unsigned sim_reset_fails;        /* 1: a soft or hard reset never completes */
void *sim_translate(ULONG64 va, int write, ULONG64 *leaf);     /* AS 0 */
void *sim_walk(unsigned as, ULONG64 va, int write, ULONG64 *leaf);
/* 1: jobs may run in other address spaces than AS 0. */
extern int sim_spaces;
