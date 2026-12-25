/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How much memory the GPU may hold at once: the size of maliwddm's one
 * aperture segment. Its own file, checked by tests/segment-host.
 *
 * The segment has no memory of its own, so its size costs nothing until it is
 * used. What is resident in it is, though: locked pages that Windows cannot
 * page out, and the UMD keeps a buffer resident as long as it lives.
 *
 * Bounds:
 *  - Windows takes the smaller of this and half of the RAM (WDK, Calculating
 *    Graphics Memory), whatever is said here.
 *  - Every allocation, resident or not, has a GPU address of its own between
 *    32 MB and 4 GB (MK_VA_START, MK_VA_END). More is allocated than is
 *    resident: 1168 MB with 1024 on the TaishanPi 4M. So 3 GB at most of
 *    those 4, and 3.5 if somebody asks for it.
 */
#pragma once

#define MW_SEG_DEFAULT_MB       1024u
#define MW_SEG_MIN_MB           256u
#define MW_SEG_AUTO_MAX_MB      3072u
#define MW_SEG_MAX_MB           3584u

/* The setting GpuSegmentMB: 0 1024 MB, as always; 1 by the RAM: 3/8 of it
 * below 6 GB, half from there on; anything else that many MB. RamMb is what
 * Windows has, 0 if not known: some of a 4 GB board's 4096 is the firmware's. */
static unsigned MwSegmentMb(unsigned Setting, unsigned RamMb)
{
    unsigned mb, ram;

    if (Setting == 0 || (Setting == 1 && RamMb == 0))
        return MW_SEG_DEFAULT_MB;
    if (Setting != 1) {
        mb = Setting & ~255u;
        return mb < MW_SEG_MIN_MB ? MW_SEG_MIN_MB : mb > MW_SEG_MAX_MB ? MW_SEG_MAX_MB : mb;
    }
    if (RamMb >= 2 * MW_SEG_AUTO_MAX_MB)
        return MW_SEG_AUTO_MAX_MB;
    ram = (RamMb + 1023) & ~1023u;
    mb = ram < 6144 ? ram / 8 * 3 : ram / 2;
    return mb < MW_SEG_DEFAULT_MB ? MW_SEG_DEFAULT_MB : mb > MW_SEG_AUTO_MAX_MB ? MW_SEG_AUTO_MAX_MB : mb;
}
