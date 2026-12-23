/*
 * outwin.c - a placeholder so that the driver links on branch four-hdmi:
 * MwOutWindow and MwFourFind are branch four-core's. Hdmi.Four is never set
 * here, so nothing calls them. Delete this file with the merge.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "maliwddm.h"

void MwOutWindow(MW_ADAPTER *A, ULONG Out, ULONG W, ULONG H, ULONG Pitch, ULONG FbAddr, BOOLEAN On)
{
    UNREFERENCED_PARAMETER(A);
    UNREFERENCED_PARAMETER(Out);
    UNREFERENCED_PARAMETER(W);
    UNREFERENCED_PARAMETER(H);
    UNREFERENCED_PARAMETER(Pitch);
    UNREFERENCED_PARAMETER(FbAddr);
    UNREFERENCED_PARAMETER(On);
}

BOOLEAN MwFourFind(MW_ADAPTER *A)
{
    UNREFERENCED_PARAMETER(A);
    return FALSE;
}
