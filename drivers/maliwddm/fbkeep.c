// SPDX-License-Identifier: GPL-2.0
/*
 * The driver's own framebuffers (hpd.c MwHpdReserve) across a restart of
 * the adapter.
 *
 * At a stop dxgkrnl gets the framebuffer the screen shows
 * (MwStopDeviceAndReleasePostDisplayOwnership) and Basic Display draws in
 * it, while the VOP2 goes on reading it. After a mode set of the driver's
 * own that is memory of ours, so it cannot be freed at the stop. It used to
 * stay allocated for good. Now it is written down, the next start takes it
 * over, and once dxgkrnl has handed that start another one and no window
 * reads it, it becomes the buffer for the next mode set again. Restarting
 * then goes round between two buffers. Nothing on the screen is moved or
 * switched off for this.
 *
 * The list is a volatile registry value (Device Parameters\maliwddm-kept):
 * it outlives the driver's image, which Windows may unload in between, and
 * not a reboot, which the memory does not outlive either. The registry is
 * not trusted: a buffer is taken over only if its address maps to the
 * recorded memory and the page after its picture says the same, with a
 * number made when it was allocated.
 *
 * Order, so that the list never names memory that is not ours: written
 * without a buffer first, the buffer freed after.
 *
 * Every framebuffer of a start stays at its stop, also one no window reads
 * or ever read: freed, it was lost to a later start, with gigabytes free but
 * not in one piece (boards: 2026-12-24 DP's and then HDMI's on a TaishanPi
 * 3M, 2026-12-25 HDMI's on a 4M after 14 restarts). The next start takes it
 * back at the size it had, or frees it (MwFbKeepTrim, MwFbKeepDrop). With
 * UsbcDp HDMI's is the one on the screen and is taken as it is
 * (MwFbKeepScreen), so restarts need no new memory.
 *
 * It is not freed when the image is unloaded: Windows unloads it for a
 * disable, an update and a removal alike and does not say which. Without a
 * next start it stays until a reboot, as the one on the screen always did.
 *
 * On the RK3576 which windows read what is not asked of the hardware
 * (KeepLook): 0.8.1 read no window register there, and neither does this.
 *
 * Trace: Fb_Taken (remembered buffers taken over at this start), Fb_Held
 * (of them, neither on the screen nor free), Fb_Reused, Fb_Kept (left
 * allocated at the last stop), Fb_KeptPages, Fb_Lost (left allocated and
 * not written down: only a reboot frees them), Fb_Windows (1: the windows
 * could be read at the last decision).
 */
#include "maliwddm.h"

#define KEEP_KEY    L"maliwddm-kept"
#ifndef KEEP_KERNEL                     /* tests/fbkeep-host is a program */
#define KEEP_KERNEL(Va)     ((LONG64)(Va) < 0)
#endif

static NTSTATUS KeepOpen(MW_ADAPTER *A, HANDLE *Key)
{
    UNICODE_STRING name = RTL_CONSTANT_STRING(KEEP_KEY);
    OBJECT_ATTRIBUTES oa;
    HANDLE dev;
    NTSTATUS st;

    if (A == NULL || A->Pdo == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
        return STATUS_UNSUCCESSFUL;
    st = IoOpenDeviceRegistryKey(A->Pdo, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE, &dev);
    if (!NT_SUCCESS(st))
        return st;
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, dev, NULL);
    st = ZwCreateKey(Key, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, NULL);
    ZwClose(dev);
    return st;
}

static NTSTATUS KeepGet(MW_ADAPTER *A, PCWSTR Name, ULONG Type, PVOID Data, ULONG Size)
{
    struct { KEY_VALUE_PARTIAL_INFORMATION Info; UCHAR Room[sizeof(MW_KEEP_REC)]; } v;
    UNICODE_STRING name;
    HANDLE key;
    ULONG len;
    NTSTATUS st = KeepOpen(A, &key);

    if (!NT_SUCCESS(st))
        return st;
    RtlInitUnicodeString(&name, Name);
    st = ZwQueryValueKey(key, &name, KeyValuePartialInformation, &v, sizeof(v), &len);
    ZwClose(key);
    if (!NT_SUCCESS(st))
        return st;
    if (v.Info.Type != Type || v.Info.DataLength != Size || Size > sizeof(MW_KEEP_REC))
        return STATUS_UNSUCCESSFUL;
    RtlCopyMemory(Data, v.Info.Data, Size);
    return STATUS_SUCCESS;
}

static NTSTATUS KeepPut(MW_ADAPTER *A, PCWSTR Name, ULONG Type, PVOID Data, ULONG Size)
{
    UNICODE_STRING name;
    HANDLE key;
    NTSTATUS st = KeepOpen(A, &key);

    if (!NT_SUCCESS(st))
        return st;
    RtlInitUnicodeString(&name, Name);
    st = ZwSetValueKey(key, &name, 0, Type, Data, Size);
    ZwClose(key);
    return st;
}

static NTSTATUS KeepWrite(MW_ADAPTER *A, const MW_KEEP_BUF *B, ULONG N)
{
    MW_KEEP_REC r;

    RtlZeroMemory(&r, sizeof(r));
    r.Magic = MW_KEEP_MAGIC;
    r.Version = MW_KEEP_VERSION;
    r.Count = N;
    for (ULONG i = 0; i < N; i++)
        r.B[i] = B[i];
    r.Sum = MwKeepSum(&r);
    return KeepPut(A, L"Framebuffers", REG_BINARY, &r, sizeof(r));
}

static MW_KEEP_MARK *KeepMark(const MW_KEEP_BUF *B)
{
    return (MW_KEEP_MARK *)(ULONG_PTR)(B->Va + B->Bytes);
}

/* The buffer of a mode set, as its mark names it: only the number is read
 * from there. */
static MW_KEEP_BUF KeepOwn(PUCHAR Va, PHYSICAL_ADDRESS Pa, SIZE_T Bytes)
{
    MW_KEEP_BUF b;

    b.Va = (ULONG64)(ULONG_PTR)Va;
    b.Pa = (ULONG64)Pa.QuadPart;
    b.Bytes = Bytes;
    b.Cookie = KeepMark(&b)->B.Cookie;
    return b;
}

/* The mark is wiped first: an old list cannot name this memory again. */
static void KeepFree(const MW_KEEP_BUF *B)
{
    KeepMark(B)->Magic = 0;
    KeMemoryBarrier();
    MmFreeContiguousMemorySpecifyCache((PVOID)(ULONG_PTR)B->Va, (SIZE_T)B->Bytes + PAGE_SIZE, MmWriteCombined);
}

/* Is this remembered buffer the memory it says. Nothing is read through the
 * address before it is known to be a mapped kernel address of that memory. */
static BOOLEAN KeepValid(const MW_KEEP_BUF *B)
{
    PUCHAR va = (PUCHAR)(ULONG_PTR)B->Va;

    if (!MwKeepShape(B) || !KEEP_KERNEL(B->Va) || va + B->Bytes + PAGE_SIZE < va)
        return FALSE;
    if (!MmIsAddressValid(va) || !MmIsAddressValid(va + B->Bytes))
        return FALSE;
    if ((ULONG64)MmGetPhysicalAddress(va).QuadPart != B->Pa ||
        (ULONG64)MmGetPhysicalAddress(va + B->Bytes).QuadPart != B->Pa + B->Bytes)
        return FALSE;
    return MwKeepMarkOk(KeepMark(B), B) != 0;
}

/* What the VOP2's windows read now. On the RK3576 the VOP2's registers are
 * only ever written (scanout.c), so there it is what the driver wrote last,
 * and at a start what the last stop left (KeepWindows); nothing uses its
 * Cluster windows. Elsewhere they are read, with the display blocks mapped
 * for it if they are not yet (a start: MwHpdStart maps them later). */
static void KeepLook(MW_ADAPTER *A, MW_KEEP_SEEN *S)
{
    MW_HDMI *H = &A->Hdmi;
    MW_KEEP_WIN w[MW_KEEP_WINS];
    BOOLEAN mapped = FALSE;

    RtlZeroMemory(S, sizeof(*S));
    S->Chip = H->R68 ? MW_KEEP_RK3566 : H->R88 ? MW_KEEP_RK3588 : MW_KEEP_RK3576;
    S->N = -1;
    /* An RK3588 whose display this start leaves alone (HdmiHpd 0): its
     * blocks are not mapped, and nothing is known. */
    if (!H->R88 && A->Gpu.Soc != NULL && A->Gpu.Soc->Id == MK_SOC_RK3588)
        return;
    if (S->Chip == MW_KEEP_RK3576) {
        S->N = (int)MwKeepWins(S->Chip, w);
        for (int i = 0; i < 4; i++) {
            S->En[S->N - 4 + i] = H->WinReg[i][0];
            S->Mst[S->N - 4 + i] = H->WinReg[i][1];
        }
        MwLog(A, L"Fb_Windows", 1);
        return;
    }
    if (!H->R68 && H->Mapped == 0) {
        (void)MwHdmiMap(A);
        mapped = TRUE;
    }
    if (MwHdmiVopReadable(A)) {
        PUCHAR vop = H->R68 ? H->R68Vop : H->Vop;
        S->N = (int)MwKeepWins(S->Chip, w);
        for (int i = 0; i < S->N; i++) {
            S->En[i] = READ_REGISTER_ULONG((PULONG)(vop + w[i].En));
            S->Mst[i] = READ_REGISTER_ULONG((PULONG)(vop + w[i].Mst));
        }
    }
    if (mapped)
        MwHdmiUnmap(A);
    MwLog(A, L"Fb_Windows", S->N >= 0);
}

/* The windows at a start, before the driver writes any: Esmart0 on what
 * dxgkrnl handed over, as after the firmware; with a buffer of an earlier
 * start, all four as that one's last stop left them (every kept buffer has
 * the same). */
static void KeepWindows(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;

    RtlZeroMemory(H->WinReg, sizeof(H->WinReg));
    H->WinReg[0][0] = 1;
    H->WinReg[0][1] = A->Fb.PhysicAddress.LowPart;
    if (H->Keeps != 0)
        RtlCopyMemory(H->WinReg, KeepMark(&H->Keep[0].B)->Win, sizeof(H->WinReg));
    H->FbNotHdmi = !H->R68 && !H->R88 && !H->Four &&
                   (!(H->WinReg[0][0] & 1) || H->WinReg[0][1] != A->Fb.PhysicAddress.LowPart);
    MwLog(A, L"Fb_NotHdmi", H->FbNotHdmi);
}

/* The spare ones freed. How many. */
static ULONG KeepFreeSpares(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    MW_KEEP_BUF stay[MW_KEEP_MAX];
    ULONG n = 0, had = H->Keeps;

    for (ULONG i = 0; i < H->Keeps; i++)
        if (H->Keep[i].Why != MW_KEEP_SPARE)
            stay[n++] = H->Keep[i].B;
    if (n == H->Keeps || !NT_SUCCESS(KeepWrite(A, stay, n)))
        return 0;
    H->Keeps = 0;
    for (ULONG i = 0; i < had; i++) {
        if (H->Keep[i].Why == MW_KEEP_SPARE)
            KeepFree(&H->Keep[i].B);
        else
            H->Keep[H->Keeps++] = H->Keep[i];
    }
    return had - H->Keeps;
}

/* From MwHpdReserve, with A->Fb as dxgkrnl gave it: the buffers earlier
 * starts left are this start's now. */
void MwFbKeepStart(MW_ADAPTER *A)
{
    MW_HDMI *H = &A->Hdmi;
    MW_KEEP_REC r;
    MW_KEEP_SEEN seen;
    ULONG held = 0;

    H->Keeps = 0;
    if (NT_SUCCESS(KeepGet(A, L"Framebuffers", REG_BINARY, &r, sizeof(r))) && MwKeepRecOk(&r, sizeof(r))) {
        for (ULONG i = 0; i < r.Count; i++) {
            BOOLEAN ok = KeepValid(&r.B[i]);
            for (ULONG k = 0; k < H->Keeps && ok; k++)
                ok = !MwKeepOverlap(&r.B[i], &H->Keep[k].B);
            if (ok)
                H->Keep[H->Keeps++].B = r.B[i];
            else
                MwLog(A, L"Fb_Refused", (ULONG)r.B[i].Pa);
        }
    }
    MwLog(A, L"Fb_Taken", H->Keeps);
    KeepWindows(A);
    if (H->Keeps != 0) {
        KeepLook(A, &seen);
        for (ULONG i = 0; i < H->Keeps; i++) {
            H->Keep[i].Why = MwKeepAtStart(MwKeepIn(&H->Keep[i].B, (ULONG64)A->Fb.PhysicAddress.QuadPart),
                                           KeepMark(&H->Keep[i].B)->Idle ? 0 : MwKeepScanned(&seen, &H->Keep[i].B));
            held += H->Keep[i].Why == MW_KEEP_HOLD;
        }
    }
    MwLog(A, L"Fb_Held", held);
    H->KeepReused = 0;
}

/* Is there a spare one of that size. */
BOOLEAN MwFbKeepSpare(MW_ADAPTER *A, SIZE_T Bytes)
{
    for (ULONG i = 0; i < A->Hdmi.Keeps; i++)
        if (A->Hdmi.Keep[i].Why == MW_KEEP_SPARE && A->Hdmi.Keep[i].B.Bytes == Bytes)
            return TRUE;
    return FALSE;
}

/* A start that has no framebuffers of its own (HdmiHpd below 3): the spare
 * ones of earlier starts are freed, the others stay on the list. */
void MwFbKeepDrop(MW_ADAPTER *A)
{
    MwFbKeepStart(A);
    if (A->Hdmi.Keeps != 0)
        MwFbKeepTrim(A);
    A->Hdmi.Keeps = 0;
}

/* The remembered buffer that is on the screen, taken as one of this start's
 * own: the picture in it stays until the first mode set. For when there is
 * no other memory; with UsbcDp for HDMI at once, so that restarts go on with
 * the same two buffers. */
PUCHAR MwFbKeepScreen(MW_ADAPTER *A, SIZE_T Bytes, PHYSICAL_ADDRESS Lo, PHYSICAL_ADDRESS *Pa)
{
    MW_HDMI *H = &A->Hdmi;

    for (ULONG i = 0; i < H->Keeps; i++) {
        MW_KEEP_BUF b = H->Keep[i].B;
        if (H->Keep[i].Why != MW_KEEP_SCREEN || b.Bytes != Bytes || b.Pa < (ULONG64)Lo.QuadPart)
            continue;
        H->Keeps--;
        for (ULONG k = i; k < H->Keeps; k++)
            H->Keep[k] = H->Keep[k + 1];
        H->KeepReused++;
        KeepMark(&b)->Idle = 0;
        Pa->QuadPart = (LONGLONG)b.Pa;
        MwLog(A, L"Fb_ScreenPa", (ULONG)b.Pa);
        return (PUCHAR)(ULONG_PTR)b.Va;
    }
    return NULL;
}

/* Displays4, with no other memory left: the remembered buffer a window that
 * is on reads (Mst, its address), taken as one of this start's own. The
 * picture in it stays until the first mode set. */
PUCHAR MwFbKeepShown(MW_ADAPTER *A, ULONG Mst, PHYSICAL_ADDRESS *Pa, SIZE_T *Bytes)
{
    MW_HDMI *H = &A->Hdmi;

    for (ULONG i = 0; i < H->Keeps; i++) {
        MW_KEEP_BUF b = H->Keep[i].B;
        if (!MwKeepIn(&b, Mst))
            continue;
        H->Keeps--;
        for (ULONG k = i; k < H->Keeps; k++)
            H->Keep[k] = H->Keep[k + 1];
        H->KeepReused++;
        KeepMark(&b)->Idle = 0;
        Pa->QuadPart = (LONGLONG)b.Pa;
        *Bytes = (SIZE_T)b.Bytes;
        MwLog(A, L"Fb_ScreenPa", (ULONG)b.Pa);
        return (PUCHAR)(ULONG_PTR)b.Va;
    }
    return NULL;
}

/* A framebuffer of the driver's own: a spare one of that size, or a new one. */
PUCHAR MwFbKeepAlloc(MW_ADAPTER *A, SIZE_T Bytes, PHYSICAL_ADDRESS Lo, PHYSICAL_ADDRESS Hi, PHYSICAL_ADDRESS *Pa)
{
    MW_HDMI *H = &A->Hdmi;
    PHYSICAL_ADDRESS none;
    MW_KEEP_BUF b;
    MW_KEEP_MARK *m;
    PUCHAR va;

    for (ULONG i = 0; i < H->Keeps; i++) {
        if (H->Keep[i].Why != MW_KEEP_SPARE || H->Keep[i].B.Bytes != Bytes ||
            H->Keep[i].B.Pa < (ULONG64)Lo.QuadPart)
            continue;
        b = H->Keep[i].B;
        H->Keeps--;
        for (ULONG k = i; k < H->Keeps; k++)
            H->Keep[k] = H->Keep[k + 1];
        H->KeepReused++;
        KeepMark(&b)->Idle = 0;
        Pa->QuadPart = (LONGLONG)b.Pa;
        return (PUCHAR)(ULONG_PTR)b.Va;
    }
    none.QuadPart = 0;
    va = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(Bytes + PAGE_SIZE, Lo, Hi, none, MmWriteCombined);
    if (va == NULL && !H->KeepTight && KeepFreeSpares(A) != 0)
        va = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(Bytes + PAGE_SIZE, Lo, Hi, none, MmWriteCombined);
    if (va == NULL)
        return NULL;
    *Pa = MmGetPhysicalAddress(va);
    b.Va = (ULONG64)(ULONG_PTR)va;
    b.Pa = (ULONG64)Pa->QuadPart;
    b.Bytes = Bytes;
    b.Cookie = (ULONG64)KeQueryPerformanceCounter(NULL).QuadPart * 0x9E3779B97F4A7C15ull ^ b.Va;
    m = KeepMark(&b);
    RtlZeroMemory(m, PAGE_SIZE);
    m->Magic = MW_KEEP_MAGIC;
    m->B = b;
    return va;
}

/* After the last MwFbKeepAlloc: a spare one nobody took (another
 * HdmiMaxPixels, UsbcDp turned off) is not needed. */
void MwFbKeepTrim(MW_ADAPTER *A)
{
    (void)KeepFreeSpares(A);
    MwLog(A, L"Fb_Reused", A->Hdmi.KeepReused);
}

/* From MwHpdDisplayStop: the windows are on the framebuffers, translation
 * is off (or would not go off). Every buffer of ours is freed, or left
 * allocated and written down. ResUsed, DpUsed: a source or a clone is still
 * on Hdmi.ResVa or Dp.ResVa. */
void MwFbKeepStop(MW_ADAPTER *A, BOOLEAN ResUsed, BOOLEAN DpUsed)
{
    MW_HDMI *H = &A->Hdmi;
    MW_KEEP_BUF b[MW_KEEP_MAX + 2 + MW_OUTS], stay[MW_KEEP_MAX + 2 + MW_OUTS];
    MW_KEEP_STOP s[MW_KEEP_MAX + 2 + MW_OUTS];
    BOOLEAN keep[MW_KEEP_MAX + 2 + MW_OUTS], need;
    MW_KEEP_SEEN seen;
    ULONG n = 0, k = 0, lost = 0, pages = 0, old = H->Keeps, needed = 0;
    BOOLEAN shown = H->ModeSets != 0 || H->Dp.ModeSets != 0, listed = H->Keeps != 0, written;
    LARGE_INTEGER frame;

    RtlZeroMemory(s, sizeof(s));
    for (ULONG i = 0; i < H->Keeps; i++, n++) {
        b[n] = H->Keep[i].B;
        s[n].Touched = TRUE;
    }
    if (H->ResVa != NULL) {
        b[n] = KeepOwn(H->ResVa, H->ResPa, H->ResBytes);
        s[n].Touched = shown;
        s[n++].InUse = ResUsed;
    }
    if (H->Dp.ResVa != NULL) {
        b[n] = KeepOwn(H->Dp.ResVa, H->Dp.ResPa, H->Dp.ResBytes);
        s[n].Touched = shown;
        s[n++].InUse = DpUsed;
    }
    /* Displays4: one for each external output (four.c). */
    for (ULONG o = MW_OUT_HDMI0; H->Four && o < MW_OUTS; o++) {
        if (H->Out[o].FbVa == NULL)
            continue;
        b[n] = KeepOwn(H->Out[o].FbVa, H->Out[o].FbPa, H->Out[o].FbBytes);
        s[n].Touched = H->Out[o].ModeSets != 0;
        s[n++].InUse = MwFourFbUsed(A, o);
        H->Out[o].FbVa = NULL;
    }
    H->Keeps = 0;
    H->ResVa = NULL;
    H->Dp.ResVa = NULL;
    if (n == 0)
        return;
    /* A window that was just moved still reads its old buffer to the end of
     * the frame: longer than one at 24 Hz. */
    frame.QuadPart = -500000;
    KeDelayExecutionThread(KernelMode, FALSE, &frame);
    KeepLook(A, &seen);
    for (ULONG i = 0; i < n; i++) {
        s[i].Screen = MwKeepIn(&b[i], (ULONG64)A->Fb.PhysicAddress.QuadPart) ||
                      MwKeepIn(&b[i], (ULONG64)H->FwFb.PhysicAddress.QuadPart);
        s[i].Paging = A->ScanPaging;
        s[i].Scanned = MwKeepScanned(&seen, &b[i]);
        /* This start's own always, an older one only while it has to. */
        need = MwKeepAtStop(&s[i]) != 0;
        keep[i] = need || (i >= old && k < MW_KEEP_MAX);
        KeepMark(&b[i])->Idle = !s[i].Screen && !s[i].Paging && s[i].Scanned == 0;
        listed = listed || KeepMark(&b[i])->Recorded != 0;
        /* Also in one that is not kept: an old list may still name it below. */
        RtlCopyMemory(KeepMark(&b[i])->Win, H->WinReg, sizeof(H->WinReg));
        if (!keep[i])
            continue;
        pages += (ULONG)(b[i].Bytes / PAGE_SIZE) + 1;
        needed += need;
        if (k < MW_KEEP_MAX)
            stay[k++] = b[i];
        else
            lost++;
    }
    /* No list where none is needed: nothing kept, now or before. */
    written = k == 0 && !listed ? TRUE : (BOOLEAN)NT_SUCCESS(KeepWrite(A, stay, k));
    /* What nobody would find again stays only if something reads it. */
    if (!written) {
        for (ULONG i = old; i < n; i++)
            keep[i] = MwKeepAtStop(&s[i]) != 0;
        lost += needed < k ? needed : k;
        k = needed;
    }
    for (ULONG i = 0; written && i < k; i++)
        KeepMark(&stay[i])->Recorded = 1;
    /* When the list could not be written the old one may name this buffer. */
    for (ULONG i = 0; i < n; i++)
        if (!keep[i] && (written || !KeepMark(&b[i])->Recorded))
            KeepFree(&b[i]);
    MwLog(A, L"Fb_Kept", k);
    MwLog(A, L"Fb_KeptPages", pages);
    MwLog(A, L"Fb_Lost", lost);
}

/* ---- LeftPages and LeftMaps (../common/memcount.h) ----
 *
 * The counters are the image's. When Windows unloads it between a stop and
 * a start they begin at 0 again, and memory left by every start would look
 * the same each time. So what was left is written down at RemoveDevice and
 * added when a new image sees its first AddDevice. */
static BOOLEAN LeftLoaded;

void MwLeftLoad(MW_ADAPTER *A)
{
    ULONG v[2];

    if (LeftLoaded)
        return;
    LeftLoaded = TRUE;
    if (!NT_SUCCESS(KeepGet(A, L"Left", REG_BINARY, v, sizeof(v))))
        return;
    InterlockedAdd64(&MkPagesLive, (LONG)v[0]);
    (void)InterlockedExchangeAdd(&MkMapsLive, (LONG)v[1]);
}

void MwLeftSave(MW_ADAPTER *A)
{
    ULONG v[2];

    v[0] = (ULONG)MkPagesLive;
    v[1] = (ULONG)MkMapsLive;
    MwLog(A, L"LeftPages", v[0]);
    MwLog(A, L"LeftMaps", v[1]);
    (void)KeepPut(A, L"Left", REG_BINARY, v, sizeof(v));
}
