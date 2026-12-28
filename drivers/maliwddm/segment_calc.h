/* SPDX-License-Identifier: GPL-2.0 */
/*
 * How large the one aperture segment is (memory.c). The aperture is the
 * Mali's MMU over system memory, so its size is a promise and no hardware:
 * how much VidMm may keep mapped at once, for all programs together.
 *
 * It was 1 GB on every board. In Windows' setup at 3840x2160 that is not
 * enough: dwm.exe had 761 MB (seven 86 MB surfaces for its blur, three
 * primaries) and WWAHost.exe 292 MB, 1053 MB together. The UMD speaks the
 * WDDM 1.3 interface, so VidMm keeps a program's allocations resident
 * together. It could not page dwm.exe's last surface in, did not take
 * WWAHost.exe's out either, and never asked the driver for anything again:
 * dwm.exe waited in DxgkDestroyAllocation with the adapter's lock held, the
 * screen stayed black, and every escape waited with it (TaishanPi 3M, 4 GB,
 * 22631, live dump of 2026-12-28).
 *
 * So half of the memory, as Windows allows for shared GPU memory anyway:
 * at least the old 1 GB, at most 2 GB (allocations of all programs share
 * addresses below 4 GB). GpuSegmentMB sets another size.
 *
 * Checked by tests/segment-host.
 */
#pragma once

#define MW_SEG_MB               (1024ull * 1024ull)
#define MW_SEG_MIN_MB           1024u
#define MW_SEG_MAX_MB           2048u
#define MW_SEG_SET_MIN_MB       512u
#define MW_SEG_SET_MAX_MB       3584u

static __inline unsigned long long MwSegmentSizeFor(unsigned long long RamBytes, unsigned SettingMb)
{
    unsigned long long mb = RamBytes / 2 / MW_SEG_MB;

    if (SettingMb >= MW_SEG_SET_MIN_MB && SettingMb <= MW_SEG_SET_MAX_MB)
        mb = SettingMb;
    else if (mb < MW_SEG_MIN_MB)
        mb = MW_SEG_MIN_MB;
    else if (mb > MW_SEG_MAX_MB)
        mb = MW_SEG_MAX_MB;
    return (mb & ~63ull) * MW_SEG_MB;
}
