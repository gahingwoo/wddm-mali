/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Enough of the WDK for maliwddm's headers and its escape handlers to build
 * as a Linux program (esc.c, esc_csf.c). One thread: a lock taken twice, or
 * a wait nobody would end, is an error at once.
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>

#define __int32 int
#define __int64 long long

#define VOID void
typedef void *PVOID, *HANDLE;
typedef char CHAR, *PCHAR;
typedef const char *PCSTR;
typedef uint8_t UCHAR, *PUCHAR, BOOLEAN, KIRQL, *PKIRQL;
typedef uint16_t USHORT;
typedef int16_t SHORT;
typedef uint32_t ULONG, *PULONG, UINT;
typedef int32_t LONG, INT, NTSTATUS, BOOL;
typedef uint64_t ULONG64, *PULONG64, ULONGLONG;
typedef int64_t LONG64, LONGLONG;
typedef size_t SIZE_T;
typedef uintptr_t ULONG_PTR, PFN_NUMBER, *PPFN_NUMBER;
typedef wchar_t WCHAR, *PWSTR;
typedef const wchar_t *PCWSTR;
typedef struct { LONG left, top, right, bottom; } RECT;
typedef union _LARGE_INTEGER {
    struct { ULONG LowPart; LONG HighPart; };
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER, PHYSICAL_ADDRESS;

/* wdm.h's device power states and power actions (DxgkDdiSetPowerState,
 * maliwddm's power.c). */
typedef ULONG DEVICE_POWER_STATE, POWER_ACTION;
enum { PowerDeviceUnspecified = 0, PowerDeviceD0, PowerDeviceD1, PowerDeviceD2, PowerDeviceD3 };
enum { PowerActionNone = 0, PowerActionReserved, PowerActionSleep, PowerActionHibernate, PowerActionShutdown,
       PowerActionShutdownReset, PowerActionShutdownOff, PowerActionWarmEject };

#define TRUE 1
#define FALSE 0
#define APIENTRY
#define NTAPI
#define NTKERNELAPI
#define IN_CONST_HANDLE const HANDLE
#define _In_
#define _Out_
#define _Inout_
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define C_ASSERT(e) _Static_assert((e), #e)
#define FIELD_OFFSET(t, f) ((LONG)offsetof(t, f))
#define RTL_SIZEOF_THROUGH_FIELD(t, f) (offsetof(t, f) + sizeof(((t *)0)->f))
#define RTL_NUMBER_OF(a) (sizeof(a) / sizeof((a)[0]))
#define ARRAYSIZE(a) RTL_NUMBER_OF(a)
#define CONTAINING_RECORD(a, t, f) ((t *)((char *)(a) - offsetof(t, f)))
#define RtlZeroMemory(d, n) memset((d), 0, (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS                  ((NTSTATUS)0)
#define STATUS_NO_MORE_ENTRIES          ((NTSTATUS)0x8000001A)
#define STATUS_UNSUCCESSFUL             ((NTSTATUS)0xC0000001)
#define STATUS_INVALID_HANDLE           ((NTSTATUS)0xC0000008)
#define STATUS_INVALID_PARAMETER        ((NTSTATUS)0xC000000D)
#define STATUS_NO_MEMORY                ((NTSTATUS)0xC0000017)
#define STATUS_ACCESS_DENIED            ((NTSTATUS)0xC0000022)
#define STATUS_BUFFER_TOO_SMALL         ((NTSTATUS)0xC0000023)
#define STATUS_SHARING_VIOLATION        ((NTSTATUS)0xC0000043)
#define STATUS_REVISION_MISMATCH        ((NTSTATUS)0xC0000059)
#define STATUS_INSUFFICIENT_RESOURCES   ((NTSTATUS)0xC000009A)
#define STATUS_DEVICE_NOT_READY         ((NTSTATUS)0xC00000A3)
#define STATUS_IO_TIMEOUT               ((NTSTATUS)0xC00000B5)
#define STATUS_NOT_SUPPORTED            ((NTSTATUS)0xC00000BB)
#define STATUS_TOO_MANY_SESSIONS        ((NTSTATUS)0xC00000CE)
#define STATUS_NOT_FOUND                ((NTSTATUS)0xC0000225)
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016)

#define CTL_CODE(t, f, m, a) (((t) << 16) | ((a) << 14) | ((f) << 2) | (m))
#define METHOD_BUFFERED 0
#define FILE_ANY_ACCESS 0
#define FILE_READ_ACCESS 1
#define FILE_WRITE_ACCESS 2
#define GENERIC_READ 0x80000000u
#define GENERIC_WRITE 0x40000000u
#define FILE_ATTRIBUTE_NORMAL 0x80
#define FILE_OPEN 1
#define FILE_NON_DIRECTORY_FILE 0x40
#define PAGE_SIZE 4096
#define PAGE_SHIFT 12
#define PAGE_READWRITE 4
#define PAGE_NOCACHE 0x200
#define POOL_FLAG_NON_PAGED 0x40
#define IO_NO_INCREMENT 0
#define OBJ_CASE_INSENSITIVE 0x40
#define OBJ_KERNEL_HANDLE 0x200
#define OBJ_PERMANENT 0x10

/* ---- lists, atomics ---- */

typedef struct _LIST_ENTRY { struct _LIST_ENTRY *Flink, *Blink; } LIST_ENTRY, *PLIST_ENTRY;
static inline void InitializeListHead(PLIST_ENTRY h) { h->Flink = h->Blink = h; }
static inline BOOLEAN IsListEmpty(const LIST_ENTRY *h) { return h->Flink == h; }
static inline void InsertTailList(PLIST_ENTRY h, PLIST_ENTRY e)
{ e->Flink = h; e->Blink = h->Blink; h->Blink->Flink = e; h->Blink = e; }
static inline BOOLEAN RemoveEntryList(PLIST_ENTRY e)
{ e->Blink->Flink = e->Flink; e->Flink->Blink = e->Blink; return e->Flink == e->Blink; }
static inline PLIST_ENTRY RemoveHeadList(PLIST_ENTRY h)
{ PLIST_ENTRY e = h->Flink; RemoveEntryList(e); return e; }

#define InterlockedIncrement(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedDecrement(p) __atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedIncrement64(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedAdd64(p, v) __atomic_add_fetch((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchange(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedOr(p, v) __atomic_fetch_or((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedAnd(p, v) __atomic_fetch_and((p), (v), __ATOMIC_SEQ_CST)
#define InterlockedExchangePointer(p, v) __atomic_exchange_n((PVOID *)(p), (PVOID)(v), __ATOMIC_SEQ_CST)
static inline LONG InterlockedCompareExchange(volatile LONG *p, LONG n, LONG o)
{ __atomic_compare_exchange_n(p, &o, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; }
static inline LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 n, LONG64 o)
{ __atomic_compare_exchange_n(p, &o, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; }
static inline PVOID InterlockedCompareExchangePointer(PVOID volatile *p, PVOID n, PVOID o)
{ __atomic_compare_exchange_n(p, &o, n, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; }
#define KeMemoryBarrier() __sync_synchronize()
#define __dsb(x) __sync_synchronize()
#define _ARM64_BARRIER_SY 0xF

/* ---- locks and waits (esc.c) ---- */

typedef struct { int Held; } FAST_MUTEX, KSPIN_LOCK, KMUTEX;
typedef struct { int Signalled, Auto; } KEVENT, *PKEVENT;
typedef struct { int N, Down; } EX_RUNDOWN_REF;
typedef struct _KDPC { int x; } KTIMER, KDPC, *PKDPC;
typedef PVOID PEX_TIMER, PIO_WORKITEM, PKTHREAD, PETHREAD;
enum { NotificationEvent, SynchronizationEvent };
enum { Executive };
enum { KernelMode, UserMode };
void MkLock(int *Held);
void MkUnlock(int *Held);
#define ExInitializeFastMutex(m) ((m)->Held = 0)
#define ExAcquireFastMutex(m) MkLock(&(m)->Held)
#define ExReleaseFastMutex(m) MkUnlock(&(m)->Held)
#define KeAcquireSpinLock(l, irql) (*(irql) = 0, MkLock(&(l)->Held))
#define KeReleaseSpinLock(l, irql) ((void)(irql), MkUnlock(&(l)->Held))
void KeInitializeEvent(PKEVENT e, int type, BOOLEAN state);
LONG KeSetEvent(PKEVENT e, LONG incr, BOOLEAN wait);
NTSTATUS KeWaitForSingleObject(PVOID obj, int reason, int mode, BOOLEAN alertable, PLARGE_INTEGER timeout);
NTSTATUS KeDelayExecutionThread(int mode, BOOLEAN alertable, PLARGE_INTEGER t);
void ExInitializeRundownProtection(EX_RUNDOWN_REF *r);
BOOLEAN ExAcquireRundownProtection(EX_RUNDOWN_REF *r);
void ExReleaseRundownProtection(EX_RUNDOWN_REF *r);
void ExWaitForRundownProtectionRelease(EX_RUNDOWN_REF *r);
static inline void KeStallExecutionProcessor(ULONG us) { (void)us; }
static inline ULONG KeGetCurrentProcessorNumberEx(PVOID p) { (void)p; return 0; }

/* ---- time, process, pool ---- */

LARGE_INTEGER KeQueryPerformanceCounter(PLARGE_INTEGER hz);
ULONG64 KeQueryInterruptTime(void);
HANDLE PsGetCurrentProcessId(void);
static inline PETHREAD PsGetCurrentThread(void) { return NULL; }
#define HandleToULong(h) ((ULONG)(ULONG_PTR)(h))
PVOID ExAllocatePool2(ULONG flags, SIZE_T size, ULONG tag);
void ExFreePoolWithTag(PVOID p, ULONG tag);

/* ---- memory and registers ---- */

typedef struct _MDL { PFN_NUMBER Pfn[128]; } MDL, *PMDL;
#define MmGetMdlPfnArray(m) ((m)->Pfn)
PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T n, ULONG prot);
void MmUnmapIoSpace(PVOID va, SIZE_T n);
static inline ULONG READ_REGISTER_ULONG(volatile ULONG *p) { return *p; }
static inline void WRITE_REGISTER_ULONG(volatile ULONG *p, ULONG v) { *p = v; }
typedef struct { ULONG SizeOfBitMap; PULONG Buffer; } RTL_BITMAP, *PRTL_BITMAP;

/* ---- objects, another driver's device ---- */

typedef struct _DRIVER_OBJECT *PDRIVER_OBJECT;
typedef struct _DEVICE_OBJECT { int StackSize; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct _FILE_OBJECT { int Refs, Open; } FILE_OBJECT, *PFILE_OBJECT;
typedef struct { int x; } OBJECT_ATTRIBUTES;
typedef struct { USHORT Length, MaximumLength; PWSTR Buffer; } UNICODE_STRING, *PUNICODE_STRING;
#define RTL_CONSTANT_STRING(s) { sizeof(s) - sizeof((s)[0]), sizeof(s), (PWSTR)(s) }
#define RtlInitUnicodeString(u, s) ((u)->Buffer = (PWSTR)(s))
#define InitializeObjectAttributes(p, n, a, r, s) ((void)((p)->x = (int)((n) != NULL)))
typedef struct { NTSTATUS Status; ULONG_PTR Information; } IO_STATUS_BLOCK;
extern PVOID *IoFileObjectType;
NTSTATUS ZwCreateFile(HANDLE *h, ULONG access, OBJECT_ATTRIBUTES *oa, IO_STATUS_BLOCK *io, PVOID size, ULONG attr,
                      ULONG share, ULONG disposition, ULONG options, PVOID ea, ULONG ealen);
NTSTATUS ZwClose(HANDLE h);
NTSTATUS ObReferenceObjectByHandle(HANDLE h, ULONG access, PVOID type, int mode, PVOID *obj, PVOID info);
void ObDereferenceObject(PVOID obj);

typedef void CALLBACK_FUNCTION(PVOID Context, PVOID Argument1, PVOID Argument2);
NTSTATUS ExCreateCallback(PVOID *cb, OBJECT_ATTRIBUTES *oa, BOOLEAN create, BOOLEAN multiple);
PVOID ExRegisterCallback(PVOID cb, CALLBACK_FUNCTION *f, PVOID context);
void ExUnregisterCallback(PVOID reg);

#define IRP_MJ_DEVICE_CONTROL 0x0e
struct _IRP;
typedef NTSTATUS IO_COMPLETION_ROUTINE(PDEVICE_OBJECT DeviceObject, struct _IRP *Irp, PVOID Context);
typedef struct _IO_STACK_LOCATION {
    UCHAR MajorFunction;
    PFILE_OBJECT FileObject;
    struct { struct { ULONG OutputBufferLength, InputBufferLength, IoControlCode; } DeviceIoControl; } Parameters;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;
typedef struct _IRP {
    struct { PVOID SystemBuffer; } AssociatedIrp;
    CHAR RequestorMode;
    struct { struct { PETHREAD Thread; } Overlay; } Tail;
    IO_STATUS_BLOCK IoStatus;
    IO_STACK_LOCATION Next;
    IO_COMPLETION_ROUTINE *Done;
    PVOID DoneContext;
} IRP, *PIRP;
PIRP IoAllocateIrp(int stack, BOOLEAN quota);
void IoFreeIrp(PIRP irp);
#define IoGetNextIrpStackLocation(i) (&(i)->Next)
#define IoSetCompletionRoutine(i, f, c, s, e, x) ((i)->Done = (f), (i)->DoneContext = (c))
NTSTATUS IoCallDriver(PDEVICE_OBJECT dev, PIRP irp);
PDEVICE_OBJECT IoGetRelatedDeviceObject(PFILE_OBJECT fo);

/* ---- contiguous memory and the registry (tests/fbkeep-host) ---- */

typedef enum { MmNonCached, MmCached, MmWriteCombined } MEMORY_CACHING_TYPE;
#define ROUND_TO_PAGES(n) (((ULONG_PTR)(n) + PAGE_SIZE - 1) & ~((ULONG_PTR)PAGE_SIZE - 1))
#define MmGetMdlByteCount(m) ((void)(m), (SIZE_T)0)
#define InterlockedExchangeAdd(p, v) __atomic_fetch_add((p), (v), __ATOMIC_SEQ_CST)
PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T n, PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi,
                                             PHYSICAL_ADDRESS boundary, MEMORY_CACHING_TYPE cache);
void MmFreeContiguousMemorySpecifyCache(PVOID p, SIZE_T n, MEMORY_CACHING_TYPE cache);
PMDL MmAllocatePagesForMdlEx(PHYSICAL_ADDRESS lo, PHYSICAL_ADDRESS hi, PHYSICAL_ADDRESS skip, SIZE_T n,
                             MEMORY_CACHING_TYPE cache, ULONG flags);
void MmFreePagesFromMdl(PMDL m);
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID va);
BOOLEAN MmIsAddressValid(PVOID va);

#define PASSIVE_LEVEL 0
#define KeGetCurrentIrql() ((KIRQL)PASSIVE_LEVEL)
#define PLUGPLAY_REGKEY_DEVICE 1
#define KEY_READ 1
#define KEY_WRITE 2
#define REG_BINARY 3
#define REG_OPTION_VOLATILE 1
typedef struct { ULONG TitleIndex, Type, DataLength; UCHAR Data[1]; } KEY_VALUE_PARTIAL_INFORMATION;
enum { KeyValuePartialInformation = 2 };
NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT dev, ULONG type, ULONG access, HANDLE *h);
NTSTATUS ZwCreateKey(HANDLE *h, ULONG access, OBJECT_ATTRIBUTES *oa, ULONG title, PVOID cls, ULONG options, PULONG disp);
NTSTATUS ZwQueryValueKey(HANDLE h, PUNICODE_STRING name, int cls, PVOID v, ULONG n, PULONG len);
NTSTATUS ZwSetValueKey(HANDLE h, PUNICODE_STRING name, ULONG title, ULONG type, PVOID v, ULONG n);
