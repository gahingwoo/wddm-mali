// SPDX-License-Identifier: GPL-2.0
//
// umdhook.h: another user-mode driver for Direct3D 9, in this process only.
//
// The runtime asks the kernel for the driver's file name with
// D3DKMTQueryAdapterInfo; the answer is changed in d3d9.dll's import table.
// On a board that runs a new build on the installed maliwddm, with UmdD3D9
// taken as 1, so nothing has to be installed or set. sim::on: the kernel
// driver is played as well (simkmd.h).
//
#pragma once

#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <vector>

#include "simkmd.h"

static wchar_t g_umd[MAX_PATH];
static unsigned g_umd_asked;
static bool g_mali;             // maliwddm answered

typedef NTSTATUS(APIENTRY *PFN_QUERY)(const D3DKMT_QUERYADAPTERINFO *);
static PFN_QUERY real_query;

static NTSTATUS APIENTRY my_query(const D3DKMT_QUERYADAPTERINFO *q)
{
    NTSTATUS st = sim::on ? sim::QueryAdapterInfo(q) : real_query(q);
    // On a board: the new driver on the installed maliwddm, with UmdD3D9 on
    // for this process whatever is set, so nothing has to be installed.
    if (!sim::on && q->Type == KMTQAITYPE_UMDRIVERPRIVATE && st >= 0 && q->pPrivateDriverData &&
        q->PrivateDriverDataSize >= sizeof(MW_UMD_ADAPTER_INFO)) {
        MW_UMD_ADAPTER_INFO *u = (MW_UMD_ADAPTER_INFO *)q->pPrivateDriverData;
        if (u->Magic == MW_UMD_INFO_MAGIC) {
            u->Size = sizeof *u;
            u->D3D9 = 1;
            g_mali = true;
        }
    }
    if (q->Type == KMTQAITYPE_UMDRIVERNAME && q->pPrivateDriverData &&
        q->PrivateDriverDataSize >= sizeof(D3DKMT_UMDFILENAMEINFO)) {
        D3DKMT_UMDFILENAMEINFO *n = (D3DKMT_UMDFILENAMEINFO *)q->pPrivateDriverData;
        if (n->Version == KMTUMDVERSION_DX9) {
            if (!g_umd_asked++)
                printf("INFO the kernel names \"%ls\" (0x%08lx); used here: %ls\n",
                       st >= 0 ? n->UmdFileName : L"", (unsigned long)st, g_umd);
            wcscpy_s(n->UmdFileName, g_umd);
            return 0;
        }
    }
    return st;
}

static unsigned patch_thunks(BYTE *base, DWORD names, DWORD table, const char *want, void *with)
{
    IMAGE_THUNK_DATA *n = (IMAGE_THUNK_DATA *)(base + names), *t = (IMAGE_THUNK_DATA *)(base + table);
    unsigned done = 0;
    for (; n->u1.AddressOfData; n++, t++) {
        if (IMAGE_SNAP_BY_ORDINAL(n->u1.Ordinal))
            continue;
        const IMAGE_IMPORT_BY_NAME *i = (const IMAGE_IMPORT_BY_NAME *)(base + n->u1.AddressOfData);
        if (strcmp((const char *)i->Name, want))
            continue;
        DWORD old;
        if (!VirtualProtect(&t->u1.Function, sizeof(void *), PAGE_READWRITE, &old))
            continue;
        t->u1.Function = (ULONG_PTR)with;
        VirtualProtect(&t->u1.Function, sizeof(void *), old, &old);
        done++;
    }
    return done;
}

// name in m's imports, normal and delayed.
static unsigned patch_import(HMODULE m, const char *name, void *with)
{
    BYTE *base = (BYTE *)m;
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    const IMAGE_DATA_DIRECTORY *d = nt->OptionalHeader.DataDirectory;
    unsigned done = 0;

    if (d[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress)
        for (IMAGE_IMPORT_DESCRIPTOR *i =
                 (IMAGE_IMPORT_DESCRIPTOR *)(base + d[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
             i->Name; i++)
            if (i->OriginalFirstThunk)
                done += patch_thunks(base, i->OriginalFirstThunk, i->FirstThunk, name, with);
    if (d[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress)
        for (IMAGE_DELAYLOAD_DESCRIPTOR *i =
                 (IMAGE_DELAYLOAD_DESCRIPTOR *)(base + d[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress);
             i->DllNameRVA; i++)
            done += patch_thunks(base, i->ImportNameTableRVA, i->ImportAddressTableRVA, name, with);
    return done;
}

static bool hook_driver_name(HMODULE m)
{
    HMODULE gdi = LoadLibraryA("gdi32.dll");
    real_query = (PFN_QUERY)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    if (sim::on) {
        for (const sim::Hook &h : sim::hooks) {
            *h.real = (void *)GetProcAddress(gdi, h.name);
            if (strcmp(h.name, "D3DKMTQueryAdapterInfo") && !patch_import(m, h.name, h.ours))
                printf("INFO sim: d3d9.dll does not import %s\n", h.name);
        }
    }
    unsigned done = patch_import(m, "D3DKMTQueryAdapterInfo", (void *)my_query);
    if (!done)
        printf("INFO d3d9.dll does not import D3DKMTQueryAdapterInfo\n");
    return done != 0 && real_query;
}
