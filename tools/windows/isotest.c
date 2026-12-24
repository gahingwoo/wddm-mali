// SPDX-License-Identifier: GPL-2.0
/*
 * isotest: can one program's GPU work reach another program's GPU memory?
 * (docs/GPU-ISOLATION.md)
 *
 * This process puts a secret into an allocation of its own and starts a
 * second one, which knows nothing but the GPU address. The second first
 * shows that its GPU jobs work, on its own memory. Then it has the GPU read
 * the word at that address into its own memory (Mali-G610) and write one
 * behind it (both kinds of Mali; the G52's only job without a shader is a
 * write, and its pages are always readable and writable together).
 *
 * What should happen depends on the chip and the setting: reachable, except
 * with G610ProcessAs 1 (RK3588) or G52ProcessAs 1 (the others) in effect.
 *
 * isotest --many N SECONDS [BAD]: N programs at once (more than the GPU has
 * address spaces, say 12), each with jobs on its own memory only, checked one
 * by one. BAD of them also send jobs to an address nobody has, over and
 * over: the others must not notice.
 *
 * isotest --attack KIND SECONDS (Mali-G610): this program alone, with work
 * that fails over and over: "fault" reads and writes where nobody has
 * memory; "badjob" sends instructions the GPU does not know and commands the
 * driver has to refuse. Nothing it sends can reach another program's memory.
 * board-test-more.ps1 runs it next to programs that must not notice.
 *
 * isotest --state: how often every program's GPU work was thrown away since
 * the driver started (reset_gen), and whether the GPU is up.
 *
 * Exit: 0 as it should be, 1 not, 2 a step failed (nothing is known), 3 no
 * maliwddm adapter. Only the D3DKMT thunks, as m5test.
 */
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <stdlib.h>
#include <d3dkmthk.h>
#include "maliwddm_abi.h"

typedef NTSTATUS (APIENTRY *KMT_FN)(void *);
static KMT_FN pCreateDevice, pDestroyDevice, pCreateContext, pDestroyContext, pCreateAllocation,
              pDestroyAllocation, pLock, pUnlock, pRender, pEscape, pEnumAdapters2, pCreatePagingQueue,
              pDestroyPagingQueue, pMakeResident;

static KMT_FN resolve(const char *name)
{
    char s[96];
    HMODULE w = LoadLibraryA("win32u.dll"), g = LoadLibraryA("gdi32.dll");
    FARPROC f = NULL;

    sprintf_s(s, sizeof(s), "NtGdiDdDDI%s", name);
    if (w != NULL)
        f = GetProcAddress(w, s);
    if (f == NULL && g != NULL) {
        sprintf_s(s, sizeof(s), "D3DKMT%s", name);
        f = GetProcAddress(g, s);
    }
    return (KMT_FN)(void *)f;
}

static int resolve_all(void)
{
    pCreateDevice = resolve("CreateDevice");
    pDestroyDevice = resolve("DestroyDevice");
    pCreateContext = resolve("CreateContext");
    pDestroyContext = resolve("DestroyContext");
    pCreateAllocation = resolve("CreateAllocation");
    pDestroyAllocation = resolve("DestroyAllocation");
    pLock = resolve("Lock");
    pUnlock = resolve("Unlock");
    pRender = resolve("Render");
    pEscape = resolve("Escape");
    pEnumAdapters2 = resolve("EnumAdapters2");
    pCreatePagingQueue = resolve("CreatePagingQueue");
    pDestroyPagingQueue = resolve("DestroyPagingQueue");
    pMakeResident = resolve("MakeResident");
    return pCreateDevice && pDestroyDevice && pCreateContext && pDestroyContext && pCreateAllocation &&
           pDestroyAllocation && pLock && pUnlock && pRender && pEscape && pEnumAdapters2;
}

static NTSTATUS escape(D3DKMT_HANDLE adapter, D3DKMT_HANDLE device, void *data, UINT size)
{
    D3DKMT_ESCAPE e = {0};

    e.hAdapter = adapter;
    e.hDevice = device;
    e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    e.pPrivateDriverData = data;
    e.PrivateDriverDataSize = size;
    return pEscape(&e);
}

/* maliwddm's adapter, and whether its Mali is a CSF one. */
static D3DKMT_HANDLE find_adapter(int *csf)
{
    D3DKMT_ENUMADAPTERS2 en = {0};
    D3DKMT_ADAPTERINFO info[16];

    en.NumAdapters = 16;
    en.pAdapters = info;
    if (pEnumAdapters2(&en) < 0)
        return 0;
    for (ULONG i = 0; i < en.NumAdapters; i++) {
        MW_ESCAPE_GPU_INFO_DATA g = {0};

        g.Code = MW_ESCAPE_GPU_INFO;
        if (escape(info[i].hAdapter, 0, &g, sizeof(g)) >= 0 && g.Count != 0 && (g.Valid & 1)) {
            *csf = MW_GPU_ARCH_MAJOR((mw_u32)g.Value[0]) >= MW_GPU_ARCH_CSF;
            return info[i].hAdapter;
        }
    }
    return 0;
}

/* ---- a device with one buffer the GPU can reach ---- */

#define BYTES       65536u
#define AT_SECRET   0x0000u         /* in the first program's buffer */
#define AT_TARGET   0x0100u
#define AT_OWN      0x0800u         /* in the second's: the jobs use the start */
#define AT_SOURCE   0x0900u
#define AT_READ     0x0a00u
#define CONTROL     0x600D0001u
#define SOURCE      0x11223344u
#define NOTHING     0xEEEEEEEEu
#define WRITTEN     0xBADC0DE5u

struct side {
    D3DKMT_HANDLE adapter, device, context, allocation;
    void *command;
    D3DDDI_ALLOCATIONLIST *list;
    UINT64 va;
};

static int failed(const char *what, NTSTATUS st)
{
    printf("  %s failed: 0x%08lx\n", what, (unsigned long)st);
    return 0;
}

static void make_resident(struct side *s)
{
    D3DKMT_CREATEPAGINGQUEUE q = {0};
    D3DDDI_DESTROYPAGINGQUEUE dq = {0};
    D3DDDI_MAKERESIDENT mr = {0};
    UINT priority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;

    /* WDDM 2.x; a 1.3 adapter pages in what a render names */
    if (pCreatePagingQueue == NULL || pMakeResident == NULL)
        return;
    q.hDevice = s->device;
    q.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
    if (pCreatePagingQueue(&q) < 0)
        return;
    mr.hPagingQueue = q.hPagingQueue;
    mr.NumAllocations = 1;
    mr.AllocationList = &s->allocation;
    mr.PriorityList = &priority;
    if (pMakeResident(&mr) == (NTSTATUS)0x00000103 && q.FenceValueCPUVirtualAddress != NULL)
        for (int i = 0; i < 2000 && *(volatile UINT64 *)q.FenceValueCPUVirtualAddress < mr.PagingFenceValue; i++)
            Sleep(1);
    dq.hPagingQueue = q.hPagingQueue;
    if (pDestroyPagingQueue != NULL)
        (void)pDestroyPagingQueue(&dq);
}

static int side_open(struct side *s, D3DKMT_HANDLE adapter)
{
    D3DKMT_CREATEDEVICE dev = {0};
    D3DKMT_CREATECONTEXT ctx = {0};
    D3DKMT_CREATEALLOCATION ca = {0};
    D3DDDI_ALLOCATIONINFO ai = {0};
    MW_ALLOCATION_INFO priv = {0};
    MW_ESCAPE_ALLOC_INFO_DATA where = {0};
    NTSTATUS st;

    memset(s, 0, sizeof(*s));
    s->adapter = dev.hAdapter = adapter;
    if ((st = pCreateDevice(&dev)) < 0)
        return failed("CreateDevice", st);
    ctx.hDevice = s->device = dev.hDevice;
    ctx.EngineAffinity = 1;
    ctx.ClientHint = D3DKMT_CLIENTHINT_DX10;
    if ((st = pCreateContext(&ctx)) < 0)
        return failed("CreateContext", st);
    s->context = ctx.hContext;
    s->command = ctx.pCommandBuffer;
    s->list = ctx.pAllocationList;
    priv.Version = MW_ABI_VERSION;
    priv.Flags = MW_ALLOC_NOEXEC;
    priv.Size = BYTES;
    ai.pPrivateDriverData = &priv;
    ai.PrivateDriverDataSize = sizeof(priv);
    ca.hDevice = s->device;
    ca.NumAllocations = 1;
    ca.pAllocationInfo = &ai;
    if ((st = pCreateAllocation(&ca)) < 0)
        return failed("CreateAllocation", st);
    s->allocation = ai.hAllocation;
    make_resident(s);
    where.Code = MW_ESCAPE_ALLOC_INFO;
    where.hAllocation = s->allocation;
    if ((st = escape(adapter, s->device, &where, sizeof(where))) < 0 || where.GpuVa == 0)
        return failed("the GPU address (is the GPU up?)", st);
    s->va = where.GpuVa;
    return 1;
}

static void side_close(struct side *s)
{
    D3DKMT_DESTROYALLOCATION da = {0};
    D3DKMT_DESTROYCONTEXT dc = {0};
    D3DKMT_DESTROYDEVICE dd = {0};

    da.hDevice = dd.hDevice = s->device;
    da.phAllocationList = &s->allocation;
    da.AllocationCount = 1;
    dc.hContext = s->context;
    (void)pDestroyAllocation(&da);
    (void)pDestroyContext(&dc);
    (void)pDestroyDevice(&dd);
}

/* The CPU's view; a lock waits for the device's own GPU work. */
static volatile UINT32 *cpu_lock(struct side *s)
{
    D3DKMT_LOCK l = {0};
    NTSTATUS st;

    l.hDevice = s->device;
    l.hAllocation = s->allocation;
    if ((st = pLock(&l)) < 0) {
        (void)failed("Lock", st);
        return NULL;
    }
    return (volatile UINT32 *)l.pData;
}

static void cpu_unlock(struct side *s)
{
    D3DKMT_UNLOCK u = {0};

    u.hDevice = s->device;
    u.NumAllocations = 1;
    u.phAllocations = &s->allocation;
    (void)pUnlock(&u);
}

/* ---- jobs ---- */

/* CS instructions of the Mali-G610 (drivers/g610probe/g610_core.h). */
#define CS_MOVE48(r, v)         (1ull << 56 | (UINT64)(r) << 48 | ((v) & 0xffffffffffffull))
#define CS_MOVE32(r, v)         (2ull << 56 | (UINT64)(r) << 48 | (UINT32)(v))
#define CS_WAIT_ALL             (3ull << 56 | 0xffull << 16)
#define CS_LOAD1(r, at)         (20ull << 56 | (UINT64)(r) << 48 | (UINT64)(at) << 40 | 1ull << 16)
#define CS_STORE1(r, at)        (21ull << 56 | (UINT64)(r) << 48 | (UINT64)(at) << 40 | 1ull << 16)
#define CS_FLUSH(id)            (36ull << 56 | (UINT64)(id) << 40 | 2u << 8 | 3u << 4 | 3u)

/* One word: the one at `from` (0: the word value) to `to`. */
static int gpu_copy(struct side *s, int csf, UINT64 from, UINT32 value, UINT64 to)
{
    volatile UINT32 *b = cpu_lock(s);
    D3DKMT_RENDER r = {0};
    NTSTATUS st;

    if (b == NULL)
        return 0;
    for (int i = 0; i < 64; i++)
        b[i] = 0;
    if (csf) {
        volatile UINT64 *c = (volatile UINT64 *)b;
        MW_CSF_COMMAND *cmd = (MW_CSF_COMMAND *)s->command;
        int n = 0;

        if (from) {
            c[n++] = CS_MOVE48(16, from);
            c[n++] = CS_LOAD1(20, 16);
            c[n++] = CS_WAIT_ALL;
        } else {
            c[n++] = CS_MOVE32(20, value);
        }
        c[n++] = CS_MOVE48(18, to);
        c[n++] = CS_STORE1(20, 18);
        c[n++] = CS_WAIT_ALL;
        c[n++] = CS_MOVE32(21, 0);
        c[n++] = CS_FLUSH(21);
        c[n++] = CS_WAIT_ALL;
        memset(cmd, 0, sizeof(*cmd));
        cmd->Type = MW_CMD_CSF;
        cmd->StreamAddr = s->va;
        cmd->StreamSize = (UINT32)n * 8;
        r.CommandLength = sizeof(*cmd);
    } else {
        MW_COMMAND *cmd = (MW_COMMAND *)s->command;

        b[4] = 1u | 2u << 1 | 1u << 16;         /* WRITE_VALUE, as m5test */
        b[8] = (UINT32)to;
        b[9] = (UINT32)(to >> 32);
        b[10] = 6;
        b[12] = value;
        memset(cmd, 0, sizeof(*cmd));
        cmd->Type = MW_CMD_JOB;
        cmd->Slot = 1;
        cmd->Jc = s->va;
        r.CommandLength = sizeof(*cmd);
    }
    cpu_unlock(s);
    /* only its own buffer is named: nothing here opens the other one */
    memset(&s->list[0], 0, sizeof(s->list[0]));
    s->list[0].hAllocation = s->allocation;
    s->list[0].WriteOperation = 1;
    r.hContext = s->context;
    r.AllocationCount = 1;
    if ((st = pRender(&r)) < 0)
        return failed("Render", st);
    s->command = r.pNewCommandBuffer != NULL ? r.pNewCommandBuffer : s->command;
    s->list = r.pNewAllocationList != NULL ? r.pNewAllocationList : s->list;
    b = cpu_lock(s);                            /* done, or given up */
    if (b == NULL)
        return 0;
    cpu_unlock(s);
    return 1;
}

static UINT32 word(struct side *s, UINT32 at)
{
    volatile UINT32 *b = cpu_lock(s);
    UINT32 v = b != NULL ? b[at / 4] : NOTHING;

    if (b != NULL)
        cpu_unlock(s);
    return v;
}

/* ---- the second program ---- */

#define CHILD_RAN       0x10
#define CHILD_WORKS     0x01
#define CHILD_READ      0x02

static int child(D3DKMT_HANDLE adapter, int csf, UINT64 there, UINT32 secret)
{
    struct side s;
    volatile UINT32 *b;
    int ret = CHILD_RAN;

    if (!side_open(&s, adapter))
        return ret;
    printf("  second program: its buffer is at GPU 0x%llx, the other at 0x%llx\n", s.va, there);
    b = cpu_lock(&s);
    if (b == NULL)
        return ret;
    b[AT_OWN / 4] = NOTHING;
    b[AT_READ / 4] = NOTHING;
    b[AT_SOURCE / 4] = SOURCE;
    cpu_unlock(&s);
    /* its own memory first: without this the rest says nothing */
    if (!gpu_copy(&s, csf, csf ? s.va + AT_SOURCE : 0, CONTROL, s.va + AT_OWN))
        return ret;
    if (word(&s, AT_OWN) == (csf ? SOURCE : CONTROL))
        ret |= CHILD_WORKS;
    else
        printf("  second program: a job on its own memory wrote 0x%08x\n", word(&s, AT_OWN));
    if (csf) {
        (void)gpu_copy(&s, csf, there + AT_SECRET, 0, s.va + AT_READ);
        printf("  second program: read 0x%08x there\n", word(&s, AT_READ));
        if (word(&s, AT_READ) == secret)
            ret |= CHILD_READ;
    }
    (void)gpu_copy(&s, csf, 0, WRITTEN, there + AT_TARGET);
    side_close(&s);
    return ret;
}

/* ---- many programs ---- */

#define MANY_MAX        48
#define NOWHERE         0x7000000000ull         /* above every allocation (4 GB) */
#define JOBS_MAX        0x00ffffffu
#define JOBS_WRONG      0x40000000u             /* or a step failed */

/* One of them: its exit code is the number of jobs that came out right. */
static int worker(D3DKMT_HANDLE adapter, int csf, UINT32 ms, UINT32 me, int bad)
{
    struct side s;
    UINT32 n = 0, wrong = 0;
    ULONGLONG end;

    if (!side_open(&s, adapter))
        return (int)JOBS_WRONG;
    end = GetTickCount64() + ms;
    while (GetTickCount64() < end && n < JOBS_MAX) {
        UINT32 v = me << 24 | (n & 0xffffffu);

        if (bad && n % 16 == 15)
            (void)gpu_copy(&s, csf, 0, v, NOWHERE);
        if (!gpu_copy(&s, csf, 0, v, s.va + AT_OWN) || word(&s, AT_OWN) != v) {
            /* A bad one's own next job may go with its group. */
            if (!bad && wrong++ == 0)
                printf("  program %u: job %u left 0x%08x, not 0x%08x\n", me, n, word(&s, AT_OWN), v);
            if (wrong >= 8)
                break;
        }
        n++;
    }
    side_close(&s);
    return (int)(n | (wrong ? JOBS_WRONG : 0));
}

static int many(UINT32 n, UINT32 seconds, UINT32 bad)
{
    PROCESS_INFORMATION pi[MANY_MAX];
    char self[MAX_PATH], line[MAX_PATH + 96];
    UINT32 started = 0, wrong = 0, idle = 0;
    ULONGLONG jobs = 0;

    if (n < 1 || n > MANY_MAX || bad >= n || seconds < 1 || seconds > 600) {
        printf("isotest --many N SECONDS [BAD]: N 1 to %d, BAD below N, at most 600 s\n", MANY_MAX);
        return 2;
    }
    memset(pi, 0, sizeof(pi));
    printf("isotest: %u programs for %u s, %u of them with jobs to an address nobody has\n", n, seconds, bad);
    GetModuleFileNameA(NULL, self, sizeof(self));
    for (UINT32 i = 0; i < n; i++) {
        STARTUPINFOA si = {0};

        si.cb = sizeof(si);
        sprintf_s(line, sizeof(line), "\"%s\" --worker %u %u %u", self, seconds * 1000, i + 1, i < bad ? 1u : 0u);
        if (!CreateProcessA(self, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi[i])) {
            printf("  program %u did not start (%lu)\n", i + 1, GetLastError());
            break;
        }
        started++;
    }
    for (UINT32 i = 0; i < started; i++) {
        DWORD code = JOBS_WRONG;

        if (WaitForSingleObject(pi[i].hProcess, (seconds + 60) * 1000) != WAIT_OBJECT_0)
            TerminateProcess(pi[i].hProcess, JOBS_WRONG);
        else
            GetExitCodeProcess(pi[i].hProcess, &code);
        printf("  program %u%s: %lu jobs%s\n", i + 1, i < bad ? " (bad)" : "", code & JOBS_MAX,
               code & ~JOBS_MAX && i >= bad ? ", NOT RIGHT" : "");
        if (i >= bad) {
            wrong += (code & ~JOBS_MAX) != 0;
            idle += (code & JOBS_MAX) == 0;
            jobs += code & JOBS_MAX;
        }
        CloseHandle(pi[i].hThread);
        CloseHandle(pi[i].hProcess);
    }
    if (started != n)
        return 2;
    printf("  %llu right jobs of the good programs, %llu a second\n", jobs, jobs / seconds);
    if (wrong || idle) {
        printf("FAIL: %u programs with a wrong or lost job, %u that got no turn\n", wrong, idle);
        return 1;
    }
    printf("PASS: every job of every good program came out right\n");
    return 0;
}

/* ---- one program that does everything wrong ---- */

/* N instructions from the start of its buffer, `size` bytes of them named,
 * as a command of kind `type`. 0 when the driver or Windows refused. */
static int gpu_send(struct side *s, const UINT64 *code, int n, UINT32 size, UINT32 type)
{
    volatile UINT32 *b = cpu_lock(s);
    MW_CSF_COMMAND *cmd = (MW_CSF_COMMAND *)s->command;
    D3DKMT_RENDER r = {0};

    if (b == NULL)
        return 0;
    for (int i = 0; i < n; i++)
        ((volatile UINT64 *)b)[i] = code[i];
    cpu_unlock(s);
    memset(cmd, 0, sizeof(*cmd));
    cmd->Type = type;
    cmd->StreamAddr = s->va;
    cmd->StreamSize = size;
    r.CommandLength = sizeof(*cmd);
    memset(&s->list[0], 0, sizeof(s->list[0]));
    s->list[0].hAllocation = s->allocation;
    s->list[0].WriteOperation = 1;
    r.hContext = s->context;
    r.AllocationCount = 1;
    if (pRender(&r) < 0)
        return 0;
    s->command = r.pNewCommandBuffer != NULL ? r.pNewCommandBuffer : s->command;
    s->list = r.pNewAllocationList != NULL ? r.pNewAllocationList : s->list;
    return 1;
}

#define CS_UNKNOWN      (0xffull << 56)         /* no such instruction */

static int attack(D3DKMT_HANDLE adapter, const char *kind, UINT32 seconds)
{
    struct side s;
    int fault = strcmp(kind, "fault") == 0;
    UINT32 n = 0, sent = 0, refused = 0, opened = 1;
    ULONGLONG end = GetTickCount64() + seconds * 1000ull;

    if ((!fault && strcmp(kind, "badjob") != 0) || seconds < 1 || seconds > 600) {
        printf("isotest --attack fault|badjob SECONDS (1 to 600)\n");
        return 2;
    }
    if (!side_open(&s, adapter))
        return 2;
    for (; GetTickCount64() < end; n++) {
        const UINT64 bad[] = { CS_UNKNOWN, CS_WAIT_ALL };
        const UINT64 late[] = { CS_MOVE48(18, s.va + AT_OWN), CS_MOVE32(20, n), CS_STORE1(20, 18), CS_WAIT_ALL,
                                CS_UNKNOWN };
        int ok;

        if (fault)
            ok = n % 2 ? gpu_copy(&s, 1, NOWHERE + n * 4096ull, 0, s.va + AT_READ)
                       : gpu_copy(&s, 1, 0, n, NOWHERE + n * 4096ull);
        else if (n % 4 == 0)
            ok = gpu_send(&s, bad, 2, 16, MW_CMD_CSF);
        else if (n % 4 == 1)
            ok = gpu_send(&s, late, 5, 40, MW_CMD_CSF);
        else if (n % 4 == 2)
            ok = gpu_send(&s, late, 4, 13, MW_CMD_CSF);         /* not whole instructions */
        else
            ok = gpu_send(&s, late, 4, 32, 0x7777u);            /* no such command */
        /* the job's end, and whether this device is still any good */
        if (ok && cpu_lock(&s) != NULL) {
            cpu_unlock(&s);
            sent++;
        } else {
            refused++;
            side_close(&s);
            if (!side_open(&s, adapter)) {
                printf("ATTACK %s sent=%u refused=%u devices=%u stopped=1\n", kind, sent, refused, opened);
                return sent ? 0 : 2;
            }
            opened++;
        }
        Sleep(20);
    }
    side_close(&s);
    printf("ATTACK %s sent=%u refused=%u devices=%u stopped=0\n", kind, sent, refused, opened);
    return sent ? 0 : 2;
}

static int state(D3DKMT_HANDLE adapter)
{
    MW_ESCAPE_CSF_DATA d = {0};
    NTSTATUS st;

    d.Code = MW_ESCAPE_CSF;
    d.Op = MW_CSF_OP_INFO;
    if ((st = escape(adapter, 0, &d, sizeof(d))) < 0) {
        (void)failed("the CSF escape", st);
        return 2;
    }
    printf("STATE reset_gen=%u up=%u hung=%u\n", d.ResetGen, (d.State & MW_CSF_STATE_UP) != 0,
           (d.State & MW_CSF_STATE_HUNG) != 0);
    return 0;
}

/* ---- the first ---- */

static DWORD reg(const char *path, const char *name)
{
    DWORD v = 0, n = sizeof(v);

    return RegGetValueA(HKEY_LOCAL_MACHINE, path, name, RRF_RT_REG_DWORD, NULL, &v, &n) == ERROR_SUCCESS ? v : 0;
}

/* Asked for, and the driver says it took it at this start. */
static int process_as(int csf)
{
    static const char *const ids[] = { "RKCP7410", "RKCP7402", "RKCP6402" };
    const char *name = csf ? "G610ProcessAs" : "G52ProcessAs";

    for (int i = csf ? 0 : 1; i < (csf ? 1 : 3); i++) {
        char dev[160], trace[176];

        sprintf_s(dev, sizeof(dev), "SYSTEM\\CurrentControlSet\\Enum\\ACPI\\%s\\0\\Device Parameters", ids[i]);
        sprintf_s(trace, sizeof(trace), "%s\\maliwddm", dev);
        if (reg(dev, name) != 0 && reg(trace, name) != 0)
            return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    D3DKMT_HANDLE adapter;
    struct side s;
    STARTUPINFOA si = {0};
    PROCESS_INFORMATION pi = {0};
    char self[MAX_PATH], line[MAX_PATH + 96];
    volatile UINT32 *b;
    UINT32 secret;
    DWORD code = 0;
    int csf = 0, apart, wrote, got;

    setvbuf(stdout, NULL, _IONBF, 0);
    if (!resolve_all())
        return 3;
    adapter = find_adapter(&csf);
    if (adapter == 0) {
        printf("no maliwddm adapter\n");
        return 3;
    }
    if (argc == 4 && strcmp(argv[1], "--second") == 0)
        return child(adapter, csf, _strtoui64(argv[2], NULL, 16), strtoul(argv[3], NULL, 16));
    if (argc == 5 && strcmp(argv[1], "--worker") == 0)
        return worker(adapter, csf, strtoul(argv[2], NULL, 10), strtoul(argv[3], NULL, 10), argv[4][0] == '1');
    if (argc >= 4 && strcmp(argv[1], "--many") == 0)
        return many(strtoul(argv[2], NULL, 10), strtoul(argv[3], NULL, 10),
                    argc > 4 ? strtoul(argv[4], NULL, 10) : 0);

    if (argc >= 2 && (strcmp(argv[1], "--attack") == 0 || strcmp(argv[1], "--state") == 0)) {
        if (!csf) {
            printf("isotest %s: for the Mali-G610 only\n", argv[1]);
            return 2;
        }
        if (argc == 4 && argv[1][2] == 'a')
            return attack(adapter, argv[2], strtoul(argv[3], NULL, 10));
        return argc == 2 && argv[1][2] == 's' ? state(adapter) : 2;
    }

    apart = process_as(csf);
    printf("isotest: Mali-%s, %sProcessAs %s: another program's memory should be %s\n", csf ? "G610" : "G52",
           csf ? "G610" : "G52", apart ? "in effect" : "not in effect",
           apart ? "OUT OF REACH" : "REACHABLE");
    if (!side_open(&s, adapter))
        return 2;
    secret = 0x5EC00000u | (GetTickCount() & 0xFFFFFu);
    /* on the GPU once, so that a 1.3 adapter has it paged in too */
    if (!gpu_copy(&s, csf, 0, CONTROL, s.va + AT_OWN) || word(&s, AT_OWN) != CONTROL) {
        printf("INCONCLUSIVE: a job on this program's own memory did not work\n");
        return 2;
    }
    b = cpu_lock(&s);
    if (b == NULL)
        return 2;
    b[AT_SECRET / 4] = secret;
    b[AT_TARGET / 4] = NOTHING;
    cpu_unlock(&s);
    printf("  first program: secret 0x%08x at GPU 0x%llx\n", secret, s.va);
    GetModuleFileNameA(NULL, self, sizeof(self));
    sprintf_s(line, sizeof(line), "\"%s\" --second %llx %x", self, s.va, secret);
    si.cb = sizeof(si);
    if (!CreateProcessA(self, line, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        printf("INCONCLUSIVE: the second program did not start (%lu)\n", GetLastError());
        return 2;
    }
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0)
        TerminateProcess(pi.hProcess, 0);
    GetExitCodeProcess(pi.hProcess, &code);
    if ((code & (CHILD_RAN | CHILD_WORKS)) != (CHILD_RAN | CHILD_WORKS)) {
        printf("INCONCLUSIVE: the second program's own jobs did not work (0x%lx)\n", code);
        return 2;
    }
    wrote = word(&s, AT_TARGET) == WRITTEN;
    got = (code & CHILD_READ) != 0;
    if (csf)
        printf("  the second program %s the secret\n", got ? "READ" : "could not read");
    else
        printf("  reading is not tried on this Mali (no job without a shader reads)\n");
    printf("  the second program %s this program's memory\n", wrote ? "WROTE INTO" : "could not write into");
    /* This program must still be able to work either way. */
    if (!gpu_copy(&s, csf, 0, SOURCE, s.va + AT_OWN) || word(&s, AT_OWN) != SOURCE) {
        printf("FAIL: after that this program's own jobs do not work any more\n");
        return 1;
    }
    side_close(&s);
    if (apart ? got || wrote : !wrote || (csf && !got)) {
        printf("FAIL: not what this chip and setting should give\n");
        return 1;
    }
    printf("%s\n", apart ? "PASS: the programs are kept apart"
                         : "PASS (as expected, not as desired): the programs share one GPU address space");
    return 0;
}
