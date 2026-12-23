/* SPDX-License-Identifier: GPL-2.0 */
/* What hpd.c and four.c (Displays4) share: hpd.c's VidPN helpers. */
#pragma once

ULONG MwHpdTargetModes(MW_ADAPTER *A, ULONG Target, MW_TIMING *Out);
void MwHpdSignal(MW_ADAPTER *A, const MW_TIMING *T, D3DKMDT_VIDEO_SIGNAL_INFO *S);
BOOLEAN MwHpdPinnedSource(const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, D3DDDI_VIDEO_PRESENT_SOURCE_ID Src,
                          UINT *W, UINT *H2);
LONG MwHpdPinnedTarget(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp,
                       D3DDDI_VIDEO_PRESENT_TARGET_ID Tgt, const MW_TIMING *M, ULONG N, BOOLEAN *Any);
void MwHpdSupPath(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp,
                  const D3DKMDT_VIDPN_PRESENT_PATH *Path, MW_DUAL_SUPPATH *P);
void MwHpdSupRing(MW_ADAPTER *A, BOOLEAN Commit, ULONG V, ULONG X);
void MwHpdComEnd(MW_ADAPTER *A, ULONG Stage, NTSTATUS St);
void MwHpdBaseline(MW_ADAPTER *A);

BOOLEAN MwFourWanted(MW_ADAPTER *A, ULONG Level);
void MwFourSettings(MW_ADAPTER *A);
NTSTATUS MwFourReserve(MW_ADAPTER *A);
void MwFourStart(MW_ADAPTER *A);
void MwFourStop(MW_ADAPTER *A);
ULONG MwFourModes(MW_ADAPTER *A, ULONG Out, MW_TIMING *M);
ULONG MwFourFitModes(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp, ULONG Target, MW_TIMING *M, ULONG N);
ULONG MwFourReason(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, D3DKMDT_HVIDPN Vp);
NTSTATUS MwFourCommit(MW_ADAPTER *A, const DXGK_VIDPN_INTERFACE *V, const DXGKARG_COMMITVIDPN *Arg);
BOOLEAN MwFourConnected(MW_ADAPTER *A, ULONG Out);
void MwFourTrace(MW_ADAPTER *A);
