/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * libdrm and mmap for Panfrost on Windows: each call becomes a DeviceIoControl
 * on \\.\MaliG52 (drivers/malikm), whose ABI is include/malikm_ioctl.h.
 *
 * The fd Panfrost holds is a CRT fd wrapping the device handle
 * (_open_osfhandle in d3d10_gdi.c), so _get_osfhandle gets it back.
 *
 * What does not carry over from Linux:
 *  - Pointers to user arrays inside DRM structs are sent inline instead.
 *  - Absolute CLOCK_MONOTONIC deadlines become relative, measured on the
 *    clock Mesa took them from (os_time_get_nano).
 *  - A sync file is a sequence number kept here against a placeholder fd.
 */
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <d3d9types.h>   /* d3dumddi.h uses the D3D9 types */
#include <d3dumddi.h>
#include <dxgiddi.h>
#include <io.h>
#include <fcntl.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "util/os_time.h"
#include "util/mali_slow.h"
#include "util/mali_count.h"
#include "drm-uapi/drm.h"
#include "drm-uapi/panfrost_drm.h"
#include "malikm_ioctl.h"
#include "maliwddm_abi.h"
#include "xf86drm.h"
#include "sys/mman.h"
#include "poll.h"

/* The Panthor uAPI (Mali-G610), malikm_panthor.c at the end of this file. */
static int pt_on(int fd);
static int pt_ioctl(int fd, unsigned long request, void *arg);
static int pt_get_cap(int fd, uint64_t capability, uint64_t *value);

/* Panthor over maliwddm (the G610's WDDM driver), malikm_panthor.c. */
static int pt_wddm(void);
static int pt_wddm_drm(uint32_t nr, uint8_t *b, uint32_t size, uint32_t len);
static int pt_wddm_map(MALIKM_MAP *m);

/* The maliwddm backend, below. */
static int wddm_on(void);
static int wddm_init(void);
static void wddm_ioctl(int fd, DWORD code, void *buf, DWORD len);

/* Linux errno, as the driver reports it, to the CRT's. Most agree. */
static int
crt_errno(int e)
{
   switch (e) {
   case MK_ETIMEDOUT: return ETIMEDOUT;
   case MK_ETIME:     return ETIME;
   case MK_ENOSYS:    return ENOSYS;
   case MK_ECANCELED: return ECANCELED;
   default:           return e;
   }
}

/* The device handle behind Mesa's fd. The UCRT will not wrap a handle whose
 * GetFileType is FILE_TYPE_UNKNOWN, which a KMDF device without a device type
 * is, so malikm_open() hands Mesa a placeholder fd (NUL) and keeps the real
 * handle here. Mesa _dup()s the fd it is given; a duplicate is not in the
 * table, and falls back to the handle this process opened. */
#define MAX_DEV_FDS 64
static struct { int fd; HANDLE h; } dev_fds[MAX_DEV_FDS];
static HANDLE dev_handle = INVALID_HANDLE_VALUE;
static SRWLOCK dev_lock = SRWLOCK_INIT;

static int trace_on(void);

/* d3d10umd's log (Debug.cpp): the debugger and, when on, the file log. */
void DebugPrintf(const char *format, ...);

/* An fd for Mesa to hold, duplicate and close where Linux has a real one:
 * the device, a dma-buf, a sync file. NUL, or where a process may not open
 * NUL, the read end of a pipe: the shell's XAML hosts are AppContainer
 * processes and got "errno 13, error 5" for NUL, which cost them the Mali. */
static int
placeholder_fd(void)
{
   int fd = _open("NUL", _O_RDWR | _O_NOINHERIT);

   if (fd < 0) {
      int e = errno, p[2];
      if (_pipe(p, 16, _O_BINARY | _O_NOINHERIT) == 0) {
         _close(p[1]);
         fd = p[0];
      } else {
         DebugPrintf("placeholder fd: NUL does not open (errno %d) and no pipe either"
                     " (errno %d, error %lu)\n", e, errno, (unsigned long)GetLastError());
      }
   }
   return fd;
}

/* MALIKM_LOOP=path\to\malicsf_loop.dll: the kernel driver for the G610
 * (drivers/malicsf), built for user mode on a simulated GPU
 * (tests/g610-host/loop.c), in place of \\.\MaliG52. Its requests take the
 * same marshalled buffers. A test harness only. */
static struct {
   int tried;
   int (*open)(void **file);
   int (*ioctl)(void *file, unsigned long code, void *buf, unsigned long len, unsigned long *got);
} loop;

static int
loop_on(void)
{
   if (!loop.tried) {
      const char *p = getenv("MALIKM_LOOP");
      loop.tried = 1;
      if (p && *p) {
         HMODULE m = LoadLibraryA(p);
         if (m) {
            loop.open = (int (*)(void **))(void (*)(void))GetProcAddress(m, "malicsf_loop_open");
            loop.ioctl = (int (*)(void *, unsigned long, void *, unsigned long, unsigned long *))
               (void (*)(void))GetProcAddress(m, "malicsf_loop_ioctl");
         }
         if (!loop.open || !loop.ioctl) {
            fprintf(stderr, "malikm: MALIKM_LOOP=%s does not load (error %lu)\n", p, (unsigned long)GetLastError());
            loop.open = NULL;
            loop.ioctl = NULL;
         }
      }
   }
   return loop.ioctl != NULL;
}

/* DeviceIoControl on the device, or on the loop. */
static BOOL
dev_ioctl(HANDLE h, DWORD code, void *buf, DWORD len, DWORD *got)
{
   if (loop_on()) {
      unsigned long g = 0;
      if (loop.ioctl(h, code, buf, len, &g)) {
         SetLastError(ERROR_INVALID_PARAMETER);
         return FALSE;
      }
      *got = g;
      return TRUE;
   }
   return DeviceIoControl(h, code, buf, len, buf, len, got, NULL);
}

int
malikm_open(void)
{
   if (loop_on()) {
      void *file = NULL;
      int fd;
      if (loop.open(&file)) {
         fprintf(stderr, "malikm: the MALIKM_LOOP driver did not come up\n");
         errno = ENODEV;
         return -1;
      }
      fd = placeholder_fd();
      if (fd < 0)
         return -1;
      AcquireSRWLockExclusive(&dev_lock);
      for (int i = 0; i < MAX_DEV_FDS; i++) {
         if (dev_fds[i].h == NULL) {
            dev_fds[i].fd = fd;
            dev_fds[i].h = file;
            break;
         }
      }
      if (dev_handle == INVALID_HANDLE_VALUE)
         dev_handle = file;
      ReleaseSRWLockExclusive(&dev_lock);
      fprintf(stderr, "malikm: MALIKM_LOOP device opened as fd %d\n", fd);
      return fd;
   }
   HANDLE h = CreateFileW(MALIKM_USER_PATH, GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
   if (h == INVALID_HANDLE_VALUE) {
      DWORD err = GetLastError();
      /* No malikm: the Mali may be driven by maliwddm, the WDDM driver,
       * reached through the D3DKMT system calls instead. */
      if (wddm_init() == 0) {
         int nul = placeholder_fd();
         if (trace_on())
            fprintf(stderr, "malikm: no \\\\.\\MaliG52; using the maliwddm adapter\n");
         /* The fd is a placeholder for Mesa to hold and duplicate. A
          * process that may not open NUL would lose the Mali here. */
         if (nul < 0)
            DebugPrintf("malikm_open: maliwddm is bound, but there is no placeholder fd\n");
         return nul;
      }
      DebugPrintf("malikm_open: no \\\\.\\MaliG52 (error %lu) and no maliwddm adapter (on %d)\n",
                  (unsigned long)err, wddm_on());
      fprintf(stderr, "malikm: cannot open \\\\.\\MaliG52 (error %lu), and no maliwddm adapter\n",
              (unsigned long)err);
      errno = err == ERROR_FILE_NOT_FOUND ? ENOENT : ENODEV;
      return -1;
   }
   int fd = placeholder_fd();
   if (fd < 0) {
      CloseHandle(h);
      return -1;
   }
   AcquireSRWLockExclusive(&dev_lock);
   for (int i = 0; i < MAX_DEV_FDS; i++) {
      if (dev_fds[i].h == NULL) {
         dev_fds[i].fd = fd;
         dev_fds[i].h = h;
         break;
      }
   }
   if (dev_handle == INVALID_HANDLE_VALUE)
      dev_handle = h;
   ReleaseSRWLockExclusive(&dev_lock);
   if (trace_on())
      fprintf(stderr, "malikm: opened \\\\.\\MaliG52 as fd %d\n", fd);
   return fd;
}

static HANDLE
fd_handle(int fd)
{
   HANDLE h = INVALID_HANDLE_VALUE;
   AcquireSRWLockShared(&dev_lock);
   for (int i = 0; i < MAX_DEV_FDS && h == INVALID_HANDLE_VALUE; i++)
      if (dev_fds[i].h != NULL && dev_fds[i].fd == fd)
         h = dev_fds[i].h;
   if (h == INVALID_HANDLE_VALUE)
      h = dev_handle;
   ReleaseSRWLockShared(&dev_lock);
   return h;
}

/* Send Buf (a MALIKM_DRM_HEADER and what follows) and return the driver's
 * result, 0 or -1 with errno set. */
static int fake_on(void);
static void fake_ioctl(DWORD code, void *buf, DWORD len);

/* MALIKM_TRACE=1: log every call to the real driver, with the DRM number,
 * the driver's result and any Win32 error. */
static int
trace_on(void)
{
   static int t = -1;
   if (t < 0) {
      const char *e = getenv("MALIKM_TRACE");
      t = e && *e && *e != '0';
   }
   return t;
}

static int
call(int fd, DWORD code, void *buf, DWORD len)
{
   HANDLE h;
   DWORD got = 0;

   if (fake_on() || wddm_on()) {
      if (fake_on())
         fake_ioctl(code, buf, len);
      else
         wddm_ioctl(fd, code, buf, len);
      int r = ((MALIKM_DRM_HEADER *)buf)->Result;
      if (r < 0) {
         errno = crt_errno(-r);
         return -1;
      }
      return 0;
   }
   h = fd_handle(fd);
   if (h == INVALID_HANDLE_VALUE) {
      if (trace_on())
         fprintf(stderr, "malikm: fd %d has no handle\n", fd);
      errno = EBADF;
      return -1;
   }
   if (!dev_ioctl(h, code, buf, len, &got)) {
      DWORD err = GetLastError();
      if (trace_on())
         fprintf(stderr, "malikm: ioctl 0x%lx nr 0x%x len %lu: DeviceIoControl failed, error %lu\n",
                 (unsigned long)code, ((MALIKM_DRM_HEADER *)buf)->Nr, (unsigned long)len,
                 (unsigned long)err);
      errno = err == ERROR_INVALID_FUNCTION ? ENOTTY : EIO;
      return -1;
   }
   int r = ((MALIKM_DRM_HEADER *)buf)->Result;
   if (trace_on())
      fprintf(stderr, "malikm: ioctl 0x%lx nr 0x%x len %lu -> %d (got %lu)\n", (unsigned long)code,
              ((MALIKM_DRM_HEADER *)buf)->Nr, (unsigned long)len, r, (unsigned long)got);
   if (r < 0) {
      errno = crt_errno(-r);
      return -1;
   }
   return 0;
}

/* ---- where a frame's time goes ----
 *
 * One line in the UMD's file log every few seconds while a process presents:
 * for each stage, the time spent in it per present and how often it ran.
 * The stages are the places a present can wait or copy; see MALIKM_PERF_* in
 * the frontend (d3d10_gdi.c has the same numbers). Sums are per process, not
 * per device: the process that presents full frames is the one of interest.
 */
#define PERF_STAGES 11
static const char *const perf_names[PERF_STAGES] = {
   "flush", "readback-map", "readback-copy", "primary-copy", "present-cb",
   "rotate", "submit", "gpu-wait", "idle-in-present", "bo-create",
   "bo-wait",  /* WAIT_BO on the BO's own submission's event (the shim's own stage) */
};
static struct {
   volatile LONG64 ticks;
   volatile LONG calls;
} perf[PERF_STAGES];
static volatile LONG perf_presents, perf_reporting;
static volatile LONG64 perf_since;

unsigned long long
malikm_perf_now(void)
{
   LARGE_INTEGER t;
   QueryPerformanceCounter(&t);
   return (unsigned long long)t.QuadPart;
}

/* The time since Since (a malikm_perf_now) went into this stage. */
void
malikm_perf_add(unsigned stage, unsigned long long since)
{
   if (stage >= PERF_STAGES)
      return;
   InterlockedAdd64(&perf[stage].ticks, (LONG64)(malikm_perf_now() - since));
   InterlockedIncrement(&perf[stage].calls);
}

/* A present is over. Every PERF_REPORT_MS, say what the presents since the
 * last report cost. */
#define PERF_REPORT_MS 5000
void
malikm_perf_frame(void)
{
   LARGE_INTEGER hz;
   LONG64 now = (LONG64)malikm_perf_now(), since = perf_since;
   char line[640];
   int off;

   InterlockedIncrement(&perf_presents);
   QueryPerformanceFrequency(&hz);
   if (since == 0) {
      InterlockedCompareExchange64(&perf_since, now, 0);
      return;
   }
   if ((now - since) * 1000 / hz.QuadPart < PERF_REPORT_MS ||
       InterlockedExchange(&perf_reporting, 1) != 0)
      return;
   LONG n = InterlockedExchange(&perf_presents, 0);
   InterlockedExchange64(&perf_since, now);
   if (n < 1)
      n = 1;
   off = snprintf(line, sizeof line, "perf: %ld presents in %lld ms; us per present (calls):",
                  (long)n, (long long)((now - since) * 1000 / hz.QuadPart));
   for (int i = 0; i < PERF_STAGES && off < (int)sizeof line - 48; i++) {
      LONG64 t = InterlockedExchange64(&perf[i].ticks, 0);
      LONG c = InterlockedExchange(&perf[i].calls, 0);
      off += snprintf(line + off, sizeof line - off, " %s %lld (%ld)", perf_names[i],
                      (long long)(t * 1000000 / hz.QuadPart / n), (long)c);
   }
   DebugPrintf("%s\n", line);
   InterlockedExchange(&perf_reporting, 0);
}

static int64_t
relative_timeout(int64_t abs_ns)
{
   if (abs_ns == INT64_MAX)
      return MALIKM_TIMEOUT_INFINITE;
   int64_t now = os_time_get_nano();
   return abs_ns > now ? abs_ns - now : 0;
}

static int dmabuf_ioctl(int fd, unsigned long request, void *arg);

int
drmIoctl(int fd, unsigned long request, void *arg)
{
   unsigned nr = request & 0xff;
   unsigned size = (request >> 16) & 0x1fff;
   size_t extra = 0;

   /* A syncobj to a sync file and back, asked as the ioctls (panvk's
    * panvk_queue_transfer_sync) rather than through libdrm's helpers:
    * the same sequence numbers as drmSyncobjExportSyncFile below. An
    * opaque syncobj fd is not supported. */
   if (nr == (DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD & 0xff) || nr == (DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE & 0xff)) {
      struct drm_syncobj_handle *a = arg;
      if (nr == (DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD & 0xff) &&
          (a->flags & DRM_SYNCOBJ_HANDLE_TO_FD_FLAGS_EXPORT_SYNC_FILE))
         return drmSyncobjExportSyncFile(fd, a->handle, &a->fd);
      if (nr == (DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE & 0xff) &&
          (a->flags & DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE))
         return drmSyncobjImportSyncFile(fd, a->handle, a->fd);
      errno = ENOSYS;
      return -1;
   }

   /* A dma-buf's sync-file ioctls (linux/dma-buf.h, type 'b') on an fd
    * drmPrimeHandleToFD gave out: Panthor's implicit sync for shared BOs. */
   if (((request >> 8) & 0xff) == 'b')
      return dmabuf_ioctl(fd, request, arg);

   /* A Panthor device (Mali-G610): its own numbers and arrays. */
   if (pt_on(fd))
      return pt_ioctl(fd, request, arg);

   switch (nr) {
   case MALIKM_NR_PANFROST_SUBMIT: {
      const struct drm_panfrost_submit *s = arg;
      extra = ((size_t)s->in_sync_count + s->bo_handle_count) * 4;
      break;
   }
   case MALIKM_NR_SYNCOBJ_WAIT:
      extra = (size_t)((const struct drm_syncobj_wait *)arg)->count_handles * 4;
      break;
   case MALIKM_NR_SYNCOBJ_RESET:
   case MALIKM_NR_SYNCOBJ_SIGNAL:
      extra = (size_t)((const struct drm_syncobj_array *)arg)->count_handles * 4;
      break;
   }

   size_t len = sizeof(MALIKM_DRM_HEADER) + size + extra;
   uint8_t *buf = calloc(1, len);
   if (!buf) {
      errno = ENOMEM;
      return -1;
   }
   MALIKM_DRM_HEADER *hdr = (MALIKM_DRM_HEADER *)buf;
   uint8_t *body = buf + sizeof(*hdr);
   hdr->Nr = nr;
   hdr->Size = size;
   memcpy(body, arg, size);

   /* Inline the arrays; their "pointers" become offsets from body. */
   switch (nr) {
   case MALIKM_NR_PANFROST_SUBMIT: {
      const struct drm_panfrost_submit *s = arg;
      struct drm_panfrost_submit *d = (void *)body;
      size_t in = (size_t)s->in_sync_count * 4;
      d->in_syncs = size;
      d->bo_handles = size + in;
      if (in)
         memcpy(body + size, (void *)(uintptr_t)s->in_syncs, in);
      if (s->bo_handle_count)
         memcpy(body + size + in, (void *)(uintptr_t)s->bo_handles, (size_t)s->bo_handle_count * 4);
      break;
   }
   case MALIKM_NR_PANFROST_WAIT_BO: {
      struct drm_panfrost_wait_bo *d = (void *)body;
      d->timeout_ns = relative_timeout(d->timeout_ns);
      break;
   }
   case MALIKM_NR_SYNCOBJ_WAIT: {
      const struct drm_syncobj_wait *s = arg;
      struct drm_syncobj_wait *d = (void *)body;
      d->handles = size;
      d->timeout_nsec = relative_timeout(s->timeout_nsec);
      memcpy(body + size, (void *)(uintptr_t)s->handles, extra);
      break;
   }
   case MALIKM_NR_SYNCOBJ_RESET:
   case MALIKM_NR_SYNCOBJ_SIGNAL: {
      const struct drm_syncobj_array *s = arg;
      ((struct drm_syncobj_array *)body)->handles = size;
      memcpy(body + size, (void *)(uintptr_t)s->handles, extra);
      break;
   }
   }

   int ret = call(fd, IOCTL_MALIKM_DRM, buf, (DWORD)len);
   if (ret == 0 && (request & IOC_OUT)) {
      /* Copy the results back, keeping the caller's own pointer and
       * timeout fields as they were. */
      switch (nr) {
      case MALIKM_NR_PANFROST_SUBMIT:
      case MALIKM_NR_PANFROST_WAIT_BO:
         break;   /* nothing comes back */
      case MALIKM_NR_SYNCOBJ_WAIT:
         ((struct drm_syncobj_wait *)arg)->first_signaled =
            ((struct drm_syncobj_wait *)body)->first_signaled;
         break;
      case MALIKM_NR_SYNCOBJ_RESET:
      case MALIKM_NR_SYNCOBJ_SIGNAL:
         break;
      default:
         memcpy(arg, body, size);
         break;
      }
   }
   free(buf);
   return ret;
}

drmVersionPtr
drmGetVersion(int fd)
{
   MALIKM_VERSION v = {0};
   HANDLE h = fd_handle(fd);
   DWORD got = 0;

   if (fake_on())
      fake_ioctl(IOCTL_MALIKM_VERSION, &v, sizeof(v));
   else if (wddm_on())
      wddm_ioctl(fd, IOCTL_MALIKM_VERSION, &v, sizeof(v));
   else if (h == INVALID_HANDLE_VALUE ||
            !dev_ioctl(h, IOCTL_MALIKM_VERSION, &v, sizeof(v), &got) ||
            got < sizeof(v)) {
      if (trace_on())
         fprintf(stderr, "malikm: VERSION failed (fd %d, error %lu)\n", fd, (unsigned long)GetLastError());
      errno = ENODEV;
      return NULL;
   }
   if (v.Name[0] == 0) {
      errno = ENODEV;
      return NULL;
   }
   if (trace_on())
      fprintf(stderr, "malikm: VERSION %.16s %d.%d\n", v.Name, v.Major, v.Minor);
   drmVersionPtr r = calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   v.Name[sizeof(v.Name) - 1] = 0;
   r->version_major = v.Major;
   r->version_minor = v.Minor;
   r->version_patchlevel = v.Patch;
   r->name = _strdup(v.Name);
   r->name_len = (int)strlen(v.Name);
   r->date = _strdup("");
   r->desc = _strdup("wddm-mali-g52 malikm");
   r->desc_len = (int)strlen(r->desc ? r->desc : "");
   return r;
}

void
drmFreeVersion(drmVersionPtr v)
{
   if (!v)
      return;
   free(v->name);
   free(v->date);
   free(v->desc);
   free(v);
}

int
drmCloseBufferHandle(int fd, uint32_t handle)
{
   struct drm_gem_close c = {.handle = handle};
   return drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &c);
}

/* Set by the maliwddm backend below: 1 if the BO is the allocation of a
 * runtime resource (a shared resource, created or opened). */
static int wddm_bo_is_resource(int fd, uint32_t handle, unsigned *dev);
static int prime_fd_new(unsigned dev);
static int fake_shared_on(void);

/* Panfrost exports a BO to mark it as shared: from then on it neither goes
 * back to the BO cache nor is swapped for a fresh one when it is mapped for
 * writing. On maliwddm a shared resource travels through the runtime, not
 * through an fd, so the export of such a BO only has to succeed: the fd is
 * a placeholder the caller closes. Everything else is still unsupported. */
int
drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime_fd)
{
   unsigned dev = 0;

   (void)flags;
   /* MALIKM_FAKE_SHARED=1 (CI): every BO of the emulated G610 exports,
    * so Panthor's implicit-sync calls on shared BOs run without WDDM. */
   if (prime_fd && ((wddm_on() && wddm_bo_is_resource(fd, handle, &dev)) ||
                    (fake_on() && fake_shared_on() && pt_on(fd)))) {
      int p = prime_fd_new(dev);
      if (p >= 0) {
         *prime_fd = p;
         return 0;
      }
   }
   errno = ENOSYS;
   return -ENOSYS;
}

int
drmPrimeFDToHandle(int fd, int prime_fd, uint32_t *handle)
{
   (void)fd; (void)prime_fd; (void)handle;
   errno = ENOSYS;
   return -ENOSYS;
}

/* ---- syncobjs: return conventions as libdrm's ---- */

int
drmSyncobjCreate(int fd, uint32_t flags, uint32_t *handle)
{
   struct drm_syncobj_create c = {.flags = flags};
   int ret = drmIoctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &c);
   if (ret)
      return ret;
   *handle = c.handle;
   return 0;
}

int
drmSyncobjDestroy(int fd, uint32_t handle)
{
   struct drm_syncobj_destroy d = {.handle = handle};
   return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &d);
}

int
drmSyncobjWait(int fd, uint32_t *handles, unsigned num_handles,
               int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
   struct drm_syncobj_wait w = {
      .handles = (uintptr_t)handles,
      .timeout_nsec = timeout_nsec,
      .count_handles = num_handles,
      .flags = flags,
   };
   if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &w) < 0)
      return -errno;
   if (first_signaled)
      *first_signaled = w.first_signaled;
   return 0;
}

int
drmSyncobjReset(int fd, const uint32_t *handles, uint32_t handle_count)
{
   struct drm_syncobj_array a = {.handles = (uintptr_t)handles, .count_handles = handle_count};
   return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_RESET, &a);
}

int
drmSyncobjSignal(int fd, const uint32_t *handles, uint32_t handle_count)
{
   struct drm_syncobj_array a = {.handles = (uintptr_t)handles, .count_handles = handle_count};
   return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_SIGNAL, &a);
}

int
drmSyncobjHandleToFD(int fd, uint32_t handle, int *obj_fd)
{
   (void)fd; (void)handle; (void)obj_fd;
   errno = ENOSYS;
   return -1;
}

int
drmSyncobjFDToHandle(int fd, int obj_fd, uint32_t *handle)
{
   (void)fd; (void)obj_fd; (void)handle;
   errno = ENOSYS;
   return -1;
}

/* Timeline syncobjs: Panthor devices only. */
int
drmSyncobjTimelineWait(int fd, uint32_t *handles, uint64_t *points, unsigned num_handles,
                       int64_t timeout_nsec, unsigned flags, uint32_t *first_signaled)
{
   if (pt_on(fd)) {
      struct drm_syncobj_timeline_wait w = {
         .handles = (uintptr_t)handles,
         .points = (uintptr_t)points,
         .timeout_nsec = timeout_nsec,
         .count_handles = num_handles,
         .flags = flags,
      };
      if (drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &w) < 0)
         return -errno;
      if (first_signaled)
         *first_signaled = w.first_signaled;
      return 0;
   }
   (void)fd; (void)handles; (void)points; (void)num_handles;
   (void)timeout_nsec; (void)flags; (void)first_signaled;
   errno = ENOSYS;
   return -ENOSYS;
}

int
drmSyncobjTransfer(int fd, uint32_t dst_handle, uint64_t dst_point,
                   uint32_t src_handle, uint64_t src_point, uint32_t flags)
{
   if (pt_on(fd)) {
      struct drm_syncobj_transfer t = {
         .src_handle = src_handle,
         .dst_handle = dst_handle,
         .src_point = src_point,
         .dst_point = dst_point,
         .flags = flags,
      };
      return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &t);
   }
   (void)fd; (void)dst_handle; (void)dst_point; (void)src_handle; (void)src_point; (void)flags;
   errno = ENOSYS;
   return -1;
}

int
drmSyncobjTimelineSignal(int fd, const uint32_t *handles, uint64_t *points, uint32_t handle_count)
{
   if (pt_on(fd)) {
      struct drm_syncobj_timeline_array a = {
         .handles = (uintptr_t)handles,
         .points = (uintptr_t)points,
         .count_handles = handle_count,
      };
      return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_SIGNAL, &a);
   }
   (void)fd; (void)handles; (void)points; (void)handle_count;
   errno = ENOSYS;
   return -1;
}

int
drmSyncobjQuery2(int fd, uint32_t *handles, uint64_t *points, uint32_t handle_count,
                 uint32_t flags)
{
   if (pt_on(fd)) {
      struct drm_syncobj_timeline_array a = {
         .handles = (uintptr_t)handles,
         .points = (uintptr_t)points,
         .count_handles = handle_count,
         .flags = flags,
      };
      return drmIoctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &a);
   }
   (void)fd; (void)handles; (void)points; (void)handle_count; (void)flags;
   errno = ENOSYS;
   return -1;
}

/* What the Vulkan runtime asks (vk_drm_syncobj, u_sync_provider): syncobjs
 * yes, timelines no, so it emulates timeline semaphores on binary ones as
 * it does on Linux panfrost. */
int
drmGetCap(int fd, uint64_t capability, uint64_t *value)
{
   /* A Panthor device answers for itself, timelines and KMD VAs included. */
   if (pt_on(fd))
      return pt_get_cap(fd, capability, value);
   switch (capability) {
   case DRM_CAP_SYNCOBJ:
      *value = 1;
      return 0;
   case DRM_CAP_SYNCOBJ_TIMELINE:
      *value = 0;
      return 0;
   default:
      errno = EINVAL;
      return -1;
   }
}

/* ---- the device, as libdrm describes one ----
 * One platform device with a render node, the Mali. The node's name is only
 * a label: nothing opens it (panvk opens the Mali with malikm_open). */

static char drm_node_name[] = "maliwddm";

static drmDevicePtr
drm_device_new(void)
{
   drmDevicePtr d = calloc(1, sizeof(*d) + DRM_NODE_MAX * sizeof(char *) +
                              sizeof(drmPlatformBusInfo));
   if (!d)
      return NULL;
   d->nodes = (char **)(d + 1);
   d->nodes[DRM_NODE_RENDER] = drm_node_name;
   d->available_nodes = 1 << DRM_NODE_RENDER;
   d->bustype = DRM_BUS_PLATFORM;
   d->businfo.platform = (drmPlatformBusInfoPtr)(d->nodes + DRM_NODE_MAX);
   strcpy(d->businfo.platform->fullname, "/rk3576/gpu@27800000");
   return d;
}

int
drmGetDevice2(int fd, uint32_t flags, drmDevicePtr *device)
{
   (void)fd; (void)flags;
   *device = drm_device_new();
   return *device ? 0 : -ENOMEM;
}

int
drmGetDevices2(uint32_t flags, drmDevicePtr devices[], int max_devices)
{
   (void)flags;
   if (!devices || max_devices < 1)
      return 1;
   devices[0] = drm_device_new();
   return devices[0] ? 1 : -ENOMEM;
}

void
drmFreeDevice(drmDevicePtr *device)
{
   if (device) {
      free(*device);
      *device = NULL;
   }
}

void
drmFreeDevices(drmDevicePtr devices[], int count)
{
   for (int i = 0; devices && i < count; i++)
      drmFreeDevice(&devices[i]);
}

/* ---- sync files ----
 * Panfrost snapshots a syncobj's fence by exporting it to a sync file and
 * importing that into a new syncobj. Here the snapshot is the fence's
 * sequence number, filed under a placeholder fd that close() can take. An fd
 * this table does not know (a dup, say) imports as "everything so far". */

#define SYNC_FDS 4096
static uint64_t sync_seq[SYNC_FDS];        /* seq + 1; 0 = unknown */
static uint8_t prime_fds[SYNC_FDS];        /* 1: an fd drmPrimeHandleToFD gave out (malikm_panthor.c) */
static uint8_t prime_dev[SYNC_FDS];        /* its BO's device (wdevs index) */
static uint8_t sync_dev[SYNC_FDS];         /* a sync file's device, for the poll hook */
static SRWLOCK sync_lock = SRWLOCK_INIT;

int
drmSyncobjExportSyncFile(int fd, uint32_t handle, int *sync_file_fd)
{
   struct {
      MALIKM_DRM_HEADER h;
      MALIKM_SYNCOBJ_SEQ s;
   } m = {{MALIKM_NR_SYNCOBJ_EXPORT_SEQ, sizeof(MALIKM_SYNCOBJ_SEQ)}, {handle}};

   if (call(fd, IOCTL_MALIKM_DRM, &m, sizeof(m)))
      return -1;
   int sfd = placeholder_fd();
   if (sfd < 0)
      return -1;
   AcquireSRWLockExclusive(&sync_lock);
   if (sfd < SYNC_FDS) {
      sync_seq[sfd] = m.s.Seq + 1;
      prime_fds[sfd] = 0;      /* the number may have been a dma-buf's */
      sync_dev[sfd] = 0;
   }
   ReleaseSRWLockExclusive(&sync_lock);
   *sync_file_fd = sfd;
   return 0;
}

int
drmSyncobjImportSyncFile(int fd, uint32_t handle, int sync_file_fd)
{
   struct {
      MALIKM_DRM_HEADER h;
      MALIKM_SYNCOBJ_SEQ s;
   } m = {{MALIKM_NR_SYNCOBJ_IMPORT_SEQ, sizeof(MALIKM_SYNCOBJ_SEQ)}, {handle, 0, MALIKM_SEQ_LATEST}};

   AcquireSRWLockShared(&sync_lock);
   if (sync_file_fd >= 0 && sync_file_fd < SYNC_FDS && sync_seq[sync_file_fd] != 0)
      m.s.Seq = sync_seq[sync_file_fd] - 1;
   ReleaseSRWLockShared(&sync_lock);
   return call(fd, IOCTL_MALIKM_DRM, &m, sizeof(m));
}

/* ---- mmap ----
 * munmap has no fd, so remember which device each mapping came from. */

struct mapping {
   void *addr;
   int fd;
};
static struct mapping *maps;
static size_t nmaps, capmaps;
static SRWLOCK map_lock = SRWLOCK_INIT;

void *
mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
   struct {
      MALIKM_DRM_HEADER h;
      MALIKM_MAP m;
   } m = {{0}, {(uint64_t)(uint32_t)off, len, 0}};
   (void)addr; (void)prot; (void)flags;

   if (call(fd, IOCTL_MALIKM_MAP, &m, sizeof(m))) {
      if (trace_on())
         fprintf(stderr, "malikm: mmap fd %d offset 0x%llx len %zu failed\n", fd,
                 (unsigned long long)(uint32_t)off, len);
      return MAP_FAILED;
   }
   void *va = (void *)(uintptr_t)m.m.Address;

   AcquireSRWLockExclusive(&map_lock);
   if (nmaps == capmaps) {
      size_t cap = capmaps ? capmaps * 2 : 256;
      struct mapping *n = realloc(maps, cap * sizeof(*n));
      if (n) {
         maps = n;
         capmaps = cap;
      }
   }
   if (nmaps < capmaps)
      maps[nmaps++] = (struct mapping){va, fd};
   ReleaseSRWLockExclusive(&map_lock);
   return va;
}

int
munmap(void *addr, size_t len)
{
   int fd = -1;
   (void)len;

   AcquireSRWLockExclusive(&map_lock);
   for (size_t i = 0; i < nmaps; i++) {
      if (maps[i].addr == addr) {
         fd = maps[i].fd;
         maps[i] = maps[--nmaps];
         break;
      }
   }
   ReleaseSRWLockExclusive(&map_lock);
   if (fd < 0) {
      errno = EINVAL;
      return -1;
   }

   struct {
      MALIKM_DRM_HEADER h;
      MALIKM_UNMAP u;
   } m = {{0}, {(uint64_t)(uintptr_t)addr}};
   return call(fd, IOCTL_MALIKM_UNMAP, &m, sizeof(m));
}


/* ---- maliwddm ----
 * The Panfrost uAPI over the WDDM driver (drivers/maliwddm), through the
 * D3DKMT system calls in win32u (WinPE's gdi32 forwards its D3DKMT exports
 * to dxcore, which WinPE lacks). One D3DKMT device and context per process.
 *
 *   CREATE_BO      CreateAllocation (MW_ALLOCATION_INFO); its fixed GPU
 *                  address from MW_ESCAPE_ALLOC_INFO
 *   mmap           a Lock held until GEM_CLOSE
 *   SUBMIT         one MW_CMD_JOB through Render, the BOs as the allocation
 *                  list (the KMD patches each, which makes VidMm map them)
 *   WAIT_BO, syncobj waits
 *                  WaitForIdle: the KMD runs one queue in order, so
 *                  everything submitted before the wait is done after it
 *   GET_PARAM      MW_ESCAPE_GPU_INFO
 */

typedef NTSTATUS (APIENTRY *KMT_FN)(void *);
static KMT_FN kmt_resolve(const char *name);
static void cb_begin(const char *name, unsigned a);
static long cb_end(const char *name, long hr, unsigned a, unsigned b);
static struct {
   KMT_FN CreateDevice, DestroyDevice, CreateContext, CreateAllocation, DestroyAllocation,
          Lock, Unlock, Render, Escape, EnumAdapters2, WaitForIdle;
   /* WDDM 2.x residency; optional, used only when the KMD asks for it */
   KMT_FN CreatePagingQueue, MakeResident;
   /* A CPU event per submission (optional): see w_render_inner */
   KMT_FN SignalSynchronizationObject2;
   KMT_FN CloseAdapter;         /* optional */
   KMT_FN QueryResourceInfo, OpenResource;      /* optional: malikm_shared_open */
   KMT_FN QueryVideoMemoryInfo;                 /* optional: malikm_memory_info */
} kmt;

struct wbo {
   D3DKMT_HANDLE h;
   uint64_t size, va;
   void *cpu;
   uint64_t listed;     /* submit that last put it in the allocation list */
   uint64_t used;       /* wseq of the last submission that named it; 0 none */
   /* The allocation of a runtime resource (a shared resource, created here
    * or opened from another process): the runtime resource and the runtime
    * device it belongs to. Such an allocation is given back through the
    * resource (malikm_shared_destroy), never by handle at GEM_CLOSE. */
   void *rt_resource;
   HANDLE rt_device;
   /* Given back already, while Panfrost still holds the BO: kept out of
    * every allocation list until its GEM_CLOSE. */
   int released;
   /* A primary Panfrost renders into (malikm_primary_begin_create). Listed
    * only in the submissions that name it: a job that does not draw to a
    * primary has no business holding a reference on one the display is
    * flipping to or from. */
   int primary;
   /* The BO of a decoder output texture (malikm_vdec_mark): exportable, so
    * that Panfrost keeps this BO for the texture and does not cache it. */
   int vdec;
   /* Opened from another process (a surface the compositor reads). */
   int opened;
   /* The surface a window's blt present is copied into and maliwddm blts
    * from (malikm_present_begin_create): exportable, like vdec, so that
    * Panfrost marks it shared and neither caches nor replaces its BO. */
   int present;
   /* A lost device's (wdev.lost): 1, the BO is memory of this process and
    * h names no allocation; 2, the allocation could not be locked any more
    * and only cpu is. */
   int dummy;
   /* VidMm was asked to keep it resident and did (w_make_resident). */
   int resident;
   uint64_t held;       /* the held renders (whold.gen) that name it */
   /* What Panfrost has it for: MW_UMDMEM_*, by the label it gave it. */
   uint8_t labelled, kind;
   /* A Direct3D texture of this process opened on a Vulkan device
    * (malikm_shared_open): the kernel's resource, closed at GEM_CLOSE. The
    * allocation is the Direct3D device's. */
   D3DKMT_HANDLE kmt_resource;
};
static struct wbo *wbo;
static uint32_t wbo_cap;

/*
 * The last submissions of each device, for the log when the runtime removes
 * a device (malikm_note_removed, from RelocateDeviceFuncs): a removal that
 * no failed callback announced (DWM, 2026-11-23) leaves at least what was
 * submitted just before it. Under wddm_lock.
 */
#define SUBMIT_NOTES 8
#define SUBMIT_NOTE_SHARED 4
static struct submit_note {
   HANDLE device;
   DWORD tick;
   unsigned slot, named, listed, shared_named;
   long status;
   D3DKMT_HANDLE shared[SUBMIT_NOTE_SHARED];
} submit_notes[SUBMIT_NOTES];
static unsigned submit_note_next;
static D3DKMT_HANDLE submit_note_shared[SUBMIT_NOTE_SHARED];
static HANDLE ddi_device_for_notes(void);

static void
submit_note(unsigned slot, unsigned named, unsigned listed, unsigned shared_named, long status)
{
   struct submit_note *n = &submit_notes[submit_note_next++ % SUBMIT_NOTES];

   n->device = ddi_device_for_notes();
   n->tick = GetTickCount();
   n->slot = slot;
   n->named = named;
   n->listed = listed;
   n->shared_named = shared_named;
   n->status = status;
   memcpy(n->shared, submit_note_shared, sizeof(n->shared));
   memset(submit_note_shared, 0, sizeof(submit_note_shared));
}
static D3DKMT_HANDLE wadapter, wdevice, wcontext;
static void *wcmd;
static UINT wcmd_size;
static D3DDDI_ALLOCATIONLIST *walloc;
static UINT walloc_size;
static D3DDDI_PATCHLOCATIONLIST *wpatch;
static UINT wpatch_size;
static MW_ESCAPE_GPU_INFO_DATA wgpu;
static LUID wluid;              /* the adapter's, for Vulkan's deviceLUID */
static uint64_t wseq;
static int wddm = -1;
static SRWLOCK wddm_lock = SRWLOCK_INIT;

/* wddm_lock, timed: a long wait here is another thread's wait for the GPU
 * or the runtime, made inside the lock. */
/* This thread holds wddm_lock. The runtime can call back into the UMD from
 * inside a runtime callback this shim makes under the lock (it moved DWM's
 * function table, RelocateDeviceFuncs, 2026-11-24), and an SRW lock taken
 * again on the same thread never returns: malikm_note_removed looks here. */
static __declspec(thread) int wddm_held;

static void
wlock(const char *who)
{
   uint64_t slow_t0 = mali_slow_now();
   AcquireSRWLockExclusive(&wddm_lock);
   wddm_held = 1;
   MALI_SLOW(slow_t0, "shim-lock", "waited for it in %s", who);
}

static void
wunlock(void)
{
   wddm_held = 0;
   ReleaseSRWLockExclusive(&wddm_lock);
}

/* Inside a hardware UMD (maliumd.dll, d3d10umd), the runtime's device and
 * its kernel callbacks replace the D3DKMT calls: the buffers then are the
 * runtime device's allocations, which Present needs. malikm_bind_d3dddi()
 * switches over before the device's screen is created. */
static struct {
   int on;
   HANDLE adapter, device, context;
   D3DDDI_DEVICECALLBACKS cb;
   const DXGI_DDI_BASE_CALLBACKS *dxgi;
   /* The surface DXGI presents from: X8R8G8B8, linear, its size told to the
    * KMD at creation, kept locked. */
   D3DKMT_HANDLE present;
   void *present_cpu;
   unsigned present_w, present_h;
   HANDLE last_event;          /* signalled when the last submission is done */
   /* The newest submission has no event (the signal callback failed), so
    * last_event is older than it and waiting on it alone would return
    * early. wddm_idle() polls the KMD's fences instead while this is set. */
   int last_unsignalled;
} ddi;

static HANDLE
ddi_device_for_notes(void)
{
   return ddi.device;
}

/* Which submissions are done, so that "is this BO busy" can be answered for
 * the BO that was asked about.
 *
 * The first shim waited for everything the device had submitted, whatever
 * the timeout: up to 95 ms for a 64 KB BO out of Panfrost's cache. The
 * second kept the timeout but still answered for the whole queue, so with
 * anything at all outstanding every BO was busy; Panfrost then makes a new
 * BO in place of the cached one, and dwm.exe went from 422 allocations in
 * ten minutes to 105833 in fourteen, each cache eviction costing about
 * 40 ms (TaishanPi 3M, 2026-11-14).
 *
 * Each submission's completion event is kept here, in order, with its wseq.
 * A context's submissions complete in order, so the newest event that is
 * signalled says every submission up to its number is done. A BO is busy
 * while the last submission that named it is newer than that. */
#define WRING 64
static struct wring {
   uint64_t seq[WRING];
   HANDLE ev[WRING];
   uint32_t n;
   uint64_t done;
} wring;

/* For MW_ESCAPE_UMDMEM (wumd_mem), of the whole process. */
static struct {
   uint32_t closed, freed, free_fails, pending_max, ring_full, no_room;
} wmem;

static void
wring_free(void)
{
   for (uint32_t i = 0; i < wring.n; i++)
      CloseHandle(wring.ev[i]);
   memset(&wring, 0, sizeof(wring));
}

/* The submission numbered seq has this event. */
static void
wring_push(uint64_t seq, HANDLE ev)
{
   HANDLE dup = NULL;
   if (!ev || !DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &dup, 0, FALSE,
                               DUPLICATE_SAME_ACCESS))
      return;
   if (wring.n == WRING) {
      /* Full: one in the middle goes, where that leaves the smallest gap;
       * never the oldest or the newest. A submission whose event is gone is
       * found done with the next one kept. The oldest went here until
       * 2026-12-25: with more than WRING submissions on the GPU and new ones
       * coming, every event was dropped before it was signalled. Nothing was
       * seen done any more, every buffer in Panfrost's cache stayed busy and
       * each batch made new ones. */
      uint32_t at = 1;
      wmem.ring_full++;
      for (uint32_t i = 2; i < WRING - 1; i++)
         if (wring.seq[i + 1] - wring.seq[i - 1] < wring.seq[at + 1] - wring.seq[at - 1])
            at = i;
      CloseHandle(wring.ev[at]);
      memmove(&wring.seq[at], &wring.seq[at + 1], (WRING - 1 - at) * sizeof(wring.seq[0]));
      memmove(&wring.ev[at], &wring.ev[at + 1], (WRING - 1 - at) * sizeof(wring.ev[0]));
      wring.n--;
   }
   wring.seq[wring.n] = seq;
   wring.ev[wring.n] = dup;
   wring.n++;
}

/* Move "done" up to the newest signalled event; no waiting. */
static void
wring_poll(void)
{
   for (uint32_t i = wring.n; i-- > 0;) {
      if (WaitForSingleObject(wring.ev[i], 0) != WAIT_OBJECT_0)
         continue;
      wring.done = wring.seq[i];
      for (uint32_t k = 0; k <= i; k++)
         CloseHandle(wring.ev[k]);
      memmove(&wring.seq[0], &wring.seq[i + 1], (wring.n - i - 1) * sizeof(wring.seq[0]));
      memmove(&wring.ev[0], &wring.ev[i + 1], (wring.n - i - 1) * sizeof(wring.ev[0]));
      wring.n -= i + 1;
      return;
   }
}

/* Is submission seq done? Two system calls at most: Panfrost asks for each
 * buffer it might use again, and wring_poll asks for up to WRING events. The
 * newest one too: a reset may have thrown the older ones away. */
static HANDLE wring_event_for(uint64_t seq);
static int
wring_done(uint64_t seq)
{
   HANDLE ev;

   if (seq <= wring.done)
      return 1;
   ev = wring_event_for(seq);
   if (!ev)
      return 0;
   if (WaitForSingleObject(ev, 0) != WAIT_OBJECT_0 &&
       (ev == wring.ev[wring.n - 1] || WaitForSingleObject(wring.ev[wring.n - 1], 0) != WAIT_OBJECT_0))
      return 0;
   wring_poll();
   return seq <= wring.done;
}

/* The event to wait on for the submission numbered seq: its own, or the
 * next newer one there is. NULL if none is kept. */
static HANDLE
wring_event_for(uint64_t seq)
{
   for (uint32_t i = 0; i < wring.n; i++)
      if (wring.seq[i] >= seq)
         return wring.ev[i];
   return NULL;
}

/* Allocations whose BO is closed but which a job submitted earlier may
 * still use. Linux's panfrost keeps a BO alive until its jobs are done,
 * and Mesa's BO cache relies on that: it closes buffers without waiting.
 * Destroying the allocation at GEM_CLOSE let VidMm unmap pages under a
 * running job (PE runs 18 on: two job faults per present.exe, a read
 * translation fault, 0x4002c3, every time at the same VA). They are
 * destroyed after the next wait for idle instead, or, when there are
 * WDEAD_FLUSH of them or WDEAD_BYTES, those that no submission can use any
 * more (wdead_trim). By number alone 63 closed surfaces of 1280x1440 were
 * 480 MB of the segment's 1024 that nobody could use. */
static struct wdead {
   D3DKMT_HANDLE h;
   uint64_t seq;                /* the newest submission when it was closed */
   uint64_t size;
} *wdead;
static uint32_t wdead_n, wdead_cap;
static uint64_t wdead_bytes;
#define WDEAD_FLUSH 64
#define WDEAD_BYTES (32ull << 20)
#define WDEAD_BYTES_WAIT (128ull << 20)

/*
 * One of these per runtime device.
 *
 * Everything above (the BO table, the command buffer, the runtime's device
 * and callbacks, the deferred destroys) was one set per process, rebound by
 * each CreateDevice. dwm.exe and LogonUI.exe have one device and never
 * noticed. explorer.exe makes a device per window and more (five in 17 s),
 * shares surfaces between them and destroys them: BOs allocated on one
 * device were then rendered through another's context, and its log filled
 * with "panfrost_batch_submit failed: 5".
 *
 * The code below still works on that one set of variables. Each entry point
 * takes wddm_lock and then makes the device the call is for the current
 * one: the variables are saved into the device that was current and loaded
 * from the one that becomes current. Device 0 is the process's own (the
 * D3DKMT path, with no runtime).
 *
 * Which device a DRM call is for is told by its fd. Each device's Panfrost
 * screen holds a duplicate of the placeholder fd, made while the screen is
 * created; so an fd first seen on a thread that is inside CreateDevice,
 * between malikm_bind_d3dddi and malikm_bind_done, belongs to that device.
 */
struct wstate {
   struct wbo *wbo;
   uint32_t wbo_cap;
   D3DKMT_HANDLE wdevice, wcontext;
   void *wcmd;
   UINT wcmd_size;
   D3DDDI_ALLOCATIONLIST *walloc;
   UINT walloc_size;
   D3DDDI_PATCHLOCATIONLIST *wpatch;
   UINT wpatch_size;
   uint64_t wseq;
   struct wdead *wdead;
   uint32_t wdead_n, wdead_cap;
   uint64_t wdead_bytes;
   /* a copy of ddi */
   int on;
   HANDLE adapter, device, context;
   D3DDDI_DEVICECALLBACKS cb;
   const DXGI_DDI_BASE_CALLBACKS *dxgi;
   D3DKMT_HANDLE present;
   void *present_cpu;
   unsigned present_w, present_h;
   HANDLE last_event;
   int last_unsignalled;
   struct wring ring;
};

#define WDEV_MAX 64
#define WDEV_FDS 8
static struct wdev {
   int used;
   HANDLE rt_device;            /* the runtime's device handle; NULL for 0 */
   int fds[WDEV_FDS];
   int nfds;
   struct wstate st;
   /* WDDM 2.x: the device's paging queue for MakeResident (w_make_resident);
    * rq_state 0 not made yet, 1 made, -1 could not be made */
   D3DKMT_HANDLE rq;
   volatile UINT64 *rq_fence;
   int rq_state;
   /* The device is gone: w_probe_lost, below. */
   int lost;
   /* The runtime moved the function table (malikm_note_removed), which it
    * does when it removes a device: ask before the next call. */
   int suspect;
   uint32_t unresident;         /* buffers of it that are not known to be resident */
} wdevs[WDEV_MAX] = {{1}};
static struct wdev *wactive = &wdevs[0];
static __declspec(thread) struct wdev *wbinding;

static void
wsave(struct wstate *s)
{
   s->wbo = wbo; s->wbo_cap = wbo_cap;
   s->wdevice = wdevice; s->wcontext = wcontext;
   s->wcmd = wcmd; s->wcmd_size = wcmd_size;
   s->walloc = walloc; s->walloc_size = walloc_size;
   s->wpatch = wpatch; s->wpatch_size = wpatch_size;
   s->wseq = wseq;
   s->wdead = wdead; s->wdead_n = wdead_n; s->wdead_cap = wdead_cap;
   s->wdead_bytes = wdead_bytes;
   s->on = ddi.on; s->adapter = ddi.adapter; s->device = ddi.device; s->context = ddi.context;
   s->cb = ddi.cb; s->dxgi = ddi.dxgi;
   s->present = ddi.present; s->present_cpu = ddi.present_cpu;
   s->present_w = ddi.present_w; s->present_h = ddi.present_h;
   s->last_event = ddi.last_event; s->last_unsignalled = ddi.last_unsignalled;
   s->ring = wring;
}

static void
wload(const struct wstate *s)
{
   wbo = s->wbo; wbo_cap = s->wbo_cap;
   wdevice = s->wdevice; wcontext = s->wcontext;
   wcmd = s->wcmd; wcmd_size = s->wcmd_size;
   walloc = s->walloc; walloc_size = s->walloc_size;
   wpatch = s->wpatch; wpatch_size = s->wpatch_size;
   wseq = s->wseq;
   wdead = s->wdead; wdead_n = s->wdead_n; wdead_cap = s->wdead_cap;
   wdead_bytes = s->wdead_bytes;
   ddi.on = s->on; ddi.adapter = s->adapter; ddi.device = s->device; ddi.context = s->context;
   ddi.cb = s->cb; ddi.dxgi = s->dxgi;
   ddi.present = s->present; ddi.present_cpu = s->present_cpu;
   ddi.present_w = s->present_w; ddi.present_h = s->present_h;
   ddi.last_event = s->last_event; ddi.last_unsignalled = s->last_unsignalled;
   wring = s->ring;
}

/* How far each device's submissions are known done (s_done). It outlives the
 * device: the next one in its place counts on from there (wdev_forget). */
static uint64_t sdone[WDEV_MAX];

/* Under wddm_lock. A chain kept for merging (wmerge) stays with its device,
 * and so do held batches (whold). */
static void wmerge_flush(void);
static void wmerge_drop(void);
static int whold_flush(unsigned why);

static void
wselect(struct wdev *d)
{
   if (d == wactive)
      return;
   wsave(&wactive->st);
   wload(&d->st);
   wactive = d;
}

/* Syncobjs that keep their state, when the Vulkan driver asks for them
 * (malikm_syncobj_state); at the end of this file. It is also how the shim
 * knows a Vulkan program. */
static int sstate;
/* malikm_wait_exact(): a wait for a submission is for that one. */
static int wexact;
static int s_done(int w, uint64_t seq);
static int s_wait_seq(int w, unsigned dev, uint64_t seq, ULONGLONG end, int infinite);

/*
 * malikm_wait_exact on the Mali-G52 (Panfrost's uAPI), for an OpenGL program:
 * which submission a syncobj stands for. Without it a syncobj is a number
 * and a wait is for everything. Only the newest are kept; one that is not
 * here is waited for as before, so a lost entry costs time, nothing else.
 * Under wddm_lock.
 */
#define WSYNCS 64
static struct {
   uint32_t handle;             /* 0: free */
   uint8_t dev;
   uint64_t seq;
} wsyncs[WSYNCS];

/* Waits can be for one submission here: malikm_wait_exact was called, the
 * device is the process's own, and its submissions have their events (without
 * them "done" could be said too early, w_render_inner). */
static int
wexact_jm(void)
{
   return wexact && !ddi.on && ddi.last_event && !ddi.last_unsignalled;
}

static int
wsync_find(uint32_t handle)
{
   for (int i = 0; i < WSYNCS && handle; i++)
      if (wsyncs[i].handle == handle)
         return i;
   return -1;
}

/* handle stands for submission seq of the current device; 0: it is gone. */
static void
wsync_set(uint32_t handle, uint64_t seq)
{
   static unsigned next;
   int i = wsync_find(handle);

   if (!wexact || ddi.on || !handle || (i < 0 && !seq))
      return;
   if (i < 0)
      i = (int)(next++ % WSYNCS);
   wsyncs[i].handle = seq ? handle : 0;
   wsyncs[i].dev = (uint8_t)(wactive - wdevs);
   wsyncs[i].seq = seq;
}

/* Milliseconds of GetTickCount64 at which a wait of ns from now is over. */
static ULONGLONG
wexact_end(int64_t ns)
{
   return GetTickCount64() +
      (ns == MALIKM_TIMEOUT_INFINITE || ns <= 0 ? 0 : (ULONGLONG)((ns + 999999) / 1000000));
}

/* The device a DRM call on this fd is for. Under wddm_lock. */
static void
wselect_fd(int fd)
{
   struct wdev *d = wbinding, *found = NULL;

   for (int i = 0; i < WDEV_MAX && !found; i++)
      for (int k = 0; wdevs[i].used && k < wdevs[i].nfds; k++)
         if (wdevs[i].fds[k] == fd)
            found = &wdevs[i];
   if (d && d->used && found != d) {
      /* Inside this device's CreateDevice: the fd is its screen's. A device
       * that had the number before has closed it. */
      if (found) {
         for (int k = 0; k < found->nfds; k++)
            if (found->fds[k] == fd)
               found->fds[k--] = found->fds[--found->nfds];
      }
      if (d->nfds < WDEV_FDS)
         d->fds[d->nfds++] = fd;
      found = d;
   }
   if (!found) {
      static volatile LONG said = 0;
      found = &wdevs[0];
      /* In a Vulkan program it is the physical device's. */
      if (ddi.on || (wactive != found && !sstate)) {
         if (InterlockedIncrement(&said) <= 20)
            DebugPrintf("shim: fd %d belongs to no runtime device\n", fd);
      }
   }
   wselect(found);
}

/* The device with this runtime handle; 0 if there is none. Under wddm_lock. */
static int
wselect_rt(void *hRTDevice)
{
   for (int i = 1; i < WDEV_MAX; i++) {
      if (wdevs[i].used && wdevs[i].rt_device == (HANDLE)hRTDevice) {
         wselect(&wdevs[i]);
         /* The runtime's own calls (presents, primaries, shared surfaces)
          * come after every chain this device has: a kept one goes now. */
         wmerge_flush();
         (void)whold_flush(MW_UMD_WHY_RUNTIME);
         return 1;
      }
   }
   return 0;
}

/* The statuses (NTSTATUS or HRESULT) that say a device is gone for good. */
static int
status_is_removed(long st)
{
   switch ((uint32_t)st) {
   case 0x88760870u:            /* D3DDDIERR_DEVICEREMOVED */
   case 0x887A0005u:            /* DXGI_ERROR_DEVICE_REMOVED */
   case 0xC00002B6u:            /* STATUS_DEVICE_REMOVED */
      return 1;
   default:
      return 0;
   }
}

static KMT_FN
kmt_resolve(const char *name)
{
   char nt[96];
   HMODULE w = LoadLibraryA("win32u.dll"), g = LoadLibraryA("gdi32.dll");
   FARPROC f = NULL;

   snprintf(nt, sizeof(nt), "NtGdiDdDDI%s", name);
   if (w)
      f = GetProcAddress(w, nt);
   if (!f && g) {
      snprintf(nt, sizeof(nt), "D3DKMT%s", name);
      f = GetProcAddress(g, nt);
   }
   return (KMT_FN)(void *)f;
}

static NTSTATUS
kmt_escape(D3DKMT_HANDLE device, void *data, UINT size)
{
   D3DKMT_ESCAPE e = {0};
   e.hAdapter = wadapter;
   e.hDevice = device;
   e.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
   e.pPrivateDriverData = data;
   e.PrivateDriverDataSize = size;
   return kmt.Escape(&e);
}

static int
wddm_on(void)
{
   return wddm > 0;
}

/*
 * Device 0, the process's own on the D3DKMT path (OpenGL, Vulkan, OpenCL):
 * -1 not tried yet, 1 it is there, 0 it is not. Kept apart from "wddm",
 * which says that some device of this process is on maliwddm: a runtime
 * device sets that and none of the kmt.* functions. Before the two were told
 * apart, a call that belonged to no runtime device went to device 0 and
 * jumped to address 0 (dwm.exe making its device again while the adapter was
 * stopping: the bind failed, the screen was created all the same).
 */
static int wdev0 = -1;
/* How long wddm_init waits for an adapter that is not there: 0 unless the
 * caller knows that there is one (malikm_expect_adapter). */
static unsigned wexpect_ms;
#define WRESTART_MS 3000        /* an adapter that is there, but not ready */

/* The front end was loaded because a maliwddm adapter exists (the OpenGL
 * ICD: opengl32.dll asked the adapter for its name). One that does not
 * answer is being restarted: wait for it this long. */
void
malikm_expect_adapter(unsigned ms)
{
   wexpect_ms = ms;
}

/* A kernel device on wadapter and its context, as the current device's.
 * NULL, or what failed, with its status. */
static const char *
wdev_kernel(const MW_ESCAPE_GPU_INFO_DATA *g, NTSTATUS *st)
{
   D3DKMT_CREATEDEVICE dev = {0};
   D3DKMT_CREATECONTEXT ctx = {0};

   dev.hAdapter = wadapter;
   *st = kmt.CreateDevice(&dev);
   if (*st < 0)
      return "CreateDevice";
   ctx.hDevice = dev.hDevice;
   ctx.NodeOrdinal = MwGpuInfoNode(g);
   ctx.EngineAffinity = 1;
   ctx.ClientHint = D3DKMT_CLIENTHINT_DX10;
   *st = kmt.CreateContext(&ctx);
   if (*st < 0) {
      D3DKMT_DESTROYDEVICE dd = {0};
      dd.hDevice = dev.hDevice;
      if (kmt.DestroyDevice)
         kmt.DestroyDevice(&dd);
      return "CreateContext";
   }
   wgpu = *g;
   wdevice = dev.hDevice;
   wcontext = ctx.hContext;
   wcmd = ctx.pCommandBuffer;
   wcmd_size = ctx.CommandBufferSize;
   walloc = ctx.pAllocationList;
   walloc_size = ctx.AllocationListSize;
   wpatch = ctx.pPatchLocationList;
   wpatch_size = ctx.PatchLocationListSize;
   return NULL;
}

/* One look at the adapters. 0: the current device is up on ours. 1: no
 * maliwddm adapter. 2: there is one, and it is not ready, or went away just
 * now. */
static int
wdev0_try(int say)
{
   D3DKMT_ADAPTERINFO *info = NULL;
   D3DKMT_ENUMADAPTERS2 en = {0};
   ULONG cap = 16;
   NTSTATUS st;
   int ret = 1;

   for (int tries = 0; ; tries++) {
      free(info);
      info = calloc(cap, sizeof(*info));
      if (!info)
         return 1;
      memset(&en, 0, sizeof(en));
      en.NumAdapters = cap;
      en.pAdapters = info;
      st = kmt.EnumAdapters2(&en);
      if (st >= 0)
         break;
      if (say)
         DebugPrintf("maliwddm: EnumAdapters2 0x%08lx (room for %lu)\n", (unsigned long)st,
                     (unsigned long)cap);
      if (tries == 3) {
         free(info);
         return 1;
      }
      cap *= 2;
   }
   for (ULONG i = 0; i < en.NumAdapters; i++) {
      MW_ESCAPE_GPU_INFO_DATA g = {0};
      const char *step = NULL;

      if (ret == 0) {
         /* Not needed. */
         D3DKMT_CLOSEADAPTER ca = {info[i].hAdapter};
         if (kmt.CloseAdapter)
            kmt.CloseAdapter(&ca);
         continue;
      }
      g.Code = MW_ESCAPE_GPU_INFO;
      wadapter = info[i].hAdapter;
      st = kmt_escape(0, &g, sizeof(g));
      if (st >= 0 && g.Count != 0 && g.Valid == 0) {
         step = "the GPU is not up";
      } else if (st >= 0 && g.Count != 0) {
         step = wdev_kernel(&g, &st);
         if (!step) {
            wluid = info[i].AdapterLuid;
            ret = 0;
            continue;
         }
      } else if (status_is_removed(st)) {
         step = "MW_ESCAPE_GPU_INFO";
      }
      if (step)
         ret = 2;
      if (say)
         DebugPrintf("maliwddm: adapter %lu of %lu (0x%x): %s 0x%08lx\n", (unsigned long)i + 1,
                     (unsigned long)en.NumAdapters, (unsigned)wadapter,
                     step ? step : "not this driver's,", (unsigned long)st);
      {
         D3DKMT_CLOSEADAPTER ca = {wadapter};
         if (kmt.CloseAdapter)
            kmt.CloseAdapter(&ca);
      }
      wadapter = 0;
   }
   free(info);
   return ret;
}

static void wdev0_drop(void);
static unsigned wbo_live(void);

/* The adapter that answers MW_ESCAPE_GPU_INFO, with a device and a context
 * on it for the current device: 0. */
static int
wdev_find(void)
{
   ULONGLONG t0 = GetTickCount64();
   int r;

   /* An adapter that was just disabled and enabled, or updated: its driver
    * answers before the GPU is up, or the old one is still in the list. The
    * first look then failed, and the program went without the Mali until
    * it was started again. */
   for (int n = 0; ; n++) {
      unsigned limit;
      r = wdev0_try(n == 0);
      if (r == 0)
         break;
      limit = r == 2 && wexpect_ms < WRESTART_MS ? WRESTART_MS : wexpect_ms;
      if (GetTickCount64() - t0 >= limit) {
         DebugPrintf("maliwddm: no device on it after %lu ms: %s\n",
                     (unsigned long)(GetTickCount64() - t0),
                     r == 2 ? "the adapter does not come up" : "no such adapter");
         return -1;
      }
      Sleep(50);
   }
   if (GetTickCount64() - t0 >= 50)
      DebugPrintf("maliwddm: the adapter was ready after %lu ms\n",
                  (unsigned long)(GetTickCount64() - t0));
   return 0;
}

/* Find the adapter that answers MW_ESCAPE_GPU_INFO, open a device and a
 * context on it. 0 on success. A failure is not kept: a program that tries
 * again gets another look. Under wddm_lock, with device 0 current. */
static int
wdev0_init(void)
{
   const char *off = getenv("MALIKM_WDDM");

   /* A lost one stays lost while anything of it is in use. Vulkan's holds
    * nothing (malikm_open_device): it is made again. */
   if (wdev0 == 1 && wdevs[0].lost && sstate && !wbo_live())
      wdev0_drop();
   if (wdev0 == 1)
      return wdevs[0].lost ? -1 : 0;
   wdev0 = 0;
   if (off && *off == '0')
      return -1;

#define R(n) kmt.n = kmt_resolve(#n)
   R(CreateDevice); R(DestroyDevice); R(CreateContext); R(CreateAllocation); R(DestroyAllocation);
   R(Lock); R(Unlock); R(Render); R(Escape); R(EnumAdapters2); R(WaitForIdle);
   R(CreatePagingQueue); R(MakeResident); R(SignalSynchronizationObject2); R(CloseAdapter);
   R(QueryResourceInfo); R(OpenResource); R(QueryVideoMemoryInfo);
#undef R
   if (!kmt.CreateDevice || !kmt.CreateContext || !kmt.CreateAllocation || !kmt.DestroyAllocation ||
       !kmt.Lock || !kmt.Unlock || !kmt.Render || !kmt.Escape || !kmt.EnumAdapters2 || !kmt.WaitForIdle)
      return -1;

   if (wdev_find())
      return -1;
   wdev0 = 1;
   wddm = 1;
   if (trace_on())
      fprintf(stderr, "malikm-wddm: adapter 0x%x device 0x%x context 0x%x, %u allocation slots\n",
              wadapter, wdevice, wcontext, walloc_size);
   return 0;
}

/* Has this process, or the runtime device being created on this thread, a
 * maliwddm device? Makes device 0 if there is no such runtime device. */
static int
wddm_init(void)
{
   int r = 0;

   wlock(__func__);
   if (!wbinding || !wbinding->used) {
      wselect(&wdevs[0]);
      r = wdev0_init();
   }
   if (wddm < 0)
      wddm = 0;
   wunlock();
   return r;
}

/* ---- the kernel calls, by D3DKMT or by the runtime's callbacks ---- */

/* The last status of a kernel call that failed, as the runtime or the
 * kernel gave it. Under wddm_lock. */
static long wlast_status;

static long
w_note(long st)
{
   if (st < 0)
      wlast_status = st;
   return st;
}

static NTSTATUS
w_escape(void *data, UINT size)
{
   if (ddi.on) {
      D3DDDICB_ESCAPE e = {0};
      e.hDevice = ddi.device;
      e.pPrivateDriverData = data;
      e.PrivateDriverDataSize = size;
      return w_note(ddi.cb.pfnEscapeCb(ddi.adapter, &e)) >= 0 ? 0 : (NTSTATUS)0xC0000001;
   }
   return (NTSTATUS)w_note(kmt_escape(wdevice, data, size));
}

/*
 * A lost device: its adapter was disabled, restarted or updated under it, or
 * the kernel removed it. Every call on it fails from then on, whatever the
 * call. Mesa was not made for that: a failed submission had it make the
 * context again, that failed, and the next draw read buffers which were gone
 * (dwm.exe at every stop of the adapter, csf_emit_tiler_desc).
 *
 * So the kernel is out of it from the first call that fails for this
 * reason. The call is made again and answered here, as all later ones: a
 * new buffer is memory of this process, a submission runs nothing, nothing
 * is waited for. Draws do nothing, no pointer goes stale, and buffers the
 * device had stay mapped until they are closed. The program is told: the
 * frontends ask (malikm_device_lost), the group state says it was reset
 * (GROUP_GET_STATE), and Vulkan's submissions fail.
 *
 * What is refused is what cannot be made up: a runtime resource's
 * allocation, a new screen's questions, a Vulkan queue's group.
 *
 * A failed call alone does not make a device lost: running out of memory
 * is not this. The status says so, or the driver no longer answers
 * MW_ESCAPE_GPU_INFO, which reads no hardware. Under wddm_lock, for the
 * current device.
 */
static volatile LONG wlost_count, wsuspect_count;

static int
w_probe_lost(const char *what)
{
   struct wdev *d = wactive;
   long status = wlast_status;
   int gone = status_is_removed(status);

   if (d->lost)
      return 1;
   for (int i = 0; i < 3 && !gone; i++) {
      MW_ESCAPE_GPU_INFO_DATA g = {0};
      g.Code = MW_ESCAPE_GPU_INFO;
      wlast_status = 0;
      if (w_escape(&g, sizeof(g)) >= 0) {
         wlast_status = status;
         return 0;
      }
      gone = status_is_removed(wlast_status);
      if (!gone)
         Sleep(20);
      gone |= i == 2;
   }
   d->lost = 1;
   InterlockedIncrement(&wlost_count);
   DebugPrintf("lost: device %u (runtime %p) is gone, seen at %s (0x%08lx, then 0x%08lx):"
               " nothing it draws is carried out any more\n", (unsigned)(d - wdevs),
               (void *)ddi.device, what, (unsigned long)status, (unsigned long)wlast_status);
   return 1;
}

static NTSTATUS
w_create(D3DDDI_ALLOCATIONINFO *ai)
{
   if (ddi.on) {
      D3DDDICB_ALLOCATE a = {0};
      a.NumAllocations = 1;
      a.pAllocationInfo = ai;
      return w_note(ddi.cb.pfnAllocateCb(ddi.device, &a)) >= 0 ? 0 : (NTSTATUS)0xC0000017;
   }
   D3DKMT_CREATEALLOCATION ca = {0};
   ca.hDevice = wdevice;
   ca.NumAllocations = 1;
   ca.pAllocationInfo = ai;
   return (NTSTATUS)w_note(kmt.CreateAllocation(&ca));
}

/*
 * WDDM 2.x residency (docs/WDDM2.md 16.10).
 *
 * Under WDDM 1.x VidMm paged in whatever a DMA buffer's allocation list
 * named. Under WDDM 2.x it does not: dxgmms2 10.0.22621.2428
 * (VIDMM_GLOBAL::ReferenceDmaBuffer) fails the render with 0xc0000001,
 * "Failed to reference DMA buffer: Allocation is not requested to be
 * resident", for any allocation no MakeResident has been asked for on the
 * rendering device. That was every render at 2.0 on the board: DxgkDdiRender
 * never ran and nothing was drawn with the GPU.
 *
 * So, when the KMD says it is a WDDM 2.x adapter (MW_ESCAPE_WDDM; a 1.3 KMD
 * refuses the escape and nothing here runs), every buffer this shim makes
 * or opens is made resident on the current device as it is created, through
 * the runtime's pfnMakeResidentCb or D3DKMTMakeResident, with a paging queue
 * per device, and the paging fence is waited for on the CPU. Residency stays
 * until the allocation is destroyed; this shim never evicts.
 */
static int wneeds_residency = -1;
static volatile LONG wres_made, wres_failed;
/* Until this time (GetTickCount64) memory is short: the last MakeResident
 * was over the budget. list_named then lists everything again. */
static ULONGLONG wres_tight;
#define WRES_TIGHT_MS 10000

/* 0; -1 when there is no room (a render that names it, or a job that touches
 * it, will fail); -2 when nothing can be made resident on this device. */
static int
w_make_resident(D3DKMT_HANDLE h)
{
   struct wdev *d = wactive;
   D3DDDI_MAKERESIDENT mr = {0};
   UINT priority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
   NTSTATUS st;

   if (wneeds_residency < 0) {
      MW_ESCAPE_WDDM_DATA w = {0};
      w.Code = MW_ESCAPE_WDDM;
      wneeds_residency = w_escape(&w, sizeof(w)) >= 0 && (w.Needs & MW_WDDM_NEEDS_RESIDENCY);
      DebugPrintf("residency: KMD WDDM 0x%x, needs 0x%x: %s\n", w.WddmVersion, w.Needs,
                  wneeds_residency ? "every buffer is made resident" : "none (WDDM 1.x)");
   }
   if (!wneeds_residency || !h)
      return 0;
   if (d->rq_state == 0) {
      d->rq_state = -1;
      if (ddi.on) {
         D3DDDICB_CREATEPAGINGQUEUE q = {0};
         q.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
         if (ddi.cb.pfnCreatePagingQueueCb && ddi.cb.pfnMakeResidentCb &&
             ddi.cb.pfnCreatePagingQueueCb(ddi.device, &q) >= 0) {
            d->rq = q.hPagingQueue;
            d->rq_fence = (volatile UINT64 *)q.FenceValueCPUVirtualAddress;
            d->rq_state = 1;
         }
      } else if (kmt.CreatePagingQueue && kmt.MakeResident) {
         D3DKMT_CREATEPAGINGQUEUE q = {0};
         q.hDevice = wdevice;
         q.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
         if (kmt.CreatePagingQueue(&q) >= 0) {
            d->rq = q.hPagingQueue;
            d->rq_fence = (volatile UINT64 *)q.FenceValueCPUVirtualAddress;
            d->rq_state = 1;
         }
      }
      DebugPrintf("residency: device %p (runtime %d): paging queue 0x%x %s\n", (void *)ddi.device,
                  ddi.on, (unsigned)d->rq, d->rq_state > 0 ? "made" : "NOT made: renders will fail");
   }
   if (d->rq_state < 0)
      return -2;
   mr.hPagingQueue = d->rq;
   mr.NumAllocations = 1;
   mr.AllocationList = &h;
   mr.PriorityList = &priority;
   if (ddi.on) {
      cb_begin("MakeResident", (unsigned)h);
      HRESULT hr = cb_end("MakeResident", ddi.cb.pfnMakeResidentCb(ddi.device, &mr), (unsigned)h, 0);
      st = hr == E_PENDING ? (NTSTATUS)0x00000103 : (hr >= 0 ? 0 : (NTSTATUS)hr);
   } else {
      st = kmt.MakeResident(&mr);
   }
   if (st < 0 || mr.NumBytesToTrim)
      wres_tight = GetTickCount64() + WRES_TIGHT_MS;
   if (st >= 0 && d->rq_fence && mr.PagingFenceValue) {
      /* STATUS_PENDING: the pages come in through the paging queue. */
      uint64_t t0 = os_time_get_nano();
      while (*d->rq_fence < mr.PagingFenceValue && os_time_get_nano() - t0 < 2000000000ull)
         SwitchToThread();
      if (*d->rq_fence < mr.PagingFenceValue)
         st = (NTSTATUS)0x00000102;     /* STATUS_TIMEOUT */
   }
   if (st < 0 || st == (NTSTATUS)0x00000102) {
      if (InterlockedIncrement(&wres_failed) <= 16)
         DebugPrintf("residency: allocation 0x%x: MakeResident 0x%08lx\n", (unsigned)h, (unsigned long)st);
      return -1;
   }
   InterlockedIncrement(&wres_made);
   return 0;
}

static void
w_destroy(D3DKMT_HANDLE h)
{
   if (ddi.on) {
      D3DDDICB_DEALLOCATE d = {0};
      d.NumAllocations = 1;
      d.HandleList = &h;
      cb_begin("Deallocate", (unsigned)h);
      if (cb_end("Deallocate", ddi.cb.pfnDeallocateCb(ddi.device, &d), (unsigned)h, 0) < 0)
         wmem.free_fails++;
      else
         wmem.freed++;
      return;
   }
   D3DKMT_DESTROYALLOCATION da = {0};
   da.hDevice = wdevice;
   da.phAllocationList = &h;
   da.AllocationCount = 1;
   if (kmt.DestroyAllocation(&da) < 0)
      wmem.free_fails++;
   else
      wmem.freed++;
}

/* Several allocations in one call: what wdead_flush hands back after an
 * idle, up to WDEAD_FLUSH of them. One pfnDeallocateCb for each cost dwm.exe
 * 6.7 ms apiece in dxgkrnl at WDDM 2.0 on the TaishanPi 3M (2026-11-28,
 * slow log: destroy-closed 429 ms for 64, inside a flush when Start
 * closed), and the whole frame waited. A negative answer means none was
 * destroyed, and the caller frees them one by one as before. */
static long
w_destroy_n(const D3DKMT_HANDLE *h, uint32_t n)
{
   if (ddi.on) {
      D3DDDICB_DEALLOCATE d = {0};
      d.NumAllocations = n;
      d.HandleList = h;
      cb_begin("Deallocate", n);
      return cb_end("Deallocate", ddi.cb.pfnDeallocateCb(ddi.device, &d), n, 1);
   }
   D3DKMT_DESTROYALLOCATION da = {0};
   da.hDevice = wdevice;
   da.phAllocationList = h;
   da.AllocationCount = n;
   return kmt.DestroyAllocation(&da) >= 0 ? 0 : -1;
}

/* C:\\mali\\dealloc-one: free closed allocations one call each, as before
 * 2026-11-28. Read once a process. */
static int
dead_batch(void)
{
   static int on = -1;
   if (on < 0) {
      on = GetFileAttributesA("C:\\mali\\dealloc-one") == INVALID_FILE_ATTRIBUTES;
      if (!on)
         DebugPrintf("switch C:\\mali\\dealloc-one: present, closed allocations are freed one call each\n");
   }
   return on;
}

/*
 * The runtime callbacks this shim made last, and the one in flight on each
 * thread. A device the runtime removes (malikm_note_removed) says which
 * callback it was removed in and what the ones before it answered: on
 * 2026-11-27 dwm.exe's device was removed inside a present with no failed
 * callback in the log, because only some of them were checked.
 */
#define CB_RING 48
struct cb_note {
   DWORD tick, tid;
   const char *name;
   long hr;
   unsigned a, b;
   void *device;
};
static struct cb_note cb_ring[CB_RING];
static volatile LONG cb_ring_next;
static __declspec(thread) const char *cb_flight;
static __declspec(thread) unsigned cb_flight_a;
static __declspec(thread) unsigned cb_flight_b;

static void
cb_begin(const char *name, unsigned a)
{
   cb_flight = name;
   cb_flight_a = a;
}

static long
cb_end(const char *name, long hr, unsigned a, unsigned b)
{
   struct cb_note *n = &cb_ring[(ULONG)InterlockedIncrement(&cb_ring_next) % CB_RING];
   n->tick = GetTickCount();
   n->tid = GetCurrentThreadId();
   n->name = name;
   n->hr = hr;
   n->a = a;
   n->b = b;
   n->device = (void *)ddi.device;
   cb_flight = NULL;
   return hr;
}

/* The execution state dxgkrnl keeps for every device of this process, at a
 * removal. The runtime has the kernel handle of its device and this shim
 * does not, so every handle value is tried: D3DKMT handles are an index
 * from bit 6 up and two bits on top, and a value that is no device is
 * refused. 1 active, 2 reset, 3 hung, 4 stopped, 5 out of memory, 6 DMA
 * fault, 7 DMA page fault (D3DKMT_DEVICEEXECUTION_STATE). */
static void
log_device_states(void)
{
   static KMT_FN get;
   unsigned found = 0;

   if (!get)
      get = kmt_resolve("GetDeviceState");
   if (!get)
      return;
   for (unsigned top = 0; top < 4; top++) {
      for (unsigned idx = 1; idx < 4096 && found < 12; idx++) {
         D3DKMT_GETDEVICESTATE st;
         memset(&st, 0, sizeof(st));
         st.hDevice = (D3DKMT_HANDLE)((top << 30) | (idx << 6));
         st.StateType = D3DKMT_DEVICESTATE_EXECUTION;
         if (get(&st) < 0)
            continue;
         found++;
         DebugPrintf("removed:   kernel device 0x%x: execution state %d\n", (unsigned)st.hDevice,
                     (int)st.ExecutionState);
      }
   }
   if (!found)
      DebugPrintf("removed:   no kernel device answered GetDeviceState\n");
}

/* The execution state of the current device (above), or -1 where its kernel
 * handle is not ours to know (the runtime's devices). */
static int
w_device_state(void)
{
   static KMT_FN get;
   D3DKMT_GETDEVICESTATE st;

   if (ddi.on || (!get && !(get = kmt_resolve("GetDeviceState"))))
      return -1;
   memset(&st, 0, sizeof(st));
   st.hDevice = wdevice;
   st.StateType = D3DKMT_DEVICESTATE_EXECUTION;
   return get(&st) < 0 ? -1 : (int)st.ExecutionState;
}

static void *
w_lock(D3DKMT_HANDLE h)
{
   if (ddi.on) {
      D3DDDICB_LOCK l = {0};
      l.hAllocation = h;
      l.Flags.IgnoreSync = 1;
      cb_begin("Lock", (unsigned)h);
      HRESULT lhr = (HRESULT)w_note(cb_end("Lock", ddi.cb.pfnLockCb(ddi.device, &l), (unsigned)h, 0));
      if (lhr < 0) {
         static volatile LONG said = 0;
         if (InterlockedIncrement(&said) <= 64)
            DebugPrintf("ddi-error: pfnLockCb 0x%08lx (allocation 0x%x)\n", (unsigned long)lhr,
                        (unsigned)l.hAllocation);
         return NULL;
      }
      return l.pData;
   }
   D3DKMT_LOCK l = {0};
   l.hDevice = wdevice;
   l.hAllocation = h;
   l.Flags.IgnoreSync = 1;
   return w_note(kmt.Lock(&l)) >= 0 ? l.pData : NULL;
}

static void
w_unlock(D3DKMT_HANDLE h)
{
   if (ddi.on) {
      D3DDDICB_UNLOCK u = {0};
      u.NumAllocations = 1;
      u.phAllocations = &h;
      cb_begin("Unlock", (unsigned)h);
      cb_end("Unlock", ddi.cb.pfnUnlockCb(ddi.device, &u), (unsigned)h, 0);
      return;
   }
   D3DKMT_UNLOCK u = {0};
   u.hDevice = wdevice;
   u.NumAllocations = 1;
   u.phAllocations = &h;
   kmt.Unlock(&u);
}

/* The runtime moved the function table since the last call: is the device
 * gone? It moves it for other reasons too. */
static void
w_ask_suspect(void)
{
   if (!wactive->suspect)
      return;
   wactive->suspect = 0;
   InterlockedDecrement(&wsuspect_count);
   wlast_status = 0;
   (void)w_probe_lost("the runtime's removal");
}

/* Render what is in the command buffer and allocation list; on return the
 * buffers are the new ones the runtime handed back. */
static NTSTATUS
w_render_inner(UINT commandLength, UINT allocations)
{
   if (ddi.on) {
      D3DDDICB_RENDER r = {0};
      r.hContext = ddi.context;
      r.CommandLength = commandLength;
      r.NumAllocations = allocations;
      cb_begin("Render", allocations);
      cb_flight_b = commandLength;
      HRESULT rhr = cb_end("Render", ddi.cb.pfnRenderCb(ddi.device, &r), allocations, commandLength);
      w_note(rhr);
      if (rhr < 0) {
         /* A failed submission is where a device the runtime removes would
          * show first (Edge's GPU process, 2026-11-22): always in the log. */
         static volatile LONG said = 0;
         if (InterlockedIncrement(&said) <= 64)
            DebugPrintf("ddi-error: pfnRenderCb 0x%08lx (%u bytes, %u allocations)\n",
                        (unsigned long)rhr, commandLength, allocations);
         return (NTSTATUS)0xC0000001;
      }
      wcmd = r.pNewCommandBuffer;
      wcmd_size = r.NewCommandBufferSize;
      walloc = r.pNewAllocationList;
      walloc_size = r.NewAllocationListSize;
      wpatch = r.pNewPatchLocationList;
      wpatch_size = r.NewPatchLocationListSize;

      /* A CPU event the scheduler sets when the context gets here. */
      HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
      if (ev) {
         D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 sig = {0};
         sig.hContext = ddi.context;
         sig.Flags.EnqueueCpuEvent = 1;
         sig.CpuEventHandle = ev;
         cb_begin("SignalSynchronizationObject2", 0);
         if (cb_end("SignalSynchronizationObject2",
                    ddi.cb.pfnSignalSynchronizationObject2Cb(ddi.device, &sig), 0, 0) >= 0) {
            if (ddi.last_event)
               CloseHandle(ddi.last_event);
            ddi.last_event = ev;
            ddi.last_unsignalled = 0;
            return 0;
         }
         CloseHandle(ev);
      }
      if (!ddi.last_unsignalled || trace_on())
         fprintf(stderr, "malikm-wddm: no completion event for this submission;"
                 " waits poll the KMD until it catches up\n");
      ddi.last_unsignalled = 1;
      return 0;
   }
   D3DKMT_RENDER r = {0};
   r.hContext = wcontext;
   r.CommandLength = commandLength;
   r.AllocationCount = allocations;
   NTSTATUS st = (NTSTATUS)w_note(kmt.Render(&r));
   if (st < 0)
      return st;
   wcmd = r.pNewCommandBuffer;
   wcmd_size = r.NewCommandBufferSize;
   walloc = r.pNewAllocationList;
   walloc_size = r.NewAllocationListSize;
   wpatch = r.pNewPatchLocationList;
   wpatch_size = r.NewPatchLocationListSize;
   /*
    * A CPU event the scheduler sets when this submission is done, as the
    * runtime path has. Without it, "done" was the KMD's fences agreeing
    * with nothing queued: but a Render the GPU scheduler has not yet handed
    * the KMD is in neither, so a submission made a moment before read as
    * done. Panfrost's BO cache took that as idle and gave a batch's buffers
    * to the next batch while the GPU had not run the first (the Mali-G610's
    * OpenGL under FurMark: its incremental rendering descriptors were
    * overwritten before the GPU read them, read faults at 0x20, a group
    * reset every few seconds; none with PAN_MESA_DEBUG=nocache).
    */
   if (kmt.SignalSynchronizationObject2) {
      HANDLE ev = CreateEventW(NULL, TRUE, FALSE, NULL);
      if (ev) {
         D3DKMT_SIGNALSYNCHRONIZATIONOBJECT2 sig = {0};
         sig.hContext = wcontext;
         sig.Flags.EnqueueCpuEvent = 1;
         sig.CpuEventHandle = ev;
         if (kmt.SignalSynchronizationObject2(&sig) >= 0) {
            if (ddi.last_event)
               CloseHandle(ddi.last_event);
            ddi.last_event = ev;
            ddi.last_unsignalled = 0;
            return 0;
         }
         CloseHandle(ev);
      }
   }
   ddi.last_unsignalled = 1;
   return 0;
}

/* The UMD's kinds are the KMD's, by number, and so are its switches. */
typedef char wumd_kinds_match[(MALI_COUNT_KINDS == MW_UMD_KINDS) ? 1 : -1];
typedef char wumd_flag_copy_gpu[(MALI_COUNT_FLAG_COPY_GPU == MW_UMD_FLAG_COPY_GPU) ? 1 : -1];
typedef char wumd_flag_readback[(MALI_COUNT_FLAG_READBACK_1 == MW_UMD_FLAG_READBACK_1) ? 1 : -1];
typedef char wumd_flag_merge[(MALI_COUNT_FLAG_MERGE_SUBMIT == MW_UMD_FLAG_MERGE_SUBMIT) ? 1 : -1];
typedef char wumd_flag_copy_batch[(MALI_COUNT_FLAG_COPY_BATCH == MW_UMD_FLAG_COPY_BATCH) ? 1 : -1];
typedef char wumd_flag_gl_async[(MALI_COUNT_FLAG_GL_ASYNC == MW_UMD_FLAG_GL_ASYNC) ? 1 : -1];
typedef char wumd_flag_stream[(MALI_COUNT_FLAG_STREAM_LINEAR == MW_UMD_FLAG_STREAM_LINEAR) ? 1 : -1];
typedef char wumd_flag_upload[(MALI_COUNT_FLAG_UPLOAD_BATCH == MW_UMD_FLAG_UPLOAD_BATCH) ? 1 : -1];
typedef char wumd_flag_cheap[(MALI_COUNT_FLAG_CHEAP_BATCH == MW_UMD_FLAG_CHEAP_BATCH) ? 1 : -1];
typedef char wumd_whys_match[(MALI_WHYS == MW_UMD_WHYS && MALI_WHY_OTHER == MW_UMD_WHY_OTHER) ? 1 : -1];
typedef char wumd_flag_valid[(MALI_COUNT_FLAG_VALID == MW_UMD_FLAG_VALID) ? 1 : -1];

/* What this process holds GPU memory for, over all its devices, to maliwddm
 * (MW_ESCAPE_UMDMEM, m5test mem). A KMD that does not know it refuses. */
static void
wumd_mem(void)
{
   MW_ESCAPE_UMDMEM_DATA d;
   MW_UMDMEM *m = &d.Now;
   struct mali_mem tex;
   unsigned most = 0;

   memset(&d, 0, MW_ESCAPE_UMDMEM_PUT_SIZE);
   d.Code = MW_ESCAPE_UMDMEM;
   d.Put = 1;
   wsave(&wactive->st);
   for (int i = 0; i < WDEV_MAX; i++) {
      const struct wstate *s = &wdevs[i].st;
      uint64_t done = s->ring.done > sdone[i] ? s->ring.done : sdone[i];

      if (!wdevs[i].used || (!s->wbo_cap && !s->wseq))
         continue;
      m->Devices++;
      m->Pending += (mw_u32)(s->wseq > done ? s->wseq - done : 0);
      m->Count[MW_UMDMEM_CLOSED] += s->wdead_n;
      m->Bytes[MW_UMDMEM_CLOSED] += s->wdead_bytes;
      for (uint32_t k = 0; k < s->wbo_cap; k++) {
         const struct wbo *bo = &s->wbo[k];
         unsigned kind = bo->rt_resource || bo->kmt_resource ? MW_UMDMEM_RUNTIME :
                         bo->labelled ? bo->kind :
                         bo->size < (1u << 20) ? MW_UMDMEM_SMALL : MW_UMDMEM_BIG;

         if (!bo->h || bo->dummy)
            continue;
         m->Count[kind]++;
         m->Bytes[kind] += bo->size;
         /* The size most of the large ones have: each against the rest of
          * its device. */
         if (bo->size >= (1u << 20) && kind <= MW_UMDMEM_BIG && bo->size != m->Size) {
            unsigned n = 0;
            for (uint32_t j = k; j < s->wbo_cap; j++)
               n += s->wbo[j].h && s->wbo[j].size == bo->size && !s->wbo[j].rt_resource;
            if (n > most) {
               most = n;
               m->Size = bo->size;
               m->SizeCount = n;
            }
         }
      }
   }
   if (m->Pending > wmem.pending_max)
      wmem.pending_max = m->Pending;
   mali_mem_get(&tex);
   m->Tex = tex.tex;
   m->TexMade = tex.tex_made;
   m->TexBytes = tex.tex_bytes;
   m->FetchHit = tex.fetch[MALI_MEM_HIT];
   m->FetchBusy = tex.fetch[MALI_MEM_BUSY];
   m->FetchNone = tex.fetch[MALI_MEM_NONE];
   m->Closed = wmem.closed;
   m->Freed = wmem.freed;
   m->FreeFails = wmem.free_fails;
   m->PendingMax = wmem.pending_max;
   m->RingFull = wmem.ring_full;
   m->NoRoom = wmem.no_room;
   m->FlushFlags = tex.flush_flags;
   m->DestroyRes = tex.ddi[MALI_DDI_DESTROY_RESOURCE];
   m->DestroyBig = tex.ddi[MALI_DDI_DESTROY_BIG];
   m->DestroySrv = tex.ddi[MALI_DDI_DESTROY_SRV];
   m->DestroyRtv = tex.ddi[MALI_DDI_DESTROY_RTV];
   m->Flushes = tex.ddi[MALI_DDI_FLUSH];
   m->QueryData = tex.ddi[MALI_DDI_QUERY_DATA];
   m->Amortized = tex.ddi[MALI_DDI_AMORTIZED];
   (void)w_escape(&d, (UINT)MW_ESCAPE_UMDMEM_PUT_SIZE);
}

/* The UMD's counters (util/mali_count.h) to maliwddm, at most once a
 * second, and the switches it answers with. Under wddm_lock, from a
 * submission, so the device the escape goes through is a live one. A
 * report that does not get through is kept for the next. */
static void
wumd_report(int force)
{
   static uint64_t last, hz;
   uint64_t now = mali_count_now();
   MW_ESCAPE_UMD_DATA d;
   struct mali_count c[MALI_COUNT_KINDS];

   if (!hz) {
      LARGE_INTEGER f;
      QueryPerformanceFrequency(&f);
      hz = (uint64_t)f.QuadPart;
   }
   if (!force && last && now - last < hz)
      return;
   last = now;
   memset(&d, 0, sizeof(d));
   d.Code = MW_ESCAPE_UMD;
   mali_count_take(c);
   for (unsigned k = 0; k < MW_UMD_KINDS; k++) {
      d.Delta[k].Calls = c[k].calls;
      d.Delta[k].Bytes = c[k].bytes;
      d.Delta[k].Ticks = c[k].ticks;
   }
   mali_why_take(d.Why);
   /* A KMD from before MW_ESCAPE_UMD refuses it: the switches stay on, as
    * they were before they existed. */
   if (w_escape(&d, sizeof(d)) < 0) {
      mali_count_give_back(c);
      for (unsigned w = 0; w < MW_UMD_WHYS; w++)
         mali_why_add(w, d.Why[w]);
      return;
   }
   if (d.Flags & MW_UMD_FLAG_VALID)
      mali_count_set_flags(d.Flags);
   wumd_mem();
}

/* The buffers the next render is written into. The runtime answers S_OK to
 * the render it removed the device in, and need not hand out new ones. */
static int
w_have_buffers(void)
{
   if (wcmd && walloc)
      return 1;
   wlast_status = (long)0x88760870;     /* D3DDDIERR_DEVICEREMOVED */
   return 0;
}

static NTSTATUS
w_render(UINT commandLength, UINT allocations)
{
   unsigned long long t0 = malikm_perf_now();
   NTSTATUS st = w_render_inner(commandLength, allocations);
   malikm_perf_add(6 /* submit */, t0);
   /* m5test perf: renders, the allocation-list entries they carried (in
    * the bytes column) and the CPU time in pfnRenderCb, by process. */
   mali_count_add(MW_UMD_SUBMIT, allocations, t0);
   wumd_report(0);
   return st;
}

/* Everything the KMD was given has completed: its fences agree and nothing
 * is queued or running. For when there is no event to wait on. */
static int
wddm_poll_idle(void)
{
   for (int ms = 0; ms < 10000; ms++) {
      /* The fences alone: the KMD then fills only those and writes no
       * registry trace for this reading. */
      MW_ESCAPE_STATS_DATA st = {0};
      st.Code = MW_ESCAPE_STATS;
      if (w_escape(&st, (UINT)offsetof(MW_ESCAPE_STATS_DATA, Vsyncs)) < 0)
         return -MK_EIO;
      if (st.LastCompletedFence == st.LastSubmittedFence && !st.Queued && !st.Running)
         return 0;
      Sleep(1);
   }
   return -MK_ETIMEDOUT;
}

/* The first n closed allocations go. */
static void
wdead_free(uint32_t n)
{
   D3DKMT_HANDLE h[WDEAD_FLUSH];

   if (!n)
      return;
   for (uint32_t at = 0, k; at < n; at += k) {
      k = n - at < WDEAD_FLUSH ? n - at : WDEAD_FLUSH;
      for (uint32_t i = 0; i < k; i++) {
         h[i] = wdead[at + i].h;
         wdead_bytes -= wdead[at + i].size;
      }
      if (k > 1 && dead_batch() && w_destroy_n(h, k) >= 0) {
         wmem.freed += k;       /* all of them in one call */
         continue;
      }
      for (uint32_t i = 0; i < k; i++)
         w_destroy(h[i]);
   }
   if (trace_on())
      fprintf(stderr, "malikm-wddm: destroyed %u closed allocations\n", n);
   wdead_n -= n;
   memmove(wdead, wdead + n, wdead_n * sizeof(*wdead));
}

static void
wdead_flush(void)
{
   wdead_free(wdead_n);
}

/*
 * One render for a batch's two chains (UmdMergeSubmit in the KMD's
 * Device Parameters, on unless 0, handed out as MW_UMD_FLAG_MERGE_SUBMIT;
 * off until the KMD's first answer, and off with a KMD that predates it).
 *
 * Panfrost submits a batch as two SUBMITs, the vertex/tiler chain and then
 * the fragment chain, on the same thread and back to back
 * (GENX(jm_submit_batch), pan_jm.c). The first carries out_sync 0 exactly
 * when the second follows: the batch's syncobj goes on the fragment chain.
 * Each SUBMIT is a pfnRenderCb with every live BO in its allocation list,
 * a CPU event and a SignalSynchronizationObject2 call, and in the kernel a
 * DMA buffer, a patch of every allocation and a SubmitCommand. maliwddm
 * runs up to MW_MAX_COMMANDS chains of one render in order, so the two can
 * be one render with two commands, which halves all of that.
 *
 * The vertex/tiler SUBMIT is kept here until the fragment one comes. Any
 * other call of this device into the shim first sends it on its own, as
 * before: a wait, a map, a close, a present, a vertex/tiler chain with an
 * out_sync. So nothing ever
 * waits on a chain that has not been submitted, and nothing is reordered
 * against the calls of this device. Under wddm_lock.
 *
 * One for each device, the current one's by name. Until 2026-12-24 there was
 * one for the process, sent on its own when another device's call came in
 * between: through the first device's pfnRenderCb, on a thread that was
 * inside the second device's DDI. The runtime expects a device's callbacks
 * from that device's own DDI calls only, and the first device's thread may
 * be on its way in here, waiting for wddm_lock.
 */
#define WMERGE_BOS_MAX 4096
static struct {
   int pending;
   uint64_t jc;
   uint32_t n, cap;
   uint32_t *bos;
   uint32_t merged, alone;      /* for the log: merged pairs, kept chains sent alone */
} wmerges[WDEV_MAX];
#define wmerge wmerges[wactive - wdevs]

/*
 * Batches held back, to go to the KMD as one render (UmdHoldBatches,
 * MW_UMD_FLAG_HOLD; in dwm.exe, or everywhere with UmdHoldScope 2).
 *
 * Panfrost ends a batch whenever another one needs what it draws. In dwm.exe
 * each copied region and each upload is one, some 25 a frame while a window
 * is dragged, and each was a pfnRenderCb with an event, a DMA buffer, a
 * patch and two interrupts. A render can carry MW_MAX_COMMANDS chains, which
 * the KMD runs one after the other, each when the one before is done: the
 * same order as so many renders.
 *
 * Held is a batch only while nobody can ask about it. It goes
 *   - when UmdHoldBatches of them are here, or the lists are full. The first
 *     ones after a Flush go sooner, 2, then 4 (UmdHoldRamp): the GPU then
 *     starts on a frame while the CPU still records it;
 *   - at a Flush, a present or the end of a query: Panfrost's flush ends in
 *     malikm_kick;
 *   - before any call of the runtime's for this device (wselect_rt), so
 *     before a surface is presented, shared or given back;
 *   - before a wait for the GPU (wddm_idle), or for a buffer it names.
 * "Is this buffer busy", with no time to wait, is answered with yes; asked
 * WHOLD_ASKS times it goes too, so that a program that polls gets on.
 *
 * On a CSF Mali (malikm_panthor.c) a batch is a stream, and up to
 * MW_MAX_CSF_COMMANDS go together, with the group's prologue once in front.
 * A stream names no buffers, so there bos is empty.
 *
 * It counts as submission wseq + 1. A buffer closed meanwhile keeps its
 * allocation until that one is done (wdead), and is listed by its
 * allocation, not by its number, which may be another buffer's by then.
 */
#define WHOLD_ASKS 256
struct whold_bo {
   D3DKMT_HANDLE h;
   uint8_t write, shared;
};
static struct whold {
   uint64_t gen;                /* not 0: something is held */
   unsigned chains, batches, asks;      /* chains: MW_COMMANDs; a stream takes two */
   uint32_t csf;                /* a CSF Mali: the group, + 1 */
   MW_COMMAND cmd[MW_MAX_COMMANDS];
   struct whold_bo *bos;
   uint32_t n, cap;
   unsigned ramp;               /* renders sent as "enough" since the last Flush */
} wholds[WDEV_MAX];
#define whold wholds[wactive - wdevs]
static volatile LONG wheld;     /* devices with something held */
static volatile LONG wramped;   /* some device has sent "enough" since its Flush */

static void
whold_drop(void)
{
   if (whold.gen)
      InterlockedDecrement(&wheld);
   whold.gen = 0;
   whold.chains = whold.batches = whold.asks = 0;
   whold.csf = 0;
   whold.n = 0;
}

static void
whold_begin(void)
{
   static uint64_t gens;
   whold.gen = ++gens;
   InterlockedIncrement(&wheld);
}

/* The number of what this device was given last, held or sent. */
static uint64_t
wseq_last(void)
{
   return wseq + (whold.gen != 0);
}

/* Somebody asks whether submission seq of device dev is done, or waits for it
 * (wait): when it is still held it goes, for a question the WHOLD_ASKS'th
 * time. Under wddm_lock; the current device stays. */
static void
whold_ask(unsigned dev, uint64_t seq, int wait)
{
   struct wdev *was = wactive;

   if (!wholds[dev].gen)
      return;
   wselect(&wdevs[dev]);
   if (seq > wseq && (wait || ++whold.asks >= WHOLD_ASKS))
      (void)whold_flush(MW_UMD_WHY_WAIT);
   wselect(was);
}

static int
is_dwm(void)
{
   static int dwm = -1;
   if (dwm < 0) {
      char path[MAX_PATH] = "";
      const char *base = path;
      GetModuleFileNameA(NULL, path, sizeof(path) - 1);
      for (const char *c = path; *c; c++)
         if (*c == '\\' || *c == '/')
            base = c + 1;
      dwm = !_stricmp(base, "dwm.exe");
   }
   return dwm;
}

/* The environment's number for this process, or -1. */
static int
env_number(const char *name, int *cache)
{
   if (*cache == -2) {
      const char *e = getenv(name);
      *cache = e && *e ? atoi(e) : -1;
   }
   return *cache;
}

/* Enough batches for a render: max, fewer for the first two of a frame. */
static unsigned
hold_enough(unsigned max)
{
   static int env = -2;
   const unsigned first = 2u << (whold.ramp < 4 ? whold.ramp : 4);

   if (env_number("MALI_HOLD_RAMP", &env) >= 0 ? !env : !(mali_count_flags() & MW_UMD_FLAG_HOLD_RAMP))
      return max;
   return first < max ? first : max;
}

/* How many batches go together; 0, each on its own. */
static unsigned
hold_max(void)
{
   static int env = -2;
   const uint32_t f = mali_count_flags();
   unsigned n;

   if (!ddi.on || sstate)
      return 0;
   if (env_number("MALI_HOLD_BATCHES", &env) >= 0)
      n = (unsigned)env;
   else if (f == 0xFFFFFFFFu || !(f & MW_UMD_FLAG_VALID) || !((f & MW_UMD_FLAG_HOLD_ALL) || is_dwm()))
      return 0;
   else
      n = MW_UMD_FLAG_HOLD(f);
   return n < 2 ? 0 : n > MW_MAX_COMMANDS / 2 ? MW_MAX_COMMANDS / 2 : n;
}

/* A render lists only what its jobs name, and buffers that are not known to
 * be resident. Never where the list is what makes them so (WDDM 1.x), and
 * not while memory is short. */
static int
list_named(void)
{
   static int env = -2;
   const uint32_t f = mali_count_flags();

   if (wneeds_residency != 1 || (wres_tight && GetTickCount64() < wres_tight))
      return 0;
   if (env_number("MALI_LIST_NAMED", &env) >= 0)
      return env != 0;
   return f != 0xFFFFFFFFu && (f & MW_UMD_FLAG_VALID) && (f & MW_UMD_FLAG_LIST_NAMED) &&
          ((f & MW_UMD_FLAG_LIST_NAMED_ALL) || (ddi.on && is_dwm()));
}

/* The current device goes, or its place is taken: so does the chain. */
static void
wmerge_drop(void)
{
   wmerge.pending = 0;
   whold_drop();
}

static int
merge_on(void)
{
   uint32_t f = mali_count_flags();
   /* ~0 is "no answer from the KMD yet". */
   return f != 0xFFFFFFFFu && (f & MW_UMD_FLAG_VALID) && (f & MW_UMD_FLAG_MERGE_SUBMIT);
}

/* The chains of one render. */
struct wchain {
   uint64_t jc;
   unsigned slot;               /* 0 fragment, 1 vertex/tiler/compute */
   const uint32_t *bos;
   uint32_t n;
};

static struct wbo *wddm_bo(uint32_t h);

/*
 * A surface opened from another process is listed as read. dxgkrnl gives
 * the compositor read-only access to the buffers of a flip model swap
 * chain, and at WDDM 1.2 and later VIDMM_GLOBAL::ReferenceDmaBuffer
 * answers a write to such an allocation with STATUS_ACCESS_DENIED: the
 * render fails, the runtime removes the device (its callback still says
 * S_OK), and at WDDM 2.0 dwm.exe's teardown then hung the session
 * (2026-11-25 and 2026-11-27, docs/EDGE-PRESENT.md). Every allocation was
 * listed as written until then. The flag does nothing else here: at 2.x
 * residency is asked for at creation, at 1.3 a read reference pages in
 * as well. C:\\mali\\open-write brings the old list back, to compare.
 * Read once a process.
 */
static int
open_read(void)
{
   static int on = -1;
   if (on < 0) {
      on = GetFileAttributesA("C:\\mali\\open-write") == INVALID_FILE_ATTRIBUTES;
      if (!on)
         DebugPrintf("switch C:\\mali\\open-write: present, opened surfaces are listed as"
                     " written (dxgkrnl refuses that for flip model buffers)\n");
   }
   return on;
}

/* The other live BOs behind the n the jobs name (see wsubmit_now); returns
 * how many there are then. Those with listed == mark or held == gen are among
 * the named ones. With list_named only the ones not known to be resident. */
static uint32_t
list_others(uint32_t n, uint64_t mark, uint64_t gen)
{
   const int few = list_named();

   if (few && !wactive->unresident)
      return n;
   for (uint32_t i = 0; i < wbo_cap && n < walloc_size; i++) {
      struct wbo *bo = &wbo[i];
      if (!bo->h || bo->released || bo->primary || bo->rt_resource || (few && bo->resident) ||
          (mark && bo->listed == mark) || (gen && bo->held == gen))
         continue;
      memset(&walloc[n], 0, sizeof(walloc[n]));
      walloc[n].hAllocation = bo->h;
      walloc[n].WriteOperation = 1;
      n++;
   }
   return n;
}

static int ptw_render(const MW_CSF_COMMAND *cmds, uint32_t n);
/* Everything held goes, as one render. Under wddm_lock, with its device
 * current. */
static int
whold_flush(unsigned why)
{
   uint32_t n, named, shared = 0;
   unsigned chains, batches;
   uint64_t gen = whold.gen, slow_t0;
   NTSTATUS st;

   if (why == MW_UMD_WHY_FULL && gen) {
      whold.ramp++;
      wramped = 1;
   } else if (why != MW_UMD_WHY_FULL)
      whold.ramp = 0;           /* a Flush, a present, a wait: another frame */
   if (!gen)
      return 0;
   if (wactive->lost) {
      whold_drop();
      return 0;
   }
   if (!w_have_buffers()) {
      whold_drop();
      return -MK_EIO;
   }
   if (whold.csf) {
      MW_COMMAND cmd[MW_MAX_COMMANDS];

      chains = whold.chains;
      batches = whold.batches;
      memcpy(cmd, whold.cmd, chains * sizeof(MW_COMMAND));
      whold_drop();
      mali_why_add(why, 1);
      mali_why_add(MW_UMD_WHY_ALONG, batches - 1);
      if (ptw_render((const MW_CSF_COMMAND *)cmd, chains / 2) == 0)
         return 0;
      wseq++;                   /* the number is taken, by syncobjs too */
      DebugPrintf("hold: a render of %u batches failed\n", batches);
      (void)w_probe_lost("held batches");
      return -MK_EIO;
   }
   memset(submit_note_shared, 0, sizeof(submit_note_shared));
   for (n = 0; n < whold.n; n++) {
      memset(&walloc[n], 0, sizeof(walloc[n]));
      walloc[n].hAllocation = whold.bos[n].h;
      walloc[n].WriteOperation = whold.bos[n].write;
      if (whold.bos[n].shared) {
         if (shared < SUBMIT_NOTE_SHARED)
            submit_note_shared[shared] = whold.bos[n].h;
         shared++;
      }
   }
   named = n;
   n = list_others(n, 0, gen);
   chains = whold.chains;
   batches = whold.batches;
   memcpy(wcmd, whold.cmd, chains * sizeof(MW_COMMAND));
   whold_drop();
   mali_why_add(why, 1);
   mali_why_add(MW_UMD_WHY_ALONG, batches - 1);
   slow_t0 = mali_slow_now();
   st = w_render((UINT)(chains * sizeof(MW_COMMAND)), n);
   submit_note(1, named, n, shared, st);
   MALI_SLOW(slow_t0, "submit", "pfnRenderCb, %u batches in %u chains, %u BOs named, %u listed",
             batches, chains, named, n);
   /* The number is taken, also by one that failed: buffers have it. */
   wseq++;
   if (st < 0) {
      DebugPrintf("hold: a render of %u batches failed: 0x%08lx\n", batches, (unsigned long)st);
      (void)w_probe_lost("held batches");
      return -MK_EIO;
   }
   if (ddi.last_event && !ddi.last_unsignalled)
      wring_push(wseq, ddi.last_event);
   return 0;
}

/* A number no BO has in "listed". */
static uint64_t
wmark_next(void)
{
   static uint64_t mark;
   return ++mark;
}

/* How many allocations these chains add to the held ones. */
static uint32_t
whold_new(const struct wchain *c, unsigned chains)
{
   const uint64_t mark = wmark_next();
   uint32_t more = 0;

   for (unsigned k = 0; k < chains; k++) {
      for (uint32_t i = 0; i < c[k].n; i++) {
         struct wbo *bo = wddm_bo(c[k].bos[i]);
         if (bo->listed == mark || (whold.gen && bo->held == whold.gen))
            continue;
         bo->listed = mark;
         more++;
      }
   }
   return more;
}

/* Hold these chains, a batch. -MK_E2BIG: they are for a render of their own. */
static int
whold_add(const struct wchain *c, unsigned chains, unsigned max)
{
   uint32_t more;
   int r;

   for (unsigned k = 0; k < chains; k++)
      for (uint32_t i = 0; i < c[k].n; i++)
         if (!wddm_bo(c[k].bos[i]))
            return -MK_ENOENT;
   more = whold_new(c, chains);
   if (more > walloc_size || (size_t)chains * sizeof(MW_COMMAND) > wcmd_size)
      return -MK_E2BIG;
   if (whold.gen && (whold.n + more > walloc_size || whold.chains + chains > MW_MAX_COMMANDS ||
                     (size_t)(whold.chains + chains) * sizeof(MW_COMMAND) > wcmd_size)) {
      r = whold_flush(MW_UMD_WHY_FULL);
      if (r < 0)
         return r;
      /* All of them are new now, and the runtime's lists are others. */
      more = whold_new(c, chains);
      if (more > walloc_size || (size_t)chains * sizeof(MW_COMMAND) > wcmd_size)
         return -MK_E2BIG;
   }
   if (whold.n + more > whold.cap) {
      uint32_t cap = whold.n + more < 256 ? 256 : 2 * (whold.n + more);
      struct whold_bo *b = realloc(whold.bos, cap * sizeof(*b));
      if (!b) {
         r = whold_flush(MW_UMD_WHY_FULL);
         return r < 0 ? r : -MK_E2BIG;
      }
      whold.bos = b;
      whold.cap = cap;
   }
   if (!whold.gen)
      whold_begin();
   for (unsigned k = 0; k < chains; k++) {
      for (uint32_t i = 0; i < c[k].n; i++) {
         struct wbo *bo = wddm_bo(c[k].bos[i]);
         uint32_t at = whold.n;
         bo->used = wseq + 1;
         if (bo->held == whold.gen || bo->released)
            continue;
         bo->held = whold.gen;
         /* A runtime resource closed and opened again is the same
          * allocation under another number, and one is listed once. */
         if (bo->rt_resource)
            for (at = 0; at < whold.n && whold.bos[at].h != bo->h; at++)
               ;
         if (at < whold.n)
            continue;
         whold.bos[whold.n].h = bo->h;
         whold.bos[whold.n].write = !(bo->opened && open_read());
         whold.bos[whold.n].shared = bo->rt_resource != NULL;
         whold.n++;
      }
      whold.cmd[whold.chains].Type = MW_CMD_JOB;
      whold.cmd[whold.chains].Slot = c[k].slot;
      whold.cmd[whold.chains].Jc = c[k].jc;
      whold.chains++;
   }
   whold.batches++;
   return whold.batches >= hold_enough(max) ? whold_flush(MW_UMD_WHY_FULL) : 0;
}

/* One batch, or one of its chains: held, or one render. Under wddm_lock. */
static int wsubmit_now(const struct wchain *c, unsigned chains);
static int
wsubmit(const struct wchain *c, unsigned chains)
{
   unsigned max;
   int r;

   if (wactive->lost)
      return sstate ? -MK_ENODEV : 0;
   if (!w_have_buffers())
      return -MK_EIO;
   max = hold_max();
   if (max) {
      r = whold_add(c, chains, max);
      if (r != -MK_E2BIG)
         return r;
   }
   r = whold_flush(MW_UMD_WHY_FULL);    /* the setting changed, or c is too large for company */
   return r < 0 ? r : wsubmit_now(c, chains);
}

/* A device's submissions run in the order they are made, and dxgkrnl orders
 * the devices that share a buffer: maliwddm. Panfrost then needs no sync
 * files for its shared buffers (mesa-patches/0273). */
int
malikm_in_order(void)
{
   return wddm_on() && !fake_on();
}

/* A Flush of Panfrost's: what is held for this screen's device goes. */
void
malikm_kick(int fd)
{
   if (!wheld && !wramped)
      return;
   AcquireSRWLockExclusive(&wddm_lock);
   wddm_held = 1;
   wselect_fd(fd);
   wmerge_flush();
   (void)whold_flush(MW_UMD_WHY_KICK);
   wramped = 0;
   wunlock();
}

/* One render with these chains, in order: their BOs first, then every other
 * live BO. Under wddm_lock. */
static int
wsubmit_now(const struct wchain *c, unsigned chains)
{
   uint64_t mark;
   uint32_t n = 0, named, shared_named = 0;
   unsigned slow_slot = c[0].slot;
   uint64_t slow_t0;
   NTSTATUS st;

   if (wactive->lost)
      return sstate ? -MK_ENODEV : 0;
   if (!w_have_buffers())
      return -MK_EIO;
   if ((size_t)chains * sizeof(MW_COMMAND) > wcmd_size)
      return -MK_E2BIG;
   mark = wmark_next();
   memset(submit_note_shared, 0, sizeof(submit_note_shared));
   for (unsigned k = 0; k < chains; k++) {
      for (uint32_t i = 0; i < c[k].n; i++) {
         struct wbo *bo = wddm_bo(c[k].bos[i]);
         if (!bo)
            return -MK_ENOENT;
         if (bo->listed == mark || bo->released)
            continue;
         if (n == walloc_size)
            return -MK_E2BIG;
         bo->listed = mark;
         if (bo->rt_resource) {
            if (shared_named < SUBMIT_NOTE_SHARED)
               submit_note_shared[shared_named] = bo->h;
            shared_named++;
         }
         memset(&walloc[n], 0, sizeof(walloc[n]));
         walloc[n].hAllocation = bo->h;
         /* Written, except a surface opened from another process. */
         walloc[n].WriteOperation = !(bo->opened && open_read());
         n++;
      }
   }
   /* Every other live BO too. Linux's panfrost maps a BO into the GPU
    * VM when it is created, so a job may touch BOs it does not name,
    * and Mesa relies on that. VidMm only pages in (and maliwddm only
    * maps) what is in the allocation list, so such a job faulted: PE,
    * 2026-10-17, two read translation faults (0x4002c3) at 0xa131000,
    * the first byte of a 64 KiB BO, in every present.exe run.
    *
    * Not the allocations of runtime resources (shared, created here or
    * opened from another process, and primaries): those are pipe
    * resources, named by every job that uses them. Listed in every
    * submission, as writes, DWM's jobs held a write reference on every
    * application surface it had opened, and each application's jobs on
    * every swap chain buffer DWM was composing. With redirection on
    * (2026-11-23) DWM's device was removed within 30 ms of opening a
    * composition buffer just presented, eight times in a row, with no
    * failed callback in its log, and DWM gave up (0x8898008D).
    *
    * At WDDM 2.x the list does not make anything resident (MakeResident
    * at creation does, w_make_resident), but every allocation it names
    * must be resident; leaving runtime resources out names fewer. */
   named = n;
   n = list_others(n, mark, 0);
   if (trace_on() && n != named)
      fprintf(stderr, "malikm-wddm: submit names %u BOs, %u more listed for residency\n",
              named, n - named);
   MW_COMMAND *cmd = wcmd;
   for (unsigned k = 0; k < chains; k++) {
      cmd[k].Type = MW_CMD_JOB;
      cmd[k].Slot = c[k].slot;
      cmd[k].Jc = c[k].jc;
   }
   slow_t0 = mali_slow_now();
   st = w_render((UINT)(chains * sizeof(MW_COMMAND)), n);
   submit_note(slow_slot, named, n, shared_named, st);
   /* cmd is the old command buffer now; the runtime has handed out a new one. */
   MALI_SLOW(slow_t0, "submit", "pfnRenderCb, %s, %u BOs named, %u listed",
             chains > 1 ? "vertex/tiler and fragment chains merged" :
             slow_slot ? "vertex/tiler chain" : "fragment chain", named, n);
   if (st < 0) {
      if (trace_on())
         fprintf(stderr, "malikm-wddm: Render failed 0x%08lx\n", (unsigned long)st);
      return -MK_EIO;
   }
   wseq++;
   /* The BOs the jobs name are busy until they are done. Those listed
    * only to keep them resident are not: nothing in the jobs touches them. */
   for (unsigned k = 0; k < chains; k++) {
      for (uint32_t i = 0; i < c[k].n; i++) {
         struct wbo *bo = wddm_bo(c[k].bos[i]);
         if (bo)
            bo->used = wseq;
      }
   }
   if (ddi.last_event && !ddi.last_unsignalled)
      wring_push(wseq, ddi.last_event);
   return 0;
}

/* Send a kept vertex/tiler chain on its own. Under wddm_lock, with its
 * device current. */
static void
wmerge_flush(void)
{
   struct wchain c;
   int r;

   if (!wmerge.pending)
      return;
   wmerge.pending = 0;
   c.jc = wmerge.jc;
   c.slot = 1;
   c.bos = wmerge.bos;
   c.n = wmerge.n;
   r = wsubmit(&c, 1);
   wmerge.alone++;
   if (r < 0)
      DebugPrintf("merge: a kept vertex/tiler chain could not be submitted on its own: %d\n", r);
}

/* WaitForSingleObject, giving up when the device is lost: the event of a
 * submission the adapter was stopped under is not known to be signalled. 0
 * signalled, 1 lost, -1 the time is up. An engine reset is no loss, but what
 * the device had queued dxgkrnl may have thrown away, and the event with
 * it: 0 too, as there is nothing left to wait for. */
#define WLOST_LOOK_MS 500
static int ptw_reset_since(void);       /* malikm_panthor.c */
static int
w_wait_event(HANDLE ev, DWORD ms)
{
   DWORD waited = 0;

   for (;;) {
      DWORD step = ms - waited < WLOST_LOOK_MS ? ms - waited : WLOST_LOOK_MS;
      if (WaitForSingleObject(ev, step) == WAIT_OBJECT_0)
         return 0;
      waited += step;
      wlast_status = 0;
      if (step == WLOST_LOOK_MS && w_probe_lost("a wait for the GPU"))
         return 1;
      if (step == WLOST_LOOK_MS && ptw_reset_since())
         return 0;
      if (waited >= ms)
         return -1;
   }
}

/* Everything submitted so far is done (one in-order queue in the KMD).
 * Why is for the slow-operation log: which caller waited. The wait is made
 * with wddm_lock held, so every other thread of the process that calls into
 * the shim waits as long (shim-lock in the log). */
static int
wddm_idle(const char *why)
{
   int ret = 0;
   unsigned long long t0;

   wmerge_flush();              /* nothing is waited for that was never submitted */
   (void)whold_flush(MW_UMD_WHY_WAIT);
   if (wactive->lost) {
      wdead_flush();
      return 0;
   }
   t0 = malikm_perf_now();
   uint64_t slow_t0 = mali_slow_now();
   uint32_t slow_dead = wdead_n;

   if (ddi.on) {
      if (ddi.last_event && w_wait_event(ddi.last_event, 10000) != 0)
         ret = -MK_ETIMEDOUT;
      else if (ddi.last_unsignalled)
         ret = wddm_poll_idle();
   } else {
      D3DKMT_WAITFORIDLE w = {0};
      w.hDevice = wdevice;
      wlast_status = 0;
      ret = w_note(kmt.WaitForIdle(&w)) >= 0 ? 0 : -MK_EIO;
   }
   if (ret && w_probe_lost("a wait for the GPU"))
      ret = 0;                  /* nothing runs any more */
   malikm_perf_add(7 /* gpu-wait */, t0);
   mali_count_add(MALI_COUNT_GPU_WAIT, 0, t0);
   MALI_SLOW(slow_t0, "gpu-idle", "for %s, %s, %s", why,
             ddi.on ? (ddi.last_unsignalled ? "polled the KMD" : "on the last event")
                    : "WaitForIdle", ret ? "timed out" : "idle");
   if (ret == 0) {
      uint64_t dead_t0 = mali_slow_now();
      wdead_flush();
      MALI_SLOW(dead_t0, "destroy-closed", "%u allocations", slow_dead);
   }
   if (ret == 0 && trace_on()) {
      /* A job that failed since the last wait, with the BO trace above it
       * that says which buffer its fault address belongs to. */
      static uint32_t failed_seen;
      MW_ESCAPE_STATS_DATA st = {0};
      st.Code = MW_ESCAPE_STATS;
      if (w_escape(&st, sizeof(st)) >= 0 && st.JobsFailed != failed_seen) {
         fprintf(stderr, "malikm-wddm: %u job(s) failed by now: js 0x%x fault 0x%x @0x%llx\n",
                 st.JobsFailed, st.LastJsStatus, st.LastFaultStatus,
                 (unsigned long long)st.LastFaultAddress);
         failed_seen = st.JobsFailed;
      }
   }
   return ret;
}

/*
 * WAIT_BO and SYNCOBJ_WAIT carry a timeout, relative by now. Panfrost asks
 * with a timeout of 0 whether a buffer is busy: panfrost_bo_cache_fetch
 * before reusing a cached BO, and panfrost_ptr_map before deciding to give
 * a WRITE_DISCARD map a fresh buffer instead of waiting. Both expect an
 * answer at once. wddm_idle ignores the timeout and waits until the GPU
 * has finished everything this device submitted, so each of those
 * questions can cost a whole frame of GPU time, with wddm_lock held.
 *
 * The timeout is kept: the wait gives up when it runs out and answers Busy,
 * which is what Panfrost expects of the Linux kernel. The answer is still
 * for the whole queue, not for the one BO, so it says busy more often than
 * Linux would; never ready when it is not. Busy is MK_ETIMEDOUT for WAIT_BO
 * and MK_ETIME for a syncobj, as Linux returns them.
 *
 * On the TaishanPi 3M, dwm.exe's log of slow operations had 38 waits of up
 * to 95 ms in 605 s with the timeout ignored, most of them inside a 64 KB
 * "Batch pool" BO taken from the cache, and none in 67 s with it kept. The
 * file C:\mali\wait-all (read once per process) brings the old waits back.
 */
static int
wait_keeps_timeout(void)
{
   static int on = -1;
   if (on < 0)
      on = GetFileAttributesA("C:\\mali\\wait-all") == INVALID_FILE_ATTRIBUTES;
   return on;
}

static int
wddm_idle_within(int64_t timeout_ns, int busy, const char *why)
{
   uint64_t slow_t0 = mali_slow_now();
   int ret;

   if (whold.gen) {
      /* A question about what was submitted: held batches came after the
       * fence it is about (malikm_kick) and are left alone. */
      if (timeout_ns == 0 && ddi.on && ddi.last_event && !ddi.last_unsignalled && !wactive->lost)
         return w_wait_event(ddi.last_event, 0) == 0 ? 0 : busy;
      (void)whold_flush(MW_UMD_WHY_WAIT);
   }
   if (wactive->lost || !wait_keeps_timeout() || !ddi.on || timeout_ns == MALIKM_TIMEOUT_INFINITE ||
       timeout_ns >= 10000000000ll) {
      ret = wddm_idle(why);
   } else if (!ddi.last_event && !ddi.last_unsignalled) {
      ret = wddm_idle(why);            /* nothing submitted: returns at once */
   } else if (ddi.last_unsignalled) {
      /* No event to wait on: one look at the KMD's fences, or the poll. */
      MW_ESCAPE_STATS_DATA st = {0};
      st.Code = MW_ESCAPE_STATS;
      if (timeout_ns > 0)
         ret = wddm_idle(why);
      else if (w_escape(&st, sizeof(st)) >= 0 &&
               st.LastCompletedFence == st.LastSubmittedFence && !st.Queued && !st.Running)
         ret = wddm_idle(why);
      else
         ret = busy;
   } else {
      DWORD ms = (DWORD)((timeout_ns + 999999) / 1000000);
      ret = w_wait_event(ddi.last_event, ms) >= 0 ? wddm_idle(why) : busy;
   }
   MALI_SLOW(slow_t0, why, "timeout %lld ns%s, %s", (long long)timeout_ns,
             wait_keeps_timeout() ? "" : " (not kept)", ret == busy ? "busy" : ret ? "error" : "ready");
   return ret;
}

/*
 * Primaries: the surfaces of a swap chain that the runtime presents itself.
 *
 * d3d10umd's CreateResource gets a pPrimaryDesc for them (dwm.exe makes
 * three at 2560x1440 for its full-screen swap chain). The runtime can only
 * present an allocation that belongs to such a resource: handing
 * pfnPresentCb an allocation of ours that it has never been told about, as
 * the code below did for every present, returns E_INVALIDARG there. So each
 * primary gets an allocation made through pfnAllocateCb with the runtime's
 * resource handle and the Primary flag.
 *
 * Panfrost still renders into its own buffer. A present copies the frame
 * into the primary's allocation on the CPU and then presents or flips that.
 */
unsigned
malikm_primary_create(void *hRTDevice, void *hRTResource, unsigned w, unsigned h,
                      unsigned vidpn_source)
{
   D3DKMT_HANDLE handle = 0;

   wlock(__func__);
   if (wselect_rt(hRTDevice) && ddi.on && ddi.cb.pfnAllocateCb) {
      MW_ALLOCATION_INFO pi = {0};
      D3DDDI_ALLOCATIONINFO ai = {0};
      D3DDDICB_ALLOCATE a = {0};
      HRESULT hr;

      pi.Version = MW_ABI_VERSION;
      pi.Flags = MW_ALLOC_NOEXEC | MW_ALLOC_PRIMARY | MW_ALLOC_SRC_FLAGS(vidpn_source);
      pi.Width = w;
      pi.Height = h;
      pi.Pitch = w * 4;
      pi.Format = D3DDDIFMT_A8R8G8B8;
      pi.Size = (uint64_t)w * h * 4;
      ai.pPrivateDriverData = &pi;
      ai.PrivateDriverDataSize = sizeof(pi);
      ai.VidPnSourceId = vidpn_source;
      ai.Flags.Primary = 1;
      a.hResource = hRTResource;
      a.NumAllocations = 1;
      a.pAllocationInfo = &ai;
      hr = ddi.cb.pfnAllocateCb(ddi.device, &a);
      if (hr >= 0) {
         handle = ai.hAllocation;
         w_make_resident(handle);
      }
      DebugPrintf("primary: %ux%u source %u, pfnAllocateCb 0x%08lx, allocation 0x%x\n",
                  w, h, vidpn_source, (unsigned long)hr, (unsigned)handle);
   }
   wunlock();
   return handle;
}

void
malikm_primary_destroy(void *hRTDevice, unsigned handle)
{
   if (!handle)
      return;
   wlock(__func__);
   if (wselect_rt(hRTDevice) && ddi.on) {
      uint64_t slow_t0 = mali_slow_now();
      w_destroy(handle);
      MALI_SLOW(slow_t0, "primary-destroy", "pfnDeallocateCb 0x%x", handle);
   }
   wunlock();
}

/*
 * DXGI's SetDisplayMode for a primary: make the swap chain's surface the one
 * the display shows. This is what moves a VidPN source from the desktop's
 * shared primary to the swap chain; until it has happened dxgkrnl answers
 * every flip of that chain with STATUS_GRAPHICS_PRESENT_MODE_CHANGED, and
 * DXGI calls SetDisplayMode again. d3d10umd had it as a stub: dwm.exe called
 * it 1887 times in one run, once at start and once after each failed flip.
 * Returns the HRESULT of pfnSetDisplayModeCb.
 */
long
malikm_set_display_mode(void *hRTDevice, unsigned primary_allocation)
{
   /* S_OK when it cannot be asked, as the stub was: E_FAIL from a DXGI DDI
    * removes the device. */
   HRESULT hr = S_OK;

   wlock(__func__);
   if (wselect_rt(hRTDevice) && wactive->lost) {
      hr = D3DDDIERR_DEVICEREMOVED;
   } else if (wselect_rt(hRTDevice) && ddi.on && ddi.cb.pfnSetDisplayModeCb && primary_allocation) {
      static volatile LONG said = 0;
      D3DDDICB_SETDISPLAYMODE m = {0};

      m.hPrimaryAllocation = primary_allocation;
      hr = ddi.cb.pfnSetDisplayModeCb(ddi.device, &m);
      if (InterlockedIncrement(&said) <= 20)
         DebugPrintf("SetDisplayMode: primary 0x%x, pfnSetDisplayModeCb 0x%08lx, format attribute 0x%x\n",
                     primary_allocation, (unsigned long)hr, (unsigned)m.PrivateDriverFormatAttribute);
   } else {
      DebugPrintf("SetDisplayMode: not possible (bound %d, primary 0x%x)\n", ddi.on,
                  primary_allocation);
   }
   wunlock();
   return hr;
}

/* The HRESULT of the last pfnPresentCb on this thread, for d3d10umd's
 * Present to hand back to DXGI. */
static __declspec(thread) long present_result;

long
malikm_present_result(void)
{
   return present_result;
}

/* What the present in progress on this thread is for: set by d3d10umd's
 * Present around the frame read-back that ends in malikm_present_d3dddi. */
static __declspec(thread) struct {
   void *device;                /* the runtime device that presents */
   D3DKMT_HANDLE src, dst;
   int set;
} present_target;

void
malikm_present_target(void *hRTDevice, unsigned src_allocation, unsigned dst_allocation, int set)
{
   if (set)
      present_result = 0;
   present_target.device = hRTDevice;
   present_target.src = src_allocation;
   present_target.dst = dst_allocation;
   present_target.set = set;
}

/* The name of a runtime callback's failure, for the log. The values are
 * the WDK's (d3dukmdt.h, MAKE_D3DHRESULT); the checks below fail the build
 * if a name here and the header disagree. Edge's composition swap chain
 * got 0x88760873 from pfnPresentCb on the board (2026-11-23). */
typedef char mw_check_devremoved[(D3DDDIERR_DEVICEREMOVED == (HRESULT)0x88760870L) ? 1 : -1];
typedef char mw_check_invalidhandle[(D3DDDIERR_INVALIDHANDLE == (HRESULT)0x88760873L) ? 1 : -1];
typedef char mw_check_notavailable[(D3DDDIERR_NOTAVAILABLE == (HRESULT)0x8876086AL) ? 1 : -1];

static const char *
cb_result_name(HRESULT hr)
{
   switch (hr) {
   case S_OK: return "S_OK";
   case D3DDDIERR_DEVICEREMOVED: return "D3DDDIERR_DEVICEREMOVED";
   case D3DDDIERR_INVALIDHANDLE: return "D3DDDIERR_INVALIDHANDLE";
   case D3DDDIERR_NOTAVAILABLE: return "D3DDDIERR_NOTAVAILABLE";
   case D3DDDIERR_WASSTILLDRAWING: return "D3DDDIERR_WASSTILLDRAWING";
   case E_INVALIDARG: return "E_INVALIDARG";
   case E_OUTOFMEMORY: return "E_OUTOFMEMORY";
   case DXGI_DDI_ERR_UNSUPPORTED: return "DXGI_DDI_ERR_UNSUPPORTED";
#ifdef DXGI_DDI_ERR_NONEXCLUSIVEMODE
   case DXGI_DDI_ERR_NONEXCLUSIVEMODE: return "DXGI_DDI_ERR_NONEXCLUSIVEMODE";
#endif
   default: return "?";
   }
}

/* Present an allocation the runtime knows as the presented resource's, as
 * it is: a shared surface, which Panfrost has rendered into directly. The
 * HRESULT of pfnPresentCb. */
long
malikm_present_allocation(void *hRTDevice, unsigned src_allocation, unsigned dst_allocation,
                          void *dxgi_context)
{
   static volatile LONG said = 0;
   /* With no pfnPresentCb to call the frame is dropped and logged, not
    * failed: E_FAIL from a DXGI DDI removes the device (Edge, 2026-11-22). */
   HRESULT hr = S_OK;
   int called = 0;

   wlock(__func__);
   if (wselect_rt(hRTDevice) && wactive->lost) {
      wunlock();
      return D3DDDIERR_DEVICEREMOVED;
   }
   if (wselect_rt(hRTDevice) && ddi.on && ddi.dxgi && ddi.dxgi->pfnPresentCb && src_allocation) {
      called = 1;
      DXGIDDICB_PRESENT p = {0};
      p.hSrcAllocation = src_allocation;
      p.hDstAllocation = dst_allocation;
      p.pDXGIContext = dxgi_context;
      p.hContext = ddi.context;
      unsigned long long t0 = malikm_perf_now();
      uint64_t slow_t0 = mali_slow_now();
      cb_begin("Present", (unsigned)p.hSrcAllocation);
      hr = cb_end("Present", ddi.dxgi->pfnPresentCb(ddi.device, &p), (unsigned)p.hSrcAllocation,
                  (unsigned)p.hDstAllocation);
      malikm_perf_add(4 /* present-cb */, t0);
      MALI_SLOW(slow_t0, "present-cb", "pfnPresentCb 0x%x -> 0x%x, 0x%08lx", src_allocation,
                dst_allocation, (unsigned long)hr);
   }
   if (!called)
      DebugPrintf("ddi-error: present of allocation 0x%x not possible (bound %d, DXGI callbacks %d):"
                  " frame dropped\n", src_allocation, ddi.on, ddi.dxgi != NULL);
   else if (InterlockedIncrement(&said) <= 40 || hr < 0)
      DebugPrintf("present: shared allocation 0x%x -> 0x%x, pfnPresentCb 0x%08lx (%s),"
                  " DXGI context %p\n", src_allocation, dst_allocation, (unsigned long)hr,
                  cb_result_name(hr), dxgi_context);
   wunlock();
   return hr;
}

/* As malikm_present_d3dddi, straight from the read-back map: rows of
 * Stride bytes, R and B exchanged when Rgba. One pass over the frame
 * (d3d10_gdi.c). 0 when the runtime was asked to present (present_result
 * says how that went), -1 when this device is not on the runtime and the
 * caller presents some other way. */
static void
copy_rows(uint8_t *dst, size_t dst_pitch, const uint8_t *src, size_t stride, unsigned w,
          unsigned h, int rgba)
{
   for (unsigned y = 0; y < h; y++) {
      const uint32_t *s = (const uint32_t *)(src + (size_t)y * stride);
      uint32_t *d = (uint32_t *)(dst + (size_t)y * dst_pitch);
      if (!rgba) {
         memcpy(d, s, (size_t)w * 4);
      } else {
         for (unsigned x = 0; x < w; x++) {
            uint32_t p = s[x];
            d[x] = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
         }
      }
   }
}

int
malikm_present_d3dddi_rows(const void *map, unsigned stride, unsigned w, unsigned h, int rgba,
                           void *dxgi_context)
{
   int ret = -1;
   /* With no surface to present from (it could not be made or locked):
    * out of memory, which the runtime takes from a DXGI DDI without
    * removing the device. PresentImpl returns this. */
   HRESULT hr = E_OUTOFMEMORY;
   D3DKMT_HANDLE src = 0, dst = 0;

   wlock(__func__);
   if (!present_target.set || !wselect_rt(present_target.device) || !ddi.on || !ddi.dxgi ||
       !ddi.dxgi->pfnPresentCb)
      goto out;
   ret = 0;
   if (wactive->lost) {
      present_result = D3DDDIERR_DEVICEREMOVED;
      goto out;
   }
   if (present_target.src) {
      /* A primary: into its own allocation. */
      void *cpu = w_lock(present_target.src);
      if (cpu) {
         unsigned long long t0 = malikm_perf_now();
         copy_rows((uint8_t *)cpu, (size_t)w * 4, (const uint8_t *)map, stride, w, h, rgba);
         w_unlock(present_target.src);
         malikm_perf_add(3 /* primary-copy */, t0);
         src = present_target.src;
         dst = present_target.dst;
      }
   } else {
      if (ddi.present && (ddi.present_w != w || ddi.present_h != h)) {
         w_unlock(ddi.present);
         w_destroy(ddi.present);
         ddi.present = 0;
         ddi.present_cpu = NULL;
      }
      if (!ddi.present) {
         MW_ALLOCATION_INFO pi = {0};
         D3DDDI_ALLOCATIONINFO ai = {0};
         pi.Version = MW_ABI_VERSION;
         pi.Flags = MW_ALLOC_NOEXEC;
         pi.Width = w;
         pi.Height = h;
         pi.Pitch = w * 4;
         pi.Format = D3DDDIFMT_X8R8G8B8;
         pi.Size = (uint64_t)w * h * 4;
         ai.pPrivateDriverData = &pi;
         ai.PrivateDriverDataSize = sizeof(pi);
         if (w_create(&ai) >= 0) {
            w_make_resident(ai.hAllocation);
            ddi.present = ai.hAllocation;
            ddi.present_w = w;
            ddi.present_h = h;
         }
      }
      if (ddi.present && !ddi.present_cpu)
         ddi.present_cpu = w_lock(ddi.present);
      if (ddi.present && ddi.present_cpu) {
         copy_rows((uint8_t *)ddi.present_cpu, (size_t)w * 4, (const uint8_t *)map, stride, w, h,
                   rgba);
         src = ddi.present;
      }
   }
   if (src) {
      DXGIDDICB_PRESENT p = {0};
      p.hSrcAllocation = src;
      p.hDstAllocation = dst;
      p.pDXGIContext = dxgi_context;
      p.hContext = ddi.context;
      unsigned long long t0 = malikm_perf_now();
      cb_begin("Present", (unsigned)p.hSrcAllocation);
      hr = cb_end("Present", ddi.dxgi->pfnPresentCb(ddi.device, &p), (unsigned)p.hSrcAllocation,
                  (unsigned)p.hDstAllocation);
      malikm_perf_add(4 /* present-cb */, t0);
   }
   present_result = hr;
out:
   wunlock();
   return ret;
}

/* Present for d3d10umd on the hardware runtime: Bgrx is the frame, linear
 * and top-down; it is copied into a surface of the runtime device and
 * handed to DXGI, which has maliwddm blt it (on the CPU, for now) to the
 * screen. 0 if presented; -1 if not bound to the runtime (the caller falls
 * back to GDI). */
int
malikm_present_d3dddi(const void *bgrx, unsigned w, unsigned h, void *dxgi_context)
{
   int ret = -1;

   static volatile LONG said = 0;

   wlock(__func__);
   if (!present_target.set || !wselect_rt(present_target.device) || !ddi.on || !ddi.dxgi ||
       !ddi.dxgi->pfnPresentCb) {
      if (InterlockedIncrement(&said) <= 20)
         DebugPrintf("present: not through DXGI (bound %d, dxgi callbacks %p)\n",
                     ddi.on, (void *)ddi.dxgi);
      goto out;
   }
   /* From here on this is the runtime's device: a frame that cannot be
    * presented is dropped and the runtime told. Not -1: the caller would
    * take the runtime's DXGI context for its own D3DKMT_PRESENT and draw
    * into whatever window that reads as. */
   ret = 0;
   present_result = wactive->lost ? D3DDDIERR_DEVICEREMOVED : E_OUTOFMEMORY;
   if (wactive->lost)
      goto out;
   if (present_target.set && present_target.src) {
      /* A primary: copy the frame into its own allocation and present that. */
      unsigned long long t0 = malikm_perf_now();
      void *cpu = w_lock(present_target.src);
      HRESULT hr = E_OUTOFMEMORY;       /* E_FAIL would remove the device */

      if (cpu) {
         DXGIDDICB_PRESENT p = {0};
         memcpy(cpu, bgrx, (size_t)w * h * 4);
         w_unlock(present_target.src);
         malikm_perf_add(3 /* primary-copy */, t0);
         p.hSrcAllocation = present_target.src;
         p.hDstAllocation = present_target.dst;
         p.pDXGIContext = dxgi_context;
         p.hContext = ddi.context;
         t0 = malikm_perf_now();
         cb_begin("Present", (unsigned)p.hSrcAllocation);
      hr = cb_end("Present", ddi.dxgi->pfnPresentCb(ddi.device, &p), (unsigned)p.hSrcAllocation,
                  (unsigned)p.hDstAllocation);
         malikm_perf_add(4 /* present-cb */, t0);
      }
      present_result = hr;
      if (InterlockedIncrement(&said) <= 20)
         DebugPrintf("present: primary 0x%x -> 0x%x, %ux%u, lock %p, pfnPresentCb 0x%08lx\n",
                     (unsigned)present_target.src, (unsigned)present_target.dst, w, h, cpu,
                     (unsigned long)hr);
      goto out;
   }
   if (ddi.present && (ddi.present_w != w || ddi.present_h != h)) {
      w_unlock(ddi.present);
      w_destroy(ddi.present);
      ddi.present = 0;
      ddi.present_cpu = NULL;
   }
   if (!ddi.present) {
      MW_ALLOCATION_INFO pi = {0};
      D3DDDI_ALLOCATIONINFO ai = {0};
      pi.Version = MW_ABI_VERSION;
      pi.Flags = MW_ALLOC_NOEXEC;
      pi.Width = w;
      pi.Height = h;
      pi.Pitch = w * 4;
      pi.Format = D3DDDIFMT_X8R8G8B8;
      pi.Size = (uint64_t)w * h * 4;
      ai.pPrivateDriverData = &pi;
      ai.PrivateDriverDataSize = sizeof(pi);
      if (w_create(&ai) < 0)
         goto out;
      w_make_resident(ai.hAllocation);
      ddi.present = ai.hAllocation;
      ddi.present_w = w;
      ddi.present_h = h;
   }
   if (!ddi.present_cpu)        /* not locked then, or before */
      ddi.present_cpu = w_lock(ddi.present);
   if (!ddi.present_cpu)
      goto out;
   memcpy(ddi.present_cpu, bgrx, (size_t)w * h * 4);

   DXGIDDICB_PRESENT p = {0};
   p.hSrcAllocation = ddi.present;
   p.pDXGIContext = dxgi_context;
   p.hContext = ddi.context;
   cb_begin("Present", (unsigned)p.hSrcAllocation);
   HRESULT hr = cb_end("Present", ddi.dxgi->pfnPresentCb(ddi.device, &p), (unsigned)p.hSrcAllocation,
                  (unsigned)p.hDstAllocation);
   present_result = hr;
   if (InterlockedIncrement(&said) <= 20)
      DebugPrintf("present: %ux%u, pfnPresentCb 0x%08lx, DXGI context %p\n", w, h,
                  (unsigned long)hr, dxgi_context);
   if (trace_on() && hr < 0)
      fprintf(stderr, "malikm: pfnPresentCb failed\n");
out:
   wunlock();
   return ret;
}

/* The current device's state goes: its allocations went with the runtime's
 * device. Device 0 is current afterwards. */
static void
wdev_forget(struct wdev *dev)
{
   /* Nothing of it runs any more: its fences, which its syncobjs and those of
    * other devices name by place and number, are done. The next device here
    * takes the numbers after them. Were it to start at 1 again, all it
    * submitted would be done at once, and its buffers used again under the
    * GPU, until it had submitted as much as this one. */
   if (sdone[dev - wdevs] < wseq)
      sdone[dev - wdevs] = wseq;
   wmerge_drop();               /* a chain kept for merging dies with its device */
   for (uint32_t i = 0; i < wbo_cap; i++)
      if (wbo[i].h && wbo[i].dummy && wbo[i].cpu)
         VirtualFree(wbo[i].cpu, 0, MEM_RELEASE);
   free(wbo);
   free(wdead);
   if (ddi.last_event)
      CloseHandle(ddi.last_event);
   wring_free();
   if (dev->lost)
      InterlockedDecrement(&wlost_count);
   if (dev->suspect)
      InterlockedDecrement(&wsuspect_count);
   wselect(&wdevs[0]);
}

/* Device 0 goes, lost and with no buffer left on it: the next wdev0_init
 * makes another. Under wddm_lock, with device 0 current. */
static void
wdev0_drop(void)
{
   const struct wstate none = {0};
   D3DKMT_DESTROYDEVICE dd = {0};

   dd.hDevice = wdevice;
   wdev_forget(&wdevs[0]);
   wload(&none);
   wseq = sdone[0];
   memset(&wdevs[0], 0, sizeof(wdevs[0]));
   wdevs[0].used = 1;
   if (kmt.DestroyDevice)
      kmt.DestroyDevice(&dd);
   wdev0 = -1;
}

/*
 * A kernel device of its own for a VkDevice.
 *
 * Every VkDevice of a process, and every VkInstance, was on device 0. After a
 * TDR dxgkrnl takes nothing more from a device it holds to blame, and after a
 * restart of the adapter from none: the program was told
 * VK_ERROR_DEVICE_LOST, did what one does then, destroyed its VkDevice and
 * made another, and that one was on the same kernel device and as dead. Only
 * a new process got the Mali back.
 *
 * Returns an fd for Mesa, which closes it, or -1; *token is for
 * malikm_close_device, after that. With no maliwddm (malikm, MALIKM_FAKE) the
 * fd is as good as any other and there is no token.
 */
int
malikm_open_device(void **token)
{
   MW_ESCAPE_GPU_INFO_DATA g = {0};
   struct wdev *was, *d = NULL;
   NTSTATUS st;
   int fd = -1;

   *token = NULL;
   if (fake_on() || !wddm_on())
      return placeholder_fd();
   wlock(__func__);
   was = wactive;
   /* The physical device's own (its clock, a second VkInstance). */
   wselect(&wdevs[0]);
   if (wdev0_init()) {
      wselect(was);
      wunlock();
      errno = ENODEV;
      return -1;
   }
   for (int i = 1; i < WDEV_MAX && !d; i++)
      if (!wdevs[i].used)
         d = &wdevs[i];
   if (!d) {
      wselect(was);
      wunlock();
      errno = EMFILE;
      return -1;
   }
   memset(d, 0, sizeof(*d));
   d->used = 1;
   d->st.wseq = sdone[d - wdevs];
   wselect(d);
   /* On the adapter as it was found, unless it is gone. */
   g.Code = MW_ESCAPE_GPU_INFO;
   st = kmt_escape(0, &g, sizeof(g));
   if ((st >= 0 && g.Count != 0 && g.Valid != 0 && !wdev_kernel(&g, &st)) || wdev_find() == 0)
      fd = placeholder_fd();
   if (fd < 0) {
      D3DKMT_DESTROYDEVICE dd = {0};
      dd.hDevice = wdevice;
      wdev_forget(d);
      memset(d, 0, sizeof(*d));
      if (dd.hDevice && kmt.DestroyDevice)
         kmt.DestroyDevice(&dd);
      errno = ENODEV;
   } else {
      /* Whoever had this number has closed it. */
      for (int i = 0; i < WDEV_MAX; i++)
         for (int k = 0; k < wdevs[i].nfds; k++)
            if (wdevs[i].fds[k] == fd)
               wdevs[i].fds[k--] = wdevs[i].fds[--wdevs[i].nfds];
      d->fds[0] = fd;
      d->nfds = 1;
      *token = d;
   }
   wselect(was);
   wunlock();
   return fd;
}

/* The VkDevice is gone, and all it had: its kernel device goes. */
void
malikm_close_device(void *token)
{
   struct wdev *d = token, *was;
   D3DKMT_DESTROYDEVICE dd = {0};

   if (!d)
      return;
   wlock(__func__);
   was = wactive;
   wselect(d);
   (void)wddm_idle("device-close");
   dd.hDevice = wdevice;
   wdev_forget(d);              /* device 0 is current */
   memset(d, 0, sizeof(*d));
   if (kmt.DestroyDevice)
      kmt.DestroyDevice(&dd);   /* and with it what it still had */
   if (was != d)
      wselect(was);
   wunlock();
}

/* What VidMm lets this process have of the GPU's memory, and what it has, in
 * bytes. 0 if it does not say. */
int
malikm_memory_info(uint64_t *budget, uint64_t *used)
{
   int ok = 0;

   *budget = *used = 0;
   if (fake_on() || !wddm_on() || !kmt.QueryVideoMemoryInfo)
      return 0;
   wlock(__func__);
   /* An adapter with no memory of its own has it all in one of the two. */
   for (int group = 0; group < 2; group++) {
      D3DKMT_QUERYVIDEOMEMORYINFO m;
      memset(&m, 0, sizeof(m));
      m.hAdapter = wadapter;
      m.MemorySegmentGroup = group ? D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL
                                   : D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL;
      if (kmt.QueryVideoMemoryInfo(&m) < 0)
         continue;
      *budget += m.Budget;
      *used += m.CurrentUsage;
      ok = 1;
   }
   wunlock();
   return ok && *budget;
}

/* The runtime's device and callbacks, from d3d10umd's CreateDevice. 0 if
 * this is maliwddm's adapter and Panfrost now goes through the callbacks. */
int
malikm_bind_d3dddi(HANDLE hRTAdapter, HANDLE hRTDevice, const void *pKTCallbacks,
                   const void *pDXGIBaseCallbacks)
{
   const D3DDDI_DEVICECALLBACKS *cb = pKTCallbacks;
   MW_ESCAPE_GPU_INFO_DATA g = {0};
   int ret = -1;

   if (!cb || !cb->pfnEscapeCb || !cb->pfnAllocateCb || !cb->pfnRenderCb || !cb->pfnCreateContextCb ||
       !cb->pfnDeallocateCb || !cb->pfnLockCb || !cb->pfnUnlockCb ||
       !cb->pfnSignalSynchronizationObject2Cb) {
      DebugPrintf("bind: the runtime's callbacks are incomplete (%p)\n", (void *)cb);
      return -1;
   }
   wlock(__func__);
   /* This device's own set of state: a free one, or the one a destroyed
    * device with the same handle left behind. */
   struct wdev *dev = NULL;
   for (int i = 1; i < WDEV_MAX; i++)
      if (wdevs[i].used && wdevs[i].rt_device == hRTDevice)
         dev = &wdevs[i];
   for (int i = 1; i < WDEV_MAX && !dev; i++)
      if (!wdevs[i].used)
         dev = &wdevs[i];
   wbinding = NULL;
   if (!dev) {
      wunlock();
      DebugPrintf("bind: runtime device %p: no free device slot\n", hRTDevice);
      return -1;
   }
   if (dev->used) {
      /* Left over: its allocations went with the runtime's device. */
      wselect(dev);
      wdev_forget(dev);
   }
   memset(dev, 0, sizeof(*dev));
   dev->used = 1;
   dev->rt_device = hRTDevice;
   dev->st.wseq = sdone[dev - wdevs];
   wselect(dev);
   /* Ask the adapter through the callbacks: a software runtime routes them
    * to d3d10umd's own D3DKMT stubs, which fail. */
   D3DDDICB_ESCAPE e = {0};
   e.hDevice = hRTDevice;
   e.pPrivateDriverData = &g;
   e.PrivateDriverDataSize = sizeof(g);
   g.Code = MW_ESCAPE_GPU_INFO;
   HRESULT ehr = cb->pfnEscapeCb(hRTAdapter, &e), chr = E_FAIL;
   if (ehr >= 0 && g.Count != 0 && g.Valid != 0) {
      D3DDDICB_CREATECONTEXT c = {0};
      /* The KMD names the node for this device: dwm's own with G610Csg 3
       * (its fences then complete apart from other programs'), else 0. */
      c.NodeOrdinal = MwGpuInfoNode(&g);
      c.EngineAffinity = 1;
      chr = cb->pfnCreateContextCb(hRTDevice, &c);
      if (chr >= 0) {
         ddi.on = 1;
         ddi.adapter = hRTAdapter;
         ddi.device = hRTDevice;
         ddi.context = c.hContext;
         ddi.cb = *cb;
         ddi.dxgi = pDXGIBaseCallbacks;
         wcmd = c.pCommandBuffer;
         wcmd_size = c.CommandBufferSize;
         walloc = c.pAllocationList;
         walloc_size = c.AllocationListSize;
         wpatch = c.pPatchLocationList;
         wpatch_size = c.PatchLocationListSize;
         wgpu = g;
         wddm = 1;
         ret = 0;
      }
   }
   if (ret == 0) {
      wbinding = dev;
   } else {
      wselect(&wdevs[0]);
      memset(dev, 0, sizeof(*dev));
   }
   wunlock();
   /* Why a process does or does not get the Mali: without this the only
    * sign is "screen softpipe" a few lines later. */
   DebugPrintf("bind: runtime device %p: %s (GPU info escape 0x%08lx, %u params, valid 0x%llx;"
               " create context 0x%08lx)\n", hRTDevice, ret == 0 ? "bound" : "NOT bound",
               (unsigned long)ehr, (unsigned)g.Count, (unsigned long long)g.Valid,
               (unsigned long)chr);
   if (trace_on())
      fprintf(stderr, "malikm: bind to the runtime device %p: %s\n", hRTDevice,
              ret == 0 ? "yes, through its callbacks" : "no (not maliwddm, or software runtime)");
   return ret;
}

/* Is this runtime device lost? For d3d10umd, which tells the runtime. No
 * lock and no question to the kernel while no device of the process is. */
static int flost;               /* MALIKM_FAKE_LOST, reached */

int
malikm_device_lost(void *hRTDevice)
{
   int lost = 0;

   if (flost)
      return 1;
   if (!wlost_count && !wsuspect_count)
      return 0;
   wlock(__func__);
   for (int i = 1; i < WDEV_MAX; i++) {
      struct wdev *d = &wdevs[i];
      if (!d->used || d->rt_device != (HANDLE)hRTDevice)
         continue;
      if (d->suspect && !d->lost) {
         wselect(d);
         w_ask_suspect();
      }
      lost = d->lost;
   }
   wunlock();
   return lost;
}

/* The device's screen exists (or will not): fds seen on this thread from
 * now on are looked up, not adopted. */
void
malikm_bind_done(void)
{
   wbinding = NULL;
}

/* DestroyDevice: the runtime's device is going, and its allocations with
 * it. Forget the device. */
void
malikm_unbind_d3dddi(void *hRTDevice)
{
   wlock(__func__);
   for (int i = 1; i < WDEV_MAX; i++) {
      struct wdev *dev = &wdevs[i];
      if (!dev->used || dev->rt_device != (HANDLE)hRTDevice)
         continue;
      wselect(dev);
      unsigned live = 0;
      for (uint32_t k = 0; k < wbo_cap; k++)
         live += wbo[k].h != 0;
      DebugPrintf("unbind: runtime device %p, %u buffer(s) still open, %u waiting to be"
                  " destroyed\n", hRTDevice, live, (unsigned)wdead_n);
      wdev_forget(dev);
      memset(dev, 0, sizeof(*dev));
   }
   if (wbinding && !wbinding->used)
      wbinding = NULL;
   wunlock();
}

static struct wbo *
wddm_bo(uint32_t h)
{
   return h && h <= wbo_cap && wbo[h - 1].h ? &wbo[h - 1] : NULL;
}

static int
wddm_bo_is_resource(int fd, uint32_t handle, unsigned *dev)
{
   int ret;

   wlock(__func__);
   wselect_fd(fd);
   *dev = (unsigned)(wactive - wdevs);
   struct wbo *bo = wddm_bo(handle);
   ret = bo && ((bo->rt_resource && !bo->released) || bo->vdec || bo->present);
   wunlock();
   return ret;
}

/*
 * Zero-copy decode (Mesa patch 0082, Video.cpp; docs/VIDEO-DECODE.md, V3b):
 * the VDPU383 writes the picture into the pages of the application's NV12
 * texture, which vdpu383.sys gets from maliwddm (MW_ESCAPE_VDEC_EXPORT,
 * video/vdpu383/vdpu383_import.h).
 *
 * malikm_vdec_mark: the BO of such a texture. Exporting it succeeds from
 * now on (drmPrimeHandleToFD above), so Panfrost marks it shared: it is
 * never swapped for a fresh BO when mapped for writing, which would leave
 * the decoder writing the old pages, and it does not go back to the BO
 * cache when freed, so its allocation is destroyed at once and the KMD
 * makes the decoder let go of the pages. 0 on success.
 *
 * malikm_vdec_export: the export token and the size in pages of the BO's
 * allocation; the same token while the export lasts. 0 on success; -1 if
 * the KMD refuses (zero copy off, not resident) or the BO is not marked.
 */
int
malikm_vdec_mark(void *hRTDevice, unsigned gem)
{
   int ret = -1;

   wlock(__func__);
   if (wddm_on() && wselect_rt(hRTDevice)) {
      struct wbo *bo = wddm_bo(gem);
      if (bo && !bo->released) {
         bo->vdec = 1;
         ret = 0;
      }
   }
   wunlock();
   return ret;
}

int
malikm_vdec_export(void *hRTDevice, unsigned gem, unsigned long long *token, unsigned *pages)
{
   MW_ESCAPE_VDEC_EXPORT_DATA x;
   int ret = -1;

   memset(&x, 0, sizeof(x));
   wlock(__func__);
   if (wddm_on() && wselect_rt(hRTDevice)) {
      struct wbo *bo = wddm_bo(gem);
      if (bo && bo->vdec && !bo->released) {
         x.Code = MW_ESCAPE_VDEC_EXPORT;
         x.hAllocation = bo->h;
         if (w_escape(&x, sizeof(x)) >= 0 && x.Token && x.Pages) {
            *token = x.Token;
            *pages = x.Pages;
            ret = 0;
         }
      }
   }
   wunlock();
   return ret;
}

/*
 * Shared resources (D3D10_DDI_RESOURCE_MISC_SHARED): one process renders
 * into the surface and another samples it, with no copy in between
 * (LogonUI.exe and dwm.exe: the logon screen). So the buffer Panfrost
 * renders into has to be an allocation the runtime knows as the resource's:
 * made through pfnAllocateCb with the runtime's resource handle on the
 * creating side, and on the opening side the allocation handle the runtime
 * passes to OpenResource. maliwddm gives an allocation one GPU address for
 * its whole life in the one address space all processes share, so both
 * sides see the same GPU address.
 *
 * d3d10umd brackets screen->resource_create with malikm_shared_begin_* and
 * malikm_shared_end on the calling thread; the first CREATE_BO in between
 * becomes (create) or wraps (open) that allocation. The template has
 * PIPE_BIND_SHARED, which keeps Panfrost away from its BO cache and makes
 * the layout linear on both sides.
 */
#define SHARED_CREATE 1
#define SHARED_OPEN   2
#define SHARED_PRIMARY 3        /* malikm_primary_begin_create, below */
#define SHARED_PRESENT 4        /* malikm_present_begin_create, below */
#define SHARED_KMT 5            /* malikm_shared_open, below */
#define SHARED_PRIV_MAX 128

static __declspec(thread) struct {
   int mode;                    /* 0, SHARED_CREATE, SHARED_OPEN */
   int done;                    /* a BO took the allocation */
   HANDLE device;               /* the runtime device of the resource */
   void *rt_resource;
   unsigned w, h;
   unsigned pitch, vidpn_source;   /* a primary's */
   int ten_bit;                 /* a primary's: R10G10B10A2, else BGRA8 */
   int afbc;                       /* a primary's: compressed (malikm_primary_afbc) */
   unsigned char priv[SHARED_PRIV_MAX];
   unsigned priv_size;
   D3DKMT_HANDLE allocation;    /* open: in; create: out */
   D3DKMT_HANDLE kmt_resource;  /* SHARED_KMT's */
} shared_next;

void
malikm_shared_begin_create(void *hRTDevice, void *hRTResource, unsigned w, unsigned h,
                           const void *desc, unsigned desc_size)
{
   memset(&shared_next, 0, sizeof(shared_next));
   if (desc_size > SHARED_PRIV_MAX) {
      DebugPrintf("shared create: description of %u bytes does not fit\n", desc_size);
      return;
   }
   shared_next.mode = SHARED_CREATE;
   shared_next.device = hRTDevice;
   shared_next.rt_resource = hRTResource;
   shared_next.w = w;
   shared_next.h = h;
   memcpy(shared_next.priv, desc, desc_size);
   shared_next.priv_size = desc_size;
}

/*
 * A Direct3D 11 texture of this process, made by our own UMD with
 * D3D11_RESOURCE_MISC_SHARED, as a buffer of a Vulkan device: the swap chain
 * that presents through Direct3D copies its frames there on the GPU
 * (mesa-patches/vulkan/0015).
 *
 * Share is what IDXGIResource::GetSharedHandle gives. The kernel opens the
 * texture's allocation on the device behind fd; the next buffer Mesa makes on
 * this thread takes it (malikm_shared_taken says whether one did), and
 * closing that buffer closes it. The texture must be w by h, 4 bytes a pixel,
 * and is linear with rows of *pitch bytes: how the UMD makes every shared
 * texture (mesa-patches/0099). 0, or -1 with nothing opened.
 *
 * Nothing orders the two devices' work on it: the caller waits on the CPU.
 */
struct shared_desc {            /* SharedResourceDesc, mesa-patches/0034 */
   uint32_t magic[2], size, target, pipe_format, width, height, depth, array_size, last_level;
   uint32_t nr_samples, nr_storage_samples, bind, usage, dxgi_format, mip_levels;
};

static int
shared_desc_fits(const uint8_t *p, size_t n, unsigned w, unsigned h)
{
   for (size_t at = 0; p && at + sizeof(struct shared_desc) <= n; at += 4) {
      struct shared_desc d;
      memcpy(&d, p + at, sizeof(d));
      if (d.magic[0] == 0x494c414d && d.magic[1] == 0x31524853 && d.size == sizeof(d))
         return d.width == w && d.height == h && d.array_size <= 1 && d.last_level == 0 && d.nr_samples <= 1;
   }
   return 0;
}

int
malikm_shared_open(int fd, void *share, unsigned w, unsigned h, unsigned *pitch, uint64_t *size)
{
   D3DKMT_QUERYRESOURCEINFO q;
   D3DKMT_OPENRESOURCE o;
   D3DDDI_OPENALLOCATIONINFO oa;
   MW_ESCAPE_ALLOC_INFO_DATA where = {0};
   uint8_t *data = NULL;
   const char *step = NULL;
   NTSTATUS st = 0;

   *pitch = (w * 4 + 63) & ~63u;
   *size = (uint64_t)*pitch * h;
   memset(&shared_next, 0, sizeof(shared_next));
   if (fake_on())
      return 0;                 /* a buffer of the emulated driver's own */
   if (!wddm_on() || !kmt.QueryResourceInfo || !kmt.OpenResource)
      return -1;
   memset(&q, 0, sizeof(q));
   memset(&o, 0, sizeof(o));
   memset(&oa, 0, sizeof(oa));
   wlock(__func__);
   wselect_fd(fd);
   q.hDevice = o.hDevice = wdevice;
   q.hGlobalShare = o.hGlobalShare = (D3DKMT_HANDLE)(uintptr_t)share;
   st = wactive->lost ? -1 : kmt.QueryResourceInfo(&q);
   if (st < 0 || q.NumAllocations != 1) {
      step = "QueryResourceInfo";
   } else {
      size_t total = (size_t)q.PrivateRuntimeDataSize + q.ResourcePrivateDriverDataSize +
                     q.TotalPrivateDriverDataSize;
      data = calloc(1, total + 1);
      o.NumAllocations = 1;
      o.pOpenAllocationInfo = &oa;
      o.pPrivateRuntimeData = data;
      o.PrivateRuntimeDataSize = q.PrivateRuntimeDataSize;
      o.pResourcePrivateDriverData = data + q.PrivateRuntimeDataSize;
      o.ResourcePrivateDriverDataSize = q.ResourcePrivateDriverDataSize;
      o.pTotalPrivateDriverDataBuffer = data + q.PrivateRuntimeDataSize + q.ResourcePrivateDriverDataSize;
      o.TotalPrivateDriverDataBufferSize = q.TotalPrivateDriverDataSize;
      st = data ? kmt.OpenResource(&o) : -1;
      if (st < 0) {
         step = "OpenResource";
      } else {
         where.Code = MW_ESCAPE_ALLOC_INFO;
         where.hAllocation = oa.hAllocation;
         st = w_escape(&where, sizeof(where));
         if (st < 0 || !where.GpuVa || where.Size < *size)
            step = "its address";
         else if (!shared_desc_fits(data, total, w, h))
            step = "its description";
      }
   }
   if (step) {
      if (o.hResource) {
         D3DKMT_DESTROYALLOCATION da = {0};
         da.hDevice = wdevice;
         da.hResource = o.hResource;
         kmt.DestroyAllocation(&da);
      }
   } else {
      shared_next.mode = SHARED_KMT;
      shared_next.allocation = oa.hAllocation;
      shared_next.kmt_resource = o.hResource;
   }
   wunlock();
   free(data);
   DebugPrintf("shared kmt: %ux%u, %s 0x%08lx, allocation 0x%x at GPU 0x%llx, %llu bytes\n", w, h,
               step ? step : "opened", (unsigned long)st, (unsigned)oa.hAllocation,
               (unsigned long long)where.GpuVa, (unsigned long long)where.Size);
   return step ? -1 : 0;
}

/* Did a buffer take what malikm_shared_open opened? If not it is closed. */
int
malikm_shared_taken(int fd)
{
   int taken = shared_next.mode != SHARED_KMT || shared_next.done;

   if (!taken) {
      D3DKMT_DESTROYALLOCATION da = {0};
      wlock(__func__);
      wselect_fd(fd);
      da.hDevice = wdevice;
      da.hResource = shared_next.kmt_resource;
      kmt.DestroyAllocation(&da);
      wunlock();
   }
   memset(&shared_next, 0, sizeof(shared_next));
   return taken;
}

void
malikm_shared_begin_open(void *hRTDevice, void *hRTResource, unsigned hAllocation)
{
   memset(&shared_next, 0, sizeof(shared_next));
   shared_next.mode = SHARED_OPEN;
   shared_next.device = hRTDevice;
   shared_next.rt_resource = hRTResource;
   shared_next.allocation = hAllocation;
}

/*
 * A primary Panfrost renders into.
 *
 * malikm_primary_create (above) gives the runtime an allocation next to
 * Panfrost's own buffer, and every present copies the frame from one to the
 * other on the CPU. A primary can instead be made the way a shared resource
 * is: the buffer Panfrost creates between this call and malikm_shared_end is
 * the runtime's primary allocation itself, made through pfnAllocateCb with
 * the resource handle and the Primary flag. maliwddm already gives every
 * allocation, primaries included, a GPU address and maps its pages there
 * when VidMm makes it resident, so nothing changes in the kernel. A present
 * of such a primary is malikm_present_allocation: no pixel is touched.
 *
 * Pitch is the row pitch Panfrost will use (the caller checks afterwards
 * that it did); maliwddm copies the primary to the framebuffer with it.
 * Ten_bit: the buffer is R10G10B10A2, which only a maliwddm that said
 * Primary10 is told (MW_UMD_ADAPTER_INFO).
 * The allocation goes back through malikm_shared_destroy.
 */
void
malikm_primary_begin_create(void *hRTDevice, void *hRTResource, unsigned w, unsigned h,
                            unsigned pitch, unsigned vidpn_source, int ten_bit)
{
   memset(&shared_next, 0, sizeof(shared_next));
   shared_next.mode = SHARED_PRIMARY;
   shared_next.device = hRTDevice;
   shared_next.rt_resource = hRTResource;
   shared_next.w = w;
   shared_next.h = h;
   shared_next.pitch = pitch;
   shared_next.vidpn_source = vidpn_source;
   shared_next.ten_bit = ten_bit;
}

/*
 * Between malikm_primary_begin_create and the buffer's creation: may this
 * primary be compressed? The DRM modifier to make it with, 0 for linear.
 * maliwddm says (AfbcScanOut, docs/SCANOUT.md; the RK3588 only, off by
 * default), and is asked every time: it takes a yes back for good when
 * something needed to read a primary. The allocation then says it is.
 */
unsigned long long
malikm_primary_afbc(void)
{
   MW_ESCAPE_AFBC_DATA d = {0};

   wlock(__func__);
   if (shared_next.mode == SHARED_PRIMARY && wselect_rt(shared_next.device) && ddi.on) {
      d.Code = MW_ESCAPE_AFBC;
      d.Source = shared_next.vidpn_source;
      d.Width = shared_next.w;
      d.Height = shared_next.h;
      d.Pitch = shared_next.pitch;
      if (w_escape(&d, sizeof(d)) < 0)
         d.Allowed = 0;
      shared_next.afbc = d.Allowed != 0;
   }
   wunlock();
   if (!d.Allowed)
      return 0;
   DebugPrintf("primary: compressed, %ux%u source %u\n", d.Width, d.Height, d.Source);
   return MW_AFBC_MODIFIER;
}

/*
 * The surface a window's blt model present is copied into on the GPU and
 * blted from by maliwddm (d3d10umd PresentCopyEnsure). The buffer Panfrost
 * creates between this call and malikm_shared_end is an allocation of this
 * device's like any other BO, with two differences: maliwddm is told its
 * size and pitch, as it is for the allocation the read-back path presents
 * from, and MW_ALLOC_CACHED has VidMm back it with cached pages, which the
 * kernel reads at memory speed. It belongs to no runtime resource and goes
 * away at its GEM_CLOSE. Nothing may map it in user mode: the CPU's caches
 * are not coherent with what the GPU writes, and only maliwddm invalidates
 * them.
 */
void
malikm_present_begin_create(void *hRTDevice, unsigned w, unsigned h, unsigned pitch)
{
   memset(&shared_next, 0, sizeof(shared_next));
   shared_next.mode = SHARED_PRESENT;
   shared_next.device = hRTDevice;
   shared_next.w = w;
   shared_next.h = h;
   shared_next.pitch = pitch;
}

/* RotateResourceIdentities gave the primary, or the shared swap chain
 * buffer, on this allocation to another runtime resource: it is that
 * resource's deallocation that returns it. */
void
malikm_primary_rebind(void *hRTDevice, unsigned allocation, void *hRTResource)
{
   wlock(__func__);
   if (wselect_rt(hRTDevice)) {
      for (uint32_t i = 0; i < wbo_cap; i++) {
         if (wbo[i].h == allocation && (wbo[i].primary || wbo[i].rt_resource) &&
             !wbo[i].released)
            wbo[i].rt_resource = hRTResource;
      }
   }
   wunlock();
}

/*
 * A device removed inside pfnRenderCb: the runtime does not say what
 * D3DKMTRender answered, and its callback returns S_OK. Ask the kernel
 * again, on the same context and buffers, with a command maliwddm refuses:
 * STATUS_INVALID_PARAMETER (0xC000000D) then means dxgkrnl took the
 * allocation list and reached the driver, anything else is dxgkrnl's own
 * refusal. Then each allocation alone, as written and as read, to find the
 * one it refuses. Nothing is queued: the refused command runs no job.
 */
static void
render_probe(unsigned allocations, unsigned command_length)
{
   static KMT_FN render;
   static volatile LONG done;
   MW_COMMAND saved_cmd;
   D3DDDI_ALLOCATIONLIST saved_first;
   D3DDDI_ALLOCATIONLIST *list;
   D3DKMT_RENDER r;
   NTSTATUS st;
   unsigned refused = 0;

   if (!ddi.on || !wcmd || !walloc || !allocations || allocations > walloc_size ||
       wcmd_size < sizeof(MW_COMMAND) || InterlockedIncrement(&done) > 2)
      return;
   if (!render)
      render = kmt_resolve("Render");
   if (!render)
      return;
   list = malloc(allocations * sizeof(*list));
   if (!list)
      return;
   memcpy(list, walloc, allocations * sizeof(*list));
   saved_cmd = *(MW_COMMAND *)wcmd;
   saved_first = walloc[0];
   memset(wcmd, 0xFF, sizeof(MW_COMMAND));       /* no MW_CMD_JOB: refused by MwRender */

   memset(&r, 0, sizeof(r));
   r.hContext = (D3DKMT_HANDLE)(uintptr_t)ddi.context;
   r.CommandLength = sizeof(MW_COMMAND);
   r.AllocationCount = allocations;
   st = render(&r);
   DebugPrintf("removed:   D3DKMTRender again, context 0x%x, %u allocations (%u command bytes"
               " were sent), a refused command: 0x%08lx\n", (unsigned)r.hContext, allocations,
               command_length, (unsigned long)st);
   for (unsigned i = 0; i < allocations && refused < 12; i++) {
      NTSTATUS w, rd;
      struct wbo *bo = NULL;

      for (uint32_t k = 0; k < wbo_cap && !bo; k++)
         if (wbo[k].h == list[i].hAllocation)
            bo = &wbo[k];
      memset(&walloc[0], 0, sizeof(walloc[0]));
      walloc[0].hAllocation = list[i].hAllocation;
      walloc[0].WriteOperation = 1;
      memset(&r, 0, sizeof(r));
      r.hContext = (D3DKMT_HANDLE)(uintptr_t)ddi.context;
      r.CommandLength = sizeof(MW_COMMAND);
      r.AllocationCount = 1;
      w = render(&r);
      walloc[0].WriteOperation = 0;
      memset(&r, 0, sizeof(r));
      r.hContext = (D3DKMT_HANDLE)(uintptr_t)ddi.context;
      r.CommandLength = sizeof(MW_COMMAND);
      r.AllocationCount = 1;
      rd = render(&r);
      if (w == (NTSTATUS)0xC000000D && rd == (NTSTATUS)0xC000000D)
         continue;
      refused++;
      DebugPrintf("removed:   allocation %u of %u, 0x%x (%s%s%s, %llu bytes): written 0x%08lx,"
                  " read 0x%08lx\n", i, allocations, (unsigned)list[i].hAllocation,
                  bo && bo->opened ? "opened" : bo && bo->rt_resource ? "runtime resource" : "own",
                  bo && bo->primary ? ", primary" : "", bo && bo->released ? ", released" : "",
                  bo ? (unsigned long long)bo->size : 0ull, (unsigned long)w, (unsigned long)rd);
   }
   if (!refused)
      DebugPrintf("removed:   no allocation is refused alone (0xC000000D for each, written and"
                  " read)\n");
   walloc[0] = saved_first;
   *(MW_COMMAND *)wcmd = saved_cmd;
   free(list);
}

/* The runtime removed this device (it moved the device's function table,
 * RelocateDeviceFuncs). Nothing here can learn why; what this device last
 * submitted, and which runtime resources each submission named, goes into
 * the log next to the line that says so. */
void
malikm_note_removed(void *hRTDevice)
{
   DWORD now = GetTickCount();
   unsigned live = 0, shared = 0, opened_released = 0;
   int locked = 0, nested = wddm_held;

   /* Never wait for the lock here. Called on a thread that already holds
    * it (the runtime moving the table from inside a callback this shim
    * made), AcquireSRWLockExclusive never returned: dwm.exe stopped
    * composing for good and every new window hung (2026-11-24). Another
    * thread may hold it for long, too, so only a short try. */
   if (!nested) {
      for (int i = 0; i < 20 && !locked; i++) {
         locked = TryAcquireSRWLockExclusive(&wddm_lock);
         if (!locked)
            Sleep(1);
      }
      if (locked)
         wddm_held = 1;
   }
   DebugPrintf("removed: device %p, %s\n", hRTDevice,
               nested ? "inside a call that holds the shim lock (a callback made under it)" :
               locked ? "shim lock taken" : "shim lock busy on another thread; BOs not counted");
   if (locked && wselect_rt(hRTDevice)) {
      for (uint32_t i = 0; i < wbo_cap; i++) {
         if (!wbo[i].h)
            continue;
         live++;
         if (wbo[i].rt_resource)
            shared++;
         if (wbo[i].rt_resource && wbo[i].released)
            opened_released++;
      }
      DebugPrintf("removed:   %u BOs live (%u of runtime resources, %u of them given back"
                  " but still held)\n", live, shared, opened_released);
   }
   /* Nested: the runtime is inside a callback made for the current device,
    * and that is the one it removes. */
   if (locked || nested) {
      for (int i = 1; i < WDEV_MAX; i++) {
         if (wdevs[i].used && wdevs[i].rt_device == (HANDLE)hRTDevice && !wdevs[i].suspect) {
            wdevs[i].suspect = 1;
            InterlockedIncrement(&wsuspect_count);
         }
      }
   }
   DebugPrintf("removed:   callback in flight on this thread: %s (0x%x)\n",
               cb_flight ? cb_flight : "none", cb_flight ? cb_flight_a : 0);
   for (unsigned k = 1; k <= CB_RING; k++) {
      const struct cb_note *c = &cb_ring[((ULONG)cb_ring_next + k) % CB_RING];
      if (!c->name)
         continue;
      DebugPrintf("removed:   callback %lu ms before, thread %lu, device %p: %s(0x%x, 0x%x) 0x%08lx\n",
                  (unsigned long)(now - c->tick), (unsigned long)c->tid, c->device, c->name, c->a,
                  c->b, (unsigned long)c->hr);
   }
   log_device_states();
   if (nested && cb_flight && !strcmp(cb_flight, "Render"))
      render_probe(cb_flight_a, cb_flight_b);
   /* The notes are this shim's own small array: read without the lock, a
    * note being written shows half old, half new, nothing worse. */
   for (unsigned k = 0; k < SUBMIT_NOTES; k++) {
      const struct submit_note *n =
         &submit_notes[(submit_note_next + k) % SUBMIT_NOTES];
      if (!n->tick || n->device != (HANDLE)hRTDevice)
         continue;
      DebugPrintf("removed:   submit %lu ms before: %s chain, %u named, %u listed, %u runtime"
                  " resources named (0x%x 0x%x 0x%x 0x%x), status 0x%08lx\n",
                  (unsigned long)(now - n->tick), n->slot ? "vertex/tiler" : "fragment",
                  n->named, n->listed, n->shared_named, n->shared[0], n->shared[1],
                  n->shared[2], n->shared[3], (unsigned long)n->status);
   }
   if (locked)
      wunlock();
}

/* Everything this device has submitted is done. For a present that may not
 * rely on the scheduler to keep a flip behind the rendering it shows. */
int
malikm_wait_idle(void *hRTDevice)
{
   int ret = -1;

   wlock(__func__);
   if (wselect_rt(hRTDevice) && ddi.on)
      ret = wddm_idle("present-wait");
   wunlock();
   return ret;
}

/* The allocation the BO was made on; 0 if no BO was created in between (a
 * BO from Panfrost's cache, or not the runtime's device) or it failed. */
unsigned
malikm_shared_end(void)
{
   unsigned ret = shared_next.done ? shared_next.allocation : 0;

   if (shared_next.mode && !shared_next.done)
      DebugPrintf("shared %s: resource %p: no buffer was made on the allocation\n",
                  shared_next.mode == SHARED_CREATE ? "create" :
                  shared_next.mode == SHARED_PRIMARY ? "primary" :
                  shared_next.mode == SHARED_PRESENT ? "present" : "open",
                  shared_next.rt_resource);
   memset(&shared_next, 0, sizeof(shared_next));
   return ret;
}

/* Give the resource's allocations back to the runtime: the creator's are
 * destroyed when the last process lets go, an opener's are closed. Called
 * after d3d10umd has flushed and dropped its reference. */
void
malikm_shared_destroy(void *hRTDevice, void *hRTResource)
{
   if (!hRTResource)
      return;
   wlock(__func__);
   if (wselect_rt(hRTDevice) && ddi.on && ddi.cb.pfnDeallocateCb) {
      D3DDDICB_DEALLOCATE d = {0};
      unsigned held = 0;
      HRESULT hr;
      int idle;

      /* Nothing submitted may still be running on it. */
      uint64_t slow_t0 = mali_slow_now();
      idle = wddm_idle("shared-destroy");
      for (uint32_t i = 0; i < wbo_cap; i++) {
         struct wbo *bo = &wbo[i];
         if (!bo->h || bo->rt_resource != hRTResource || bo->rt_device != (HANDLE)hRTDevice)
            continue;
         /* Panfrost has not closed it (a batch still refers to it). */
         if (bo->cpu && bo->dummy)
            VirtualFree(bo->cpu, 0, MEM_RELEASE);
         else if (bo->cpu)
            w_unlock(bo->h);
         bo->cpu = NULL;
         bo->released = 1;
         held++;
      }
      d.hResource = hRTResource;
      cb_begin("Deallocate(resource)", held);
      hr = cb_end("Deallocate(resource)", ddi.cb.pfnDeallocateCb((HANDLE)hRTDevice, &d), held, 0);
      MALI_SLOW(slow_t0, "shared-destroy", "resource %p, %u buffer(s) held, pfnDeallocateCb 0x%08lx",
                hRTResource, held, (unsigned long)hr);
      DebugPrintf("shared destroy: resource %p device %p, idle %d, %u buffer(s) still held,"
                  " pfnDeallocateCb 0x%08lx\n", hRTResource, hRTDevice, idle, held,
                  (unsigned long)hr);
   }
   wunlock();
}

/* BOs this device holds, for the slow-operation log. Under wddm_lock. */
static unsigned
wbo_live(void)
{
   unsigned n = 0;
   for (uint32_t i = 0; i < wbo_cap; i++)
      n += wbo[i].h != 0;
   return n;
}

/* From malikm_panthor.c's BO_CREATE only: not a Panfrost flag. */
#define PT_PF_BO_GPU_UNCACHED (1u << 27)

/* An empty slot of the BO table, as a handle; 0 if there is no memory. */
static uint32_t
wbo_slot(void)
{
   uint32_t cap = wbo_cap ? wbo_cap * 2 : 256;
   struct wbo *n;

   for (uint32_t i = 0; i < wbo_cap; i++)
      if (!wbo[i].h)
         return i + 1;
   n = realloc(wbo, cap * sizeof(*n));
   if (!n)
      return 0;
   memset(n + wbo_cap, 0, (cap - wbo_cap) * sizeof(*n));
   wbo = n;
   cap = wbo_cap + 1;
   wbo_cap = wbo_cap ? wbo_cap * 2 : 256;
   return cap;
}

/* A GPU address for what no GPU will read: in the range the KMD's are in,
 * and, as those of executable buffers, inside one 16 MB window. */
static uint64_t
wdummy_va(uint64_t size)
{
   static uint64_t next = 0x2000000;
   uint64_t va;

   if (size <= 0x1000000 && (next >> 24) != ((next + size - 1) >> 24))
      next = (next + 0xffffff) & ~0xffffffull;
   if (next + size > 0xf0000000ull)
      next = 0x2000000;
   va = next;
   next += (size + 0xffff) & ~0xffffull;
   return va;
}

#define WDUMMY_H 0xDEAD0001u

/* A DRM call on a lost device (w_probe_lost). 1 and *r if it is answered
 * here; the others change nothing outside this process. */
static int
wddm_lost_drm(uint32_t nr, uint8_t *b, int *r)
{
   switch (nr) {
   case MALIKM_NR_PANFROST_CREATE_BO: {
      struct drm_panfrost_create_bo *a = (void *)b;
      uint64_t sz = ((uint64_t)a->size + 4095) & ~4095ull;
      uint32_t h;
      void *cpu;

      if (a->flags & PANFROST_BO_HEAP)
         sz = (sz + 0x1fffff) & ~0x1fffffull;
      if (ddi.on && shared_next.mode && !shared_next.done && shared_next.mode != SHARED_PRESENT) {
         *r = -MK_ENODEV;       /* the runtime's allocation, and there is none */
         return 1;
      }
      cpu = VirtualAlloc(NULL, (SIZE_T)sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      h = cpu ? wbo_slot() : 0;
      if (!h) {
         if (cpu)
            VirtualFree(cpu, 0, MEM_RELEASE);
         *r = -MK_ENOMEM;
         return 1;
      }
      memset(&wbo[h - 1], 0, sizeof(wbo[0]));
      wbo[h - 1].h = WDUMMY_H;
      wbo[h - 1].size = sz;
      wbo[h - 1].va = wdummy_va(sz);
      wbo[h - 1].cpu = cpu;
      wbo[h - 1].dummy = 1;
      a->handle = h;
      a->offset = wbo[h - 1].va;
      *r = 0;
      return 1;
   }
   case MALIKM_NR_PANFROST_SUBMIT:
      /* Vulkan is to say VK_ERROR_DEVICE_LOST. Gallium could do nothing
       * with an error but make its context again. */
      *r = sstate ? -MK_ENODEV : 0;
      return 1;
   case MALIKM_NR_SYNCOBJ_WAIT:
      ((struct drm_syncobj_wait *)b)->first_signaled = 0;
      *r = 0;
      return 1;
   default:
      return 0;
   }
}

/* Enough closed allocations: those the GPU is done with go, without a wait.
 * If that leaves too many, the GPU is behind with what used them: wait. */
static void
wdead_trim(void)
{
   uint32_t n = 0;

   if (wdead_n < WDEAD_FLUSH && wdead_bytes < WDEAD_BYTES)
      return;
   while (n < wdead_n && s_done(1, wdead[n].seq))
      n++;
   wdead_free(n);
   if (wdead_n >= WDEAD_FLUSH || wdead_bytes >= WDEAD_BYTES_WAIT)
      wddm_idle("closed BOs");
}

static int
wddm_drm(uint32_t nr, uint8_t *b, uint32_t size)
{
   int lost_r;

   if (wactive->lost && wddm_lost_drm(nr, b, &lost_r))
      return lost_r;
   switch (nr) {
   case MALIKM_NR_PANFROST_GET_PARAM: {
      struct drm_panfrost_get_param *a = (void *)b;
      if (a->param >= MW_GPU_PARAMS || !(wgpu.Valid & (1ull << a->param)))
         return -MK_EINVAL;
      a->value = wgpu.Value[a->param];
      if (a->param == DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP) {
         /* The time now, not when the process opened the GPU. */
         MW_ESCAPE_GPU_INFO_DATA g = {0};
         g.Code = MW_ESCAPE_GPU_INFO;
         if (w_escape(&g, sizeof(g)) >= 0 && (g.Valid & (1ull << a->param)))
            a->value = g.Value[a->param];
      }
      return 0;
   }
   case MALIKM_NR_PANFROST_CREATE_BO: {
      struct drm_panfrost_create_bo *a = (void *)b;
      uint64_t sz = ((uint64_t)a->size + 4095) & ~4095ull;
      if (a->flags & PANFROST_BO_HEAP)
         sz = (sz + 0x1fffff) & ~0x1fffffull;
      struct {
         MW_ALLOCATION_INFO pi;
         unsigned char desc[SHARED_PRIV_MAX];   /* a shared resource's description */
      } priv;
      D3DDDI_ALLOCATIONINFO ai = {0};
      MW_ESCAPE_ALLOC_INFO_DATA where = {0};
      int shared = (ddi.on || shared_next.mode == SHARED_KMT) && !shared_next.done ? shared_next.mode : 0;
      unsigned long long t0 = malikm_perf_now();
      uint64_t slow_t0 = mali_slow_now();

      /* The primary's buffer holds all its rows; anything smaller made
       * first is something else. */
      if ((shared == SHARED_PRIMARY || shared == SHARED_PRESENT) &&
          sz < (uint64_t)shared_next.pitch * shared_next.h)
         shared = 0;

      memset(&priv, 0, sizeof(priv));
      priv.pi.Version = MW_ABI_VERSION;
      priv.pi.Flags = (a->flags & PANFROST_BO_NOEXEC) ? MW_ALLOC_NOEXEC : 0;
      if (a->flags & PT_PF_BO_GPU_UNCACHED)
         priv.pi.Flags |= MW_ALLOC_GPU_UNCACHED;
      priv.pi.Size = sz;
      ai.pPrivateDriverData = &priv;
      ai.PrivateDriverDataSize = sizeof(priv.pi);
      where.Code = MW_ESCAPE_ALLOC_INFO;

      if (shared_next.mode && !shared)
         DebugPrintf("shared: another buffer of %llu bytes while resource %p is being made"
                     " (bound %d); it gets an allocation of its own\n",
                     (unsigned long long)sz, shared_next.rt_resource, ddi.on);

      if (shared == SHARED_KMT) {
         /* The allocation exists: malikm_shared_open has it on this device. */
         where.hAllocation = shared_next.allocation;
         if (w_escape(&where, sizeof(where)) < 0 || where.GpuVa == 0 || where.Size < sz)
            return -MK_ENOMEM;
         ai.hAllocation = shared_next.allocation;
      } else if (shared == SHARED_OPEN) {
         /* The allocation exists: the runtime opened it for this device. */
         NTSTATUS est;
         where.hAllocation = shared_next.allocation;
         est = w_escape(&where, sizeof(where));
         DebugPrintf("shared open: resource %p device %p (bound device %p), allocation 0x%x:"
                     " escape 0x%08lx, GPU 0x%llx, %llu bytes, wanted %llu\n",
                     shared_next.rt_resource, (void *)shared_next.device, (void *)ddi.device,
                     (unsigned)shared_next.allocation, (unsigned long)est,
                     (unsigned long long)where.GpuVa, (unsigned long long)where.Size,
                     (unsigned long long)sz);
         if (est < 0 || where.GpuVa == 0 || where.Size < sz)
            return -MK_ENOMEM;
         ai.hAllocation = shared_next.allocation;
      } else if (shared == SHARED_CREATE) {
         /* The runtime's resource gets this allocation, and with it the
          * description the opening side rebuilds the resource from: as the
          * resource's private data and again behind the allocation's. */
         D3DDDICB_ALLOCATE al = {0};
         HRESULT hr;

         priv.pi.Width = shared_next.w;
         priv.pi.Height = shared_next.h;
         priv.pi.Pitch = shared_next.w * 4;
         priv.pi.Format = D3DDDIFMT_A8R8G8B8;
         memcpy(priv.desc, shared_next.priv, shared_next.priv_size);
         ai.PrivateDriverDataSize = sizeof(priv.pi) + shared_next.priv_size;
         al.pPrivateDriverData = shared_next.priv;
         al.PrivateDriverDataSize = shared_next.priv_size;
         al.hResource = shared_next.rt_resource;
         al.NumAllocations = 1;
         al.pAllocationInfo = &ai;
         hr = ddi.cb.pfnAllocateCb(shared_next.device, &al);
         DebugPrintf("shared create: resource %p device %p (bound device %p), %llu bytes:"
                     " pfnAllocateCb 0x%08lx, allocation 0x%x, kernel resource 0x%x\n",
                     shared_next.rt_resource, (void *)shared_next.device, (void *)ddi.device,
                     (unsigned long long)sz, (unsigned long)hr, (unsigned)ai.hAllocation,
                     (unsigned)al.hKMResource);
         if (hr < 0)
            return -MK_ENOMEM;
         where.hAllocation = ai.hAllocation;
         if (w_escape(&where, sizeof(where)) < 0 || where.GpuVa == 0) {
            D3DDDICB_DEALLOCATE d = {0};
            DebugPrintf("shared create: no GPU address for allocation 0x%x\n",
                        (unsigned)ai.hAllocation);
            d.hResource = shared_next.rt_resource;
            ddi.cb.pfnDeallocateCb(shared_next.device, &d);
            return -MK_ENOMEM;
         }
         DebugPrintf("shared create: allocation 0x%x at GPU 0x%llx, %llu bytes\n",
                     (unsigned)ai.hAllocation, (unsigned long long)where.GpuVa,
                     (unsigned long long)where.Size);
      } else if (shared == SHARED_PRIMARY) {
         /* The runtime's primary: what malikm_primary_create asks for, with
          * the size and pitch of the buffer Panfrost is creating. */
         D3DDDICB_ALLOCATE al = {0};
         HRESULT hr;

         priv.pi.Flags = MW_ALLOC_NOEXEC | MW_ALLOC_PRIMARY | MW_ALLOC_SRC_FLAGS(shared_next.vidpn_source);
         if (shared_next.afbc)
            priv.pi.Flags |= MW_ALLOC_AFBC;
         priv.pi.Width = shared_next.w;
         priv.pi.Height = shared_next.h;
         priv.pi.Pitch = shared_next.pitch;
         priv.pi.Format = shared_next.ten_bit ? D3DDDIFMT_A2B10G10R10 : D3DDDIFMT_A8R8G8B8;
         ai.VidPnSourceId = shared_next.vidpn_source;
         ai.Flags.Primary = 1;
         al.hResource = shared_next.rt_resource;
         al.NumAllocations = 1;
         al.pAllocationInfo = &ai;
         hr = ddi.cb.pfnAllocateCb(shared_next.device, &al);
         if (hr >= 0) {
            where.hAllocation = ai.hAllocation;
            if (w_escape(&where, sizeof(where)) < 0 || where.GpuVa == 0 || where.Size < sz) {
               D3DDDICB_DEALLOCATE d = {0};
               d.hResource = shared_next.rt_resource;
               ddi.cb.pfnDeallocateCb(shared_next.device, &d);
               hr = E_FAIL;
            }
         }
         DebugPrintf("primary: rendered into, %ux%u pitch %u source %u, %llu bytes:"
                     " pfnAllocateCb 0x%08lx, allocation 0x%x at GPU 0x%llx\n",
                     shared_next.w, shared_next.h, shared_next.pitch, shared_next.vidpn_source,
                     (unsigned long long)sz, (unsigned long)hr, (unsigned)ai.hAllocation,
                     (unsigned long long)where.GpuVa);
         if (hr < 0)
            return -MK_ENOMEM;
      } else {
         if (shared == SHARED_PRESENT) {
            /* Described to maliwddm, which blts a present from it, and on
             * cached pages. A KMD that does not know the flag ignores it. */
            priv.pi.Flags = MW_ALLOC_NOEXEC | MW_ALLOC_CACHED;
            priv.pi.Width = shared_next.w;
            priv.pi.Height = shared_next.h;
            priv.pi.Pitch = shared_next.pitch;
            priv.pi.Format = D3DDDIFMT_X8R8G8B8;
         }
         if (w_create(&ai) < 0)
            return -MK_ENOMEM;
         where.hAllocation = ai.hAllocation;
         if (w_escape(&where, sizeof(where)) < 0 || where.GpuVa == 0) {
            w_destroy(ai.hAllocation);
            return -MK_ENOMEM;
         }
      }
      /* WDDM 2.x: before any render can name it, whichever way it came. */
      int room = w_make_resident(ai.hAllocation);
      if (room == -1 && !wactive->lost && wdead_n) {
         /* What is closed keeps its place in the segment until it is
          * destroyed: that first, then once more. */
         if (wddm_idle("no room") == 0)
            room = w_make_resident(ai.hAllocation);
      }
      if (room == -1 && !wactive->lost) {
         /* The segment is full. Out of memory: Panfrost then empties its
          * cache and asks once more (panfrost_bo_create), and only if that
          * fails too the program is told. Taken for a buffer all the same,
          * the next submission failed and the device was lost. */
         wmem.no_room++;
         DebugPrintf("residency: no room for %llu bytes\n", (unsigned long long)sz);
         if (!shared || shared == SHARED_PRESENT) {
            w_destroy(ai.hAllocation);
         } else if (shared == SHARED_CREATE || shared == SHARED_PRIMARY) {
            D3DDDICB_DEALLOCATE d = {0};
            d.hResource = shared_next.rt_resource;
            ddi.cb.pfnDeallocateCb(shared_next.device, &d);
         }
         return -MK_ENOMEM;
      }
      uint32_t h = 0;
      for (uint32_t i = 0; i < wbo_cap && !h; i++)
         if (!wbo[i].h)
            h = i + 1;
      if (!h) {
         uint32_t cap = wbo_cap ? wbo_cap * 2 : 256;
         struct wbo *n = realloc(wbo, cap * sizeof(*n));
         if (!n) {
            if (shared == SHARED_PRESENT) {
               w_destroy(ai.hAllocation);
            } else if (shared == SHARED_CREATE || shared == SHARED_PRIMARY) {
               D3DDDICB_DEALLOCATE d = {0};
               d.hResource = shared_next.rt_resource;
               ddi.cb.pfnDeallocateCb(shared_next.device, &d);
            } else if (!shared) {
               w_destroy(ai.hAllocation);
            }
            return -MK_ENOMEM;
         }
         memset(n + wbo_cap, 0, (cap - wbo_cap) * sizeof(*n));
         wbo = n;
         h = wbo_cap + 1;
         wbo_cap = cap;
      }
      wbo[h - 1] = (struct wbo){ai.hAllocation, where.Size, where.GpuVa, NULL};
      wbo[h - 1].resident = room == 0 && wneeds_residency == 1;
      wactive->unresident += !wbo[h - 1].resident;
      if (shared == SHARED_PRESENT) {
         /* A BO of this device's own; only the handle goes back. */
         wbo[h - 1].present = 1;
         shared_next.allocation = ai.hAllocation;
         shared_next.done = 1;
      } else if (shared == SHARED_KMT) {
         wbo[h - 1].kmt_resource = shared_next.kmt_resource;
         shared_next.done = 1;
      } else if (shared) {
         wbo[h - 1].rt_resource = shared_next.rt_resource;
         wbo[h - 1].rt_device = shared_next.device;
         wbo[h - 1].primary = shared == SHARED_PRIMARY;
         wbo[h - 1].opened = shared == SHARED_OPEN;
         shared_next.allocation = ai.hAllocation;
         shared_next.done = 1;
      }
      a->handle = h;
      a->offset = where.GpuVa;
      malikm_perf_add(9 /* bo-create */, t0);
      MALI_SLOW(slow_t0, "bo-create", "%llu bytes, %s, %u live BOs on this device",
                (unsigned long long)sz,
                shared == SHARED_CREATE ? "shared" : shared == SHARED_OPEN ? "opened" :
                shared == SHARED_PRIMARY ? "primary" : "plain", wbo_live());
      /* Where every BO lives, so a GPU fault address can be traced back to
       * the buffer it fell in (the 0x4002c3 faults at a fixed VA). */
      if (trace_on())
         fprintf(stderr, "malikm-wddm: bo %u va 0x%llx-0x%llx flags 0x%x%s\n", h,
                 (unsigned long long)where.GpuVa,
                 (unsigned long long)(where.GpuVa + where.Size),
                 (unsigned)a->flags, (a->flags & PANFROST_BO_HEAP) ? " HEAP" : "");
      return 0;
   }
   case MALIKM_NR_PANFROST_MMAP_BO: {
      struct drm_panfrost_mmap_bo *a = (void *)b;
      if (!wddm_bo(a->handle))
         return -MK_ENOENT;
      a->offset = MALIKM_MMAP_OFFSET(a->handle);
      return 0;
   }
   case MALIKM_NR_PANFROST_GET_BO_OFFSET: {
      struct drm_panfrost_get_bo_offset *a = (void *)b;
      struct wbo *bo = wddm_bo(a->handle);
      if (!bo)
         return -MK_ENOENT;
      a->offset = bo->va;
      return 0;
   }
   case MALIKM_NR_PANFROST_MADVISE:
      ((struct drm_panfrost_madvise *)b)->retained = 1;
      return 0;
   case MALIKM_NR_PANFROST_WAIT_BO: {
      struct drm_panfrost_wait_bo *a = (void *)b;
      struct wbo *bo = wddm_bo(a->handle);
      if (!bo)
         return -MK_ENOENT;
      if (wactive->lost)
         return 0;
      if (whold.gen && bo->held == whold.gen) {
         if (a->timeout_ns == 0 && ++whold.asks < WHOLD_ASKS)
            return -MK_ETIMEDOUT;
         (void)whold_flush(MW_UMD_WHY_WAIT);
         if (wactive->lost)
            return 0;
      }
      if (wait_keeps_timeout() && ddi.on) {
         /* Is the last submission that named this BO done? */
         uint64_t slow_t0 = mali_slow_now();
         HANDLE ev;
         if (wring_done(bo->used))
            return 0;
         if (a->timeout_ns == 0)
            return -MK_ETIMEDOUT;
         ev = wring_event_for(bo->used);
         if (ev && a->timeout_ns != MALIKM_TIMEOUT_INFINITE && a->timeout_ns < 10000000000ll) {
            DWORD ms = (DWORD)((a->timeout_ns + 999999) / 1000000);
            unsigned long long wait_t0 = malikm_perf_now();
            int w = w_wait_event(ev, ms);
            malikm_perf_add(10 /* bo-wait */, wait_t0);
            MALI_SLOW(slow_t0, "wait-bo", "its own submission %llu, timeout %lld ns, %s",
                      (unsigned long long)bo->used, (long long)a->timeout_ns,
                      w == 0 ? "ready" : w > 0 ? "lost" : "busy");
            if (w > 0)
               return 0;
            if (w < 0)
               return -MK_ETIMEDOUT;
            wring_poll();
            return 0;
         }
         /* No event for it, or no limit: the whole queue, as before. */
      }
      if (wexact_jm()) {
         const uint64_t seq = bo->used;
         if (s_done(1, seq))
            return 0;
         if (a->timeout_ns == 0)
            return -MK_ETIMEDOUT;
         /* The lock is dropped in here: bo is not to be used after it. */
         int r = s_wait_seq(1, (unsigned)(wactive - wdevs), seq, wexact_end(a->timeout_ns),
                            a->timeout_ns == MALIKM_TIMEOUT_INFINITE);
         return r == -MK_ETIME ? -MK_ETIMEDOUT : r;
      }
      return wddm_idle_within(a->timeout_ns, -MK_ETIMEDOUT, "wait-bo");
   }
   case MALIKM_NR_PANFROST_SUBMIT: {
      struct drm_panfrost_submit *a = (void *)b;
      const uint32_t *bos = (const uint32_t *)(b + a->bo_handles);
      struct wchain c[2];
      if (!a->jc)
         return -MK_EINVAL;
      if (a->bo_handle_count > walloc_size || sizeof(MW_COMMAND) > wcmd_size)
         return -MK_E2BIG;
      c[1].jc = a->jc;
      c[1].slot = (a->requirements & PANFROST_JD_REQ_FS) ? 0 : 1;
      c[1].bos = bos;
      c[1].n = a->bo_handle_count;
      if (wmerge.pending) {
         if (c[1].slot == 0) {
            /* The fragment chain of the kept vertex/tiler chain's batch. */
            int r;
            c[0].jc = wmerge.jc;
            c[0].slot = 1;
            c[0].bos = wmerge.bos;
            c[0].n = wmerge.n;
            wmerge.pending = 0;
            r = wsubmit(c, 2);
            if (r != -MK_E2BIG) {
               wmerge.merged++;
               if (wmerge.merged == 1 || (trace_on() && (wmerge.merged & 1023) == 0))
                  DebugPrintf("merge: %u batches sent as one render, %u vertex/tiler chains alone\n",
                              wmerge.merged, wmerge.alone);
               return r;
            }
            /* Too many BOs for one list: one at a time, as before. */
            r = wsubmit(&c[0], 1);
            if (r < 0)
               return r;
            return wsubmit(&c[1], 1);
         }
         wmerge_flush();
      }
      if (c[1].slot == 1 && a->out_sync == 0 && merge_on() && 2 * sizeof(MW_COMMAND) <= wcmd_size &&
          a->bo_handle_count <= WMERGE_BOS_MAX) {
         /* A fragment chain follows: keep this one for it. */
         for (uint32_t i = 0; i < a->bo_handle_count; i++)
            if (!wddm_bo(bos[i]))
               return -MK_ENOENT;
         if (a->bo_handle_count > wmerge.cap) {
            uint32_t cap = a->bo_handle_count < 64 ? 64 : a->bo_handle_count;
            uint32_t *nb = realloc(wmerge.bos, cap * sizeof(*nb));
            if (!nb)
               return wsubmit(&c[1], 1);
            wmerge.bos = nb;
            wmerge.cap = cap;
         }
         if (a->bo_handle_count)
            memcpy(wmerge.bos, bos, a->bo_handle_count * sizeof(*bos));
         wmerge.n = a->bo_handle_count;
         wmerge.jc = a->jc;
         wmerge.pending = 1;
         return 0;
      }
      return wsubmit(&c[1], 1);
   }
   case MALIKM_NR_GEM_CLOSE: {
      struct wbo *bo = wddm_bo(((struct drm_gem_close *)b)->handle);
      if (!bo)
         return -MK_EINVAL;
      if (trace_on())
         fprintf(stderr, "malikm-wddm: close bo %u va 0x%llx\n",
                 ((struct drm_gem_close *)b)->handle, (unsigned long long)bo->va);
      if (bo->dummy && bo->cpu) {
         VirtualFree(bo->cpu, 0, MEM_RELEASE);
         bo->cpu = NULL;
      }
      if (bo->dummy == 1) {
         memset(bo, 0, sizeof(*bo));
         return 0;
      }
      wactive->unresident -= !bo->resident && wactive->unresident;
      if (bo->cpu) {
         uint64_t slow_t0 = mali_slow_now();
         w_unlock(bo->h);
         MALI_SLOW(slow_t0, "bo-unmap", "pfnUnlockCb at close, %llu bytes",
                   (unsigned long long)bo->size);
      }
      if (bo->rt_resource) {
         /* A runtime resource's allocation goes back through the resource,
          * in malikm_shared_destroy. */
         memset(bo, 0, sizeof(*bo));
         return 0;
      }
      if (bo->kmt_resource) {
         /* The Direct3D device's: only this device's view of it goes, once
          * the GPU is done with it. */
         D3DKMT_DESTROYALLOCATION da = {0};
         da.hDevice = wdevice;
         da.hResource = bo->kmt_resource;
         memset(bo, 0, sizeof(*bo));
         (void)wddm_idle("shared-close");
         kmt.DestroyAllocation(&da);
         return 0;
      }
      /* Not destroyed yet: see wdead. The handle number is free at once. */
      if (wdead_n == wdead_cap) {
         uint32_t cap = wdead_cap ? wdead_cap * 2 : WDEAD_FLUSH;
         struct wdead *n = realloc(wdead, cap * sizeof(*n));
         if (!n) {
            wddm_idle("bo-close, no memory");
            w_destroy(bo->h);
            memset(bo, 0, sizeof(*bo));
            return 0;
         }
         wdead = n;
         wdead_cap = cap;
      }
      wdead[wdead_n++] = (struct wdead){bo->h, wseq_last(), bo->size};
      wdead_bytes += bo->size;
      wmem.closed++;
      memset(bo, 0, sizeof(*bo));
      wdead_trim();
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_CREATE: {
      static uint32_t next = 1;
      ((struct drm_syncobj_create *)b)->handle = next++;
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_WAIT: {
      struct drm_syncobj_wait *a = (void *)b;
      a->first_signaled = 0;
      return wddm_idle_within(a->timeout_nsec, -MK_ETIME, "syncobj-wait");
   }
   case MALIKM_NR_SYNCOBJ_DESTROY:
   case MALIKM_NR_SYNCOBJ_RESET:
   case MALIKM_NR_SYNCOBJ_SIGNAL:
      return 0;
   case MALIKM_NR_SYNCOBJ_EXPORT_SEQ:
      ((MALIKM_SYNCOBJ_SEQ *)b)->Seq = wseq;
      return 0;
   case MALIKM_NR_SYNCOBJ_IMPORT_SEQ:
      return 0;
   default:
      (void)size;
      return -MK_ENOSYS;
   }
}

/* wddm_drm for an OpenGL program (and the Direct3D one, for which nothing
 * is different): the syncobjs that stand for one submission (wsyncs). Under
 * wddm_lock. */
static int
gl_drm(uint32_t nr, uint8_t *b, uint32_t size)
{
   int r, i;

   if (!wexact || ddi.on)
      return wddm_drm(nr, b, size);
   switch (nr) {
   case MALIKM_NR_PANFROST_SUBMIT:
      r = wddm_drm(nr, b, size);
      if (r == 0)
         wsync_set(((struct drm_panfrost_submit *)b)->out_sync, wseq);
      return r;
   case MALIKM_NR_SYNCOBJ_IMPORT_SEQ: {
      MALIKM_SYNCOBJ_SEQ *q = (void *)b;
      wsync_set(q->Handle, q->Seq == MALIKM_SEQ_LATEST ? wseq : q->Seq);
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_DESTROY:
      wsync_set(((struct drm_syncobj_destroy *)b)->handle, 0);
      return 0;
   case MALIKM_NR_SYNCOBJ_WAIT: {
      struct drm_syncobj_wait *a = (void *)b;
      /* One, as Panfrost waits for them; more: for everything, as before. */
      if (a->count_handles == 1 && wexact_jm() && !wactive->lost &&
          (i = wsync_find(*(const uint32_t *)(b + a->handles))) >= 0) {
         const uint64_t seq = wsyncs[i].seq;
         const unsigned dev = wsyncs[i].dev;

         a->first_signaled = 0;
         if (dev == (unsigned)(wactive - wdevs) && a->timeout_nsec == 0)
            return s_done(1, seq) ? 0 : -MK_ETIME;
         return s_wait_seq(1, dev, seq, wexact_end(a->timeout_nsec),
                           a->timeout_nsec == MALIKM_TIMEOUT_INFINITE);
      }
      return wddm_drm(nr, b, size);
   }
   default:
      return wddm_drm(nr, b, size);
   }
}

static int sync_layer(int w, uint32_t nr, uint8_t *b, uint32_t size);

/* One request, for the current device. Under wddm_lock. */
static void
wddm_run(DWORD code, void *buf, DWORD len)
{
   MALIKM_DRM_HEADER *h = buf;

   switch (code) {
   case IOCTL_MALIKM_VERSION: {
      MALIKM_VERSION *v = buf;
      memset(v, 0, sizeof(*v));
      if (pt_wddm()) {
         /* A CSF Mali: Mesa takes its Panthor backend. */
         v->Major = 1;
         v->Minor = 7;
         strcpy(v->Name, "panthor");
         break;
      }
      v->Major = MALIKM_DRM_MAJOR;
      v->Minor = MALIKM_DRM_MINOR;
      /* 1.3 has the timestamp queries, and nothing else Mesa asks for. */
      if (wgpu.Valid & (1ull << DRM_PANFROST_PARAM_SYSTEM_TIMESTAMP_FREQUENCY))
         v->Minor = 3;
      strcpy(v->Name, "panfrost");
      break;
   }
   case IOCTL_MALIKM_MAP: {
      /* A persistent mapping: Panfrost keeps BOs mapped for their lifetime.
       * IgnoreSync: the GPU may still use the BO; ordering is Panfrost's. */
      MALIKM_MAP *m = (MALIKM_MAP *)(h + 1);
      struct wbo *bo = wddm_bo(MALIKM_MMAP_HANDLE(m->Offset));
      if (MALIKM_MMAP_HANDLE(m->Offset) == 0 && pt_wddm()) {
         h->Result = pt_wddm_map(m);
         break;
      }
      h->Result = -MK_EINVAL;
      if (bo && !bo->released && m->Size <= bo->size) {
         if (!bo->cpu && wactive->lost) {
            bo->cpu = VirtualAlloc(NULL, (SIZE_T)bo->size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            bo->dummy = bo->cpu ? 2 : 0;
         }
         if (!bo->cpu) {
            uint64_t lock_t0 = mali_slow_now();
            bo->cpu = w_lock(bo->h);
            MALI_SLOW(lock_t0, "bo-map", "pfnLockCb, %llu bytes, %s", (unsigned long long)bo->size,
                      bo->cpu ? "mapped" : "failed");
         }
         if (bo->cpu) {
            m->Address = (uint64_t)(uintptr_t)bo->cpu;
            h->Result = 0;
         }
      }
      break;
   }
   case IOCTL_MALIKM_UNMAP:
      h->Result = 0;   /* the Lock stays until GEM_CLOSE */
      break;
   case IOCTL_MALIKM_DRM:
      if (pt_wddm())
         h->Result = pt_wddm_drm(h->Nr, (uint8_t *)(h + 1), h->Size,
                                 len >= sizeof(*h) ? (uint32_t)(len - sizeof(*h)) : 0);
      else
         h->Result = sstate ? sync_layer(1, h->Nr, (uint8_t *)(h + 1), h->Size)
                            : gl_drm(h->Nr, (uint8_t *)(h + 1), h->Size);
      break;
   default:
      h->Result = -MK_ENOSYS;
      break;
   }
}

/* Whether a failure is worth a question to the kernel whether the device is
 * still there. A timeout is an answer, and the waits ask for themselves. */
static int
wddm_ask(int result)
{
   return result < 0 && result != -MK_ETIME && result != -MK_ETIMEDOUT && result != -MK_ENOSYS;
}

static void
wddm_ioctl(int fd, DWORD code, void *buf, DWORD len)
{
   MALIKM_DRM_HEADER *h = buf;

   /* One lock for the whole process: a thread waiting for the GPU inside
    * it holds up every other thread's allocations, maps and submissions. */
   uint64_t slow_t0 = mali_slow_now();
   AcquireSRWLockExclusive(&wddm_lock);
   wddm_held = 1;
   MALI_SLOW(slow_t0, "shim-lock", "waited for it, ioctl 0x%lx nr 0x%x", (unsigned long)code,
             code == IOCTL_MALIKM_DRM ? h->Nr : 0);
   wselect_fd(fd);
   /* A kept vertex/tiler chain goes first unless this is the SUBMIT that
    * may join it (see wmerge). */
   if (wmerge.pending && !(code == IOCTL_MALIKM_DRM && h->Nr == MALIKM_NR_PANFROST_SUBMIT))
      wmerge_flush();
   if (wactive == &wdevs[0] && wdev0 != 1) {
      /* No runtime device's fd, and the process has no device of its own
       * (wdev0): nothing to ask. A VERSION with no name is ENODEV. */
      if (code == IOCTL_MALIKM_VERSION)
         memset(buf, 0, sizeof(MALIKM_VERSION));
      else
         h->Result = code == IOCTL_MALIKM_UNMAP ? 0 : -MK_ENODEV;
      wunlock();
      return;
   }
   w_ask_suspect();
   wlast_status = 0;
   wddm_run(code, buf, len);
   if (code != IOCTL_MALIKM_VERSION && !wactive->lost && wddm_ask(h->Result) &&
       w_probe_lost(code == IOCTL_MALIKM_MAP ? "a map" : "a DRM call"))
      wddm_run(code, buf, len);         /* once more, answered here */
   if (trace_on() && code == IOCTL_MALIKM_DRM)
      fprintf(stderr, "malikm-wddm: nr 0x%x -> %d\n", h->Nr, h->Result);
   wunlock();
}

/* ---- MALIKM_FAKE ----
 * The driver, emulated in this process on the same marshalled buffers, for
 * CI runners with no Mali: buffers are ordinary memory, the GET_PARAM values
 * are the RK3576's G52 as Linux Panfrost reported it, and every job
 * "completes" the moment it is submitted without anything running. It drives
 * Panfrost's whole Windows path (screen, compiler, command streams, the shim's
 * marshalling) short of the GPU. Pixels read back are whatever was there. */

struct fake_bo {
   void *cpu;
   uint64_t size, va;
   uint32_t flags;
};
static struct fake_bo *fbo;
static uint32_t fbo_cap, fsync_next = 1;
static uint64_t fva = 0x2000000, fseq, fsubmits;
static SRWLOCK fake_lock = SRWLOCK_INIT;
static int fake = -1;

static int
fake_on(void)
{
   if (fake < 0) {
      const char *e = getenv("MALIKM_FAKE");
      fake = e && *e && *e != '0';
   }
   return fake;
}

/* MALIKM_FAKE=2: also log every call. */
static int
fake_trace(void)
{
   const char *e = getenv("MALIKM_FAKE");
   return e && *e == '2';
}

static struct fake_bo *
fake_bo(uint32_t h)
{
   return h && h <= fbo_cap && fbo[h - 1].cpu ? &fbo[h - 1] : NULL;
}

static int
fake_drm(uint32_t nr, uint8_t *b, uint32_t size)
{
   switch (nr) {
   case MALIKM_NR_PANFROST_GET_PARAM: {
      struct drm_panfrost_get_param *a = (void *)b;
      static const uint64_t v[] = {
         [DRM_PANFROST_PARAM_GPU_PROD_ID] = 0x7402,
         [DRM_PANFROST_PARAM_GPU_REVISION] = 0x1000,
         [DRM_PANFROST_PARAM_SHADER_PRESENT] = 0x7,
         [DRM_PANFROST_PARAM_TILER_PRESENT] = 0x1,
         [DRM_PANFROST_PARAM_L2_PRESENT] = 0x1,
         [DRM_PANFROST_PARAM_AS_PRESENT] = 0xff,
         [DRM_PANFROST_PARAM_JS_PRESENT] = 0x7,
         [DRM_PANFROST_PARAM_L2_FEATURES] = 0x07120206,
         [DRM_PANFROST_PARAM_CORE_FEATURES] = 0x2,
         [DRM_PANFROST_PARAM_TILER_FEATURES] = 0x209,
         [DRM_PANFROST_PARAM_MEM_FEATURES] = 0x1,
         [DRM_PANFROST_PARAM_MMU_FEATURES] = 0x2823,
         [DRM_PANFROST_PARAM_NR_CORE_GROUPS] = 1,
         [DRM_PANFROST_PARAM_SELECTED_COHERENCY] = DRM_PANFROST_GPU_COHERENCY_NONE,
      };
      if (a->param > DRM_PANFROST_PARAM_AFBC_FEATURES &&
          a->param != DRM_PANFROST_PARAM_SELECTED_COHERENCY)
         return -MK_EINVAL;
      a->value = v[a->param];
      return 0;
   }
   case MALIKM_NR_PANFROST_CREATE_BO: {
      struct drm_panfrost_create_bo *a = (void *)b;
      uint64_t sz = ((uint64_t)a->size + 4095) & ~4095ull;
      if (a->flags & PANFROST_BO_HEAP)
         sz = (sz + 0x1fffff) & ~0x1fffffull;
      void *cpu = VirtualAlloc(NULL, (SIZE_T)sz, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
      if (!cpu)
         return -MK_ENOMEM;
      uint32_t h = 0;
      for (uint32_t i = 0; i < fbo_cap && !h; i++)
         if (!fbo[i].cpu)
            h = i + 1;
      if (!h) {
         uint32_t cap = fbo_cap ? fbo_cap * 2 : 256;
         struct fake_bo *n = realloc(fbo, cap * sizeof(*n));
         if (!n) {
            VirtualFree(cpu, 0, MEM_RELEASE);
            return -MK_ENOMEM;
         }
         memset(n + fbo_cap, 0, (cap - fbo_cap) * sizeof(*n));
         fbo = n;
         h = fbo_cap + 1;
         fbo_cap = cap;
      }
      /* Executable buffers stay inside one 16 MB window, as in the driver. */
      if (!(a->flags & PANFROST_BO_NOEXEC) && (fva >> 24) != ((fva + sz - 1) >> 24))
         fva = (fva + 0xffffff) & ~0xffffffull;
      fbo[h - 1] = (struct fake_bo){cpu, sz, fva, a->flags};
      fva += sz;
      a->handle = h;
      a->offset = fbo[h - 1].va;
      return 0;
   }
   case MALIKM_NR_PANFROST_MMAP_BO: {
      struct drm_panfrost_mmap_bo *a = (void *)b;
      if (!fake_bo(a->handle))
         return -MK_ENOENT;
      a->offset = MALIKM_MMAP_OFFSET(a->handle);
      return 0;
   }
   case MALIKM_NR_PANFROST_GET_BO_OFFSET: {
      struct drm_panfrost_get_bo_offset *a = (void *)b;
      struct fake_bo *bo = fake_bo(a->handle);
      if (!bo)
         return -MK_ENOENT;
      a->offset = bo->va;
      return 0;
   }
   case MALIKM_NR_PANFROST_MADVISE:
      ((struct drm_panfrost_madvise *)b)->retained = 1;
      return 0;
   case MALIKM_NR_PANFROST_WAIT_BO:
      return fake_bo(((struct drm_panfrost_wait_bo *)b)->handle) ? 0 : -MK_ENOENT;
   case MALIKM_NR_PANFROST_SUBMIT: {
      struct drm_panfrost_submit *a = (void *)b;
      const uint32_t *bos = (const uint32_t *)(b + a->bo_handles);
      for (uint32_t i = 0; i < a->bo_handle_count; i++)
         if (!fake_bo(bos[i]))
            return -MK_ENOENT;
      if (!a->jc)
         return -MK_EINVAL;
      fseq++;
      if (++fsubmits <= 16 || (fsubmits & 255) == 0)
         fprintf(stderr, "malikm-fake: submit %llu jc=0x%llx reqs=%u bos=%u in=%u out=%u\n",
                 (unsigned long long)fsubmits, (unsigned long long)a->jc, a->requirements,
                 a->bo_handle_count, a->in_sync_count, a->out_sync);
      return 0;
   }
   case MALIKM_NR_GEM_CLOSE: {
      struct fake_bo *bo = fake_bo(((struct drm_gem_close *)b)->handle);
      if (!bo)
         return -MK_EINVAL;
      VirtualFree(bo->cpu, 0, MEM_RELEASE);
      bo->cpu = NULL;
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_CREATE:
      ((struct drm_syncobj_create *)b)->handle = fsync_next++;
      return 0;
   case MALIKM_NR_SYNCOBJ_WAIT:
      ((struct drm_syncobj_wait *)b)->first_signaled = 0;
      return 0;
   case MALIKM_NR_SYNCOBJ_DESTROY:
   case MALIKM_NR_SYNCOBJ_RESET:
   case MALIKM_NR_SYNCOBJ_SIGNAL:
      return 0;
   case MALIKM_NR_SYNCOBJ_EXPORT_SEQ:
      ((MALIKM_SYNCOBJ_SEQ *)b)->Seq = fseq;
      return 0;
   case MALIKM_NR_SYNCOBJ_IMPORT_SEQ:
      return 0;
   default:
      (void)size;
      return -MK_ENOSYS;
   }
}

/* The emulated G610 (MALIKM_FAKE_GPU=g610), in malikm_panthor.c. */
static int pt_fake_g610(void);
static int pt_fake_drm(uint32_t nr, uint8_t *b, uint32_t size);
static int pt_fake_map(MALIKM_MAP *m);
static void pt_fake_group_lost(uint8_t *b);

/*
 * MALIKM_FAKE_FAIL=N: the Nth request fails, and every one after it, as on a
 * device that went away. N- is that one alone (out of memory). Requests are
 * counted from 1 in the order they are made; what cannot fail on Linux
 * either (closing, unmapping, destroying) is counted and carried out. The
 * count at the end goes to stderr, for the loop that raises N. This tests
 * Mesa's own error paths: on maliwddm a device that is gone does not get
 * there (w_probe_lost).
 *
 * MALIKM_FAKE_LOST=N: from the Nth request on the device is lost, with the
 * answers maliwddm's shim gives then (wddm_lost_drm, ptw_lost). N-: it also
 * refuses every submission and new group, as the shim did when dwm.exe
 * crashed: Panfrost then tries to make its queue again, and cannot.
 *
 * MALIKM_FAKE_STUCK=1: no fence is ever seen signalled by a wait with a time
 * limit, as after a reset that threw the work away with its signal.
 */
static int
fake_stuck(const MALIKM_DRM_HEADER *h)
{
   static int on = -1;

   if (on < 0) {
      const char *e = getenv("MALIKM_FAKE_STUCK");
      on = e && *e == '1';
   }
   return on && h->Nr == MALIKM_NR_SYNCOBJ_WAIT &&
          ((const struct drm_syncobj_wait *)(h + 1))->timeout_nsec != MALIKM_TIMEOUT_INFINITE;
}

static uint32_t ffail_at, ffail_n, flost_at;
static int ffail_one, flost_refuse;

static void
fake_fail_report(void)
{
   fprintf(stderr, "malikm-fake: %u requests\n", ffail_n);
}

static int
fake_fails(DWORD code, const MALIKM_DRM_HEADER *h)
{
   static int read;

   if (!read) {
      const char *e = getenv("MALIKM_FAKE_FAIL");
      read = 1;
      if (e && *e) {
         char *end = NULL;
         ffail_at = (uint32_t)strtoul(e, &end, 10);
         ffail_one = end && *end == '-';
         atexit(fake_fail_report);
      }
      e = getenv("MALIKM_FAKE_LOST");
      if (e && *e) {
         char *end = NULL;
         flost_at = (uint32_t)strtoul(e, &end, 10);
         flost_refuse = end && *end == '-';
         atexit(fake_fail_report);
      }
   }
   ffail_n++;
   if (flost_at && ffail_n == flost_at) {
      flost = 1;
      fprintf(stderr, "malikm-fake: the device is lost from request %u on\n", ffail_n);
   }
   if (!ffail_at || ffail_n < ffail_at || (ffail_one && ffail_n > ffail_at) || code == IOCTL_MALIKM_UNMAP)
      return 0;
   if (code != IOCTL_MALIKM_DRM)
      return 1;
   if (h->Nr == MALIKM_NR_GEM_CLOSE || h->Nr == MALIKM_NR_SYNCOBJ_DESTROY)
      return 0;
   return !pt_fake_g610() || (h->Nr != MALIKM_NR_PANTHOR_VM_DESTROY &&
                              h->Nr != MALIKM_NR_PANTHOR_GROUP_DESTROY &&
                              h->Nr != MALIKM_NR_PANTHOR_TILER_HEAP_DESTROY);
}

/* A DRM call of the emulated driver with its device lost: 1 if it is
 * answered here. The rest changes nothing outside this process there either. */
static int
fake_lost_drm(MALIKM_DRM_HEADER *h)
{
   const int refuse = sstate || flost_refuse;

   h->Result = 0;
   if (!pt_fake_g610()) {
      if (h->Nr != MALIKM_NR_PANFROST_SUBMIT)
         return 0;
      h->Result = refuse ? -MK_ENODEV : 0;
      return 1;
   }
   switch (h->Nr) {
   case MALIKM_NR_PANTHOR_DEV_QUERY:
      h->Result = -MK_ENODEV;
      return 1;
   case MALIKM_NR_PANTHOR_GROUP_CREATE:
   case MALIKM_NR_PANTHOR_GROUP_SUBMIT:
      /* Vulkan's; Gallium's go on into the void. */
      h->Result = refuse ? -MK_ENODEV : 0;
      return refuse;
   default:
      return 0;
   }
}

static void
fake_ioctl(DWORD code, void *buf, DWORD len)
{
   MALIKM_DRM_HEADER *h = buf;
   (void)len;

   AcquireSRWLockExclusive(&fake_lock);
   if (fake_fails(code, h)) {
      if (code == IOCTL_MALIKM_VERSION)
         memset(buf, 0, sizeof(MALIKM_VERSION));
      else
         h->Result = ffail_one ? -MK_ENOMEM : -MK_EIO;
      ReleaseSRWLockExclusive(&fake_lock);
      return;
   }
   if (fake_trace())
      fprintf(stderr, "malikm-fake: ioctl 0x%lx nr 0x%x size %u\n", (unsigned long)code,
              code == IOCTL_MALIKM_DRM ? h->Nr : 0, code == IOCTL_MALIKM_DRM ? h->Size : 0);
   switch (code) {
   case IOCTL_MALIKM_VERSION: {
      MALIKM_VERSION *v = buf;
      memset(v, 0, sizeof(*v));
      if (pt_fake_g610()) {
         /* Panthor 1.7: BO labels, the user MMIO offset, BO_SYNC and
          * BO_QUERY_INFO; not 1.9's sparse maps. */
         v->Major = 1;
         v->Minor = 7;
         strcpy(v->Name, "panthor");
         break;
      }
      v->Major = MALIKM_DRM_MAJOR;
      v->Minor = MALIKM_DRM_MINOR;
      strcpy(v->Name, "panfrost");
      break;
   }
   case IOCTL_MALIKM_MAP: {
      MALIKM_MAP *m = (MALIKM_MAP *)(h + 1);
      if (pt_fake_g610()) {
         h->Result = pt_fake_map(m);
         break;
      }
      struct fake_bo *bo = fake_bo(MALIKM_MMAP_HANDLE(m->Offset));
      h->Result = bo && m->Size <= bo->size ? 0 : -MK_EINVAL;
      if (bo)
         m->Address = (uint64_t)(uintptr_t)bo->cpu;
      break;
   }
   case IOCTL_MALIKM_UNMAP:
      h->Result = 0;
      break;
   case IOCTL_MALIKM_DRM:
      if (flost && fake_lost_drm(h))
         break;
      if (fake_stuck(h)) {
         h->Result = -MK_ETIME;
         break;
      }
      if (pt_fake_g610())
         h->Result = pt_fake_drm(h->Nr, (uint8_t *)(h + 1), h->Size);
      else
         h->Result = sstate ? sync_layer(0, h->Nr, (uint8_t *)(h + 1), h->Size)
                            : fake_drm(h->Nr, (uint8_t *)(h + 1), h->Size);
      break;
   default:
      h->Result = -MK_ENOSYS;
      break;
   }
   if (flost && code == IOCTL_MALIKM_DRM && pt_fake_g610() &&
       h->Nr == MALIKM_NR_PANTHOR_GROUP_GET_STATE && h->Result == 0)
      pt_fake_group_lost((uint8_t *)(h + 1));
   if (fake_trace() && code != IOCTL_MALIKM_VERSION)
      fprintf(stderr, "malikm-fake:   -> %d\n", h->Result);
   ReleaseSRWLockExclusive(&fake_lock);
}

/* ---- syncobjs that keep their state ----
 *
 * Without this, a syncobj of the maliwddm and emulated paths is a number:
 * signal and reset do nothing and a wait waits for the device's queue to
 * go idle. That is all Gallium Panfrost needs, since it waits only on
 * fences it has submitted, and the KMD runs one in-order queue, so a job's
 * in_syncs (earlier work) always hold. Vulkan asks more: a fence nobody
 * submitted is not signalled, an event the host set is, vkGetFenceStatus
 * never blocks. So for the Vulkan driver (and only there: the Direct3D and
 * OpenGL drivers never turn it on) each syncobj has a state:
 *
 *   SO_UNSIG  no fence; SO_SIG  signalled; SO_PEND  waiting for submission
 *   seq of device dev (the shim's wseq, or the emulated driver's fseq).
 *
 * A submission is known complete once a wait for idle returned after it,
 * or when the KMD's statistics say nothing is queued or running (the
 * emulated driver finishes every job as it is submitted). A zero timeout
 * never blocks. A nonzero one on a pending syncobj waits for the queue to go
 * idle, as before. One with no fence behind it is polled, with the lock
 * dropped, until something submits or signals it or the time is up
 * (DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT; without that flag it is EINVAL,
 * as on Linux). Under wddm_lock (w) or fake_lock (!w), as the callers are.
 */
#define SO_UNSIG 1
#define SO_SIG   2
#define SO_PEND  3
struct sobj {
   uint8_t st;
   uint8_t dev;
   uint64_t seq;
};
static struct sobj *sobjs;
static uint32_t sobj_cap;

void
malikm_syncobj_state(int on)
{
   sstate = on != 0;
}

/* An OpenGL program with UmdGlPresent (mesa-patches/0171) keeps a frame on
 * the GPU while it waits for the one before. s_wait_seq then waits as it does
 * for Vulkan; without this it waits for everything submitted, with
 * wddm_lock held, and the two frames could never overlap. For the rest of
 * the process. */
void
malikm_wait_exact(void)
{
   wexact = 1;
}

int
malikm_adapter_luid(void *luid)
{
   if (!wddm_on() || fake_on())
      return 0;
   memcpy(luid, &wluid, sizeof(wluid));
   return 1;
}

static struct sobj *
sobj_get(uint32_t h)
{
   return h && h <= sobj_cap && sobjs[h - 1].st ? &sobjs[h - 1] : NULL;
}

static unsigned
s_dev(int w)
{
   return w ? (unsigned)(wactive - wdevs) : 0;
}

static uint64_t
s_seq(int w)
{
   return w ? wseq : fseq;
}

static int
sobj_new(int w, int signaled, uint32_t *handle)
{
   uint32_t i;
   for (i = 0; i < sobj_cap && sobjs[i].st; i++)
      ;
   if (i == sobj_cap) {
      uint32_t cap = sobj_cap ? sobj_cap * 2 : 64;
      struct sobj *n = realloc(sobjs, cap * sizeof(*n));
      if (!n)
         return -MK_ENOMEM;
      memset(n + sobj_cap, 0, (cap - sobj_cap) * sizeof(*n));
      sobjs = n;
      sobj_cap = cap;
   }
   sobjs[i].st = signaled ? SO_SIG : SO_UNSIG;
   sobjs[i].dev = (uint8_t)s_dev(w);
   sobjs[i].seq = 0;
   *handle = i + 1;
   return 0;
}

/* Is submission seq of the current device done? No waiting. */
static int
s_done(int w, uint64_t seq)
{
   if (!w)
      return 1;
   unsigned d = s_dev(w);
   if (seq <= sdone[d] || wactive->lost)
      return 1;
   if (seq > wseq)
      return 0;                 /* held (whold) */
   if (ddi.on || (ddi.last_event && !ddi.last_unsignalled)) {
      /* The submissions' own events (both paths, w_render_inner). */
      (void)wring_done(seq);
      if (wring.done > sdone[d])
         sdone[d] = wring.done;
   } else {
      MW_ESCAPE_STATS_DATA st = {0};
      st.Code = MW_ESCAPE_STATS;
      if (w_escape(&st, sizeof(st)) >= 0 && st.LastCompletedFence == st.LastSubmittedFence &&
          !st.Queued && !st.Running)
         sdone[d] = wseq;
   }
   return seq <= sdone[d];
}

static int
s_ready(int w, const struct sobj *o)
{
   if (o->st == SO_SIG)
      return 1;
   if (o->st != SO_PEND)
      return 0;
   if (w && o->dev != s_dev(w)) {
      struct wdev *was = wactive;
      wselect(&wdevs[o->dev]);
      int r = s_done(w, o->seq);
      wselect(was);
      return r;
   }
   return s_done(w, o->seq);
}

/* Wait until everything device dev submitted is done. */
static int
s_idle(int w, unsigned dev)
{
   if (!w)
      return 0;
   struct wdev *was = wactive;
   wselect(&wdevs[dev]);
   int r = wddm_idle("syncobj-wait");
   if (r == 0)
      sdone[dev] = wseq;
   wselect(was);
   return r;
}

/*
 * Wait until submission seq of device dev is done; -MK_ETIME when the time is
 * up first (end, in GetTickCount64's milliseconds, unless infinite).
 *
 * For the drivers whose syncobjs keep their state (Vulkan), and for OpenGL
 * with malikm_wait_exact. s_idle, which the others use, waits for everything the device has submitted, for as long as
 * that takes, and with wddm_lock held: a vkWaitForFences of one millisecond
 * came back when the last frame in flight was done, and no other thread of
 * the program could allocate, map or submit meanwhile. Here it is the
 * submission's own completion event (wring), and the lock is free.
 *
 * So syncobjs, groups and buffers may change while this waits: a caller looks
 * them up again by handle. The current device is the same as before.
 */
static int
s_wait_seq(int w, unsigned dev, uint64_t seq, ULONGLONG end, int infinite)
{
   struct wdev *was = wactive;
   unsigned looks = 0;
   int r = 0;

   if (!w)
      return 0;
   if (!sstate && (!wexact || ddi.on))
      return s_idle(w, dev);
   unsigned long long t0 = malikm_perf_now();
   wselect(&wdevs[dev]);
   wmerge_flush();
   while (!s_done(w, seq)) {
      HANDLE ev = wring_event_for(seq), mine = NULL;
      ULONGLONG now = GetTickCount64();
      DWORD ms = WLOST_LOOK_MS, got;

      if (!infinite && now >= end) {
         r = -MK_ETIME;
         break;
      }
      /* Another thread closes the ring's own handle when it finds it done.
       * No event (the signal call failed, or the ring has forgotten it), or
       * ten seconds without one: everything, as the others wait. */
      if (looks >= 10000 / WLOST_LOOK_MS || !ev ||
          !DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &mine, 0, FALSE,
                           DUPLICATE_SAME_ACCESS)) {
         r = s_idle(w, dev);
         break;
      }
      if (!infinite && end - now < ms)
         ms = (DWORD)(end - now);
      wunlock();
      got = WaitForSingleObject(mine, ms);
      CloseHandle(mine);
      wlock("syncobj-wait");
      wselect(&wdevs[dev]);
      if (got == WAIT_OBJECT_0) {
         wring_poll();
         if (wring.done > sdone[dev])
            sdone[dev] = wring.done;
         continue;
      }
      if (ms < WLOST_LOOK_MS)
         continue;
      looks++;
      wlast_status = 0;
      if (w_probe_lost("a wait for the GPU"))
         break;                 /* nothing runs any more */
      /* A device dxgkrnl has reset (D3DKMT_DEVICEEXECUTION_RESET and up)
       * never signals: what it had queued was thrown away. The group's state
       * then says that the work did not run. */
      if (w_device_state() > 1 || ptw_reset_since())
         sdone[dev] = wseq;
   }
   if (!sstate)
      mali_count_add(MALI_COUNT_GPU_WAIT, 0, t0);
   /* As after an idle, when this was the last of it. */
   if (r == 0 && wdead_n && (wactive->lost || sdone[dev] >= wseq))
      wdead_flush();
   wselect(was);
   return r;
}

/* Submission seq of device dev is not done after WLOST_LOOK_MS: will it ever
 * be? 1: nothing to wait for any more. The questions of w_wait_event and
 * s_wait_seq: is the device gone, did a reset throw its queue away, or is
 * there no event for it at all (the signal behind the newest render could not
 * be queued: the KMD's fences are asked instead). Under wddm_lock. */
static int
s_over(unsigned dev, uint64_t seq)
{
   struct wdev *was = wactive;
   int over = 1;

   wselect(&wdevs[dev]);
   wlast_status = 0;
   if (w_probe_lost("a wait for a shared buffer"))
      ;
   else if (w_device_state() > 1 || ptw_reset_since())
      sdone[dev] = wseq;
   else if (!s_done(1, seq))
      over = !wring_event_for(seq) && s_idle(1, dev) == 0;
   wselect(was);
   return over;
}

/* Let another thread in for a millisecond. */
static void
s_pause(int w)
{
   if (w) {
      struct wdev *was = wactive;
      wunlock();
      Sleep(1);
      wlock("syncobj-wait");
      wselect(was);
   } else {
      ReleaseSRWLockExclusive(&fake_lock);
      Sleep(1);
      AcquireSRWLockExclusive(&fake_lock);
   }
}

static int
s_wait(int w, struct drm_syncobj_wait *a, const uint32_t *hs)
{
   const int all = (a->flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0;
   const int infinite = a->timeout_nsec == MALIKM_TIMEOUT_INFINITE;
   const ULONGLONG end = GetTickCount64() +
      (infinite ? 0 : (ULONGLONG)((a->timeout_nsec + 999999) / 1000000));

   if (a->count_handles == 0)
      return -MK_EINVAL;
   for (;;) {
      uint32_t ready = 0, first = UINT32_MAX, unsub = 0;
      for (uint32_t i = 0; i < a->count_handles; i++) {
         const struct sobj *o = sobj_get(hs[i]);
         if (!o)
            return -MK_EINVAL;
         if (s_ready(w, o)) {
            ready++;
            if (first == UINT32_MAX)
               first = i;
         } else if (o->st != SO_PEND) {
            unsub++;
         }
      }
      if (all ? ready == a->count_handles : ready > 0) {
         a->first_signaled = first;
         return 0;
      }
      if (unsub && !(a->flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT))
         return -MK_EINVAL;
      if (a->timeout_nsec == 0)
         return -MK_ETIME;
      /* Pending ones: wait for them (for any of them, the oldest), then
       * look again. */
      int waited = 0;
      uint32_t oldest = UINT32_MAX;
      for (uint32_t i = 0; i < a->count_handles; i++) {
         const struct sobj *o = sobj_get(hs[i]);
         if (!o || o->st != SO_PEND || s_ready(w, o))
            continue;
         if (!all) {
            if (oldest == UINT32_MAX || o->seq < sobj_get(hs[oldest])->seq)
               oldest = i;
            continue;
         }
         int r = s_wait_seq(w, o->dev, o->seq, end, infinite);
         if (r < 0)
            return r;
         waited = 1;
      }
      if (oldest != UINT32_MAX) {
         const struct sobj *o = sobj_get(hs[oldest]);
         int r = s_wait_seq(w, o->dev, o->seq, end, infinite);
         if (r < 0)
            return r;
         waited = 1;
      }
      if (waited)
         continue;
      /* Only syncobjs nothing has submitted yet are left. */
      if (!infinite && GetTickCount64() >= end)
         return -MK_ETIME;
      s_pause(w);
   }
}

static int
sync_layer(int w, uint32_t nr, uint8_t *b, uint32_t size)
{
   switch (nr) {
   case MALIKM_NR_SYNCOBJ_CREATE: {
      struct drm_syncobj_create *a = (void *)b;
      return sobj_new(w, (a->flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0, &a->handle);
   }
   case MALIKM_NR_SYNCOBJ_DESTROY: {
      struct sobj *o = sobj_get(((struct drm_syncobj_destroy *)b)->handle);
      if (!o)
         return -MK_EINVAL;
      memset(o, 0, sizeof(*o));
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_RESET:
   case MALIKM_NR_SYNCOBJ_SIGNAL: {
      struct drm_syncobj_array *a = (void *)b;
      const uint32_t *hs = (const uint32_t *)(b + a->handles);
      for (uint32_t i = 0; i < a->count_handles; i++)
         if (!sobj_get(hs[i]))
            return -MK_EINVAL;
      for (uint32_t i = 0; i < a->count_handles; i++)
         sobj_get(hs[i])->st = nr == MALIKM_NR_SYNCOBJ_SIGNAL ? SO_SIG : SO_UNSIG;
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_WAIT: {
      struct drm_syncobj_wait *a = (void *)b;
      return s_wait(w, a, (const uint32_t *)(b + a->handles));
   }
   case MALIKM_NR_SYNCOBJ_EXPORT_SEQ: {
      MALIKM_SYNCOBJ_SEQ *q = (void *)b;
      const struct sobj *o = sobj_get(q->Handle);
      if (!o || o->st == SO_UNSIG)
         return -MK_EINVAL;   /* no fence to export, as on Linux */
      q->Seq = o->st == SO_PEND ? o->seq : 0;
      return 0;
   }
   case MALIKM_NR_SYNCOBJ_IMPORT_SEQ: {
      MALIKM_SYNCOBJ_SEQ *q = (void *)b;
      struct sobj *o = sobj_get(q->Handle);
      if (!o)
         return -MK_EINVAL;
      o->dev = (uint8_t)s_dev(w);
      o->seq = q->Seq == MALIKM_SEQ_LATEST ? s_seq(w) : q->Seq;
      o->st = o->seq ? SO_PEND : SO_SIG;
      return 0;
   }
   case MALIKM_NR_PANFROST_SUBMIT: {
      struct drm_panfrost_submit *a = (void *)b;
      uint32_t out = a->out_sync;
      if (out && !sobj_get(out))
         return -MK_EINVAL;
      /* The in_syncs are met by the queue's order. The backend ignores
       * both fields, except that an out_sync keeps a chain from being held
       * back for merging (wmerge), which a syncobj pending on it needs. */
      int r = w ? wddm_drm(nr, b, size) : fake_drm(nr, b, size);
      if (r == 0 && out) {
         struct sobj *o = sobj_get(out);
         o->st = SO_PEND;
         o->dev = (uint8_t)s_dev(w);
         o->seq = s_seq(w);
      }
      return r;
   }
   default:
      return w ? wddm_drm(nr, b, size) : fake_drm(nr, b, size);
   }
}

/* ---- Panthor (Mali-G610) ---- */
#include "malikm_panthor.c"
