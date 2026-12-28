// SPDX-License-Identifier: GPL-2.0
/*
 * umd-lost-host: the whole of win32-compat/malikm_drm.c, the kernel side of
 * the Direct3D, OpenGL and Vulkan drivers on maliwddm, against a kernel that
 * goes away. The Win32 API, the runtime's callbacks and D3DKMT are below.
 *
 * Each scenario runs once to count its kernel calls, and then once for each
 * of them, in a process of its own (the shim's state is static), with
 *
 *   LOST      that call and all later ones failing: the adapter was disabled,
 *             restarted or updated (dwm.exe's crash at every one of those);
 *   GENERIC   the same with a status that does not say so;
 *   SILENT    the render that lost the device answering S_OK, as the runtime
 *             does, with no new buffers;
 *   ONE       that call alone failing: out of memory.
 *
 * Whatever fails: no access to memory that is gone, no call to an address of
 * 0 (ASan and the exit code see to those), the lock is never taken twice and
 * is free afterwards, nothing waits for long, and the caller is told.
 */
#define mmap shim_mmap
#define munmap shim_munmap
#include "../../win32-compat/malikm_drm.c"
#undef mmap
#undef munmap
#include <signal.h>
#include <sys/wait.h>

uint32_t mock_count_flags = 0xFFFFFFFFu;
uint32_t mock_why[MALI_WHYS];
static const char *k_exe = "C:\\app\\game.exe";
unsigned GetModuleFileNameA(void *m, char *path, unsigned n) { (void)m; snprintf(path, n, "%s", k_exe); return (unsigned)strlen(path); }
static int failures, verbose;

#define CHECK(c) do { if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

void
DebugPrintf(const char *fmt, ...)
{
   va_list ap;
   if (!verbose)
      return;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

/* ---- Win32 ---- */

static ULONGLONG now_ms = 1000;
static ULONGLONG k_up_at, k_there_at;   /* when the adapter answers, when it is listed */

ULONGLONG GetTickCount64(void) { return now_ms; }
static void k_run(void);
void Sleep(DWORD ms) { now_ms += ms; k_run(); }

void
mock_lock(SRWLOCK *l, const char *name)
{
   if (l->held) {
      fprintf(stderr, "FAIL: %s taken twice on one thread: this never returns\n", name);
      _exit(3);
   }
   l->held = 1;
}

void
mock_unlock(SRWLOCK *l)
{
   CHECK(l->held);
   l->held = 0;
}

void *mock_valloc(size_t n) { return calloc(1, n ? n : 1); }
int mock_vfree(void *p) { free(p); return 1; }

struct event { int refs, set; };

HANDLE
CreateEventW(void *sa, BOOL manual, BOOL initial, const void *name)
{
   struct event *e = calloc(1, sizeof(*e));
   (void)sa; (void)manual; (void)name;
   e->refs = 1;
   e->set = initial;
   return e;
}

BOOL
CloseHandle(HANDLE h)
{
   struct event *e = h;
   if (--e->refs == 0)
      free(e);
   return TRUE;
}

BOOL
DuplicateHandle(HANDLE sp, HANDLE h, HANDLE dp, HANDLE *out, DWORD a, BOOL i, DWORD o)
{
   (void)sp; (void)dp; (void)a; (void)i; (void)o;
   ((struct event *)h)->refs++;
   *out = h;
   return TRUE;
}

static int waited_locked;               /* a wait for the GPU kept every other thread out */

DWORD
WaitForSingleObject(HANDLE h, DWORD ms)
{
   struct event *e = h;
   if (ms)
      k_run();
   if (e->set)
      return WAIT_OBJECT_0;
   if (ms)
      waited_locked |= wddm_lock.held;
   now_ms += ms;
   if (ms)
      k_run();
   return e->set ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
}

/* ---- the kernel ---- */

enum { NONE, LOST, GENERIC, SILENT, ONE };
static const char *const mode_name[] = {"none", "lost", "generic", "silent", "one"};

#define KALLOCS 4096
#define KQUEUE 1024
static struct {
   int g610, wddm2;
   int mode;
   unsigned n, fail_at;                 /* calls so far; the one that fails */
   int hit;                             /* it was made */
   int dead;
   unsigned adapters, ours;             /* listed; which of them is ours */
   struct { void *cpu; size_t size; uint64_t va; int used; } a[KALLOCS];
   uint64_t va;
   void *cmds[16][3];                   /* each device's DMA buffer and lists handed out last */
   unsigned at;                         /* whose they are now (k_dev) */
   struct event *q[KQUEUE];
   unsigned nq;
   uint64_t fence, renders;
   UINT64 paging;
   uint32_t heaps;
} k;
#define cmd_now cmds[k.at]
static void k_dev(HANDLE d) { k.at = (unsigned)((uintptr_t)d & 15); }

/* What the run without a failure made, for the ones with. */
#define KCALLS 4096
static struct calls { unsigned n; uint8_t render[KCALLS]; } made;

/* 0, or the status this call fails with. Closing never fails for want of
 * memory. */
static int k_fail_signal;               /* SignalSynchronizationObject2 fails */
static int32_t
k_call(const char *name, int close)
{
   if (k_fail_signal && !strcmp(name, "Signal"))
      return (int32_t)0xC0000017;
   k.n++;
   if (k.n < KCALLS)
      made.render[k.n] = !strcmp(name, "Render");
   if (verbose)
      fprintf(stderr, "kernel %u: %s\n", k.n, name);
   if (k.mode != NONE && k.n == k.fail_at) {
      k.hit = 1;
      if (k.mode == ONE)
         return close ? 0 : (int32_t)0xC0000017;        /* STATUS_NO_MEMORY */
      k.dead = 1;
      if (k.mode == SILENT && !strcmp(name, "Render"))
         return 1;
   }
   if (!k.dead)
      return 0;
   return k.mode == GENERIC ? (int32_t)0xC0000001 : (int32_t)0x88760870;
}

/* What was submitted runs, unless the adapter is gone. */
static int k_state = 1;                 /* D3DKMTGetDeviceState: 1 active, 2 reset */
static ULONGLONG k_busy_until;          /* the GPU is on something long */
static uint32_t k_gen;                  /* the KMD's reset generation */
static unsigned k_each_ms;              /* not 0: each submission takes this long, one after the other */
static ULONGLONG k_next_at;             /* when the oldest is done */
static void
k_run(void)
{
   if (now_ms < k_busy_until || k_state != 1)
      return;
   if (k_each_ms) {
      while (k.nq && now_ms >= k_next_at) {
         k.q[0]->set = 1;
         CloseHandle(k.q[0]);
         memmove(&k.q[0], &k.q[1], --k.nq * sizeof(k.q[0]));
         k_next_at += k_each_ms;
      }
      return;
   }
   for (unsigned i = 0; i < k.nq; i++) {
      if (!k.dead)
         k.q[i]->set = 1;
      CloseHandle(k.q[i]);
   }
   k.nq = 0;
}

static void
k_signal(HANDLE ev)
{
   if (k.nq == KQUEUE)
      k_run();
   ((struct event *)ev)->refs++;
   if (!k.nq)
      k_next_at = now_ms + k_each_ms;
   k.q[k.nq++] = ev;
}

/* New buffers; the ones handed out before are the kernel's again. */
static void
k_buffers(void **cmd, UINT *cs, D3DDDI_ALLOCATIONLIST **al, UINT *as, D3DDDI_PATCHLOCATIONLIST **pl, UINT *ps)
{
   for (int i = 0; i < 3; i++)
      free(k.cmd_now[i]);
   *cs = 32 * sizeof(MW_COMMAND);
   *as = 512;
   *ps = 1;
   *cmd = k.cmd_now[0] = malloc(*cs);
   *al = k.cmd_now[1] = malloc(*as * sizeof(**al));
   *pl = k.cmd_now[2] = malloc(sizeof(**pl));
}

static struct { unsigned cmds, allocs; uint64_t jc[32]; uint32_t h[512]; } k_last;     /* the newest render */
static int32_t
k_render(const UINT len, UINT nalloc)
{
   int32_t st = k_call("Render", 0);

   if (st < 0)
      return st;
   if (st > 0)
      return st;
   CHECK(len && k.cmd_now[0] && nalloc <= 512);
   if (*(uint32_t *)k.cmd_now[0] != (uint32_t)(k.g610 ? MW_CMD_CSF : MW_CMD_JOB))
      return (int32_t)0xC000000D;       /* MwRender refuses it (render_probe) */
   for (UINT i = 0; i < nalloc; i++) {
      uint32_t h = ((D3DDDI_ALLOCATIONLIST *)k.cmd_now[1])[i].hAllocation;
      CHECK(h && h < KALLOCS && k.a[h].used);
   }
   k_last.cmds = len / sizeof(MW_COMMAND);
   k_last.allocs = nalloc;
   CHECK(k_last.cmds <= 32);
   for (unsigned i = 0; !k.g610 && i < k_last.cmds && i < 32; i++)
      k_last.jc[i] = ((MW_COMMAND *)k.cmd_now[0])[i].Jc;
   for (unsigned i = 0; k.g610 && i < k_last.cmds / 2; i++)
      k_last.jc[i] = ((MW_CSF_COMMAND *)k.cmd_now[0])[i].StreamAddr;
   for (UINT i = 0; i < nalloc; i++) {
      k_last.h[i] = ((D3DDDI_ALLOCATIONLIST *)k.cmd_now[1])[i].hAllocation;
      for (UINT j = 0; j < i; j++)
         CHECK(k_last.h[j] != k_last.h[i]);
   }
   k.renders++;
   k.fence++;
   return 0;
}

static int32_t
k_alloc(D3DDDI_ALLOCATIONINFO *ai, UINT n)
{
   int32_t st = k_call("Allocate", 0);
   const MW_ALLOCATION_INFO *pi = ai->pPrivateDriverData;

   CHECK(n == 1);
   if (st < 0)
      return st;
   for (uint32_t h = 1; h < KALLOCS; h++) {
      if (k.a[h].used)
         continue;
      k.a[h].used = 1;
      k.a[h].size = (pi->Size + 4095) & ~4095ull;
      k.a[h].cpu = calloc(1, k.a[h].size);
      k.a[h].va = 0x2000000 + k.va;
      k.va += (k.a[h].size + 0xffff) & ~0xffffull;
      ai->hAllocation = h;
      return 0;
   }
   return (int32_t)0xC0000017;
}

static int32_t
k_free(const D3DKMT_HANDLE *h, UINT n)
{
   int32_t st = k_call("Destroy", 1);
   if (st < 0)
      return st;
   for (UINT i = 0; i < n; i++) {
      CHECK(h[i] && h[i] < KALLOCS && k.a[h[i]].used);
      free(k.a[h[i]].cpu);
      memset(&k.a[h[i]], 0, sizeof(k.a[0]));
   }
   return 0;
}

static int32_t
k_lock(uint32_t h, void **p)
{
   int32_t st = k_call("Lock", 0);
   if (st < 0)
      return st;
   CHECK(h && h < KALLOCS && k.a[h].used);
   *p = k.a[h].cpu;
   return 0;
}

static MW_UMDMEM k_mem;                 /* the last MW_ESCAPE_UMDMEM */

/* GpuTimestamps: the G52's clock at each question, or no such parameters. */
static uint64_t k_stamp;
static int k_no_stamps;
static uint32_t k_umd_flags = MW_UMD_FLAG_VALID | MW_UMD_FLAG_MERGE_SUBMIT;
static uint32_t k_why[MW_UMD_WHYS];
static UINT64 k_trim;                   /* MakeResident: so much over the budget */

static int32_t
k_escape(void *data, UINT size)
{
   static const uint32_t g610[4] = {0xa867, 0, 0x50005, 0}, g52[2] = {0x7402, 0};
   int32_t st = k_call("Escape", 0);

   if (st < 0)
      return st;
   switch (*(uint32_t *)data) {
   case MW_ESCAPE_GPU_INFO: {
      MW_ESCAPE_GPU_INFO_DATA *g = data;
      g->Count = MW_GPU_PARAMS;
      g->Valid = 0;
      if (now_ms < k_up_at)
         return 0;                      /* the driver is there, the GPU not yet */
      if (k.g610) {
         memcpy(g->Value, (uint64_t[]){g610[0], g610[1], g610[2]}, 24);
         g->Valid = 7;
      } else {
         for (int i = 0; i < MW_GPU_PARAMS; i++)
            g->Value[i] = 1;
         g->Value[0] = g52[0];
         g->Value[41] = 1000 + ++k_stamp;       /* SYSTEM_TIMESTAMP */
         g->Valid = (1ull << MW_GPU_PARAMS) - 1;
         if (k_no_stamps)
            g->Valid &= ~(3ull << 41);
      }
      return 0;
   }
   case MW_ESCAPE_ALLOC_INFO: {
      MW_ESCAPE_ALLOC_INFO_DATA *a = data;
      CHECK(a->hAllocation && a->hAllocation < KALLOCS && k.a[a->hAllocation].used);
      a->GpuVa = k.a[a->hAllocation].va;
      a->Size = k.a[a->hAllocation].size;
      return 0;
   }
   case MW_ESCAPE_WDDM:
      ((MW_ESCAPE_WDDM_DATA *)data)->WddmVersion = k.wddm2 ? 0x2000 : 0x1300;
      ((MW_ESCAPE_WDDM_DATA *)data)->Needs = k.wddm2 ? MW_WDDM_NEEDS_RESIDENCY : 0;
      return 0;
   case MW_ESCAPE_UMD:
      CHECK(size == sizeof(MW_ESCAPE_UMD_DATA));
      ((MW_ESCAPE_UMD_DATA *)data)->Flags = k_umd_flags;
      for (int i = 0; i < MW_UMD_WHYS; i++)
         k_why[i] += ((MW_ESCAPE_UMD_DATA *)data)->Why[i];
      return 0;
   case MW_ESCAPE_UMDMEM:
      CHECK(size == MW_ESCAPE_UMDMEM_PUT_SIZE && ((MW_ESCAPE_UMDMEM_DATA *)data)->Put == 1);
      k_mem = ((MW_ESCAPE_UMDMEM_DATA *)data)->Now;
      return 0;
   case MW_ESCAPE_STATS:
      k_run();
      memset((char *)data + 4, 0, size - 4);
      ((MW_ESCAPE_STATS_DATA *)data)->LastCompletedFence = k.fence;
      ((MW_ESCAPE_STATS_DATA *)data)->LastSubmittedFence = k.fence;
      return 0;
   case MW_ESCAPE_CSF: {
      MW_ESCAPE_CSF_DATA *d = data;
      d->ResetGen = k_gen;
      d->State = MW_CSF_STATE_UP | MW_CSF_STATE_GROUPS;
      d->Result = 0;
      if (d->Op == MW_CSF_OP_DRM && d->Nr == MALIKM_NR_PANTHOR_TILER_HEAP_CREATE) {
         struct drm_panthor_tiler_heap_create *t = (void *)(d + 1);
         t->handle = ++k.heaps;
         t->tiler_heap_ctx_gpu_va = 0xe0000000;
         t->first_heap_chunk_gpu_va = 0xe1000000;
      } else if (d->Op == MW_CSF_OP_DRM && d->Nr == MALIKM_NR_PANTHOR_GROUP_CREATE) {
         ((struct drm_panthor_group_create *)(d + 1))->group_handle = 1;
      }
      return 0;
   }
   default:
      return (int32_t)0xC00000BB;
   }
}

/* The runtime's callbacks. A runtime turns the kernel's status into an
 * HRESULT; these pass on the two kinds that matter. */
#define RT_DEVICE(i) ((HANDLE)(uintptr_t)(0xD0000 + (i)))
#define RT_ADAPTER ((HANDLE)(uintptr_t)0xA0000)
#define RT_RESOURCE ((HANDLE)(uintptr_t)0xE0000)
static int note_removed_in_render;
/* Not NULL: the device whose DDI the runtime is in. Its callbacks are to be
 * called from there, and no other device's: that one's own thread may hold
 * the runtime's lock of it and wait for wddm_lock. */
static HANDLE rt_in;
static unsigned rt_foreign;
static struct { uint32_t h; HANDLE res; } k_res[8];

static HRESULT
cb_hr(int32_t st)
{
   return st >= 0 ? S_OK : st == (int32_t)0x88760870 ? st : st == (int32_t)0xC0000017 ? E_OUTOFMEMORY : E_FAIL;
}

static HRESULT
cb_allocate(HANDLE d, D3DDDICB_ALLOCATE *a)
{
   HRESULT hr = cb_hr(k_alloc(a->pAllocationInfo, a->NumAllocations));
   (void)d;
   for (int i = 0; hr >= 0 && a->hResource && i < 8; i++) {
      if (!k_res[i].h) {
         k_res[i].h = a->pAllocationInfo->hAllocation;
         k_res[i].res = a->hResource;
         break;
      }
   }
   return hr;
}

static HRESULT
cb_deallocate(HANDLE d, const D3DDDICB_DEALLOCATE *a)
{
   (void)d;
   if (!a->hResource)
      return cb_hr(k_free(a->HandleList, a->NumAllocations));
   for (int i = 0; i < 8; i++) {
      if (k_res[i].res == a->hResource) {
         HRESULT hr = cb_hr(k_free(&k_res[i].h, 1));
         memset(&k_res[i], 0, sizeof(k_res[i]));
         return hr;
      }
   }
   return cb_hr(k_call("Destroy", 1));
}

static HRESULT cb_lock(HANDLE d, D3DDDICB_LOCK *l) { (void)d; return cb_hr(k_lock(l->hAllocation, &l->pData)); }
static HRESULT cb_unlock(HANDLE d, const D3DDDICB_UNLOCK *u) { (void)d; (void)u; return cb_hr(k_call("Unlock", 1)); }
static HRESULT cb_escape(HANDLE a, const D3DDDICB_ESCAPE *e)
{
   CHECK(a == RT_ADAPTER);
   return cb_hr(k_escape(e->pPrivateDriverData, e->PrivateDriverDataSize));
}

static HRESULT
cb_render(HANDLE d, D3DDDICB_RENDER *r)
{
   k_dev(d);
   rt_foreign += rt_in && d != rt_in;
   int32_t st = k_render(r->CommandLength, r->NumAllocations);
   /* The runtime moves the function table from inside the callback that
    * lost the device. */
   if (st && note_removed_in_render) {
      note_removed_in_render = 0;
      malikm_note_removed(d);
   }
   if (st < 0)
      return cb_hr(st);
   if (st == 0)
      k_buffers(&r->pNewCommandBuffer, &r->NewCommandBufferSize, &r->pNewAllocationList,
                &r->NewAllocationListSize, &r->pNewPatchLocationList, &r->NewPatchLocationListSize);
   return S_OK;
}

static HRESULT
cb_context(HANDLE d, D3DDDICB_CREATECONTEXT *c)
{
   int32_t st = k_call("CreateContext", 0);
   k_dev(d);
   if (st < 0)
      return cb_hr(st);
   c->hContext = (HANDLE)(uintptr_t)0xC0000;
   k_buffers(&c->pCommandBuffer, &c->CommandBufferSize, &c->pAllocationList, &c->AllocationListSize,
             &c->pPatchLocationList, &c->PatchLocationListSize);
   return S_OK;
}

static HRESULT
cb_signal(HANDLE d, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *s)
{
   int32_t st = k_call("Signal", 0);
   (void)d;
   if (st >= 0)
      k_signal(s->CpuEventHandle);
   return cb_hr(st);
}

static HRESULT cb_mode(HANDLE d, D3DDDICB_SETDISPLAYMODE *m) { (void)d; (void)m; return cb_hr(k_call("SetDisplayMode", 0)); }
static HRESULT cb_present(HANDLE d, DXGIDDICB_PRESENT *p) { (void)d; CHECK(p->hSrcAllocation); return cb_hr(k_call("Present", 0)); }

static HRESULT
cb_paging(HANDLE d, D3DDDICB_CREATEPAGINGQUEUE *q)
{
   int32_t st = k_call("CreatePagingQueue", 0);
   (void)d;
   q->hPagingQueue = 1;
   q->FenceValueCPUVirtualAddress = &k.paging;
   return cb_hr(st);
}

/* The segment: not 0, no more bytes than this are resident at once. */
static size_t k_segment;
static int32_t
k_resident(const D3DDDI_MAKERESIDENT *m)
{
   int32_t st = k_call("MakeResident", 0);
   const uint32_t h = m->AllocationList[0];
   size_t used = 0;

   if (st < 0 || !k_segment)
      return st;
   for (int i = 1; i < KALLOCS; i++)
      used += k.a[i].used && i != h ? k.a[i].size : 0;
   return used + k.a[h].size > k_segment ? (int32_t)0xC0000017 : 0;
}

static HRESULT
cb_resident(HANDLE d, D3DDDI_MAKERESIDENT *m)
{
   int32_t st = k_resident(m);
   (void)d;
   m->NumBytesToTrim = k_trim;
   if (st >= 0)
      m->PagingFenceValue = ++k.paging;
   return cb_hr(st);
}

static const D3DDDI_DEVICECALLBACKS callbacks = {
   cb_allocate, cb_deallocate, cb_lock, cb_unlock, cb_render, cb_escape, cb_context, cb_signal, cb_mode,
   cb_paging, cb_resident,
};
static const DXGI_DDI_BASE_CALLBACKS dxgi_callbacks = {cb_present};

/* D3DKMT, by name. */
static int kmt_missing;                 /* no such calls in win32u.dll */

static NTSTATUS
kmt_enum(void *p)
{
   D3DKMT_ENUMADAPTERS2 *e = p;
   int32_t st = k_call("EnumAdapters2", 0);
   unsigned n = now_ms < k_there_at ? k.adapters - 1 : k.adapters;

   if (st < 0)
      return st;
   if (e->NumAdapters < n)
      return (NTSTATUS)0xC0000023;      /* STATUS_BUFFER_TOO_SMALL */
   for (unsigned i = 0, j = 0; j < n; i++) {
      if (i == k.ours && n != k.adapters)
         continue;
      e->pAdapters[j++].hAdapter = 0x40000 + i;
   }
   e->NumAdapters = n;
   return 0;
}

static NTSTATUS
kmt_escape_(void *p)
{
   D3DKMT_ESCAPE *e = p;
   if (e->hAdapter != 0x40000 + k.ours)
      return (NTSTATUS)0xC00000BB;      /* not ours: refused, not counted */
   return k_escape(e->pPrivateDriverData, e->PrivateDriverDataSize);
}

static unsigned kmt_closed, kmt_devices;
static NTSTATUS kmt_close(void *p) { (void)p; kmt_closed++; return 0; }
static NTSTATUS kmt_device(void *p) { int32_t st = k_call("CreateDevice", 0); if (st >= 0) { kmt_devices++; ((D3DKMT_CREATEDEVICE *)p)->hDevice = 0x50000; } return st; }
static NTSTATUS kmt_undevice(void *p) { (void)p; kmt_devices--; return k_call("DestroyDevice", 1); }
static NTSTATUS
kmt_context(void *p)
{
   D3DKMT_CREATECONTEXT *c = p;
   int32_t st = k_call("CreateContext", 0);
   k_dev(NULL);
   if (st < 0)
      return st;
   c->hContext = 0x60000;
   k_buffers(&c->pCommandBuffer, &c->CommandBufferSize, &c->pAllocationList, &c->AllocationListSize,
             &c->pPatchLocationList, &c->PatchLocationListSize);
   return 0;
}
static NTSTATUS kmt_alloc(void *p) { D3DKMT_CREATEALLOCATION *a = p; return k_alloc(a->pAllocationInfo, a->NumAllocations); }
static unsigned kmt_opened;            /* resources open */
static NTSTATUS
kmt_unalloc(void *p)
{
   D3DKMT_DESTROYALLOCATION *a = p;
   if (a->hResource) {
      CHECK(a->hResource == 0x70000 && kmt_opened && !a->AllocationCount);
      kmt_opened--;
      return k_call("Destroy", 1);
   }
   return k_free(a->phAllocationList, a->AllocationCount);
}

/* The Direct3D texture behind the global handle 0x7777: 64 by 48. */
static uint32_t kmt_tex;
static uint32_t tex_desc[16] = {0x494c414d, 0x31524853, 64, 2, 1, 64, 48, 1, 1, 0, 0, 0, 0, 0, 87, 1};
static NTSTATUS
kmt_query_res(void *p)
{
   D3DKMT_QUERYRESOURCEINFO *q = p;
   int32_t st = k_call("QueryResourceInfo", 0);
   if (st < 0)
      return st;
   if (q->hGlobalShare != 0x7777)
      return (NTSTATUS)0xC000000D;
   q->PrivateRuntimeDataSize = 20;
   q->ResourcePrivateDriverDataSize = sizeof(tex_desc);
   q->TotalPrivateDriverDataSize = 40 + sizeof(tex_desc);
   q->NumAllocations = 1;
   return 0;
}
static NTSTATUS
kmt_open_res(void *p)
{
   D3DKMT_OPENRESOURCE *o = p;
   int32_t st = k_call("OpenResource", 0);
   if (st < 0)
      return st;
   CHECK(o->hGlobalShare == 0x7777 && o->NumAllocations == 1 && o->PrivateRuntimeDataSize == 20 &&
         o->ResourcePrivateDriverDataSize == sizeof(tex_desc) &&
         o->TotalPrivateDriverDataBufferSize == 40 + sizeof(tex_desc));
   memset(o->pPrivateRuntimeData, 0xee, 20);
   memcpy(o->pResourcePrivateDriverData, tex_desc, sizeof(tex_desc));
   memset(o->pTotalPrivateDriverDataBuffer, 0xee, 40 + sizeof(tex_desc));
   o->pOpenAllocationInfo[0].hAllocation = kmt_tex;
   o->hResource = 0x70000;
   kmt_opened++;
   return 0;
}
static NTSTATUS
kmt_video(void *p)
{
   D3DKMT_QUERYVIDEOMEMORYINFO *q = p;
   int32_t st = k_call("QueryVideoMemoryInfo", 0);
   if (st < 0)
      return st;
   CHECK(q->hAdapter == 0x40000 + k.ours);
   q->Budget = q->MemorySegmentGroup == D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL ? 0 : 900 << 20;
   q->CurrentUsage = q->MemorySegmentGroup == D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL ? 0 : 100 << 20;
   return 0;
}
static NTSTATUS
kmt_state(void *p)
{
   ((D3DKMT_GETDEVICESTATE *)p)->ExecutionState = k_state;
   return 0;
}
static NTSTATUS kmt_lock(void *p) { D3DKMT_LOCK *l = p; return k_lock(l->hAllocation, &l->pData); }
static NTSTATUS kmt_unlock(void *p) { (void)p; return k_call("Unlock", 1); }
static NTSTATUS
kmt_render(void *p)
{
   D3DKMT_RENDER *r = p;
   if (r->hContext == 0x60000)
      k_dev(NULL);                      /* else render_probe, on the runtime's context */
   int32_t st = k_render(r->CommandLength, r->AllocationCount);
   if (st == 0)
      k_buffers(&r->pNewCommandBuffer, &r->NewCommandBufferSize, &r->pNewAllocationList,
                &r->NewAllocationListSize, &r->pNewPatchLocationList, &r->NewPatchLocationListSize);
   return st;
}
static NTSTATUS
kmt_idle(void *p)
{
   int32_t st = k_call("WaitForIdle", 0);
   (void)p;
   while (st >= 0 && k_each_ms && k.nq) {
      waited_locked |= wddm_lock.held;
      now_ms++;
      k_run();
   }
   k_run();
   return st;
}
static NTSTATUS
kmt_signal(void *p)
{
   int32_t st = k_call("Signal", 0);
   if (st >= 0)
      k_signal(((D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 *)p)->CpuEventHandle);
   return st;
}
static NTSTATUS
kmt_paging(void *p)
{
   D3DKMT_CREATEPAGINGQUEUE *q = p;
   q->hPagingQueue = 1;
   q->FenceValueCPUVirtualAddress = &k.paging;
   return k_call("CreatePagingQueue", 0);
}
static NTSTATUS
kmt_resident(void *p)
{
   int32_t st = k_resident(p);
   if (st >= 0)
      ((D3DDDI_MAKERESIDENT *)p)->PagingFenceValue = ++k.paging;
   return st;
}

HMODULE LoadLibraryA(const char *name) { return (HMODULE)(uintptr_t)(name[0] == 'w' ? 1 : 2); }

FARPROC
GetProcAddress(HMODULE m, const char *name)
{
   static const struct { const char *name; NTSTATUS (*f)(void *); } t[] = {
      {"EnumAdapters2", kmt_enum}, {"Escape", kmt_escape_}, {"CloseAdapter", kmt_close},
      {"CreateDevice", kmt_device}, {"DestroyDevice", kmt_undevice}, {"CreateContext", kmt_context},
      {"CreateAllocation", kmt_alloc}, {"DestroyAllocation", kmt_unalloc}, {"Lock", kmt_lock},
      {"Unlock", kmt_unlock}, {"Render", kmt_render}, {"WaitForIdle", kmt_idle},
      {"SignalSynchronizationObject2", kmt_signal}, {"CreatePagingQueue", kmt_paging},
      {"MakeResident", kmt_resident}, {"QueryResourceInfo", kmt_query_res}, {"OpenResource", kmt_open_res},
      {"QueryVideoMemoryInfo", kmt_video}, {"GetDeviceState", kmt_state},
   };
   if (m != (HMODULE)1 || strncmp(name, "NtGdiDdDDI", 10) || kmt_missing)
      return NULL;
   for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); i++)
      if (!strcmp(name + 10, t[i].name))
         return (FARPROC)t[i].f;
   return NULL;
}

/* ---- what Mesa does with it ---- */

#define BOS 68
struct buf { uint32_t h; uint64_t va; uint32_t *cpu; size_t size; };
struct dev {
   int fd, i;
   uint32_t sync, group, heap, vm;
   struct buf b[BOS];
};

static int is_lost(void) { return wactive->lost; }

/* 0, or errno. */
static int
io(struct dev *d, unsigned long req, void *arg)
{
   int r = drmIoctl(d->fd, req, arg) ? errno : 0;
   CHECK(!wddm_lock.held && !wddm_held);
   return r;
}

static int
buf_new(struct dev *d, struct buf *b, size_t size)
{
   memset(b, 0, sizeof(*b));
   if (k.g610) {
      struct drm_panthor_bo_create a = {.size = size, .exclusive_vm_id = d->vm};
      struct drm_panthor_vm_bind_op op = {0};
      struct drm_panthor_vm_bind vb = {.vm_id = d->vm, .ops = DRM_PANTHOR_OBJ_ARRAY(1, &op)};
      struct drm_panthor_bo_mmap_offset mo = {0};
      if (io(d, DRM_IOCTL_PANTHOR_BO_CREATE, &a))
         return -1;
      b->h = a.handle;
      b->size = a.size;
      op.flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP | MALIKM_PANTHOR_VM_BIND_OP_MAP_KMD_VA;
      op.bo_handle = a.handle;
      op.size = a.size;
      op.va = 4096;
      mo.handle = a.handle;
      if (io(d, DRM_IOCTL_PANTHOR_VM_BIND, &vb) || io(d, DRM_IOCTL_PANTHOR_BO_MMAP_OFFSET, &mo))
         return -1;
      b->va = op.va;
      b->cpu = shim_mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, (off_t)mo.offset);
   } else {
      struct drm_panfrost_create_bo a = {.size = size};
      struct drm_panfrost_mmap_bo m = {0};
      if (io(d, DRM_IOCTL_PANFROST_CREATE_BO, &a))
         return -1;
      b->h = a.handle;
      b->va = a.offset;
      b->size = size;
      m.handle = a.handle;
      if (io(d, DRM_IOCTL_PANFROST_MMAP_BO, &m))
         return -1;
      b->cpu = shim_mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, d->fd, (off_t)m.offset);
   }
   if (b->cpu == MAP_FAILED)
      b->cpu = NULL;
   if (!b->cpu)
      return -1;
   CHECK(b->va);
   memset(b->cpu, 0x5a, size);
   return 0;
}

static void
buf_free(struct dev *d, struct buf *b)
{
   struct drm_gem_close c = {.handle = b->h};
   if (b->cpu)
      CHECK(shim_munmap(b->cpu, b->size) == 0);         /* Panfrost aborts if it fails */
   if (b->h)
      CHECK(io(d, DRM_IOCTL_GEM_CLOSE, &c) == 0);
   memset(b, 0, sizeof(*b));
}

static int
wait_buf(struct dev *d, struct buf *b, int64_t ns)
{
   if (k.g610)
      return drmSyncobjWait(d->fd, &d->sync, 1, ns, 0, NULL) ? errno : 0;
   struct drm_panfrost_wait_bo w = {.handle = b->h, .timeout_ns = ns};
   return io(d, DRM_IOCTL_PANFROST_WAIT_BO, &w);
}

/* A batch: the vertex/tiler and the fragment chain, or a stream. */
static int
draw(struct dev *d)
{
   int r;
   if (k.g610) {
      struct drm_panthor_sync_op so = {
         .flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ | DRM_PANTHOR_SYNC_OP_SIGNAL, .handle = d->sync};
      struct drm_panthor_queue_submit q = {
         .stream_size = 64, .stream_addr = d->b[0].va, .syncs = DRM_PANTHOR_OBJ_ARRAY(1, &so)};
      struct drm_panthor_group_submit s = {.group_handle = d->group, .queue_submits = DRM_PANTHOR_OBJ_ARRAY(1, &q)};
      memset(d->b[0].cpu, 0, 64);
      return io(d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s);
   }
   uint32_t bos[2] = {d->b[0].h, d->b[1].h};
   struct drm_panfrost_submit s = {.jc = d->b[0].va, .bo_handles = (uintptr_t)bos, .bo_handle_count = 2};
   r = io(d, DRM_IOCTL_PANFROST_SUBMIT, &s);
   if (r)
      return r;
   s.requirements = PANFROST_JD_REQ_FS;
   s.out_sync = d->sync;
   return io(d, DRM_IOCTL_PANFROST_SUBMIT, &s);
}

/* The state of the context's group (csf_check_ctx_state_and_reinit). */
static int
group_reset(struct dev *d)
{
   struct drm_panthor_group_get_state gs = {.group_handle = d->group};
   if (!k.g610)
      return 0;
   return io(d, DRM_IOCTL_PANTHOR_GROUP_GET_STATE, &gs) == 0 &&
          (gs.state & (DRM_PANTHOR_GROUP_STATE_TIMEDOUT | DRM_PANTHOR_GROUP_STATE_FATAL_FAULT)) != 0;
}

/* Group, heap: csf_init_context. */
static int
context_up(struct dev *d)
{
   if (!k.g610)
      return 0;
   struct drm_panthor_queue_create qc = {.priority = 1, .ringbuf_size = 65536};
   struct drm_panthor_group_create g = {.queues = DRM_PANTHOR_OBJ_ARRAY(1, &qc), .max_compute_cores = 4,
      .max_fragment_cores = 4, .max_tiler_cores = 1, .compute_core_mask = 0x50005,
      .fragment_core_mask = 0x50005, .tiler_core_mask = 1, .vm_id = d->vm};
   struct drm_panthor_tiler_heap_create h = {.vm_id = d->vm, .initial_chunk_count = 5, .chunk_size = 2 << 20,
      .max_chunks = 64, .target_in_flight = 65535};
   d->group = d->heap = 0;
   if (io(d, DRM_IOCTL_PANTHOR_GROUP_CREATE, &g))
      return -1;
   d->group = g.group_handle;
   if (io(d, DRM_IOCTL_PANTHOR_TILER_HEAP_CREATE, &h))
      return -1;
   d->heap = h.handle;
   return 0;
}

static void
context_down(struct dev *d)
{
   struct drm_panthor_tiler_heap_destroy h = {.handle = d->heap};
   struct drm_panthor_group_destroy g = {.group_handle = d->group};
   if (d->heap)
      io(d, DRM_IOCTL_PANTHOR_TILER_HEAP_DESTROY, &h);
   if (d->group)
      CHECK(io(d, DRM_IOCTL_PANTHOR_GROUP_DESTROY, &g) == 0);
   d->heap = d->group = 0;
}

/* The screen: 0, or -1 for "no device" (Panfrost then has no screen). */
static int
screen_on(struct dev *d)
{
   drmVersionPtr v;
   int g610;

   v = drmGetVersion(d->fd);
   if (!v)
      return -1;
   g610 = !strcmp(v->name, "panthor");
   drmFreeVersion(v);
   CHECK(g610 == k.g610);
   if (k.g610) {
      struct drm_panthor_vm_create vm = {.user_va_range = 1ull << 32};
      if (io(d, DRM_IOCTL_PANTHOR_VM_CREATE, &vm))
         return -1;
      d->vm = vm.id;
   } else {
      struct drm_panfrost_get_param p = {.param = DRM_PANFROST_PARAM_GPU_PROD_ID};
      if (io(d, DRM_IOCTL_PANFROST_GET_PARAM, &p))
         return -1;
      CHECK(p.value == 0x7402);
   }
   return drmSyncobjCreate(d->fd, 0, &d->sync);
}

static int
screen_up(struct dev *d)
{
   d->fd = malikm_open();
   CHECK(!wddm_lock.held);
   return d->fd < 0 ? -1 : screen_on(d);
}

/* What a program draws with the device it has. Each failure is Mesa's to
 * deal with; here it only ends the step it is in. */
static void
frames(struct dev *d, void *rt)
{
   static uint32_t image[16 * 16];
   int done = 0;

   if (context_up(d) == 0 && buf_new(d, &d->b[0], 8192) == 0 && buf_new(d, &d->b[1], 65536) == 0) {
      for (int f = 0; f < 4; f++) {
         int r = draw(d);
         if (r && group_reset(d)) {
            context_down(d);
            if (context_up(d))
               break;
         }
         r = wait_buf(d, &d->b[1], f & 1 ? INT64_MAX : 0);
         CHECK(r == 0 || r == ETIMEDOUT || r == ETIME || k.hit);
         /* Buffers that come and go, once enough of them to have the closed
          * ones destroyed (WDEAD_FLUSH). */
         for (int i = 2; i < (f == 1 ? BOS : 4); i++)
            if (buf_new(d, &d->b[i], 4096 * (1 + i % 3)) && k.mode != ONE)
               break;
         for (int i = 2; i < BOS; i++)
            if (d->b[i].h)
               buf_free(d, &d->b[i]);
         if (d->b[0].cpu)
            memset(d->b[0].cpu, 0, 64);
         done++;
      }
   }
   if (rt) {
      long hr;
      unsigned h;

      malikm_primary_begin_create(rt, RT_RESOURCE, 16, 16, 64, 0, 0);
      if (buf_new(d, &d->b[2], 4096) && k.mode != ONE && k.hit)
         CHECK(is_lost());
      h = malikm_shared_end();
      hr = malikm_set_display_mode(rt, h ? h : 1);
      CHECK(!is_lost() || hr == D3DDDIERR_DEVICEREMOVED);
      if (h) {
         hr = malikm_present_allocation(rt, h, 0, NULL);
         CHECK(!is_lost() || hr == D3DDDIERR_DEVICEREMOVED);
      }
      malikm_shared_destroy(rt, RT_RESOURCE);
      buf_free(d, &d->b[2]);
      for (int primary = 0; primary < 2; primary++) {
         h = primary ? malikm_primary_create(rt, RT_RESOURCE, 16, 16, 0) : 0;
         for (int rows = 0; rows < 2; rows++) {
            /* Never "not on the runtime": the caller would take DXGI's
             * context for a D3DKMT_PRESENT. */
            malikm_present_target(rt, h, 0, 1);
            CHECK((rows ? malikm_present_d3dddi_rows(image, 64, 16, 16, 1, (void *)16)
                        : malikm_present_d3dddi(image, 16, 16, (void *)16)) == 0);
            CHECK(malikm_present_result() != E_FAIL || k.mode == GENERIC);
            CHECK(!is_lost() || malikm_present_result() < 0);
            malikm_present_target(NULL, 0, 0, 0);
         }
         if (h) {
            malikm_primary_destroy(rt, h);
            memset(k_res, 0, sizeof(k_res));
         }
      }
      CHECK(malikm_wait_idle(rt) == 0 || !k.dead);
   }
   if (!k.hit)
      CHECK(done == 4);
}

static void
screen_down(struct dev *d)
{
   for (int i = 0; i < BOS; i++)
      buf_free(d, &d->b[i]);
   context_down(d);
   if (d->sync)
      drmSyncobjDestroy(d->fd, d->sync);
   if (d->fd >= 0)
      close(d->fd);
}

/* d3d10umd's CreateDevice, frames, DestroyDevice. -1: it said removed. */
static int
d3d_device(int i)
{
   void *rt = RT_DEVICE(i);
   struct dev d = {.fd = -1, .i = i};
   int ret = -1;

   if (malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0) {
      if (screen_up(&d) == 0) {
         malikm_bind_done();
         frames(&d, rt);
         ret = 0;
      } else {
         CHECK(k.hit);
      }
      malikm_bind_done();
      /* The call that lost it may have been one whose failure nobody sees:
       * the next one that matters tells. */
      if (k.dead && ret == 0) {
         (void)draw(&d);
         (void)wait_buf(&d, &d.b[1], INT64_MAX);
         CHECK(malikm_device_lost(rt));
      }
      if (!k.dead)
         CHECK(!malikm_device_lost(rt));
      screen_down(&d);
   }
   malikm_unbind_d3dddi(rt);
   CHECK(!malikm_device_lost(rt));
   return ret;
}

static void
k_restart(void)
{
   k_run();
   k.dead = 0;
   k.mode = NONE;
}

static void
finish(void)
{
   k_run();
   for (int i = 0; i < 3 * 16; i++)
      free(k.cmds[i / 3][i % 3]);
   for (int i = 0; i < KALLOCS; i++)
      free(k.a[i].cpu);
}

/* ---- the scenarios ---- */

/* A device; what it had fails; the adapter is back and the process, as
 * dwm.exe does, makes another. */
static void
s_d3d(void)
{
   ULONGLONG t0 = now_ms;
   int r = d3d_device(1);

   CHECK(r == 0 || k.hit);
   CHECK(now_ms - t0 < 5000);
   made.n = k.n;                        /* the second device is to work */
   k_restart();
   k.hit = 0;
   CHECK(d3d_device(2) == 0);
   CHECK(wlost_count == 0 && wsuspect_count == 0);
}

/* The same, with the runtime moving the table inside the render. */
static void
s_d3d_moved(void)
{
   note_removed_in_render = 1;
   s_d3d();
}

/* A second device of the process is lost and the first is not touched. */
static void
s_d3d_two(void)
{
   struct dev d = {.fd = -1, .i = 9};
   unsigned at = k.fail_at;

   k.fail_at = 0;
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(9), &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   k.n = 0;
   k.fail_at = at;
   frames(&d, NULL);
   (void)d3d_device(1);
   if (!k.dead)
      CHECK(!malikm_device_lost(RT_DEVICE(9)));
   screen_down(&d);
   malikm_unbind_d3dddi(RT_DEVICE(9));
}

/* OpenGL and Vulkan: the process's own device, through D3DKMT. */
static void
s_gl(void)
{
   struct dev d = {.fd = -1};
   ULONGLONG t0 = now_ms;

   if (screen_up(&d) == 0) {
      frames(&d, NULL);
      if (k.dead) {
         (void)draw(&d);
         (void)wait_buf(&d, &d.b[1], INT64_MAX);
         CHECK(is_lost());
      }
   } else {
      CHECK(k.hit);
   }
   screen_down(&d);
   CHECK(now_ms - t0 < 5000 + WRESTART_MS);
}

/* The same with waits for one submission (UmdGlPresent). */
static void
s_gl_exact(void)
{
   malikm_wait_exact();
   s_gl();
}

/* Two frames of an OpenGL program on the GPU: with malikm_wait_exact a wait
 * for the first ends while the second runs, and other threads get in
 * meanwhile; without it the wait is for both. */
static void
gl_overlap(int exact)
{
   struct dev d = {.fd = -1};
   uint32_t first, second;
   struct buf old = {0};
   ULONGLONG t0, one, both;             /* when the first frame is done, and the second */
   unsigned r0;

   if (exact)
      malikm_wait_exact();
   CHECK(screen_up(&d) == 0 && context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   first = d.sync;
   CHECK(drmSyncobjCreate(d.fd, 0, &second) == 0);
   waited_locked = 0;
   k_each_ms = 5000;
   t0 = now_ms;
   r0 = k.renders;
   CHECK(draw(&d) == 0);
   one = 5000 * (k.renders - r0);       /* the G52's two chains may be two renders */
   d.sync = second;
   if (!k.g610) {                       /* buffers of its own, for WAIT_BO */
      old = d.b[1];
      CHECK(buf_new(&d, &d.b[1], 8192) == 0);
   }
   CHECK(draw(&d) == 0);
   both = 5000 * (k.renders - r0);
   CHECK(one >= 5000 && both > one);
   CHECK(drmSyncobjWait(d.fd, &first, 1, INT64_MAX, 0, NULL) == 0);
   if (exact) {
      CHECK(now_ms - t0 >= one && now_ms - t0 < one + 1000);
      if (!k.g610) {
         /* the first frame's buffer is free, the second's is not */
         CHECK(wait_buf(&d, &old, 0) == 0);
         CHECK(wait_buf(&d, &d.b[1], 0) == ETIMEDOUT);
         CHECK(now_ms - t0 < one + 1000);
      }
      CHECK(drmSyncobjWait(d.fd, &second, 1, 0, 0, NULL) != 0);
      CHECK(!waited_locked);
   } else {
      CHECK(now_ms - t0 >= both);
      CHECK(waited_locked);
   }
   CHECK(drmSyncobjWait(d.fd, &second, 1, INT64_MAX, 0, NULL) == 0);
   CHECK(now_ms - t0 >= both && now_ms - t0 < both + 1000);
   k_each_ms = 0;
   if (old.h)
      buf_free(&d, &old);
   CHECK(drmSyncobjDestroy(d.fd, first) == 0);
   screen_down(&d);
}

static void t_gl_overlap(void) { gl_overlap(1); }
static void t_gl_no_overlap(void) { gl_overlap(0); }

/* Vulkan's submissions are not to vanish: VK_ERROR_DEVICE_LOST. */
static void
s_vk(void)
{
   struct dev d = {.fd = -1};
   malikm_syncobj_state(1);
   if (screen_up(&d) == 0 && context_up(&d) == 0 && buf_new(&d, &d.b[0], 8192) == 0 &&
       buf_new(&d, &d.b[1], 8192) == 0) {
      for (int i = 0; i < 4; i++) {
         (void)draw(&d);
         (void)drmSyncobjWait(d.fd, &d.sync, 1, INT64_MAX, 0, NULL);
      }
      if (k.dead && !k.g610)
         CHECK(draw(&d) == ENODEV);
   }
   screen_down(&d);
}

/* A VkDevice: a kernel device of its own (malikm_open_device). -1: none. */
static int
vk_device(void)
{
   struct dev d = {.fd = -1};
   void *token = NULL;
   int ret = -1;

   d.fd = malikm_open_device(&token);
   CHECK(!wddm_lock.held && !wddm_held);
   CHECK((d.fd >= 0) == (token != NULL));
   if (d.fd < 0)
      return -1;
   if (screen_on(&d) == 0) {
      CHECK(wactive == token);
      frames(&d, NULL);
      ret = 0;
   }
   screen_down(&d);
   malikm_close_device(token);
   CHECK(!wddm_lock.held && !wddm_held);
   return ret;
}

/* Vulkan: whatever call the VkDevice is lost at, the program destroys it and
 * makes another on the same VkInstance, and that one works. It did not: all
 * of a process were on one kernel device. */
static void
s_vkdev(void)
{
   ULONGLONG t0 = now_ms;
   unsigned base;
   int fd, r = -1;

   malikm_syncobj_state(1);
   fd = malikm_open();
   if (fd >= 0) {
      base = kmt_devices;
      CHECK(base == 1);
      r = vk_device();
      CHECK(kmt_devices == base);
   }
   CHECK(r == 0 || k.hit);
   CHECK(now_ms - t0 < 5000 + 2 * WRESTART_MS);
   made.n = k.n;                        /* from here on all is to work */
   k_restart();
   k.hit = 0;
   if (fd < 0)
      fd = malikm_open();
   CHECK(fd >= 0);
   for (int i = 0; i < 3; i++)
      CHECK(vk_device() == 0);
   CHECK(kmt_devices == 1);
   CHECK(!wdevs[0].lost);
   CHECK(!waited_locked);
}

/* Not failure by number: what happened on the board, step by step. */

/* A vkWaitForFences with a timeout, and a device dxgkrnl has reset. */
static void
t_vk_wait(void)
{
   struct dev d = {.fd = -1}, p = {.fd = -1};
   void *token = NULL;
   ULONGLONG t0;

   malikm_syncobj_state(1);
   p.fd = malikm_open();
   d.fd = malikm_open_device(&token);
   CHECK(p.fd >= 0 && d.fd >= 0 && screen_on(&d) == 0 && context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   t0 = now_ms;
   k_busy_until = now_ms + 1700;
   CHECK(draw(&d) == 0);
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, os_time_get_nano() + 20000000, 0, NULL) == -ETIME || errno == ETIME);
   CHECK(now_ms - t0 >= 20 && now_ms - t0 < 60);
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, INT64_MAX, 0, NULL) == 0);
   CHECK(now_ms >= k_busy_until && now_ms < k_busy_until + 600);
   CHECK(!waited_locked);
   /* A TDR: what was queued never signals, and the wait ends all the same. */
   CHECK(draw(&d) == 0);
   k_state = 2;
   t0 = now_ms;
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, INT64_MAX, 0, NULL) == 0);
   CHECK(now_ms - t0 <= 1000);
   k_state = 1;
   screen_down(&d);
   malikm_close_device(token);
   CHECK(kmt_devices == 1);
}

/* An engine reset that Direct3D's device is blamed for: dxgkrnl throws away
 * what it had queued, the events never come and the kernel answers as ever.
 * The wait ends, the next submission is refused, and with a new group the
 * device draws again. */
static void
t_d3d_reset(void)
{
   void *rt = RT_DEVICE(1);
   struct dev d = {.fd = -1, .i = 1};
   ULONGLONG t0;

   CHECK(malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   CHECK(draw(&d) == 0 && wait_buf(&d, &d.b[1], INT64_MAX) == 0);
   if (k.g610) {
      /* Only slow: the wait is as long as the work, no reset seen. */
      t0 = now_ms;
      k_busy_until = now_ms + 3000;
      CHECK(draw(&d) == 0 && wait_buf(&d, &d.b[1], INT64_MAX) == 0);
      CHECK(now_ms - t0 >= 3000 && now_ms - t0 < 4000);
      CHECK(draw(&d) == 0);
      k_state = 2;
      k_gen++;
      t0 = now_ms;
      CHECK(wait_buf(&d, &d.b[1], INT64_MAX) == 0);
      CHECK(now_ms - t0 <= 1000);
      CHECK(!malikm_device_lost(rt));
      CHECK(draw(&d) == EINVAL && group_reset(&d));
      k_state = 1;
      context_down(&d);
      CHECK(context_up(&d) == 0);
      /* The new group's work is waited for again. */
      t0 = now_ms;
      k_busy_until = now_ms + 1500;
      CHECK(draw(&d) == 0 && wait_buf(&d, &d.b[1], INT64_MAX) == 0);
      CHECK(now_ms - t0 >= 1500 && now_ms - t0 < 2500);
   }
   malikm_bind_done();
   screen_down(&d);
   malikm_unbind_d3dddi(rt);
}

/* The wait for a buffer Panfrost shares (every surface that is presented or
 * composed, panthor_kmod_bo_wait): a sync file of all its device submitted,
 * and sync_wait on it, which is malikm_poll. ms: when to give up here; the
 * driver's own is 24 days. 1 it is done, 0 the time is up. */
static int
wait_shared(struct dev *d, struct buf *b, int ms)
{
   struct mk_dma_buf_sync_file e = {0};
   struct pollfd p = {.events = POLLIN};
   int fd = -1, r;

   CHECK(drmPrimeHandleToFD(d->fd, b->h, 0, &fd) == 0);
   CHECK(drmIoctl(fd, 0xc0086202ul, &e) == 0);
   close(fd);
   p.fd = e.fd;
   r = malikm_poll(&p, 1, ms);
   CHECK(!wddm_lock.held && !wddm_held);
   close(e.fd);
   return r;
}

/* A program's shared surface when the completion event of its last frame does
 * not come. Every other wait of the shim looks after half a second what became
 * of the device (w_wait_event); this one waited for ever: one program stood
 * still, the GPU was idle, dxgkrnl saw no timeout and other programs went
 * on. */
static void
t_shared_wait(void)
{
   void *rt = RT_DEVICE(1);
   struct dev d = {.fd = -1, .i = 1};
   ULONGLONG t0;

   if (!k.g610)
      return;                           /* the G52 waits with WAIT_BO */
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   malikm_primary_begin_create(rt, RT_RESOURCE, 16, 16, 64, 0, 0);
   CHECK(buf_new(&d, &d.b[2], 4096) == 0);
   CHECK(malikm_shared_end() != 0);

   /* Slow is not lost: as long as the work, and no lock held. */
   waited_locked = 0;
   k_busy_until = now_ms + 3000;
   t0 = now_ms;
   CHECK(draw(&d) == 0);
   CHECK(wait_shared(&d, &d.b[2], 0) == 0);
   CHECK(wait_shared(&d, &d.b[2], 60000) == 1);
   CHECK(now_ms - t0 >= 3000 && now_ms - t0 < 4000);
   CHECK(!waited_locked);

   /* The signal behind the last frame could not be queued: no event at all. */
   k_fail_signal = 1;
   CHECK(draw(&d) == 0);
   k_fail_signal = 0;
   t0 = now_ms;
   CHECK(wait_shared(&d, &d.b[2], 60000) == 1);
   CHECK(now_ms - t0 <= 1500);

   /* An engine reset: dxgkrnl threw away what the device had queued. */
   CHECK(draw(&d) == 0);
   k_state = 2;
   k_gen++;
   t0 = now_ms;
   CHECK(wait_shared(&d, &d.b[2], 60000) == 1);
   CHECK(now_ms - t0 <= 1500);
   CHECK(!malikm_device_lost(rt));
   k_state = 1;
   context_down(&d);
   CHECK(context_up(&d) == 0);

   /* The adapter stops under it. */
   k_busy_until = now_ms + 100000;
   CHECK(draw(&d) == 0);
   k.mode = LOST;
   k.dead = 1;
   t0 = now_ms;
   CHECK(wait_shared(&d, &d.b[2], 60000) == 1);
   CHECK(now_ms - t0 <= 1500);
   CHECK(malikm_device_lost(rt));
   screen_down(&d);
   malikm_unbind_d3dddi(rt);
   memset(k_res, 0, sizeof(k_res));
}

/* More submissions on the GPU than the shim keeps events for (WRING), and
 * new ones all the time: what the GPU has done is seen done meanwhile. It
 * was not until everything had stopped, so no buffer in Panfrost's cache was
 * ever free and each batch made new ones. */
static void
t_deep_queue(void)
{
   void *rt = RT_DEVICE(1);
   struct dev d = {.fd = -1, .i = 1};
   uint64_t base;

   CHECK(malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   k_run();
   k_each_ms = 10;
   base = wseq;
   for (int i = 0; i < 600; i++)
      CHECK(draw(&d) == 0);
   CHECK(k.nq >= 600);
   /* One done, one more submitted: always as many on the GPU. */
   for (int i = 0; i < 2000; i++) {
      unsigned out;
      now_ms += 10;
      k_run();
      CHECK(draw(&d) == 0);
      out = k.nq;
      if (i < 700)
         continue;
      CHECK(!s_done(1, wseq - out + 1));                  /* on the GPU: never early */
      CHECK(s_done(1, base + 1));
      CHECK(s_done(1, wseq - out - out / 16));           /* and not much too late */
   }
   CHECK(wring.n <= WRING);
   k_each_ms = 0;
   k_run();
   CHECK(s_done(1, wseq));
   screen_down(&d);
   malikm_unbind_d3dddi(rt);
}

/* Large buffers closed while the GPU always has work: they are given back
 * by their size, not only when there are 64 of them, never while a
 * submission may use them, and without a wait for the whole queue. */
static void
t_closed_bytes(void)
{
   void *rt = RT_DEVICE(1);
   struct dev d = {.fd = -1, .i = 1};
   const size_t big = 8 << 20;

   CHECK(malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   k_run();
   k_each_ms = 10;
   waited_locked = 0;
   for (int i = 0; i < 3; i++)
      CHECK(draw(&d) == 0);
   for (int i = 0; i < 60; i++) {
      size_t held = 0;
      uint32_t kh;

      CHECK(buf_new(&d, &d.b[2], big) == 0);
      kh = wbo[d.b[2].h - 1].h;
      CHECK(draw(&d) == 0);
      buf_free(&d, &d.b[2]);
      CHECK(k.a[kh].used);                       /* its submission has not run */
      while (k.nq > 3) {                         /* older ones have */
         now_ms += 10;
         k_run();
      }
      for (int h = 1; h < KALLOCS; h++)
         held += k.a[h].used ? k.a[h].size : 0;
      CHECK(held <= WDEAD_BYTES + 2 * big);
   }
   CHECK(!waited_locked);
   k_each_ms = 0;
   k_run();
   screen_down(&d);
   malikm_unbind_d3dddi(rt);
   CHECK(wdead_n == 0 && wdead_bytes == 0);
}

/* The segment is full (WDDM 2.x). What is closed goes first and the buffer is
 * there; with nothing left to give up the caller is told, the allocation is
 * not left behind, and the device goes on. Until 2026-12-25 a Direct3D
 * program got the buffer all the same and lost its device at the next
 * render. */
static void
t_no_room(void)
{
   void *rt = RT_DEVICE(1);
   struct dev d = {.fd = -1, .i = 1};
   const size_t big = 4 << 20;
   unsigned count = 0, now = 0;

   if (!k.wddm2)
      return;                           /* VidMm makes the room itself */
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   k_segment = 4 * big + 65536;
   for (int i = 2; i < 6; i++)
      CHECK(buf_new(&d, &d.b[i], big) == 0);
   CHECK(draw(&d) == 0);
   buf_free(&d, &d.b[2]);
   CHECK(wdevs[1].st.wdead_n || wdead_n);
   CHECK(buf_new(&d, &d.b[2], big) == 0);       /* in the closed one's place */
   CHECK(wmem.no_room == 0);

   for (int h = 1; h < KALLOCS; h++)
      count += k.a[h].used;
   CHECK(buf_new(&d, &d.b[6], big) != 0);
   memset(&d.b[6], 0, sizeof(d.b[6]));
   CHECK(wmem.no_room == 1);
   for (int h = 1; h < KALLOCS; h++)
      now += k.a[h].used;
   CHECK(now == count);
   malikm_primary_begin_create(rt, RT_RESOURCE, 1024, 1024, 4096, 0, 0);
   CHECK(buf_new(&d, &d.b[6], big) != 0);
   memset(&d.b[6], 0, sizeof(d.b[6]));
   CHECK(malikm_shared_end() == 0);
   for (int i = 0; i < 8; i++)
      CHECK(!k_res[i].h);
   CHECK(!malikm_device_lost(rt));
   CHECK(draw(&d) == 0);
   buf_free(&d, &d.b[3]);
   CHECK(buf_new(&d, &d.b[6], big) == 0);
   k_segment = 0;
   screen_down(&d);
   malikm_unbind_d3dddi(rt);
}

static void
label(struct dev *d, struct buf *b, const char *l)
{
   struct drm_panthor_bo_set_label a = {.handle = b->h, .label = (uintptr_t)l};
   CHECK(io(d, DRM_IOCTL_PANTHOR_BO_SET_LABEL, &a) == 0);
}

/* What the shim says it holds memory for is what the kernel has, by kind. */
static void
t_mem_report(void)
{
   void *rt = RT_DEVICE(1);
   struct dev d = {.fd = -1, .i = 1};
   uint64_t held = 0, sum = 0;
   unsigned n = 0, count = 0;

   CHECK(malikm_bind_d3dddi(RT_ADAPTER, rt, &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 65536) == 0);
   for (int i = 2; i < 6; i++)
      CHECK(buf_new(&d, &d.b[i], 3 << 20) == 0);
   CHECK(buf_new(&d, &d.b[6], 5 << 20) == 0);
   if (k.g610) {
      label(&d, &d.b[1], "Batch pool");
      label(&d, &d.b[2], "Unused (BO cache)");
      label(&d, &d.b[3], "Unused (BO cache)");
      label(&d, &d.b[3], "a texture");           /* taken out again */
   }
   k_run();
   k_each_ms = 10;
   CHECK(draw(&d) == 0);
   buf_free(&d, &d.b[5]);
   CHECK(draw(&d) == 0);
   wlock(__func__);
   wselect(&wdevs[1]);
   wumd_report(1);
   wunlock();
   if (k.g610) {
      CHECK(k_mem.Count[MW_UMDMEM_BATCH] == 1 && k_mem.Bytes[MW_UMDMEM_BATCH] == 65536);
      CHECK(k_mem.Count[MW_UMDMEM_CACHE] == 1 && k_mem.Bytes[MW_UMDMEM_CACHE] == 3 << 20);
   }
   CHECK(k_mem.Count[MW_UMDMEM_BIG] == (k.g610 ? 3u : 4u));
   CHECK(k_mem.Count[MW_UMDMEM_CLOSED] == 1 && k_mem.Bytes[MW_UMDMEM_CLOSED] == 3 << 20);
   CHECK(k_mem.Size == 3 << 20 && k_mem.SizeCount == 3);
   CHECK(k_mem.Devices == 1 && k_mem.Closed == 1 && k_mem.Freed == 0 && k_mem.FreeFails == 0);
   CHECK(k_mem.Pending == k.nq && k_mem.Pending >= 2);
   CHECK(k_mem.Tex == 7 && k_mem.TexMade == 9 && k_mem.TexBytes == 70 << 20);
   CHECK(k_mem.DestroyRes == 11 && k_mem.DestroyBig == 12 && k_mem.DestroySrv == 13 && k_mem.DestroyRtv == 14);
   CHECK(k_mem.Flushes == 15 && k_mem.QueryData == 16 && k_mem.Amortized == 17 && k_mem.FlushFlags == 3);
   CHECK(k_mem.FetchHit == 1 && k_mem.FetchBusy == 2 && k_mem.FetchNone == 3);
   for (int i = 0; i < MW_UMDMEM_KINDS; i++) {
      sum += k_mem.Bytes[i];
      n += k_mem.Count[i];
   }
   for (int h = 1; h < KALLOCS; h++) {
      held += k.a[h].used ? k.a[h].size : 0;
      count += k.a[h].used;
   }
   CHECK(sum == held && n == count);
   k_each_ms = 0;
   k_run();
   screen_down(&d);
   malikm_unbind_d3dddi(rt);
}

/* The G52: a batch's vertex/tiler chain is kept for its fragment chain
 * (wmerge). Between the two another thread comes in with another device: the
 * kept chain stays with its own. It was rendered at once, through the first
 * device's callback, in the middle of the second one's call. */
static void
t_merge_two(void)
{
   struct dev d[2] = {{.fd = -1, .i = 1}, {.fd = -1, .i = 2}};
   struct drm_panfrost_submit s = {0};
   uint32_t bos[2];
   uint64_t before;

   if (k.g610)
      return;
   for (int i = 0; i < 2; i++) {
      CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1 + i), &callbacks, &dxgi_callbacks) == 0);
      CHECK(screen_up(&d[i]) == 0);
      malikm_bind_done();
      CHECK(buf_new(&d[i], &d[i].b[0], 8192) == 0 && buf_new(&d[i], &d[i].b[1], 8192) == 0);
   }
   mock_count_flags = MW_UMD_FLAG_VALID | MW_UMD_FLAG_MERGE_SUBMIT;
   before = k.renders;
   rt_in = RT_DEVICE(1);
   bos[0] = d[0].b[0].h;
   bos[1] = d[0].b[1].h;
   s.jc = d[0].b[0].va;
   s.bo_handles = (uintptr_t)bos;
   s.bo_handle_count = 2;
   CHECK(io(&d[0], DRM_IOCTL_PANFROST_SUBMIT, &s) == 0);
   CHECK(k.renders == before);          /* kept */
   rt_in = RT_DEVICE(2);
   CHECK(draw(&d[1]) == 0);             /* its two chains, one render */
   CHECK(wait_buf(&d[1], &d[1].b[1], INT64_MAX) == 0);
   CHECK(rt_foreign == 0);
   CHECK(k.renders == before + 1);
   rt_in = RT_DEVICE(1);
   s.requirements = PANFROST_JD_REQ_FS;
   s.out_sync = d[0].sync;
   CHECK(io(&d[0], DRM_IOCTL_PANFROST_SUBMIT, &s) == 0);
   CHECK(k.renders == before + 2);      /* with the kept one */
   CHECK(wait_buf(&d[0], &d[0].b[1], INT64_MAX) == 0);
   /* A chain kept when its device goes is not the next one's. */
   s.requirements = 0;
   s.out_sync = 0;
   CHECK(io(&d[0], DRM_IOCTL_PANFROST_SUBMIT, &s) == 0);
   before = k.renders;
   malikm_unbind_d3dddi(RT_DEVICE(1));
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1), &callbacks, &dxgi_callbacks) == 0);
   malikm_bind_done();
   malikm_unbind_d3dddi(RT_DEVICE(1));
   CHECK(k.renders == before);
   CHECK(rt_foreign == 0);
   rt_in = NULL;
   screen_down(&d[1]);
   malikm_unbind_d3dddi(RT_DEVICE(2));
}

#define HOLD(n) (MW_UMD_FLAG_VALID | MW_UMD_FLAG_MERGE_SUBMIT | (n) << MW_UMD_FLAG_HOLD_SHIFT)
static void
flags(uint32_t f)
{
   mock_count_flags = k_umd_flags = f;
}

/* d3d-hold, d3d-hold-two: the scenarios above as dwm.exe, with batches held
 * and short lists: whatever call fails. */
static void
s_d3d_hold(void)
{
   k_exe = "C:\\Windows\\System32\\dwm.exe";
   flags(HOLD(8u) | MW_UMD_FLAG_LIST_NAMED);
   s_d3d();
}

static void
s_d3d_hold_two(void)
{
   flags(HOLD(3u) | MW_UMD_FLAG_HOLD_ALL | MW_UMD_FLAG_LIST_NAMED | MW_UMD_FLAG_LIST_NAMED_ALL);
   s_d3d_two();
}

static int wait_shared(struct dev *d, struct buf *b, int ms);
/* Batches held back (whold): what goes when, in which order, with what. */
static void
t_hold(void)
{
   struct dev d = {.fd = -1, .i = 1};
   struct buf old;
   uint64_t r0;
   uint32_t h;
   int found = 0;

   if (k.g610)
      return;
   k_exe = "C:\\Windows\\System32\\DWM.EXE";
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1), &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   for (int i = 0; i < 12; i++)
      CHECK(buf_new(&d, &d.b[i], 8192) == 0);

   /* Off: a render each. */
   flags(HOLD(0u));
   r0 = k.renders;
   for (int i = 0; i < 3; i++)
      CHECK(draw(&d) == 0);
   CHECK(k.renders == r0 + 3 && k_last.cmds == 2);

   /* Three, then a Flush: one render, in order. */
   flags(HOLD(8u));
   r0 = k.renders;
   for (int i = 0; i < 3; i++) {
      struct buf t = d.b[0];
      d.b[0] = d.b[2 + i];
      CHECK(draw(&d) == 0);
      d.b[0] = t;
   }
   CHECK(k.renders == r0);
   malikm_kick(d.fd);
   CHECK(k.renders == r0 + 1 && k_last.cmds == 6);
   for (int i = 0; i < 6; i++)
      CHECK(k_last.jc[i] == d.b[2 + i / 2].va);
   malikm_kick(d.fd);
   CHECK(k.renders == r0 + 1);

   /* The eighth takes the seven along. */
   for (int i = 0; i < 8; i++) {
      CHECK(k.renders == r0 + 1);
      CHECK(draw(&d) == 0);
   }
   CHECK(k.renders == r0 + 2 && k_last.cmds == 16);

   /* UmdHoldRamp: 2, then 4, then 8; a Flush starts again. */
   flags(HOLD(8u) | MW_UMD_FLAG_HOLD_RAMP);
   for (int f = 0; f < 2; f++) {
      const uint64_t r1 = k.renders;
      static const uint8_t at[20] = {0, 1, 1, 1, 1, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3};
      malikm_kick(d.fd);
      for (int i = 0; i < 20; i++) {
         CHECK(draw(&d) == 0);
         CHECK(k.renders == r1 + at[i]);
      }
      malikm_kick(d.fd);
      CHECK(k.renders == r1 + 4 && k_last.cmds == 12);
   }
   flags(HOLD(8u));
   r0 = k.renders - 2;

   /* A buffer held work names is busy; one it does not is not, and a wait
    * for that one sends nothing. */
   k_run();
   CHECK(draw(&d) == 0);
   CHECK(wait_buf(&d, &d.b[1], 0) == ETIMEDOUT);
   CHECK(wait_buf(&d, &d.b[9], 0) == 0 && wait_buf(&d, &d.b[9], INT64_MAX) == 0);
   CHECK(k.renders == r0 + 2);
   CHECK(wait_buf(&d, &d.b[1], INT64_MAX) == 0);
   CHECK(k.renders == r0 + 3);

   /* A program that polls gets on. */
   CHECK(draw(&d) == 0);
   for (h = 0; h < 600 && wait_buf(&d, &d.b[1], 0); h++)
      if (k.renders != r0 + 3)
         k_run();
   CHECK(h < 600 && k.renders == r0 + 4);

   /* The fence of what is sent, with something held after it: no wait, and
    * nothing is sent for the question. */
   CHECK(draw(&d) == 0);
   malikm_kick(d.fd);
   CHECK(k.renders == r0 + 5);
   CHECK(draw(&d) == 0);
   k_run();
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, 0, 0, NULL) == 0);
   CHECK(k.renders == r0 + 5);

   /* Closed while a held batch names it, and its number given to another:
    * the render lists the old one, still there. */
   old = d.b[1];
   for (uint32_t i = 1; i < KALLOCS; i++)
      if (k.a[i].used && k.a[i].va == old.va)
         found = (int)i;
   buf_free(&d, &d.b[1]);
   CHECK(buf_new(&d, &d.b[1], 8192) == 0 && d.b[1].h == old.h && d.b[1].va != old.va);
   malikm_kick(d.fd);
   CHECK(k.renders == r0 + 6 && k_last.allocs && found);
   h = 0;
   for (unsigned i = 0; i < k_last.allocs; i++)
      h += (int)k_last.h[i] == found;
   CHECK(h == 1);
   CHECK(malikm_wait_idle(RT_DEVICE(1)) == 0);
   CHECK(!k.a[found].used);

   /* The same with so many closed that they are given back: not before
    * the render that names it (k_render looks). */
   CHECK(draw(&d) == 0);
   k_run();
   buf_free(&d, &d.b[1]);
   for (int i = 0; i < 70; i++) {
      struct buf t;
      CHECK(buf_new(&d, &t, 4096) == 0);
      buf_free(&d, &t);
   }
   CHECK(k.renders == r0 + 7);
   CHECK(buf_new(&d, &d.b[1], 8192) == 0);
   r0++;

   /* Any call of the runtime's comes after what is held. */
   CHECK(draw(&d) == 0);
   (void)malikm_set_display_mode(RT_DEVICE(1), 1);
   CHECK(k.renders == r0 + 7);

   /* Turned off with something held. */
   CHECK(draw(&d) == 0);
   flags(HOLD(0u));
   CHECK(draw(&d) == 0);
   CHECK(k.renders == r0 + 9);

   /* More buffers than one list has. */
   flags(HOLD(16u));
   for (int i = 0; i < 6; i++) {
      uint32_t bos[BOS * 3];
      struct drm_panfrost_submit s = {.jc = d.b[0].va, .bo_handles = (uintptr_t)bos, .requirements = PANFROST_JD_REQ_FS};
      static struct buf many[6][100];
      for (int j = 0; j < 100; j++) {
         CHECK(buf_new(&d, &many[i][j], 4096) == 0);
         bos[j] = many[i][j].h;
      }
      s.bo_handle_count = 100;
      CHECK(io(&d, DRM_IOCTL_PANFROST_SUBMIT, &s) == 0);
   }
   CHECK(k.renders == r0 + 10 && k_last.cmds == 5);
   malikm_kick(d.fd);
   CHECK(k.renders == r0 + 11 && k_last.cmds == 1);

   /* What is held when the device goes is not the next one's. */
   CHECK(draw(&d) == 0);
   screen_down(&d);
   malikm_unbind_d3dddi(RT_DEVICE(1));
   CHECK(wheld == 0 && k.renders == r0 + 11);
}

/* The same on a CSF Mali: a batch is a stream, the group's queue state goes
 * in front once, and what is asked about is a syncobj. */
static void
t_hold_csf(void)
{
   struct dev d = {.fd = -1, .i = 1};
   struct drm_panthor_sync_op so = {.flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ | DRM_PANTHOR_SYNC_OP_SIGNAL};
   struct drm_panthor_queue_submit q = {.stream_size = 64, .syncs = DRM_PANTHOR_OBJ_ARRAY(1, &so)};
   struct drm_panthor_group_submit s = {.queue_submits = DRM_PANTHOR_OBJ_ARRAY(1, &q)};
   uint64_t r0, *ins, pro;
   unsigned n;

   if (!k.g610)
      return;
   k_exe = "dwm.exe";
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1), &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   CHECK(context_up(&d) == 0);
   for (int i = 0; i < 12; i++) {
      CHECK(buf_new(&d, &d.b[i], 8192) == 0);
      memset(d.b[i].cpu, 0, 64);
   }
   so.handle = d.sync;
   s.group_handle = d.group;
   /* The context's first stream sets the heap. */
   flags(HOLD(0u) | MW_UMD_FLAG_LIST_NAMED);
   ins = (uint64_t *)(void *)d.b[2].cpu;
   ins[0] = 1ull << 56 | 72ull << 48 | 0xe0000000ull;
   ins[1] = 48ull << 56 | 72ull << 40;
   q.stream_addr = d.b[2].va;
   r0 = k.renders;
   CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   CHECK(k.renders == r0 + 1 && k_last.cmds == 4 && k_last.jc[1] == d.b[2].va);
   pro = k_last.jc[0];
   CHECK(k_last.allocs == (k.wddm2 ? 2 : 13));

   flags(HOLD(8u) | MW_UMD_FLAG_LIST_NAMED);
   n = k.n;
   for (int i = 0; i < 5; i++) {
      q.stream_addr = d.b[3 + i].va;
      CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   }
   CHECK(k.renders == r0 + 1);
   CHECK(k.n == n + 1);                 /* one question about the group, not five */
   /* The fence of the last is not there, and nobody waits for it yet. */
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, 0, 0, NULL) != 0 && errno == ETIME);
   CHECK(k.renders == r0 + 1);
   malikm_kick(d.fd);
   CHECK(k.renders == r0 + 2 && k_last.cmds == 12 && k_last.jc[0] == pro);
   for (int i = 0; i < 5; i++)
      CHECK(k_last.jc[1 + i] == d.b[3 + i].va);
   CHECK(k_last.allocs == (k.wddm2 ? 6 : 13));
   k_run();
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, 0, 0, NULL) == 0);

   /* A wait sends it; a program that polls gets on; the eighth takes along. */
   CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, INT64_MAX, 0, NULL) == 0);
   CHECK(k.renders == r0 + 3);
   CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   for (n = 0; n < 600 && drmSyncobjWait(d.fd, &d.sync, 1, 0, 0, NULL); n++)
      if (k.renders != r0 + 3)
         k_run();
   CHECK(n < 600 && k.renders == r0 + 4);
   for (int i = 0; i < 8; i++) {
      CHECK(k.renders == r0 + 4);
      CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   }
   CHECK(k.renders == r0 + 5 && k_last.cmds == 18);

   /* A shared buffer's sync file made while something is held. */
   malikm_primary_begin_create(RT_DEVICE(1), RT_RESOURCE, 16, 16, 64, 0, 0);
   buf_free(&d, &d.b[11]);
   CHECK(buf_new(&d, &d.b[11], 4096) == 0);
   CHECK(malikm_shared_end() != 0);
   CHECK(malikm_wait_idle(RT_DEVICE(1)) == 0);
   CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   CHECK(wait_shared(&d, &d.b[11], 0) == 0);
   CHECK(k.renders == r0 + 5);
   CHECK(wait_shared(&d, &d.b[11], 60000) == 1);
   CHECK(k.renders == r0 + 6);

   /* The group goes, and its heap: what is held first. */
   CHECK(io(&d, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &s) == 0);
   context_down(&d);
   CHECK(k.renders == r0 + 7 && wheld == 0);
   malikm_shared_destroy(RT_DEVICE(1), RT_RESOURCE);
   screen_down(&d);
   malikm_unbind_d3dddi(RT_DEVICE(1));
}

/* Not dwm.exe: the default holds nothing there, and lists everything. */
static void
t_hold_scope(void)
{
   struct dev d = {.fd = -1, .i = 1};
   uint64_t r0;

   if (k.g610)
      return;
   k_exe = "C:\\x\\notdwm.exe";
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1), &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   for (int i = 0; i < 10; i++)
      CHECK(buf_new(&d, &d.b[i], 8192) == 0);
   flags(HOLD(8u) | MW_UMD_FLAG_LIST_NAMED);
   r0 = k.renders;
   CHECK(draw(&d) == 0 && draw(&d) == 0);
   CHECK(k.renders == r0 + 2 && k_last.allocs == 10);
   flags(HOLD(8u) | MW_UMD_FLAG_HOLD_ALL);
   CHECK(draw(&d) == 0);
   CHECK(k.renders == r0 + 2);
   screen_down(&d);
   malikm_unbind_d3dddi(RT_DEVICE(1));
}

/* Short lists: only where every buffer was made resident, and not while
 * memory is short. */
static void
t_list(void)
{
   struct dev d = {.fd = -1, .i = 1};
   const unsigned few = k.wddm2 ? 2 : 10;

   if (k.g610)
      return;
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1), &callbacks, &dxgi_callbacks) == 0);
   CHECK(screen_up(&d) == 0);
   malikm_bind_done();
   for (int i = 0; i < 10; i++)
      CHECK(buf_new(&d, &d.b[i], 8192) == 0);
   flags(HOLD(0u));
   CHECK(draw(&d) == 0 && k_last.allocs == 10);
   flags(HOLD(0u) | MW_UMD_FLAG_LIST_NAMED | MW_UMD_FLAG_LIST_NAMED_ALL);
   CHECK(draw(&d) == 0 && k_last.allocs == few);
   flags(HOLD(4u) | MW_UMD_FLAG_HOLD_ALL | MW_UMD_FLAG_LIST_NAMED | MW_UMD_FLAG_LIST_NAMED_ALL);
   CHECK(draw(&d) == 0);
   malikm_kick(d.fd);
   CHECK(k_last.allocs == few);
   /* One that is not known to be resident is listed. */
   if (k.wddm2) {
      wbo[d.b[5].h - 1].resident = 0;
      wactive->unresident++;
      CHECK(draw(&d) == 0);
      malikm_kick(d.fd);
      CHECK(k_last.allocs == 3);
      wbo[d.b[5].h - 1].resident = 1;
      wactive->unresident--;
   }
   /* Over the budget: everything, for ten seconds. */
   k_trim = 4096;
   CHECK(buf_new(&d, &d.b[10], 8192) == 0);
   k_trim = 0;
   CHECK(draw(&d) == 0);
   malikm_kick(d.fd);
   CHECK(k_last.allocs == 11);
   now_ms += 11000;
   CHECK(draw(&d) == 0);
   malikm_kick(d.fd);
   CHECK(k_last.allocs == (k.wddm2 ? 2 : 11));
   screen_down(&d);
   malikm_unbind_d3dddi(RT_DEVICE(1));
}

/* The VkInstance's own device is lost too, and made again. */
static void
t_vk_instance(void)
{
   struct dev p = {.fd = -1};
   MW_ESCAPE_GPU_INFO_DATA g = {.Code = MW_ESCAPE_GPU_INFO};
   uint64_t budget, used;

   malikm_syncobj_state(1);
   CHECK(screen_up(&p) == 0);
   CHECK(malikm_memory_info(&budget, &used) == 1 && budget == 900 << 20 && used == 100 << 20);
   k.mode = LOST;
   k.dead = 1;
   CHECK(malikm_memory_info(&budget, &used) == 0);
   wlock("test");
   (void)w_escape(&g, sizeof(g));
   CHECK(w_probe_lost("the test"));
   wunlock();
   CHECK(vk_device() != 0);             /* the adapter is still away */
   k_restart();
   CHECK(vk_device() == 0);
   CHECK(!wdevs[0].lost && wlost_count == 0 && kmt_devices == 1);
   CHECK(malikm_memory_info(&budget, &used) == 1);
}

/* A Direct3D texture as a Vulkan device's buffer (malikm_shared_open). */
static void
s_vk_shared(void)
{
   struct dev d = {.fd = -1}, p = {.fd = -1};
   MW_ALLOCATION_INFO pi = {.Size = 65536};
   D3DDDI_ALLOCATIONINFO ai = {.pPrivateDriverData = &pi, .PrivateDriverDataSize = sizeof(pi)};
   void *token = NULL;
   unsigned pitch, at = k.fail_at;
   uint64_t size;
   int r;

   malikm_syncobj_state(1);
   k.fail_at = 0;
   CHECK(k_alloc(&ai, 1) == 0);
   kmt_tex = ai.hAllocation;
   p.fd = malikm_open();
   d.fd = malikm_open_device(&token);
   CHECK(p.fd >= 0 && d.fd >= 0 && screen_on(&d) == 0);
   k.n = 0;
   k.fail_at = at;
   if (k.mode == NONE) {
      CHECK(malikm_shared_open(d.fd, (void *)0x7778, 64, 48, &pitch, &size) != 0);
      CHECK(malikm_shared_open(d.fd, (void *)0x7777, 64, 49, &pitch, &size) != 0);
      CHECK(kmt_opened == 0);
      CHECK(malikm_shared_open(d.fd, (void *)0x7777, 64, 48, &pitch, &size) == 0);
      CHECK(kmt_opened == 1 && malikm_shared_taken(d.fd) == 0 && kmt_opened == 0);
   }
   r = malikm_shared_open(d.fd, (void *)0x7777, 64, 48, &pitch, &size);
   CHECK(pitch == 256 && size == 256 * 48);
   if (r == 0) {
      int b = buf_new(&d, &d.b[0], size);
      if (malikm_shared_taken(d.fd)) {
         CHECK(kmt_opened == 1);
         if (b == 0)
            CHECK(d.b[0].va == k.a[kmt_tex].va);
      }
      buf_free(&d, &d.b[0]);
   }
   CHECK(r == 0 || k.hit);
   CHECK(k.a[kmt_tex].used);            /* the Direct3D device's, still */
   CHECK(kmt_opened == 0 || k.hit);
   screen_down(&d);
   malikm_close_device(token);
   CHECK(!wddm_lock.held && !wddm_held);
}

/* dwm.exe jumped to address 0. A device of the process is on maliwddm; the
 * adapter stops; the next device does not bind, and its screen is made all
 * the same (d3d10umd did, until Mesa patch 0127). */
static void
t_null_call(void)
{
   struct dev d = {.fd = -1};
   struct drm_panfrost_get_param p = {0};
   struct drm_panfrost_create_bo bo = {.size = 4096};
   int fd;

   CHECK(d3d_device(1) == 0);
   k.mode = LOST;
   k.dead = 1;
   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(2), &callbacks, &dxgi_callbacks) != 0);
   fd = open("/dev/null", O_RDWR);
   CHECK(drmIoctl(fd, DRM_IOCTL_PANFROST_GET_PARAM, &p) != 0 && errno == ENODEV);
   CHECK(drmIoctl(fd, DRM_IOCTL_PANFROST_CREATE_BO, &bo) != 0 && errno == ENODEV);   /* the jump to 0 */
   CHECK(drmGetVersion(fd) == NULL);
   close(fd);
   CHECK(screen_up(&d) != 0);
   malikm_unbind_d3dddi(RT_DEVICE(2));
}

/* After a restart of the adapter dwm.exe makes its next device, in the place
 * the one before had here. The driver counted the new one's submissions from
 * 1 again, but remembered how far the old one had come: everything the new
 * one submitted was "done" at once, until it had submitted as much, and Mesa
 * gave buffers out again that the GPU was still using. MMU faults and failed
 * jobs in the seconds after each restart (board, 2026-12-22). */
static void
t_slot_again(void)
{
   enum { OLD = 40, NEW = 27 };
   struct dev d = {.fd = -1, .i = 1}, n = {.fd = -1, .i = 2};
   unsigned early = 0;
   uint32_t left;
   struct wdev *slot;

   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(1), &callbacks, &dxgi_callbacks) == 0);
   slot = wactive;
   CHECK(screen_up(&d) == 0 && context_up(&d) == 0);
   malikm_bind_done();
   CHECK(buf_new(&d, &d.b[0], 8192) == 0 && buf_new(&d, &d.b[1], 8192) == 0);
   for (int i = 0; i < OLD; i++) {
      CHECK(draw(&d) == 0);
      CHECK(drmSyncobjWait(d.fd, &d.sync, 1, INT64_MAX, 0, NULL) == 0);
   }
   /* One it did not wait for: over with the device, whoever still asks. */
   CHECK(draw(&d) == 0);
   CHECK(drmSyncobjWait(d.fd, &d.sync, 1, 0, 0, NULL) != 0);
   left = d.sync;
   k.mode = LOST;
   k.dead = 1;
   malikm_unbind_d3dddi(RT_DEVICE(1));
   k_restart();

   CHECK(malikm_bind_d3dddi(RT_ADAPTER, RT_DEVICE(2), &callbacks, &dxgi_callbacks) == 0);
   CHECK(wactive == slot);
   CHECK(screen_up(&n) == 0 && context_up(&n) == 0);
   malikm_bind_done();
   CHECK(drmSyncobjWait(n.fd, &left, 1, 0, 0, NULL) == 0);
   CHECK(buf_new(&n, &n.b[0], 8192) == 0 && buf_new(&n, &n.b[1], 8192) == 0);
   for (int i = 0; i < NEW; i++) {
      CHECK(draw(&n) == 0);
      early += drmSyncobjWait(n.fd, &n.sync, 1, 0, 0, NULL) == 0;       /* the GPU has not run it */
      CHECK(drmSyncobjWait(n.fd, &n.sync, 1, INT64_MAX, 0, NULL) == 0);
      CHECK(drmSyncobjWait(n.fd, &n.sync, 1, 0, 0, NULL) == 0);
   }
   if (early)
      fprintf(stderr, "%u of %d submissions were done before the GPU ran them\n", early, NEW);
   CHECK(early == 0);
   screen_down(&n);
   malikm_unbind_d3dddi(RT_DEVICE(2));
}

/* An OpenGL program started while the adapter restarts. */
static void
t_gl_restart(void)
{
   struct dev d = {.fd = -1};

   k_up_at = now_ms + 1200;             /* it answers, the GPU is not up */
   CHECK(screen_up(&d) == 0);
   CHECK(now_ms >= k_up_at && now_ms < k_up_at + 200);
   CHECK(kmt_devices == 1);
   frames(&d, NULL);
   screen_down(&d);
}

static void
t_gl_listed_late(void)
{
   struct dev d = {.fd = -1};

   k_there_at = now_ms + 1200;          /* not in the list yet */
   malikm_expect_adapter(3000);
   CHECK(screen_up(&d) == 0);
   frames(&d, NULL);
   screen_down(&d);
}

static void
t_gl_no_adapter(void)
{
   struct dev d = {.fd = -1};
   ULONGLONG t0 = now_ms;

   k_there_at = ~0ull;                  /* no Mali: at once, and not for good */
   CHECK(screen_up(&d) != 0);
   CHECK(now_ms - t0 < 50);
   k_there_at = 0;
   CHECK(screen_up(&d) == 0);
   screen_down(&d);
}

/* GpuTimestamps: the uAPI version that has them, and the time as it is at
 * each question; without the setting the version and the answers of before. */
static void
gl_stamps(int on)
{
   struct dev d = {.fd = -1};
   uint64_t t[3] = {0};
   drmVersionPtr v;

   if (k.g610)
      return;
   k_no_stamps = !on;
   CHECK(screen_up(&d) == 0);
   v = drmGetVersion(d.fd);
   CHECK(v && v->version_major == 1 && v->version_minor == (on ? 3 : 1));
   drmFreeVersion(v);
   for (int i = 0; i < 3; i++) {
      struct drm_panfrost_get_param g = {.param = DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP};
      int r = io(&d, DRM_IOCTL_PANFROST_GET_PARAM, &g);
      CHECK(on ? r == 0 : r == EINVAL);
      t[i] = g.value;
   }
   CHECK(!on || (t[0] > 1000 && t[1] > t[0] && t[2] > t[1]));
   screen_down(&d);
}

static void t_gl_stamps(void) { gl_stamps(1); }
static void t_gl_no_stamps(void) { gl_stamps(0); }

/* More adapters than the first list had room for: every start of the
 * display driver may leave one more. */
static void
t_gl_many(void)
{
   struct dev d = {.fd = -1};

   k.adapters = 70;
   k.ours = 69;
   CHECK(screen_up(&d) == 0);
   CHECK(kmt_closed == 69);
   screen_down(&d);
}

static void
t_no_kmt(void)
{
   struct dev d = {.fd = -1};
   kmt_missing = 1;
   CHECK(screen_up(&d) != 0);
}

/* ---- */

static int
run(void (*f)(void), int g610, int wddm2, int mode, unsigned at, struct calls *calls)
{
   int p[2], st;
   pid_t c;

   if (pipe(p))
      return -1;
   fflush(NULL);
   c = fork();
   if (c == 0) {
      close(p[0]);
      alarm(60);
      k.g610 = g610;
      k.wddm2 = wddm2;
      k.adapters = 2;
      k.ours = 1;
      k.mode = mode;
      k.fail_at = at;
      f();
      if (!made.n)
         made.n = k.n < KCALLS ? k.n : KCALLS - 1;
      finish();
      if (calls && write(p[1], &made, sizeof(made)) != sizeof(made))
         _exit(4);
      _exit(failures ? 1 : 0);
   }
   close(p[1]);
   for (size_t got = 0; calls && got < sizeof(*calls);) {
      ssize_t r = read(p[0], (char *)calls + got, sizeof(*calls) - got);
      if (r <= 0)
         break;
      got += (size_t)r;
   }
   close(p[0]);
   waitpid(c, &st, 0);
   if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
      return 0;
   fprintf(stderr, "FAILED: %s, WDDM %s, %s at call %u: %s %d\n", g610 ? "G610" : "G52", wddm2 ? "2.0" : "1.3",
           mode_name[mode], at, WIFSIGNALED(st) ? "signal" : "exit code",
           WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
   return 1;
}

int
main(int argc, char **argv)
{
   static const struct { const char *name; void (*f)(void); int each; } s[] = {
      {"d3d", s_d3d, 1}, {"d3d-moved", s_d3d_moved, 1}, {"d3d-two", s_d3d_two, 1}, {"d3d-hold", s_d3d_hold, 1}, {"d3d-hold-two", s_d3d_hold_two, 1},
      {"hold", t_hold, 0}, {"hold-csf", t_hold_csf, 0}, {"hold-scope", t_hold_scope, 0}, {"list", t_list, 0}, {"gl", s_gl, 1}, {"gl-exact", s_gl_exact, 1},
      {"gl-overlap", t_gl_overlap, 0}, {"gl-no-overlap", t_gl_no_overlap, 0}, {"vk", s_vk, 1},
      {"vk-device", s_vkdev, 1}, {"vk-shared", s_vk_shared, 1}, {"vk-wait", t_vk_wait, 0}, {"d3d-reset", t_d3d_reset, 0},
      {"shared-wait", t_shared_wait, 0}, {"merge-two", t_merge_two, 0}, {"deep-queue", t_deep_queue, 0}, {"closed-bytes", t_closed_bytes, 0}, {"mem-report", t_mem_report, 0}, {"no-room", t_no_room, 0},
      {"vk-instance", t_vk_instance, 0},
      {"null-call", t_null_call, 0}, {"slot-again", t_slot_again, 0}, {"gl-restart", t_gl_restart, 0}, {"gl-listed-late", t_gl_listed_late, 0},
      {"gl-no-adapter", t_gl_no_adapter, 0}, {"gl-many-adapters", t_gl_many, 0}, {"gl-stamps", t_gl_stamps, 0}, {"gl-no-stamps", t_gl_no_stamps, 0}, {"no-d3dkmt", t_no_kmt, 0},
   };
   const char *only = argc > 1 ? argv[1] : NULL;
   unsigned bad = 0, runs = 0;

   /* umd-lost-host NAME g610 wddm2 MODE CALL: one run, with the log. */
   if (argc > 5) {
      verbose = 1;
      for (size_t i = 0; i < sizeof(s) / sizeof(s[0]); i++)
         if (!strcmp(only, s[i].name))
            return run(s[i].f, atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), (unsigned)atoi(argv[5]), NULL);
      return 2;
   }
   for (size_t i = 0; i < sizeof(s) / sizeof(s[0]); i++) {
      if (only && strcmp(only, s[i].name))
         continue;
      for (int c = 0; c < 4; c++) {
         static struct calls calls;
         unsigned before = bad, r0 = runs;
         memset(&calls, 0, sizeof(calls));
         bad += run(s[i].f, c & 1, c >> 1, NONE, 0, &calls);
         runs++;
         for (int m = LOST; s[i].each && m <= ONE; m++)
            for (unsigned at = 1; at <= calls.n && bad < 40; at++) {
               if (m == SILENT && !calls.render[at])
                  continue;             /* the same as LOST */
               bad += run(s[i].f, c & 1, c >> 1, m, at, NULL);
               runs++;
            }
         printf("%-17s %s WDDM %s: %u kernel calls, %u runs, %s\n", s[i].name, c & 1 ? "G610" : "G52 ",
                c >> 1 ? "2.0" : "1.3", calls.n, runs - r0, bad == before ? "ok" : "FAILED");
      }
   }
   printf("%u runs, %u failed\n", runs, bad);
   return bad != 0;
}
