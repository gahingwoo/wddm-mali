/* SPDX-License-Identifier: GPL-2.0 */
/* The few Win32 names win32-compat/malikm_panthor.c and the ABI headers
 * use, for a single-threaded Linux build. */
#pragma once
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define __int32 int
#define __int64 long long
typedef uint32_t DWORD, ULONG, UINT;
typedef int32_t LONG;
typedef uint64_t ULONGLONG;
typedef size_t SIZE_T;
typedef void *HANDLE;
typedef union { long long QuadPart; } LARGE_INTEGER;
typedef int SRWLOCK;

#define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#define CTL_CODE(t, f, m, a) (((t) << 16) | ((a) << 14) | ((f) << 2) | (m))
#define METHOD_BUFFERED 0
#define FILE_ANY_ACCESS 0
#define MEM_RESERVE 0x2000
#define MEM_COMMIT 0x1000
#define MEM_RELEASE 0x8000
#define PAGE_READWRITE 4
#define _stricmp strcasecmp
#define InterlockedIncrement(p) (++*(p))
#define MemoryBarrier() __sync_synchronize()
#define AcquireSRWLockExclusive(l) ((void)(l))
#define ReleaseSRWLockExclusive(l) ((void)(l))
#define AcquireSRWLockShared(l) ((void)(l))
#define ReleaseSRWLockShared(l) ((void)(l))
#define Sleep(ms) ((void)(ms))
#define QueryPerformanceCounter(t) ((t)->QuadPart = 0)
#define QueryPerformanceFrequency(t) ((t)->QuadPart = 1)
#define VirtualAlloc(a, n, t, p) calloc(1, n)
#define VirtualFree(p, n, t) free(p)
extern ULONGLONG test_ticks;
#define GetTickCount64() (test_ticks)
