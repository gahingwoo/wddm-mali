/* SPDX-License-Identifier: GPL-2.0 */
/* The Win32, D3DKMT and D3D DDI names win32-compat/malikm_drm.c uses, for a
 * single-threaded Linux build: the fields it touches, not the real layouts.
 * The other headers it includes are empty next to this one. */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define __int32 int
#define __int64 long long
#define __stdcall
#define WINAPI
#define APIENTRY
#define CALLBACK
#define __declspec(x) MOCK_DECLSPEC_##x
#define MOCK_DECLSPEC_thread __thread
#define MOCK_DECLSPEC_selectany __attribute__((weak))
#define MOCK_DECLSPEC_dllexport
typedef uint32_t DWORD, ULONG, UINT;
typedef int32_t LONG, HRESULT, NTSTATUS, BOOL;
typedef uint64_t ULONGLONG, UINT64;
typedef int64_t LONGLONG, LONG64;
typedef size_t SIZE_T;
typedef void *HANDLE, *HMODULE, *LPVOID, *PVOID;
typedef void (*FARPROC)(void);
typedef struct { DWORD LowPart; LONG HighPart; } LUID;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef struct { int held; } SRWLOCK;
#define SRWLOCK_INIT {0}
#define TRUE 1
#define FALSE 0

#define S_OK ((HRESULT)0)
#define E_FAIL ((HRESULT)0x80004005)
#define E_PENDING ((HRESULT)0x8000000A)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define ERROR_FILE_NOT_FOUND 2
#define ERROR_ACCESS_DENIED 5
#define ERROR_INVALID_FUNCTION 1
#define ERROR_INVALID_PARAMETER 87
#define _strdup strdup
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define INFINITE 0xFFFFFFFFu
#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFFu
#define GENERIC_READ 1
#define GENERIC_WRITE 2
#define FILE_SHARE_READ 1
#define FILE_SHARE_WRITE 2
#define OPEN_EXISTING 3
#define DUPLICATE_SAME_ACCESS 2
#define CTL_CODE(t, f, m, a) (((t) << 16) | ((a) << 14) | ((f) << 2) | (m))
#define METHOD_BUFFERED 0
#define FILE_ANY_ACCESS 0
#define FILE_READ_ACCESS 1
#define FILE_WRITE_ACCESS 2
#define MEM_RESERVE 0x2000
#define MEM_COMMIT 0x1000
#define MEM_RELEASE 0x8000
#define PAGE_READWRITE 4
#define _stricmp strcasecmp

#define InterlockedIncrement(p) __sync_add_and_fetch((p), 1)
#define InterlockedDecrement(p) __sync_sub_and_fetch((p), 1)
#define InterlockedExchange(p, v) __sync_lock_test_and_set((p), (v))
#define InterlockedExchange64(p, v) __sync_lock_test_and_set((p), (v))
#define InterlockedAdd64(p, v) __sync_add_and_fetch((p), (v))
#define InterlockedCompareExchange64(p, v, c) __sync_val_compare_and_swap((p), (c), (v))
#define MemoryBarrier() __sync_synchronize()
#define SwitchToThread() ((void)0)

/* The test's side, in test.c. */
void mock_lock(SRWLOCK *l, const char *name);
void mock_unlock(SRWLOCK *l);
#define AcquireSRWLockExclusive(l) mock_lock((l), #l)
#define ReleaseSRWLockExclusive(l) mock_unlock(l)
#define AcquireSRWLockShared(l) mock_lock((l), #l)
#define ReleaseSRWLockShared(l) mock_unlock(l)
static inline int TryAcquireSRWLockExclusive(SRWLOCK *l) { return l->held ? 0 : (l->held = 1); }
void Sleep(DWORD ms);
ULONGLONG GetTickCount64(void);
#define GetTickCount() ((DWORD)GetTickCount64())
#define GetCurrentThreadId() 1u
#define GetCurrentProcess() ((HANDLE)1)
#define GetLastError() ((DWORD)ERROR_FILE_NOT_FOUND)
#define SetLastError(e) ((void)(e))
#define QueryPerformanceCounter(t) ((t)->QuadPart = (long long)GetTickCount64())
#define QueryPerformanceFrequency(t) ((t)->QuadPart = 1000)
#define VirtualAlloc(a, n, t, p) mock_valloc(n)
#define VirtualFree(p, n, t) mock_vfree(p)
void *mock_valloc(size_t n);
int mock_vfree(void *p);
#include <stdarg.h>
HANDLE CreateEventW(void *sa, BOOL manual, BOOL initial, const void *name);
BOOL CloseHandle(HANDLE h);
BOOL DuplicateHandle(HANDLE sp, HANDLE h, HANDLE dp, HANDLE *out, DWORD a, BOOL i, DWORD o);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
HMODULE LoadLibraryA(const char *name);
FARPROC GetProcAddress(HMODULE m, const char *name);
static inline DWORD GetFileAttributesA(const char *p) { (void)p; return INVALID_FILE_ATTRIBUTES; }
static inline HANDLE CreateFileW(const void *n, DWORD a, DWORD s, void *sa, DWORD d, DWORD f, HANDLE t)
{
   (void)n; (void)a; (void)s; (void)sa; (void)d; (void)f; (void)t;
   return INVALID_HANDLE_VALUE;         /* no \\.\MaliG52 */
}
static inline BOOL DeviceIoControl(HANDLE h, DWORD c, void *i, DWORD in, void *o, DWORD on, DWORD *got, void *ov)
{
   (void)h; (void)c; (void)i; (void)in; (void)o; (void)on; (void)got; (void)ov;
   return FALSE;
}

/* io.h */
#define _O_RDWR O_RDWR
#define _O_BINARY 0
#define _O_NOINHERIT 0
#define _open(n, f) open("/dev/null", (f))
#define _close close
#define _dup dup
#define _pipe(p, n, f) pipe(p)
#define _get_osfhandle(fd) ((intptr_t)-1)
#define _open_osfhandle(h, f) (-1)

/* ---- D3DKMT ---- */
typedef uint32_t D3DKMT_HANDLE;
typedef struct { D3DKMT_HANDLE hAdapter; LUID AdapterLuid; ULONG NumOfSources; } D3DKMT_ADAPTERINFO;
typedef struct { ULONG NumAdapters; D3DKMT_ADAPTERINFO *pAdapters; } D3DKMT_ENUMADAPTERS2;
typedef struct { D3DKMT_HANDLE hAdapter; } D3DKMT_CLOSEADAPTER;
typedef struct { D3DKMT_HANDLE hAdapter, hDevice; } D3DKMT_CREATEDEVICE;
typedef struct { D3DKMT_HANDLE hDevice; } D3DKMT_DESTROYDEVICE, D3DKMT_WAITFORIDLE;
#define D3DKMT_CLIENTHINT_DX10 3
typedef struct { D3DKMT_HANDLE hAllocation; UINT WriteOperation; } D3DDDI_ALLOCATIONLIST;
typedef struct { UINT AllocationIndex; } D3DDDI_PATCHLOCATIONLIST;
typedef struct {
   D3DKMT_HANDLE hDevice, hContext;
   UINT NodeOrdinal, EngineAffinity, ClientHint;
   void *pCommandBuffer;
   UINT CommandBufferSize;
   D3DDDI_ALLOCATIONLIST *pAllocationList;
   UINT AllocationListSize;
   D3DDDI_PATCHLOCATIONLIST *pPatchLocationList;
   UINT PatchLocationListSize;
} D3DKMT_CREATECONTEXT;
typedef struct {
   D3DKMT_HANDLE hAllocation;
   void *pPrivateDriverData;
   UINT PrivateDriverDataSize, VidPnSourceId;
   struct { UINT Primary; } Flags;
} D3DDDI_ALLOCATIONINFO;
typedef struct { D3DKMT_HANDLE hDevice; UINT NumAllocations; D3DDDI_ALLOCATIONINFO *pAllocationInfo; } D3DKMT_CREATEALLOCATION;
typedef struct { D3DKMT_HANDLE hDevice, hResource; const D3DKMT_HANDLE *phAllocationList; UINT AllocationCount; } D3DKMT_DESTROYALLOCATION;
typedef struct { D3DKMT_HANDLE hAllocation; const void *pPrivateDriverData; UINT PrivateDriverDataSize; } D3DDDI_OPENALLOCATIONINFO;
typedef struct {
   D3DKMT_HANDLE hDevice, hGlobalShare;
   void *pPrivateRuntimeData;
   UINT PrivateRuntimeDataSize, TotalPrivateDriverDataSize, ResourcePrivateDriverDataSize, NumAllocations;
} D3DKMT_QUERYRESOURCEINFO;
typedef struct {
   D3DKMT_HANDLE hDevice, hGlobalShare;
   UINT NumAllocations;
   D3DDDI_OPENALLOCATIONINFO *pOpenAllocationInfo;
   void *pPrivateRuntimeData;
   UINT PrivateRuntimeDataSize;
   void *pResourcePrivateDriverData;
   UINT ResourcePrivateDriverDataSize;
   void *pTotalPrivateDriverDataBuffer;
   UINT TotalPrivateDriverDataBufferSize;
   D3DKMT_HANDLE hResource;
} D3DKMT_OPENRESOURCE;
enum { D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL, D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL };
typedef struct {
   HANDLE hProcess;
   D3DKMT_HANDLE hAdapter;
   int MemorySegmentGroup;
   UINT64 Budget, CurrentUsage, CurrentReservation, AvailableForReservation;
   UINT PhysicalAdapterIndex;
} D3DKMT_QUERYVIDEOMEMORYINFO;
typedef struct { D3DKMT_HANDLE hDevice, hAllocation; struct { UINT IgnoreSync; } Flags; void *pData; } D3DKMT_LOCK;
typedef struct { D3DKMT_HANDLE hDevice; UINT NumAllocations; const D3DKMT_HANDLE *phAllocations; } D3DKMT_UNLOCK;
typedef struct {
   D3DKMT_HANDLE hContext;
   UINT CommandLength, AllocationCount;
   void *pNewCommandBuffer;
   UINT NewCommandBufferSize;
   D3DDDI_ALLOCATIONLIST *pNewAllocationList;
   UINT NewAllocationListSize;
   D3DDDI_PATCHLOCATIONLIST *pNewPatchLocationList;
   UINT NewPatchLocationListSize;
} D3DKMT_RENDER;
#define D3DKMT_ESCAPE_DRIVERPRIVATE 0
typedef struct { D3DKMT_HANDLE hAdapter, hDevice; int Type; void *pPrivateDriverData; UINT PrivateDriverDataSize; } D3DKMT_ESCAPE;
typedef struct { D3DKMT_HANDLE hContext; struct { UINT EnqueueCpuEvent; } Flags; HANDLE CpuEventHandle; } D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2;
#define D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL 0
#define D3DDDI_ALLOCATIONPRIORITY_NORMAL 0x78000000
typedef struct { D3DKMT_HANDLE hDevice; int Priority; D3DKMT_HANDLE hPagingQueue; void *FenceValueCPUVirtualAddress; } D3DKMT_CREATEPAGINGQUEUE;
typedef struct { D3DKMT_HANDLE hPagingQueue; UINT NumAllocations; const D3DKMT_HANDLE *AllocationList; const UINT *PriorityList; UINT64 PagingFenceValue; } D3DDDI_MAKERESIDENT;
typedef int D3DKMT_DEVICEEXECUTION_STATE;
#define D3DKMT_DEVICESTATE_EXECUTION 1
typedef struct { D3DKMT_HANDLE hDevice; int StateType; D3DKMT_DEVICEEXECUTION_STATE ExecutionState; } D3DKMT_GETDEVICESTATE;

/* ---- the runtime's callbacks ---- */
#define D3DDDIERR_DEVICEREMOVED ((HRESULT)0x88760870)
#define D3DDDIERR_INVALIDHANDLE ((HRESULT)0x88760873)
#define D3DDDIERR_NOTAVAILABLE ((HRESULT)0x8876086A)
#define D3DDDIERR_WASSTILLDRAWING ((HRESULT)0x8876021C)
#define DXGI_DDI_ERR_UNSUPPORTED ((HRESULT)0x887A0004)
#define DXGI_DDI_ERR_NONEXCLUSIVEMODE ((HRESULT)0x887A0014)
#define D3DDDIFMT_A8R8G8B8 21
#define D3DDDIFMT_A2B10G10R10 31
#define D3DDDIFMT_X8R8G8B8 22
typedef struct { HANDLE hResource; D3DKMT_HANDLE hKMResource; const void *pPrivateDriverData; UINT PrivateDriverDataSize, NumAllocations; D3DDDI_ALLOCATIONINFO *pAllocationInfo; } D3DDDICB_ALLOCATE;
typedef struct { HANDLE hResource; UINT NumAllocations; const D3DKMT_HANDLE *HandleList; } D3DDDICB_DEALLOCATE;
typedef struct { D3DKMT_HANDLE hAllocation; struct { UINT IgnoreSync; } Flags; void *pData; } D3DDDICB_LOCK;
typedef struct { UINT NumAllocations; const D3DKMT_HANDLE *phAllocations; } D3DDDICB_UNLOCK;
typedef struct {
   HANDLE hContext;
   UINT CommandLength, NumAllocations;
   void *pNewCommandBuffer;
   UINT NewCommandBufferSize;
   D3DDDI_ALLOCATIONLIST *pNewAllocationList;
   UINT NewAllocationListSize;
   D3DDDI_PATCHLOCATIONLIST *pNewPatchLocationList;
   UINT NewPatchLocationListSize;
} D3DDDICB_RENDER;
typedef struct { HANDLE hDevice; void *pPrivateDriverData; UINT PrivateDriverDataSize; } D3DDDICB_ESCAPE;
typedef struct {
   UINT NodeOrdinal, EngineAffinity;
   HANDLE hContext;
   void *pCommandBuffer;
   UINT CommandBufferSize;
   D3DDDI_ALLOCATIONLIST *pAllocationList;
   UINT AllocationListSize;
   D3DDDI_PATCHLOCATIONLIST *pPatchLocationList;
   UINT PatchLocationListSize;
} D3DDDICB_CREATECONTEXT;
typedef struct { HANDLE hContext; struct { UINT EnqueueCpuEvent; } Flags; HANDLE CpuEventHandle; } D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2;
typedef struct { D3DKMT_HANDLE hPrimaryAllocation; UINT PrivateDriverFormatAttribute; } D3DDDICB_SETDISPLAYMODE;
typedef struct { int Priority; D3DKMT_HANDLE hPagingQueue; void *FenceValueCPUVirtualAddress; } D3DDDICB_CREATEPAGINGQUEUE;
typedef struct { D3DKMT_HANDLE hSrcAllocation, hDstAllocation; HANDLE hContext; } D3DDDICB_PRESENT;
typedef struct { HANDLE hContext; } D3DDDICB_DESTROYCONTEXT;
typedef struct { D3DKMT_HANDLE hPagingQueue; } D3DDDI_DESTROYPAGINGQUEUE;
/* The versions, and the table in the WDK's order: which callbacks a runtime
 * of a version has goes by where they are (malikm_bind_d3d9). */
#define D3D_UMD_INTERFACE_VERSION_WIN7 0x2003
#define D3D_UMD_INTERFACE_VERSION_WIN8 0x3004
#define D3D_UMD_INTERFACE_VERSION_WDDM1_3 0x4002
#define D3D_UMD_INTERFACE_VERSION_WDDM2_0 0x5002
typedef struct {
   HRESULT (*pfnAllocateCb)(HANDLE, D3DDDICB_ALLOCATE *);
   HRESULT (*pfnDeallocateCb)(HANDLE, const D3DDDICB_DEALLOCATE *);
   HRESULT (*pfnSetDisplayModeCb)(HANDLE, D3DDDICB_SETDISPLAYMODE *);
   HRESULT (*pfnPresentCb)(HANDLE, D3DDDICB_PRESENT *);
   HRESULT (*pfnRenderCb)(HANDLE, D3DDDICB_RENDER *);
   HRESULT (*pfnLockCb)(HANDLE, D3DDDICB_LOCK *);
   HRESULT (*pfnUnlockCb)(HANDLE, const D3DDDICB_UNLOCK *);
   HRESULT (*pfnEscapeCb)(HANDLE, const D3DDDICB_ESCAPE *);
   HRESULT (*pfnCreateContextCb)(HANDLE, D3DDDICB_CREATECONTEXT *);
   HRESULT (*pfnDestroyContextCb)(HANDLE, const D3DDDICB_DESTROYCONTEXT *);
   void (*pfnOfferAllocationsCb)(void);         /* Windows 8 */
   HRESULT (*pfnSignalSynchronizationObject2Cb)(HANDLE, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *);
   void (*pfnLogUMDMarkerCb)(void);             /* WDDM 1.3 */
   HRESULT (*pfnMakeResidentCb)(HANDLE, D3DDDI_MAKERESIDENT *);         /* WDDM 2.0 */
   HRESULT (*pfnCreatePagingQueueCb)(HANDLE, D3DDDICB_CREATEPAGINGQUEUE *);
   HRESULT (*pfnDestroyPagingQueueCb)(HANDLE, const D3DDDI_DESTROYPAGINGQUEUE *);
   void (*pfnUpdateAllocationPropertyCb)(void); /* WDDM 2.1 */
} D3DDDI_DEVICECALLBACKS;
typedef struct { D3DKMT_HANDLE hSrcAllocation, hDstAllocation; void *pDXGIContext; HANDLE hContext; } DXGIDDICB_PRESENT;
typedef struct { HRESULT (*pfnPresentCb)(HANDLE, DXGIDDICB_PRESENT *); } DXGI_DDI_BASE_CALLBACKS;
