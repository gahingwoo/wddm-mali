// SPDX-License-Identifier: GPL-2.0
//
// umdhook.dll: umdhook.h for a process that is not ours, which loads it
// before its first Direct3D 9 call (wpf.ps1 -Umd).
//
#include "umdhook.h"

#pragma comment(lib, "gdi32.lib")

extern "C" __declspec(dllexport) int __stdcall HookUmd(const wchar_t *umd, int play_kernel)
{
    HMODULE m = LoadLibraryA("d3d9.dll");
    if (!m || !umd || wcslen(umd) >= MAX_PATH)
        return 0;
    wcscpy_s(g_umd, umd);
    sim::on = play_kernel != 0;
    int ok = hook_driver_name(m);
    fflush(stdout);
    return ok;
}

// What the played kernel driver saw; 0 for nothing wrong.
extern "C" __declspec(dllexport) int __stdcall HookResult(void)
{
    if (!sim::on)
        return 0;
    printf("INFO sim: %u submissions, %u presents, %u primaries, %ld allocations now, %u wrong\n", sim::renders,
           sim::presents, sim::primaries, sim::live, sim::bad);
    fflush(stdout);
    return sim::bad || !sim::renders || !sim::presents;
}
