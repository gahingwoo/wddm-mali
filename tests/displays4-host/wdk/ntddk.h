/* SPDX-License-Identifier: GPL-2.0 */
/* tests/kmd-fuzz's WDK and what the display files need on top of it. */
#pragma once
#define __sys_reg(a, b, c, d, e) 0
#define READ_REGISTER_ULONG mk_plain_read
#define WRITE_REGISTER_ULONG mk_plain_write
#define KeStallExecutionProcessor mk_plain_stall
#include "../../kmd-fuzz/wdk/ntddk.h"
#undef READ_REGISTER_ULONG
#undef WRITE_REGISTER_ULONG
#undef KeStallExecutionProcessor
/* Every access goes through the model (hw.c). */
ULONG READ_REGISTER_ULONG(volatile ULONG *p);
void WRITE_REGISTER_ULONG(volatile ULONG *p, ULONG v);
void KeStallExecutionProcessor(ULONG us);

typedef ULONG ACCESS_MASK, DEVICE_POWER_STATE, POWER_ACTION;
/* wdm.h's values. */
enum { PowerDeviceUnspecified = 0, PowerDeviceD0, PowerDeviceD1, PowerDeviceD2, PowerDeviceD3 };
enum { PowerActionNone = 0, PowerActionReserved, PowerActionSleep, PowerActionHibernate, PowerActionShutdown,
       PowerActionShutdownReset, PowerActionShutdownOff, PowerActionWarmEject };
#ifndef DISPLAY_ADAPTER_HW_ID
#define DISPLAY_ADAPTER_HW_ID 0xFFFFFFFF
#endif
typedef const void *PCVOID;
typedef CHAR *PSZ;
#define __sys_reg_unused
#define PAGE_WRITECOMBINE 0x400
#define THREAD_ALL_ACCESS 0x1FFFFF
#define POOL_FLAG_PAGED 0x100
#define REG_DWORD 4
#define MAXULONG 0xFFFFFFFFu
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif
#define PKMUTEX KMUTEX *
#define DISPATCH_LEVEL 2
#define HIGH_LEVEL 15
#define KeRaiseIrql(l, p) (*(p) = 0)
#define KeLowerIrql(i) ((void)(i))
#define KeAcquireSpinLockAtDpcLevel(l) MkLock(&(l)->Held)
#define KeReleaseSpinLockFromDpcLevel(l) MkUnlock(&(l)->Held)
#define KeInitializeSpinLock(l) ((l)->Held = 0)
#define KeInitializeMutex(m, lv) ((m)->Held = 0)
LONG KeReleaseMutex(KMUTEX *m, BOOLEAN wait);
#define KeInitializeTimer(t) ((void)(t))
#define KeInitializeDpc(d, f, c) ((void)(d))
#define KeSetTimerEx(t, due, p, d) ((void)(t))
#define KeSetTimer(t, due, d) ((void)(t))
#define KeCancelTimer(t) ((void)(t))
#define KeFlushQueuedDpcs() ((void)0)
#define KeInsertQueueDpc(d, a, b) ((void)(d))
typedef void KDEFERRED_ROUTINE(PKDPC, PVOID, PVOID, PVOID);
#define _In_opt_
#define InterlockedAnd(p, v) __atomic_fetch_and((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchange64(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
extern PVOID *PsThreadType;
typedef void KSTART_ROUTINE(PVOID);
NTSTATUS PsCreateSystemThread(HANDLE *h, ULONG access, OBJECT_ATTRIBUTES *oa, HANDLE p, PVOID c, KSTART_ROUTINE *f, PVOID ctx);
void PsTerminateSystemThread(NTSTATUS st);
void ExNotifyCallback(PVOID cb, PVOID a, PVOID b);
#define STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN ((NTSTATUS)0xC01E0323)
#define STATUS_GRAPHICS_INVALID_VIDPN                   ((NTSTATUS)0xC01E0303)
#define STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE    ((NTSTATUS)0xC01E0304)
#define STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED    ((NTSTATUS)0xC01E0306)
#define STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET         ((NTSTATUS)0xC01E0314)
#define STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET     ((NTSTATUS)0x401E034C)
#define STATUS_GRAPHICS_MODE_NOT_PINNED                 ((NTSTATUS)0x401E0307)
#define STATUS_MONITOR_NO_DESCRIPTOR                    ((NTSTATUS)0xC01D0001)
#define STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA          ((NTSTATUS)0xC01D0009)
#define STATUS_OBJECT_NAME_NOT_FOUND                    ((NTSTATUS)0xC0000034)
#define STATUS_TIMEOUT                                  ((NTSTATUS)0x102)
#define STATUS_IO_DEVICE_ERROR                          ((NTSTATUS)0xC0000185)
#define STATUS_DEVICE_PROTOCOL_ERROR                    ((NTSTATUS)0xC0000186)
#define STATUS_CRC_ERROR                                ((NTSTATUS)0xC000003F)
#define STATUS_DEVICE_BUSY                              ((NTSTATUS)0x80000011)
SIZE_T RtlCompareMemory(const void *a, const void *b, SIZE_T n);
typedef struct { ULONG a; } EXT_SET_PARAMETERS;
#define STATUS_DATA_ERROR                               ((NTSTATUS)0xC000003E)
#define STATUS_DEVICE_NOT_CONNECTED                     ((NTSTATUS)0xC000009D)
#define STATUS_DEVICE_POWERED_OFF                       ((NTSTATUS)0x8000000A)
#define STATUS_LINK_FAILED                              ((NTSTATUS)0xC000013E)
extern volatile LONG64 MkPagesLive;
extern volatile LONG MkMapsLive;
#define _IRQL_raises_(x)
#define _IRQL_saves_
#define _IRQL_requires_(x)
#define _IRQL_restores_
#define YieldProcessor() ((void)0)
/* The high-resolution timer: vsync.c fires it. */
typedef void EXT_CALLBACK(PEX_TIMER, PVOID);
extern LONG64 ExTimerDue;               /* interrupt time, 0 not set */
#define ExInitializeSetTimerParameters(p) ((void)(p))
void ExSetTimer(PEX_TIMER t, LONG64 due, LONG64 period, EXT_SET_PARAMETERS *p);
#define ExCancelTimer(t, p) (ExTimerDue = 0)
typedef uint64_t KAFFINITY;
#define KeQueryActiveProcessors() ((KAFFINITY)0xFF)
#define KeSetSystemAffinityThreadEx(a) ((void)(a))
#define KeGetCurrentThread() NULL
#define KeSetPriorityThread(t, p) ((void)0)
#define KeTryToAcquireSpinLockAtDpcLevel(l) (MkLock(&(l)->Held), TRUE)
/* DPCs are not run: the poll thread polls anyway (hdmiport.c). */
typedef struct { PHYSICAL_ADDRESS BaseAddress; LARGE_INTEGER NumberOfBytes; } PHYSICAL_MEMORY_RANGE, *PPHYSICAL_MEMORY_RANGE;
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRanges(void);
#define ExFreePool(p) free(p)
#include <stdlib.h>
#define STATUS_GRAPHICS_MONITOR_NOT_CONNECTED           ((NTSTATUS)0xC01E0338)
