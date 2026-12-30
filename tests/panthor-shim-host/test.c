// SPDX-License-Identifier: GPL-2.0
/*
 * panthor-shim-host: Mesa's panvk calls Linux panthor through the libdrm
 * shim; here its CSF queue's calls (src/panfrost/vulkan/csf/
 * panvk_vX_gpu_queue.c, Mesa 26.2: init_subqueue(), panvk_queue_submit_*(),
 * panvk_queue_submit_process_signals()) go through the shim's marshalling
 * and its maliwddm side to csf_wddm.c and the simulated G610 (kmd.c), with
 * small streams that store, copy and wait in place of the real ones.
 *
 * malikm_panthor.c is included as malikm_drm.c includes it. What it uses of
 * that file is below, cut down to one device.
 */
#include <windows.h>
#include <poll.h>
#include <stdbool.h>
#include "drm-uapi/drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "malikm_ioctl.h"
#include "maliwddm_abi.h"
#include "kmd.h"
#include "../../drivers/maliwddm/vulkan_calc.h"

ULONGLONG test_ticks;

/* ---- malikm_drm.c's side ---- */

#undef IOC_OUT
#define IOC_OUT 0x80000000ul            /* sys/ioctl.h of the shim: the driver writes back */
#define PT_PF_BO_GPU_UNCACHED (1u << 27)
#define WDEV_MAX 4
#define SYNC_FDS 64
#define SHARED_OPEN 2

struct wbo {
   uint32_t h;
   uint64_t size, va;
   void *cpu;
   uint64_t listed, used;
   void *rt_resource;
   int released, primary, resident;
   uint8_t labelled, kind;
};
struct wdev {
   int used, lost;
};
typedef struct {
   uint32_t hAllocation, WriteOperation;
} WALLOC;

static struct wdev wdevs[WDEV_MAX] = {{1}}, *wactive = &wdevs[0];
static struct wbo *wbo;
static uint32_t wbo_cap;
static uint64_t wseq;
static WALLOC walloc[256];
static uint32_t walloc_size = 256;
static uint8_t wcmd[1024];
static size_t wcmd_size = sizeof(wcmd);
static MW_ESCAPE_GPU_INFO_DATA wgpu = {.Value = {0xa867}, .Valid = 1};
static struct { HANDLE last_event; int last_unsignalled; } ddi;
static struct { int mode, done; uint32_t allocation; } shared_next;
static SRWLOCK fake_lock, sync_lock;
static uint8_t prime_fds[SYNC_FDS], prime_dev[SYNC_FDS], sync_dev[SYNC_FDS];
static uint64_t sync_seq[SYNC_FDS];
static int (*malikm_poll_hook)(struct pollfd *, unsigned long, int);

static int pt_wddm(void);
static int pt_wddm_drm(uint32_t nr, uint8_t *b, uint32_t size, uint32_t len);

typedef int NTSTATUS;

static int fake_on(void) { return 0; }
static int fake_shared_on(void);
static int fake_trace(void) { return 0; }
static int wddm_on(void) { return 1; }
static int trace_on(void) { return 0; }
static int placeholder_fd(void) { return -1; }
static HANDLE fd_handle(int fd) { return INVALID_HANDLE_VALUE; }
static int dev_ioctl(HANDLE h, DWORD c, void *b, DWORD n, DWORD *got) { return 0; }
static void wlock(const char *who) { }
static void wunlock(void) { }
static void wselect(struct wdev *d) { wactive = d; }
static void wring_push(uint64_t seq, HANDLE ev) { }
static int64_t relative_timeout(int64_t t) { return t; }        /* the test gives relative ones */
static struct wbo *wddm_bo(uint32_t h) { return h && h <= wbo_cap && wbo[h - 1].h ? &wbo[h - 1] : NULL; }
static void *w_lock(uint32_t h);

static void DebugPrintf(const char *fmt, ...)
{
}

static int w_escape(void *d, uint32_t n) { return kmd_escape(d, n); }

/* The last render's allocation list, as dxgkrnl would get it. */
static WALLOC wlisted[256];
static uint32_t wlisted_n;
static int w_render(uint32_t bytes, uint32_t allocs)
{
   wlisted_n = allocs;
   memcpy(wlisted, walloc, allocs * sizeof(walloc[0]));
   return kmd_render(wcmd, bytes);
}

/* 1 at WDDM 2.x (malikm_drm.c: every allocation is made resident when it
 * is created), 0 at 1.3, -1 not asked yet. */
static int wneeds_residency = -1;
/* No switch file is there. */
#define INVALID_FILE_ATTRIBUTES 0xffffffffu
static uint32_t GetFileAttributesA(const char *path) { return INVALID_FILE_ATTRIBUTES; }

static int w_have_buffers(void) { return 1; }
static uint64_t wdummy_va(uint64_t size) { return 0x2000000; }
static int w_device_state(void) { return -1; }
#define WLOST_LOOK_MS 500
static int s_over(unsigned dev, uint64_t seq) { return 0; }     /* umd-lost-host's */

static int s_done(int w, uint64_t seq) { return kmd_done() >= seq; }

/* What another thread does while the lock is free (once). */
static void (*meanwhile)(void);
static void other_thread(void)
{
   void (*f)(void) = meanwhile;
   meanwhile = NULL;
   if (f)
      f();
}

static void s_pause(int w)
{
   test_ticks++;
   kmd_run();
   other_thread();
}

/* D3DKMTWaitForIdle: a render that never ends would be dxgkrnl's TDR. */
static int hung;
static int s_idle(int w, unsigned dev)
{
   for (int i = 0; i < 20000 && kmd_done() < wseq; i++)
      kmd_run();
   if (kmd_done() < wseq) {
      hung = 1;
      return -MK_EIO;
   }
   return 0;
}

/* The submission's own event, and no longer than asked. */
static int s_wait_seq(int w, unsigned dev, uint64_t seq, ULONGLONG end, int infinite)
{
   other_thread();
   for (int i = 0; i < 20000 && kmd_done() < seq; i++) {
      if (!infinite && test_ticks >= end)
         return -MK_ETIME;
      test_ticks++;
      kmd_run();
   }
   if (kmd_done() < seq) {
      hung = 1;
      return -MK_EIO;
   }
   return 0;
}

static int wddm_drm(uint32_t nr, uint8_t *b, uint32_t size)
{
   if (nr == MALIKM_NR_PANFROST_CREATE_BO) {
      struct drm_panfrost_create_bo *a = (void *)b;
      uint32_t i;
      for (i = 0; i < wbo_cap && wbo[i].h; i++)
         ;
      if (i == wbo_cap) {
         wbo = realloc(wbo, (wbo_cap + 64) * sizeof(*wbo));
         memset(wbo + wbo_cap, 0, 64 * sizeof(*wbo));
         wbo_cap += 64;
      }
      wbo[i].h = kmd_alloc(a->size, (a->flags & PT_PF_BO_GPU_UNCACHED) ? MW_ALLOC_GPU_UNCACHED : 0,
                           &wbo[i].va, &wbo[i].cpu);
      wbo[i].size = a->size;
      a->handle = i + 1;
      return wbo[i].h ? 0 : -MK_ENOMEM;
   }
   if (nr == MALIKM_NR_GEM_CLOSE) {
      struct wbo *bo = wddm_bo(((struct drm_gem_close *)b)->handle);
      if (!bo)
         return -MK_EINVAL;
      kmd_free(bo->h);
      memset(bo, 0, sizeof(*bo));
      return 0;
   }
   return -MK_ENOSYS;
}

static void *w_lock(uint32_t h) { return NULL; }

/* The shim's call(): the message to the driver and back, as wddm_ioctl. */
static int call(int fd, DWORD code, void *buf, DWORD len)
{
   MALIKM_DRM_HEADER *h = buf;
   h->Result = pt_wddm_drm(h->Nr, (uint8_t *)(h + 1), h->Size, len - (DWORD)sizeof(*h));
   if (h->Result) {
      errno = -h->Result;
      return -1;
   }
   return 0;
}

/* Batches held back (whold) are malikm_drm.c's; tests/umd-lost-host has them. */
static struct { uint64_t gen; uint32_t csf, chains, batches; MW_COMMAND cmd[MW_MAX_COMMANDS]; } whold;
static int whold_flush(unsigned why) { (void)why; return 0; }
static void whold_begin(void) { }
static void whold_ask(unsigned dev, uint64_t seq, int wait) { (void)dev; (void)seq; (void)wait; }
static unsigned hold_max(void) { return 0; }
static unsigned hold_enough(unsigned max) { return max; }
static int list_named(void) { return 0; }
static uint64_t wseq_last(void) { return wseq; }

static int drmIoctl(int fd, unsigned long req, void *arg);

#include "../../win32-compat/malikm_panthor.c"

static int drmIoctl(int fd, unsigned long req, void *arg) { return pt_ioctl(fd, req, arg); }

/* ---- the test ---- */

static int failures, checks;

#define CHECK(c) do { checks++; if (!(c)) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { unsigned long long _a = (unsigned long long)(a), _b = (unsigned long long)(b); \
    checks++; if (_a != _b) { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s == 0x%llx, want 0x%llx\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#define FD 3
#define FOREVER INT64_MAX

static uint32_t so_new(uint32_t flags)
{
   struct drm_syncobj_create a = {.flags = flags};
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_CREATE, &a), 0);
   return a.handle;
}

/* 0, or the errno. */
static int so_wait(uint32_t h, int64_t timeout, uint32_t flags)
{
   struct drm_syncobj_wait a = {.handles = (uintptr_t)&h, .timeout_nsec = timeout, .count_handles = 1,
                                .flags = flags};
   return pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_WAIT, &a) ? errno : 0;
}

static int so_wait_point(uint32_t h, uint64_t p, int64_t timeout, uint32_t flags)
{
   struct drm_syncobj_timeline_wait a = {.handles = (uintptr_t)&h, .points = (uintptr_t)&p,
                                         .timeout_nsec = timeout, .count_handles = 1, .flags = flags};
   return pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &a) ? errno : 0;
}

static uint64_t so_query(uint32_t h)
{
   uint64_t p = ~0ull;
   struct drm_syncobj_timeline_array a = {.handles = (uintptr_t)&h, .points = (uintptr_t)&p, .count_handles = 1};
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_QUERY, &a), 0);
   return p;
}

static void so_reset(uint32_t h)
{
   struct drm_syncobj_array a = {.handles = (uintptr_t)&h, .count_handles = 1};
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_RESET, &a), 0);
}

static int so_transfer(uint32_t dst, uint64_t dp, uint32_t src, uint64_t sp)
{
   struct drm_syncobj_transfer a = {.src_handle = src, .dst_handle = dst, .src_point = sp, .dst_point = dp};
   return pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_TRANSFER, &a) ? errno : 0;
}

struct bo {
   uint32_t h;
   uint64_t va;
   uint32_t *cpu;
};

/* BO_CREATE and the KMD_VA map (panthor_kmod.c with mesa-patches/0089). */
static struct bo bo_new(uint64_t size, uint32_t flags)
{
   struct drm_panthor_bo_create a = {.size = size, .flags = flags, .exclusive_vm_id = 1};
   struct drm_panthor_vm_bind_op op = {0};
   struct drm_panthor_vm_bind vb = {.vm_id = 1, .ops = DRM_PANTHOR_OBJ_ARRAY(1, &op)};
   struct bo b = {0};

   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_PANTHOR_BO_CREATE, &a), 0);
   op.flags = DRM_PANTHOR_VM_BIND_OP_TYPE_MAP | MALIKM_PANTHOR_VM_BIND_OP_MAP_KMD_VA;
   op.bo_handle = a.handle;
   op.size = a.size;
   op.va = 4096;
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_PANTHOR_VM_BIND, &vb), 0);
   b.h = a.handle;
   b.va = op.va;
   b.cpu = wddm_bo(b.h)->cpu;
   CHECK_EQ(b.va, wddm_bo(b.h)->va);
   return b;
}

/* Streams, in 0x200-byte pieces of one BO. */
static struct bo cs, data;
static uint32_t cs_next;

struct strm {
   uint64_t va;
   uint64_t *p;
   uint32_t n;
};

static struct strm strm_new(void)
{
   struct strm s = {cs.va + cs_next, (uint64_t *)((uint8_t *)cs.cpu + cs_next), 0};
   cs_next += 0x200;
   return s;
}

static uint64_t mv48(uint32_t r, uint64_t v) { return 1ull << 56 | (uint64_t)r << 48 | v; }
static uint64_t mv32(uint32_t r, uint32_t v) { return 2ull << 56 | (uint64_t)r << 48 | v; }
#define CS_WAIT1 (3ull << 56 | 1ull << 16)

static void e_store(struct strm *s, uint32_t word, uint32_t v)
{
   s->p[s->n++] = mv48(80, data.va + word * 4);
   s->p[s->n++] = mv32(10, v);
   s->p[s->n++] = 21ull << 56 | 10ull << 48 | 80ull << 40 | 1ull << 16;
   s->p[s->n++] = CS_WAIT1;
}

static void e_copy(struct strm *s, uint32_t from, uint32_t to)
{
   s->p[s->n++] = mv48(80, data.va + from * 4);
   s->p[s->n++] = 20ull << 56 | 10ull << 48 | 80ull << 40 | 1ull << 16;
   s->p[s->n++] = CS_WAIT1;
   s->p[s->n++] = mv48(80, data.va + to * 4);
   s->p[s->n++] = 21ull << 56 | 10ull << 48 | 80ull << 40 | 1ull << 16;
   s->p[s->n++] = CS_WAIT1;
}

/* SYNC_ADD64 1, SYNC_WAIT64 above v: word is even. */
static void e_add(struct strm *s, uint32_t word)
{
   s->p[s->n++] = mv48(80, data.va + word * 4);
   s->p[s->n++] = mv48(82, 1);
   s->p[s->n++] = 51ull << 56 | 80ull << 40 | 82ull << 32;
}

static void e_wait(struct strm *s, uint32_t word, uint32_t v)
{
   s->p[s->n++] = mv48(80, data.va + word * 4);
   s->p[s->n++] = mv48(82, v);
   s->p[s->n++] = 53ull << 56 | 80ull << 40 | 82ull << 32 | 1ull << 28;
}

static struct drm_panthor_queue_submit qs_stream(uint32_t q, const struct strm *s)
{
   struct drm_panthor_queue_submit a = {.queue_index = q, .stream_size = s->n * 8, .stream_addr = s->va};
   return a;
}

static struct drm_panthor_queue_submit qs_sync(uint32_t q, uint32_t n, struct drm_panthor_sync_op *ops)
{
   struct drm_panthor_queue_submit a = {.queue_index = q, .syncs = DRM_PANTHOR_OBJ_ARRAY(n, ops)};
   return a;
}

static int submit(uint32_t group, uint32_t n, struct drm_panthor_queue_submit *q)
{
   struct drm_panthor_group_submit a = {.group_handle = group, .queue_submits = DRM_PANTHOR_OBJ_ARRAY(n, q)};
   return pt_ioctl(FD, DRM_IOCTL_PANTHOR_GROUP_SUBMIT, &a) ? errno : 0;
}

static int group_new(uint32_t queues, uint32_t *handle)
{
   struct drm_panthor_queue_create qc[8];
   struct drm_panthor_group_create a = {
      .queues = DRM_PANTHOR_OBJ_ARRAY(queues, qc), .max_compute_cores = 4, .max_fragment_cores = 4,
      .max_tiler_cores = 1, .priority = PANTHOR_GROUP_PRIORITY_MEDIUM, .compute_core_mask = 0x50005,
      .fragment_core_mask = 0x50005, .tiler_core_mask = 1, .vm_id = 1,
   };
   memset(qc, 0, sizeof(qc));
   for (uint32_t i = 0; i < queues; i++)
      qc[i] = (struct drm_panthor_queue_create){.priority = 1, .ringbuf_size = 65536};
   if (pt_ioctl(FD, DRM_IOCTL_PANTHOR_GROUP_CREATE, &a))
      return errno;
   *handle = a.group_handle;
   return 0;
}

static uint32_t group_state(uint32_t h)
{
   struct drm_panthor_group_get_state a = {.group_handle = h};
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_PANTHOR_GROUP_GET_STATE, &a), 0);
   return a.state;
}

static uint64_t cap_queues(void)
{
   uint64_t v = 0;
   CHECK_EQ(pt_get_cap(FD, MALIKM_CAP_PANTHOR_GROUP_QUEUES, &v), 0);
   return v;
}

/* panvk's queue: the group and its internal syncobj. */
static uint32_t grp, qso;

/* panvk_per_arch(gpu_queue_submit): the waits on every queue, the command
 * buffers' streams, a signal per queue on the internal syncobj's points,
 * then its point 0 to each signal semaphore or fence, and the reset. */
struct sem {
   uint32_t h;
   uint64_t point;              /* 0: binary */
};

static int vk_submit(uint32_t nw, const struct sem *w, uint32_t ns, struct drm_panthor_queue_submit *streams,
                     uint32_t nsig, const struct sem *sig)
{
   struct drm_panthor_queue_submit q[64];
   struct drm_panthor_sync_op wo[4], so[3];
   uint32_t n = 0;
   int r;

   for (uint32_t i = 0; i < nw; i++)
      wo[i] = (struct drm_panthor_sync_op){
         .flags = (w[i].point ? DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ
                              : DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ) | DRM_PANTHOR_SYNC_OP_WAIT,
         .handle = w[i].h, .timeline_value = w[i].point};
   for (uint32_t i = 0; nw && i < 3; i++)
      q[n++] = qs_sync(i, nw, wo);
   for (uint32_t i = 0; i < ns; i++)
      q[n++] = streams[i];
   for (uint32_t i = 0; i < 3; i++) {
      so[i] = (struct drm_panthor_sync_op){
         .flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_TIMELINE_SYNCOBJ | DRM_PANTHOR_SYNC_OP_SIGNAL,
         .handle = qso, .timeline_value = i + 1};
      q[n++] = qs_sync(i, 1, &so[i]);
   }
   r = submit(grp, n, q);
   if (r)
      return r;
   for (uint32_t i = 0; i < nsig; i++)
      CHECK_EQ(so_transfer(sig[i].h, sig[i].point, qso, 0), 0);
   so_reset(qso);
   return 0;
}

static void test_refused(const char *fw)
{
   uint32_t h = 0;

   puts("== G610Vulkan 0: one queue per group, as before; several are refused");
   CHECK_EQ(kmd_start(fw, 0), 0);
   CHECK_EQ(cap_queues(), 1);
   CHECK_EQ(group_new(3, &h), EPERM);
   CHECK_EQ(group_new(1, &h), 0);
   CHECK_EQ(group_state(h), 0);
   kmd_stop();
   memset(ptw_groups, 0, sizeof(ptw_groups));
   if (wbo)
      memset(wbo, 0, wbo_cap * sizeof(*wbo));
   wseq = 0;
}

static void test_syncobj(void)
{
   uint32_t a = so_new(0), b = so_new(0), t = so_new(0);

   puts("== syncobjs: point 0 is the newest fence; a reset drops the points (drm_syncobj.c)");
   CHECK_EQ(so_wait(a, 0, 0), EINVAL);                  /* no fence */
   CHECK_EQ(so_wait(a, 0, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT), ETIME);
   CHECK_EQ(so_transfer(b, 0, a, 0), EINVAL);
   {
      uint64_t p = 5;
      struct drm_syncobj_timeline_array s = {.handles = (uintptr_t)&t, .points = (uintptr_t)&p, .count_handles = 1};
      CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &s), 0);
   }
   CHECK_EQ(so_query(t), 5);
   CHECK_EQ(so_wait(t, 0, 0), 0);
   CHECK_EQ(so_wait_point(t, 6, 0, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT), ETIME);
   CHECK_EQ(so_transfer(b, 0, t, 0), 0);
   CHECK_EQ(so_wait(b, 0, 0), 0);
   so_reset(t);
   CHECK_EQ(so_query(t), 0);
   CHECK_EQ(so_wait(t, 0, 0), EINVAL);
   CHECK_EQ(so_wait_point(t, 5, 0, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT), ETIME);
}

/* Another thread's vkCreateSemaphore moves the table while one waits. */
static uint32_t late;
static void grow(void)
{
   for (int i = 0; i < 300; i++)
      (void)so_new(0);
}
static void grow_and_signal(void)
{
   struct drm_syncobj_array s = {.handles = (uintptr_t)&late, .count_handles = 1};
   grow();
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_SIGNAL, &s), 0);
}

static void test_moved(void)
{
   uint32_t dst = so_new(0);
   struct drm_syncobj_transfer t = {.dst_handle = dst, .flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT};

   puts("== a wait for something not submitted yet, and three hundred new syncobjs meanwhile");
   late = so_new(0);
   t.src_handle = late;
   meanwhile = grow_and_signal;
   CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_TRANSFER, &t), 0);
   CHECK_EQ(so_wait(dst, 0, 0), 0);
}

static void test_panvk(void)
{
   struct drm_panthor_queue_submit q[64];
   struct strm v, f, k;
   uint32_t gallium, fence, tl, bin;
   volatile uint32_t *d;

   puts("== G610Vulkan not set: a group of three queues, each set up by a stream of its own (init_subqueue)");
   CHECK_EQ(cap_queues(), 4);
   cs = bo_new(1 << 16, 0);
   data = bo_new(4096, MALIKM_PANTHOR_BO_GPU_UNCACHED);
   d = data.cpu;
   CHECK_EQ(kmd_seen.uncached, 1);
   CHECK_EQ(group_new(3, &grp), 0);
   CHECK_EQ(group_new(5, &gallium), EINVAL);
   CHECK_EQ(group_new(1, &gallium), 0);
   qso = so_new(0);
   for (uint32_t i = 0; i < 3; i++) {
      struct drm_panthor_sync_op s = {.flags = DRM_PANTHOR_SYNC_OP_HANDLE_TYPE_SYNCOBJ | DRM_PANTHOR_SYNC_OP_SIGNAL,
                                      .handle = qso};
      v = strm_new();
      e_store(&v, i, 100 + i);
      q[0] = qs_stream(i, &v);
      q[0].syncs = (struct drm_panthor_obj_array)DRM_PANTHOR_OBJ_ARRAY(1, &s);
      CHECK_EQ(submit(grp, 1, q), 0);
      CHECK_EQ(so_wait(qso, FOREVER, 0), 0);
      CHECK_EQ(d[i], 100 + i);
      so_reset(qso);
   }

   puts("== vkQueueSubmit: streams that wait for each other, then its semaphore and fence");
   fence = so_new(0);
   tl = so_new(0);
   bin = so_new(0);
   v = strm_new();              /* held until word 60 (the host's part below) */
   e_wait(&v, 60, 0);
   e_wait(&v, 40, 0);           /* for the compute stream after it */
   e_store(&v, 0, 7);
   e_add(&v, 42);
   f = strm_new();
   e_wait(&f, 42, 0);
   e_copy(&f, 0, 1);
   k = strm_new();
   e_add(&k, 40);
   e_wait(&k, 42, 0);
   e_copy(&k, 0, 2);
   q[0] = qs_stream(0, &v);
   q[1] = qs_stream(1, &f);
   q[2] = qs_stream(2, &k);
   {
      struct sem s[3] = {{fence, 0}, {tl, 1}, {bin, 0}};
      CHECK_EQ(vk_submit(0, NULL, 3, q, 3, s), 0);
   }
   kmd_run();
   CHECK_EQ(so_wait(fence, 0, 0), ETIME);       /* vkGetFenceStatus: not ready */
   CHECK_EQ(so_query(tl), 0);
   CHECK_EQ(so_wait_point(tl, 1, 0, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE), 0);

   puts("== a second submit waits for the first's semaphores, on whichever queue; no queue order helps");
   k = strm_new();
   e_copy(&k, 2, 3);
   q[0] = qs_stream(2, &k);
   {
      struct sem w[2] = {{tl, 1}, {bin, 0}}, s = {tl, 2};
      CHECK_EQ(vk_submit(2, w, 1, q, 1, &s), 0);
   }
   CHECK_EQ(kmd_seen.after_all, 1);
   /* Queue 0 waited too, but had no stream: its next one is held back. */
   v = strm_new();
   e_copy(&v, 3, 4);
   q[0] = qs_stream(0, &v);
   {
      struct sem s = {tl, 3};
      CHECK_EQ(vk_submit(0, NULL, 1, q, 1, &s), 0);
   }
   CHECK_EQ(kmd_seen.after_all, 2);
   for (int i = 0; i < 10; i++)
      kmd_run();
   CHECK_EQ(d[3], 0);
   CHECK_EQ(so_wait_point(tl, 2, 0, 0), ETIME);
   /* vkWaitForFences for 5 ms comes back, and says so. */
   {
      ULONGLONG t0 = test_ticks;
      uint32_t two[2] = {bin, fence}, first = 9;
      struct drm_syncobj_wait any = {.handles = (uintptr_t)two, .timeout_nsec = 5000000, .count_handles = 2};
      meanwhile = grow;
      CHECK_EQ(so_wait(fence, 5000000, 0), ETIME);
      CHECK_EQ(so_wait_point(tl, 2, 5000000, 0), ETIME);
      any.first_signaled = first;
      CHECK(pt_ioctl(FD, DRM_IOCTL_SYNCOBJ_WAIT, &any) && errno == ETIME);
      CHECK(test_ticks - t0 >= 15 && test_ticks - t0 < 30);
      CHECK_EQ(hung, 0);
   }
   /* The GPU lets the first go: a gallium context's stream in the shared
    * group, dxgkrnl permitting (kmd_depth). */
   kmd_depth = 8;
   v = strm_new();
   e_add(&v, 60);
   q[0] = qs_stream(0, &v);
   CHECK_EQ(submit(gallium, 1, q), 0);
   CHECK_EQ(so_wait(fence, FOREVER, 0), 0);
   CHECK_EQ(so_wait_point(tl, 3, FOREVER, 0), 0);
   CHECK_EQ(so_query(tl), 3);
   CHECK_EQ(hung, 0);
   CHECK_EQ(d[1], 7);
   CHECK_EQ(d[2], 7);
   CHECK_EQ(d[3], 7);
   CHECK_EQ(d[4], 7);
   /* All of it is done: nothing left to hold back. */
   {
      struct sem w = {tl, 3}, s = {tl, 4};
      k = strm_new();
      e_store(&k, 5, 1);
      q[0] = qs_stream(2, &k);
      CHECK_EQ(vk_submit(1, &w, 1, q, 1, &s), 0);
      CHECK_EQ(kmd_seen.after_all, 2);
      w.point = 9;              /* nothing submitted will signal it */
      CHECK_EQ(vk_submit(1, &w, 1, q, 1, &s), EINVAL);
   }

   puts("== seven command buffers in one submit, more than a render holds, one DMA buffer at a time");
   kmd_depth = 1;
   memset(data.cpu, 0, 4096);
   {
      uint32_t n = 0, renders = kmd_seen.renders;
      struct sem s = {tl, 5};
      for (uint32_t i = 0; i < 7; i++) {
         uint32_t x = 100 + i * 8;
         v = strm_new();
         e_wait(&v, x, 0);              /* compute of the same command buffer */
         e_store(&v, i, i + 1);
         e_add(&v, x + 2);
         f = strm_new();
         e_wait(&f, x + 2, 0);
         e_wait(&f, x + 4, 0);
         e_copy(&f, i, 10 + i);
         k = strm_new();
         if (i)
            e_wait(&k, x - 8 + 2, 0);   /* the vertex stream of the one before */
         e_add(&k, x);
         e_add(&k, x + 4);
         if (i != 3)                    /* one without a vertex stream's copy, for an odd count */
            q[n++] = qs_stream(0, &v);
         if (i != 3 && i != 5)
            q[n++] = qs_stream(1, &f);
         q[n++] = qs_stream(2, &k);
         if (i == 3)                    /* what the next one's compute stream waits for */
            data.cpu[x + 2] = 1;
      }
      CHECK_EQ(n, 18);
      CHECK_EQ(vk_submit(0, NULL, n, q, 1, &s), 0);
      CHECK_EQ(kmd_seen.renders, renders + 2);
      CHECK(kmd_seen.most <= MW_MAX_CSF_COMMANDS);
      CHECK_EQ(so_wait_point(tl, 5, FOREVER, 0), 0);
      CHECK_EQ(hung, 0);
      for (uint32_t i = 0; i < 7; i++) {
         CHECK_EQ(d[i], i == 3 ? 0 : i + 1);
         CHECK_EQ(d[10 + i], i == 3 || i == 5 ? 0 : i + 1);
      }
   }

   puts("== a reset: the group is lost (VK_ERROR_DEVICE_LOST), its submits are refused; a new one works");
   CHECK_EQ(group_state(grp), 0);
   kmd_reset();
   CHECK_EQ(group_state(grp), DRM_PANTHOR_GROUP_STATE_TIMEDOUT);
   {
      struct sem s = {tl, 6};
      CHECK_EQ(vk_submit(0, NULL, 1, q, 1, &s), EINVAL);
   }
   for (int i = 0; i < 6; i++) {
      struct drm_panthor_group_destroy gd = {.group_handle = grp};
      CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_PANTHOR_GROUP_DESTROY, &gd), 0);
      CHECK_EQ(group_new(3, &grp), 0);          /* none leaks: the KMD has four */
   }
   k = strm_new();
   e_store(&k, 30, 0x42);
   q[0] = qs_stream(2, &k);
   {
      struct sem s = {fence, 0};
      so_reset(fence);
      CHECK_EQ(vk_submit(0, NULL, 1, q, 1, &s), 0);
   }
   CHECK_EQ(so_wait(fence, FOREVER, 0), 0);
   CHECK_EQ(d[30], 0x42);
   CHECK_EQ(kmd_seen.drops, 0);
}

/* llama.cpp with few graph nodes per submit: many submits of one command
 * buffer each, each going on from the one before, then one with a fence. */
static void test_small(void)
{
   static const uint32_t depths[] = {1, 2, 3, 8, 60};
   struct drm_panthor_queue_submit q[3];
   uint32_t fence = so_new(0), tl = so_new(0);
   uint64_t pt = 0;

   puts("== up to 364 small submits in a row, one to sixty at once with the KMD: all of them ran");
   cs = bo_new(16 << 20, 0);
   for (uint32_t k = 0; k < 5; k++)
      for (uint32_t per = 1; per <= 400; per = per * 3 + 1) {
         struct sem s = {fence, 0};

         kmd_depth = depths[k];
         cs_next = 0;
         memset(data.cpu, 0, 4096);
         for (uint32_t i = 0; i < per; i++) {
            struct strm v = strm_new(), f = strm_new(), c = strm_new();
            struct sem w = {tl, pt}, done = {tl, pt + 1};
            uint32_t a = 128 + i * 2;

            /* word i % 100 + 1 gets i + 1, from the word before it */
            e_store(&c, 1 + i % 100, i + 1);
            e_add(&c, a);
            e_wait(&v, a, 0);
            e_store(&v, 101 + i % 10, i + 1);
            e_wait(&f, a, 0);
            e_store(&f, 113 + i % 10, i + 1);
            q[0] = qs_stream(0, &v);
            q[1] = qs_stream(1, &f);
            q[2] = qs_stream(2, &c);
            CHECK_EQ(vk_submit(pt && (i & 1) ? 1 : 0, &w, 3, q, 1, &done), 0);
            pt++;
            if (kmd_waiting() > 200)
               kmd_run();
         }
         so_reset(fence);
         CHECK_EQ(vk_submit(0, NULL, 0, q, 1, &s), 0);
         CHECK_EQ(so_wait(fence, FOREVER, 0), 0);
         for (uint32_t i = per > 100 ? per - 100 : 0; i < per; i++)
            CHECK_EQ(data.cpu[1 + i % 100], i + 1);
         CHECK_EQ(group_state(grp), 0);
         CHECK_EQ(kmd_seen.drops, 0);
         CHECK_EQ(hung, 0);
      }
}

/* How a handle is listed in the last render: -1 not at all, else its
 * WriteOperation; *at: where. */
static int listed_as(uint32_t h, uint32_t *at)
{
   for (uint32_t i = 0; i < wlisted_n; i++)
      if (wlisted[i].hAllocation == wddm_bo(h)->h) {
         *at = i;
         return (int)wlisted[i].WriteOperation;
      }
   return -1;
}

/* The board, 2026-12-24 (TaishanPi 4M at WDDM 1.3): the runtime's resources
 * and the primaries were in no render's list, so VidMm paged them in only
 * for a present, and the GPU's reads and writes of them were MMU faults. */
static void test_list(void)
{
   struct drm_panthor_queue_submit q[1];
   struct bo own = bo_new(4096, 0), shared = bo_new(4096, 0), prim = bo_new(4096, 0), gone = bo_new(4096, 0);
   uint32_t at_own = 0, at_shared = 0, at_prim = 0, at = 0;
   struct strm c;

   wddm_bo(shared.h)->rt_resource = &shared;
   wddm_bo(prim.h)->primary = 1;
   wddm_bo(gone.h)->rt_resource = &gone;
   wddm_bo(gone.h)->released = 1;
   kmd_depth = 2;
   for (int mode = 0; mode < 3; mode++) {
      static const int needs[] = {0, -1, 1};

      puts(mode == 0 ? "== WDDM 1.3: a render lists runtime resources and primaries too, as reads, first"
           : mode == 1 ? "== not known yet: the same"
           : "== WDDM 2.x: the list is as it was, without them");
      wneeds_residency = needs[mode];
      cs_next = 0;
      c = strm_new();
      e_store(&c, 0, 7 + mode);
      q[0] = qs_stream(2, &c);
      CHECK_EQ(vk_submit(0, NULL, 1, q, 0, NULL), 0);
      for (int j = 0; j < 20; j++)
         kmd_run();
      CHECK_EQ(data.cpu[0], 7 + mode);
      CHECK_EQ(listed_as(own.h, &at_own), 1);
      CHECK_EQ(listed_as(cs.h, &at), 1);
      CHECK_EQ(listed_as(gone.h, &at), -1);
      if (mode < 2) {
         CHECK_EQ(listed_as(shared.h, &at_shared), 0);
         CHECK_EQ(listed_as(prim.h, &at_prim), 0);
         CHECK(at_shared < at_own && at_prim < at_own);
         CHECK(at_shared < 2 && at_prim < 2);
      } else {
         CHECK_EQ(listed_as(shared.h, &at), -1);
         CHECK_EQ(listed_as(prim.h, &at), -1);
      }
      /* Busy with the render: the process's own buffer, not the others. */
      CHECK_EQ(wddm_bo(own.h)->used, wseq);
      CHECK_EQ(wddm_bo(shared.h)->used, 0);
      CHECK_EQ(wddm_bo(prim.h)->used, 0);
   }
   wneeds_residency = -1;
   wddm_bo(shared.h)->rt_resource = NULL;
   wddm_bo(prim.h)->primary = 0;
   wddm_bo(gone.h)->rt_resource = NULL;
   wddm_bo(gone.h)->released = 0;
}

/* Work that did not run, whose fence is signalled all the same: the group is
 * lost (panvk: VK_ERROR_DEVICE_LOST) and takes no more. */
static void test_lost(void)
{
   struct drm_panthor_queue_submit q[1];
   uint32_t fence = so_new(0);
   struct sem s = {fence, 0};
   struct strm c;

   kmd_depth = 2;
   cs_next = 0;
   for (int kind = 0; kind < 2; kind++) {
      puts(kind ? "== the group ends by a fatal error, with submits behind it: lost, the next is refused"
                : "== dxgkrnl throws one of three renders away: lost, the next is refused");
      memset(data.cpu, 0, 4096);
      CHECK_EQ(group_state(grp), 0);
      for (uint32_t i = 0; i < 3; i++) {
         c = strm_new();
         if (kind && !i)
            c.p[c.n++] = 0xffull << 56;       /* no such instruction */
         e_store(&c, i, i + 1);
         q[0] = qs_stream(2, &c);
         kmd_lose = !kind && i == 1;
         CHECK_EQ(vk_submit(0, NULL, 1, q, 0, NULL), 0);
         for (int j = 0; j < 20; j++)
            kmd_run();
         if (kind)
            break;
      }
      if (!kind) {
         CHECK_EQ(data.cpu[0], 1);
         CHECK_EQ(data.cpu[1], 0);
         CHECK_EQ(data.cpu[2], 3);
         so_reset(fence);
         CHECK_EQ(vk_submit(0, NULL, 0, q, 1, &s), 0);
         CHECK_EQ(so_wait(fence, FOREVER, 0), 0);       /* Mesa then asks for the state */
      }
      CHECK_EQ(group_state(grp) != 0, 1);
      c = strm_new();
      e_store(&c, 9, 1);
      q[0] = qs_stream(2, &c);
      CHECK_EQ(vk_submit(0, NULL, 1, q, 0, NULL), EINVAL);
      {
         struct drm_panthor_group_destroy gd = {.group_handle = grp};
         CHECK_EQ(pt_ioctl(FD, DRM_IOCTL_PANTHOR_GROUP_DESTROY, &gd), 0);
         CHECK_EQ(group_new(3, &grp), 0);
      }
   }
}

int main(int argc, char **argv)
{
   if (argc < 2) {
      fprintf(stderr, "usage: %s path/to/arch10.8/mali_csffw.bin\n", argv[0]);
      return 2;
   }
   test_refused(argv[1]);
   CHECK_EQ(kmd_start(argv[1], (int)MwVulkanOn(1, MwVulkanDefault(1))), 0);   /* nothing set */
   test_syncobj();
   test_moved();
   test_panvk();
   test_small();
   test_list();
   test_lost();
   kmd_stop();
   for (uint32_t i = 0; i < ptw_so_cap; i++)
      free(ptw_sos[i].pend);
   free(ptw_sos);
   free(wbo);
   printf("%d checks, %d failures\n", checks, failures);
   return failures ? 1 : 0;
}
