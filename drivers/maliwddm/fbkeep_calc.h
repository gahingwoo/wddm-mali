/* SPDX-License-Identifier: GPL-2.0 */
/*
 * The driver's own framebuffers across a stop and the next start: what is
 * remembered, whether a remembered one is still ours, which windows read
 * memory, and what to do with each buffer (fbkeep.c does it). No register
 * and no allocation here: tests/fbkeep-host runs this and fbkeep.c.
 *
 * Window registers, mainline Linux rockchip_drm_vop2.h and
 * rockchip_vop2_reg.c: cluster windows CTRL0 +0x00 bit 0 and YRGB_MST
 * +0x10; Esmart and Smart windows REGION0_CTRL +0x10 bit 0 and YRGB_MST
 * +0x14.
 */
#pragma once
#include "hdmi_calc.h"

typedef unsigned long long mwk_u64;

#define MW_KEEP_MAX             8u
#define MW_KEEP_PAGE            4096u
#define MW_KEEP_MAGIC           0x4B42464Du     /* "MFBK" */
#define MW_KEEP_VERSION         2u              /* 2: MW_KEEP_MARK.Win */
#define MW_KEEP_LARGEST         (128ull << 20)

/* One buffer. Bytes: the picture's part. One page more is allocated, with
 * the mark (MW_KEEP_MARK) in it. */
typedef struct _MW_KEEP_BUF {
    mwk_u64 Va, Pa, Bytes, Cookie;
} MW_KEEP_BUF;

/* In the page after the picture: the buffer as the driver that allocated it
 * described it. Recorded: some record names it, so it must not be freed
 * before a record without it is written. Win: the Esmart windows as the last
 * stop left them, for a chip whose windows are not read (the RK3576); here
 * and not in the registry, which can refuse a write. Idle: that stop saw no
 * window on it, and nobody puts one there while no driver has it. 0 from a
 * driver that did not write it. */
typedef struct _MW_KEEP_MARK {
    mwh_u32 Magic, Recorded;
    MW_KEEP_BUF B;
    mwh_u32 Win[4][2];
    mwh_u32 Idle;
} MW_KEEP_MARK;

/* What the next start reads (a volatile registry value). */
typedef struct _MW_KEEP_REC {
    mwh_u32 Magic, Version, Count, Sum;
    MW_KEEP_BUF B[MW_KEEP_MAX];
} MW_KEEP_REC;

MW_HC_INLINE mwh_u32 MwKeepSum(const MW_KEEP_REC *R)
{
    mwh_u32 s = 0x811C9DC5u;

    for (mwh_u32 i = 0; i < R->Count && i < MW_KEEP_MAX; i++) {
        mwk_u64 v[4];
        v[0] = R->B[i].Va;
        v[1] = R->B[i].Pa;
        v[2] = R->B[i].Bytes;
        v[3] = R->B[i].Cookie;
        for (int k = 0; k < 4; k++) {
            s = (s ^ (mwh_u32)v[k]) * 0x01000193u;
            s = (s ^ (mwh_u32)(v[k] >> 32)) * 0x01000193u;
        }
    }
    return s;
}

MW_HC_INLINE int MwKeepRecOk(const MW_KEEP_REC *R, mwh_u32 Len)
{
    return Len == sizeof(*R) && R->Magic == MW_KEEP_MAGIC && R->Version == MW_KEEP_VERSION &&
           R->Count <= MW_KEEP_MAX && R->Sum == MwKeepSum(R);
}

/* Sizes and addresses such a buffer can have, before it is touched. */
MW_HC_INLINE int MwKeepShape(const MW_KEEP_BUF *B)
{
    return B->Va != 0 && ((B->Va | B->Pa | B->Bytes) & (MW_KEEP_PAGE - 1)) == 0 && B->Bytes != 0 &&
           B->Bytes <= MW_KEEP_LARGEST && B->Pa < (1ull << 32) && B->Pa + B->Bytes + MW_KEEP_PAGE <= (1ull << 32);
}

MW_HC_INLINE int MwKeepMarkOk(const MW_KEEP_MARK *M, const MW_KEEP_BUF *B)
{
    return M->Magic == MW_KEEP_MAGIC && M->B.Va == B->Va && M->B.Pa == B->Pa && M->B.Bytes == B->Bytes &&
           M->B.Cookie == B->Cookie;
}

MW_HC_INLINE int MwKeepIn(const MW_KEEP_BUF *B, mwk_u64 Pa)
{
    return Pa >= B->Pa && Pa - B->Pa < B->Bytes;
}

MW_HC_INLINE int MwKeepOverlap(const MW_KEEP_BUF *A, const MW_KEEP_BUF *B)
{
    return A->Pa < B->Pa + B->Bytes + MW_KEEP_PAGE && B->Pa < A->Pa + A->Bytes + MW_KEEP_PAGE;
}

/* ---- the windows ---- */

#define MW_KEEP_RK3566          0u
#define MW_KEEP_RK3576          1u
#define MW_KEEP_RK3588          2u
#define MW_KEEP_WINS            8u

typedef struct _MW_KEEP_WIN {
    mwh_u32 En, Mst;            /* the register with the enable bit (bit 0), and the address */
} MW_KEEP_WIN;

/* RK3566: Cluster0/1, Esmart0/1, Smart0/1. RK3576: Cluster0/1, Esmart0-3.
 * RK3588: Cluster0-3, Esmart0-3. Returns how many. */
MW_HC_INLINE mwh_u32 MwKeepWins(mwh_u32 Chip, MW_KEEP_WIN W[MW_KEEP_WINS])
{
    mwh_u32 n = 0, clusters = Chip == MW_KEEP_RK3588 ? 4u : 2u;

    for (mwh_u32 i = 0; i < clusters; i++, n++) {
        W[n].En = 0x1000u + 0x200u * i;
        W[n].Mst = W[n].En + 0x10u;
    }
    for (mwh_u32 i = 0; i < 4; i++, n++) {
        W[n].En = 0x1800u + 0x200u * i + 0x10u;
        W[n].Mst = 0x1800u + 0x200u * i + 0x14u;
    }
    return n;
}

typedef struct _MW_KEEP_SEEN {
    mwh_u32 Chip;
    int N;                      /* -1: the registers could not be read */
    mwh_u32 En[MW_KEEP_WINS], Mst[MW_KEEP_WINS];
} MW_KEEP_SEEN;

/* Does an enabled window read B: 1, 0, or -1 not known. On the RK3566 the
 * second window of a pair reads the first one's buffer (rk3568_scan.h), so
 * the first one's address counts while either is on. */
MW_HC_INLINE int MwKeepScanned(const MW_KEEP_SEEN *S, const MW_KEEP_BUF *B)
{
    if (S->N < 0)
        return -1;
    for (int i = 0; i < S->N; i++) {
        mwh_u32 on = S->En[i] & 1u;
        if (S->Chip == MW_KEEP_RK3566 && (i & 1) == 0 && i + 1 < S->N)
            on |= S->En[i + 1] & 1u;
        if (on && MwKeepIn(B, S->Mst[i]))
            return 1;
    }
    return 0;
}

/* ---- the decisions ---- */

/* A remembered buffer at a start. SCREEN: dxgkrnl has just handed it to us
 * as the framebuffer. HOLD: not that, but a window reads it, or that is not
 * known. SPARE: neither, so nobody uses it: it is used again, or freed. */
#define MW_KEEP_SCREEN          1u
#define MW_KEEP_HOLD            2u
#define MW_KEEP_SPARE           3u

MW_HC_INLINE mwh_u32 MwKeepAtStart(int Screen, int Scanned)
{
    return Screen ? MW_KEEP_SCREEN : Scanned == 0 ? MW_KEEP_SPARE : MW_KEEP_HOLD;
}

typedef struct _MW_KEEP_STOP {
    int Screen;                 /* it holds the framebuffer handed back, or the one this start was given */
    int InUse;                  /* a source or a clone of the driver is still on it */
    int Paging;                 /* the VOP2 IOMMU would not go off */
    int Touched;                /* a mode set of this start may have shown it, or it came from another start */
    int Scanned;                /* MwKeepScanned, after the windows moved and a frame has passed */
} MW_KEEP_STOP;

/* 1: leave it allocated and remember it. 0: free it. */
MW_HC_INLINE int MwKeepAtStop(const MW_KEEP_STOP *S)
{
    if (S->Screen || S->InUse || S->Paging || S->Scanned > 0)
        return 1;
    return S->Scanned < 0 && S->Touched;
}
