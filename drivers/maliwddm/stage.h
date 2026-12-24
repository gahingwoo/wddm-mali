/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Which step the driver is at, for a crash with no dump (docs/SETTINGS.md,
 * LastStep). Two halves:
 *
 *   MwStage[]  one byte per thread or callback of ours, a plain store by
 *              its own thread, at any IRQL.
 *   the step   where DriverEntry, start, stop, remove and unload are
 *              (MwStepNote, version.c), written to Services\maliwddm\
 *              Parameters and flushed before the step runs, with the bytes.
 *
 * With ProbeUart 1 a bugcheck prints both on the debug UART (probe.c). No
 * WDK names here: tests/wddm2-host includes it.
 */
#pragma once

/* Whose byte. */
#define MW_ST_WORKER    0   /* csfgpu.c: the CSF worker */
#define MW_ST_TRACER    1   /* csfgpu.c: the trace writer */
#define MW_ST_HPD       2   /* hpd.c: the display poll thread */
#define MW_ST_COPY      3   /* command.c: the flip copy thread */
#define MW_ST_WORKITEM  4   /* adapter.c: ClkLogWork */
#define MW_ST_WATCHDOG  5   /* probe.c */
#define MW_ST_USBC      6   /* usbcport.c: called by rkusbcpd */
#define MW_ST_VDEC      7   /* vdecexport.c: called by the decoder's driver */
#define MW_ST_COUNT     8

/* The byte: 0 never ran or not in it, 1 waiting, 0xFF ended, else at work. */
#define MW_AT_OUT       0x00
#define MW_AT_WAIT      0x01
#define MW_AT_RUN       0x02    /* any of them, nothing finer known */
#define MW_AT_ENDED     0xFF
/* The worker. */
#define MW_AT_SUBMIT    0x03
#define MW_AT_POLL      0x04
#define MW_AT_RECOVER   0x05
#define MW_AT_PREEMPT   0x06
#define MW_AT_CLOCK     0x07
#define MW_AT_NOTIFY    0x08    /* a fence to dxgkrnl */
/* The poll thread. */
#define MW_AT_DP        0x03
#define MW_AT_R88       0x04
#define MW_AT_VOP       0x05
#define MW_AT_EDID      0x06
#define MW_AT_INDICATE  0x07    /* a connection change to dxgkrnl */

/* The steps. */
#define MW_STEP_ENTRY           0x01
#define MW_STEP_ADD             0x02
#define MW_STEP_START           0x03
#define MW_STEP_RUNNING         0x04    /* StartDevice has returned */
/* In StartDevice, each with its own hardware. */
#define MW_STEP_START_VOP       0x05    /* the PMU and the CRU, whether the VOP2 is there (vopgate_calc.h) */
#define MW_STEP_START_DISPLAY   0x06    /* the VOP2, its IOMMU, HDMI's first look */
#define MW_STEP_START_GPU       0x07    /* the GPU, its firmware and clock */
#define MW_STEP_START_HPD       0x08    /* backlight, HDMI's EDID, DisplayPort */
#define MW_STEP_STOP_VDEC       0x10
#define MW_STEP_STOP_COMMAND    0x11    /* timers, the copy thread */
#define MW_STEP_STOP_CSF        0x12    /* the worker and the trace writer end, the MCU stops */
#define MW_STEP_STOP_CSF_FREE   0x13
#define MW_STEP_STOP_GPU        0x14    /* clock governor, work item, registers */
#define MW_STEP_STOP_HPD        0x15
#define MW_STEP_STOP_DISPLAY    0x16
#define MW_STEP_STOPPED         0x17    /* StopDevice has returned */
#define MW_STEP_REMOVE          0x20
#define MW_STEP_REMOVED         0x21
#define MW_STEP_UNLOAD          0x30
#define MW_STEP_UNLOADED        0x31

extern volatile unsigned char MwStage[MW_ST_COUNT];

static __inline void MwAt(unsigned Who, unsigned char What)
{
    MwStage[Who] = What;
}

/* Four of the bytes, the first the lowest. */
static __inline unsigned MwStagePack(unsigned First)
{
    return (unsigned)MwStage[First] | (unsigned)MwStage[First + 1] << 8 |
           (unsigned)MwStage[First + 2] << 16 | (unsigned)MwStage[First + 3] << 24;
}

/* DriverEntry, of the step the last load left: it ended in the middle of
 * starting, stopping or unloading. A load that was running says nothing: a
 * restart of Windows leaves that too. */
static __inline int MwStepDied(unsigned Last)
{
    return Last != 0 && Last != MW_STEP_RUNNING && Last != MW_STEP_UNLOADED;
}

/* A value in hex, 0 terminated, for a bugcheck: no runtime library at
 * HIGH_LEVEL. Out holds 17 characters. */
static __inline void MwHexText(char *Out, unsigned long long V)
{
    int n = 1, i;

    while (n < 16 && (V >> (n * 4)) != 0)
        n++;
    for (i = 0; i < n; i++)
        Out[i] = "0123456789abcdef"[(V >> ((n - 1 - i) * 4)) & 15];
    Out[n] = 0;
}
