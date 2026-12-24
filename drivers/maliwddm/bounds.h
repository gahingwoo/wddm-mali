/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The checks on what user mode hands the driver, without the WDK: the size
 * of a picture against the memory behind it, the clipping of a present, the
 * commands of a render, and which escapes change the machine. An
 * allocation's Width, Height and Pitch are the UMD's own words
 * (MW_ALLOCATION_INFO): every CPU access to its pixels asks MwPixelsFit
 * first. Tested and fuzzed by tests/kmd-fuzz.
 */
#pragma once
#include "../../include/maliwddm_abi.h"
#include "../../include/maliwddm_hitch.h"

#if defined(_MSC_VER)
#define MW_BND_INLINE static __inline
#else
#define MW_BND_INLINE static inline __attribute__((unused))
#endif

/* Larger than any mode or texture the hardware takes. */
#define MW_PIXELS_MAX_DIM 32767u

/* The bytes a 32-bit picture reaches, its last row without the padding; 0
 * when the numbers do not describe one. Pitch 0 is a packed picture. */
MW_BND_INLINE mw_u64 MwPixelsBytes(mw_u32 W, mw_u32 H, mw_u32 Pitch)
{
    mw_u64 row = (mw_u64)W * 4, pitch = Pitch != 0 ? Pitch : row;

    if (W == 0 || H == 0 || W > MW_PIXELS_MAX_DIM || H > MW_PIXELS_MAX_DIM ||
        pitch < row || (pitch & 3) != 0 || pitch > 0x7FFFFFFFu)
        return 0;
    return (mw_u64)(H - 1) * pitch + row;
}

/* Can the CPU go over every pixel of it in Bytes bytes? */
MW_BND_INLINE int MwPixelsFit(mw_u32 W, mw_u32 H, mw_u32 Pitch, mw_u64 Bytes)
{
    mw_u64 n = MwPixelsBytes(W, H, Pitch);

    return n != 0 && n <= Bytes;
}

typedef struct _MW_CLIP {
    mw_s32 Left, Top, Right, Bottom;    /* in the destination */
    mw_s32 Dx, Dy;                      /* added to it: in the source */
} MW_CLIP;

/*
 * One rectangle of a present, cut to the destination and, for a blt, to the
 * source it reads: source = destination + (SrcLeft - DstLeft, SrcTop -
 * DstTop). 0 when nothing is left. The rectangles are any 32-bit numbers,
 * so the arithmetic is 64-bit; what comes back fits 32 bits, since every
 * edge lies inside both pictures.
 */
MW_BND_INLINE int MwClipBlt(mw_s32 Left, mw_s32 Top, mw_s32 Right, mw_s32 Bottom, int Blt,
                            mw_s32 SrcLeft, mw_s32 SrcTop, mw_s32 DstLeft, mw_s32 DstTop,
                            mw_s32 DstW, mw_s32 DstH, mw_s32 SrcW, mw_s32 SrcH, MW_CLIP *Out)
{
    long long l = Left, t = Top, r = Right, b = Bottom;
    long long dx = Blt ? (long long)SrcLeft - DstLeft : 0, dy = Blt ? (long long)SrcTop - DstTop : 0;

    if (l < 0) l = 0;
    if (t < 0) t = 0;
    if (r > DstW) r = DstW;
    if (b > DstH) b = DstH;
    if (Blt) {
        if (l + dx < 0) l = -dx;
        if (t + dy < 0) t = -dy;
        if (r + dx > SrcW) r = SrcW - dx;
        if (b + dy > SrcH) b = SrcH - dy;
    }
    if (r <= l || b <= t)
        return 0;
    Out->Left = (mw_s32)l;
    Out->Top = (mw_s32)t;
    Out->Right = (mw_s32)r;
    Out->Bottom = (mw_s32)b;
    Out->Dx = (mw_s32)dx;
    Out->Dy = (mw_s32)dy;
    return 1;
}

/* One command of a render for a job-manager Mali. */
MW_BND_INLINE int MwJobCommandOk(const MW_COMMAND *C)
{
    return C->Type == MW_CMD_JOB && C->Slot <= 1 && C->Jc != 0;
}

/* One command of a render for a CSF Mali, for queue 0 of the shared group
 * (Group 0) or for a group of Queues queues. */
MW_BND_INLINE int MwCsfCommandOk(const MW_CSF_COMMAND *C, mw_u32 Group, mw_u32 Queues)
{
    /* The shared group's streams may be marked MW_CSF_QUEUE_STATE; only a
     * render's first is looked at (csfgpu.c), and only with CsfSkipState. */
    if (C->Group != Group || (C->Queue & MW_CSF_QUEUE_MASK) >= Queues ||
        (C->Queue & ~(Group != 0 ? MW_CSF_QUEUE_MASK | MW_CSF_QUEUE_AFTER_ALL : MW_CSF_QUEUE_STATE)) != 0)
        return 0;
    return C->Type == MW_CMD_CSF && C->StreamAddr != 0 && (C->StreamAddr & 63) == 0 &&
           C->StreamSize != 0 && (C->StreamSize & 7) == 0 &&
           C->StreamAddr + C->StreamSize > C->StreamAddr;
}

/*
 * The escapes that change something for everybody (the GPU's clock, how
 * flips reach the screen, the hitch recorder) or write the picture on the
 * screen: for administrators. What = the call's Mode or Op. Everything the
 * UMD and a report need stays open.
 */
MW_BND_INLINE int MwEscapeNeedsAdmin(mw_u32 Code, mw_u32 What)
{
    switch (Code) {
    case MW_ESCAPE_GPUCLK:
        return What != 0;                       /* 0 reports */
    case MW_ESCAPE_SCANOUT:
        return What <= 2 || What == 4 || What == 5;     /* the others report */
    case MW_ESCAPE_HITCH:
        return What == MW_HITCH_OP_CLEAR || What == MW_HITCH_OP_SET;
    case MW_ESCAPE_CSF:
        return What == MW_CSF_OP_PROBE || What == MW_CSF_OP_HANG;
    default:
        return 0;
    }
}
