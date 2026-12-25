/* SPDX-License-Identifier: GPL-2.0 */
/*
 * See mali_shader_cache.h.
 *
 * One cache may be used from several threads without a lock: the counters may then lose a count,
 * and two sweeps at once only find some files already gone.
 */
#include "mali_shader_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#define MSC_MAGIC 0x3143534dU /* "MSC1" */
#define MSC_PATH 1024
/* A sweep for the size limit runs at the first store and then after this many stored bytes. */
#define MSC_SWEEP_EVERY (4u * 1024 * 1024)
#define MSC_SWEEP_MAX_FILES 16384

struct msc_header {
   uint32_t magic;
   uint32_t size;
   uint64_t checksum;
   uint32_t compile_us;
   uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
};

struct mali_shader_cache {
   char base[MSC_PATH]; /* all salts */
   char dir[MSC_PATH];  /* this salt */
   uint64_t max_bytes;
   uint64_t since_sweep;
   int swept;
   unsigned tmp_seq;
   struct mali_shader_cache_stats stats;
};

static uint64_t
msc_fnv(const void *data, size_t size, uint64_t h)
{
   const uint8_t *p = data;
   for (size_t i = 0; i < size; i++)
      h = (h ^ p[i]) * 0x100000001b3ull;
   return h;
}
#define MSC_FNV_INIT 0xcbf29ce484222325ull

/* ---- the operating system ---- */

struct msc_file {
   char name[64];
   uint64_t size;
   uint64_t mtime;
};

#ifdef _WIN32

#define MSC_SEP "\\"

static uint64_t
msc_now_us(void)
{
   LARGE_INTEGER f, c;
   QueryPerformanceFrequency(&f);
   QueryPerformanceCounter(&c);
   return (uint64_t)(c.QuadPart / f.QuadPart) * 1000000 +
          (uint64_t)(c.QuadPart % f.QuadPart) * 1000000 / (uint64_t)f.QuadPart;
}

static unsigned msc_pid(void) { return GetCurrentProcessId(); }

static int
msc_reg_dword(const char *path, const char *name)
{
   HKEY k;
   DWORD v = 0, n = sizeof(v), t = 0;
   if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, path, 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
      return 0;
   if (RegQueryValueExA(k, name, NULL, &t, (BYTE *)&v, &n) != ERROR_SUCCESS || t != REG_DWORD)
      v = 0;
   RegCloseKey(k);
   return (int)v;
}

/* No cache for the system accounts (S-1-5-18/19/20) nor while setup or the first run runs. */
static int
msc_allowed(void)
{
   HANDLE tok;
   union { TOKEN_USER u; BYTE b[128]; } tu;
   DWORD n = 0;
   int ok = 0;
   if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok))
      return 0;
   if (GetTokenInformation(tok, TokenUser, &tu, sizeof(tu), &n))
      ok = !IsWellKnownSid(tu.u.User.Sid, WinLocalSystemSid) &&
           !IsWellKnownSid(tu.u.User.Sid, WinLocalServiceSid) &&
           !IsWellKnownSid(tu.u.User.Sid, WinNetworkServiceSid);
   CloseHandle(tok);
   if (!ok)
      return 0;
   if (msc_reg_dword("SYSTEM\\Setup", "SystemSetupInProgress") ||
       msc_reg_dword("SYSTEM\\Setup", "OOBEInProgress"))
      return 0;
   return 1;
}

/* 1 when the process runs below medium integrity (a browser's sandboxed processes, for one). */
static int
msc_low_integrity(void)
{
   HANDLE tok;
   union { TOKEN_MANDATORY_LABEL l; BYTE b[128]; } ml;
   DWORD n = 0, rid = SECURITY_MANDATORY_MEDIUM_RID;
   if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok))
      return 1;
   if (GetTokenInformation(tok, TokenIntegrityLevel, &ml, sizeof(ml), &n)) {
      PUCHAR count = GetSidSubAuthorityCount(ml.l.Label.Sid);
      if (count && *count)
         rid = *GetSidSubAuthority(ml.l.Label.Sid, (DWORD)*count - 1);
   }
   CloseHandle(tok);
   return rid < SECURITY_MANDATORY_MEDIUM_RID;
}

/* %LOCALAPPDATA% is the package's own folder inside an AppContainer and the user's elsewhere. A
 * low integrity process cannot write there, and what it can write must never be read by a
 * process above it (an entry is trusted once its checksum fits), so it gets a folder of its own
 * below LocalLow, which the others never open. */
static int
msc_default_base(char *out, size_t n)
{
   char la[MSC_PATH];
   DWORD r;
   if (msc_low_integrity()) {
      r = GetEnvironmentVariableA("USERPROFILE", la, sizeof(la));
      if (!r || r >= sizeof(la))
         return 0;
      return snprintf(out, n, "%s\\AppData\\LocalLow\\maliwddm\\shader-cache", la) < (int)n;
   }
   r = GetEnvironmentVariableA("LOCALAPPDATA", la, sizeof(la));
   if (!r || r >= sizeof(la))
      return 0;
   return snprintf(out, n, "%s\\maliwddm\\shader-cache", la) < (int)n;
}

static int
msc_mkdir(const char *p)
{
   return CreateDirectoryA(p, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static void *
msc_read(const char *path, size_t *size)
{
   /* Everything is shared, so nothing another process does to the file makes this wait or fail
    * it for them. */
   HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
   LARGE_INTEGER sz;
   void *buf = NULL;
   DWORD got = 0;
   if (h == INVALID_HANDLE_VALUE)
      return NULL;
   if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 &&
       sz.QuadPart <= (LONGLONG)(MALI_SHADER_CACHE_MAX_ENTRY + sizeof(struct msc_header)) &&
       (buf = malloc((size_t)sz.QuadPart)) != NULL) {
      if (!ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL) || got != (DWORD)sz.QuadPart) {
         free(buf);
         buf = NULL;
      } else
         *size = got;
   }
   CloseHandle(h);
   return buf;
}

static int
msc_write_new(const char *path, const void *a, size_t an, const void *b, size_t bn)
{
   HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
   DWORD w = 0;
   int ok;
   if (h == INVALID_HANDLE_VALUE)
      return 0;
   ok = WriteFile(h, a, (DWORD)an, &w, NULL) && w == an && WriteFile(h, b, (DWORD)bn, &w, NULL) &&
        w == bn;
   CloseHandle(h);
   if (!ok)
      DeleteFileA(path);
   return ok;
}

static int msc_rename(const char *from, const char *to)
{
   return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING);
}
static void msc_remove(const char *p) { DeleteFileA(p); }
static void msc_rmdir(const char *p) { RemoveDirectoryA(p); }

static size_t
msc_list(const char *dir, struct msc_file *out, size_t max, int dirs)
{
   char pat[MSC_PATH];
   WIN32_FIND_DATAA fd;
   HANDLE h;
   size_t n = 0;
   if (snprintf(pat, sizeof(pat), "%s\\*", dir) >= (int)sizeof(pat))
      return 0;
   h = FindFirstFileA(pat, &fd);
   if (h == INVALID_HANDLE_VALUE)
      return 0;
   do {
      int is_dir = !!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
      if (fd.cFileName[0] == '.' || is_dir != dirs || strlen(fd.cFileName) >= sizeof(out->name))
         continue;
      strcpy(out[n].name, fd.cFileName);
      out[n].size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
      out[n].mtime = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) |
                     fd.ftLastWriteTime.dwLowDateTime;
      n++;
   } while (n < max && FindNextFileA(h, &fd));
   FindClose(h);
   return n;
}

#else /* the host tests */

#define MSC_SEP "/"

static uint64_t
msc_now_us(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000 + (uint64_t)ts.tv_nsec / 1000;
}

static unsigned msc_pid(void) { return (unsigned)getpid(); }

static int
msc_allowed(void)
{
   const char *e = getenv("MALI_SHADER_CACHE_DENY"); /* stands for LocalSystem and setup */
   return !(e && *e == '1');
}

static int
msc_default_base(char *out, size_t n)
{
   const char *e = getenv("MALI_SHADER_CACHE_DIR");
   return e && *e && snprintf(out, n, "%s", e) < (int)n;
}

static int msc_mkdir(const char *p) { return mkdir(p, 0700) == 0 || errno == EEXIST; }

static void *
msc_read(const char *path, size_t *size)
{
   int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
   struct stat st;
   void *buf = NULL;
   if (fd < 0)
      return NULL;
   if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 &&
       (uint64_t)st.st_size <= MALI_SHADER_CACHE_MAX_ENTRY + sizeof(struct msc_header) &&
       (buf = malloc((size_t)st.st_size)) != NULL) {
      if (read(fd, buf, (size_t)st.st_size) != st.st_size) {
         free(buf);
         buf = NULL;
      } else
         *size = (size_t)st.st_size;
   }
   close(fd);
   return buf;
}

static int
msc_write_new(const char *path, const void *a, size_t an, const void *b, size_t bn)
{
   int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
   int ok;
   if (fd < 0)
      return 0;
   ok = write(fd, a, an) == (ssize_t)an && write(fd, b, bn) == (ssize_t)bn;
   close(fd);
   if (!ok)
      unlink(path);
   return ok;
}

static int msc_rename(const char *from, const char *to) { return rename(from, to) == 0; }
static void msc_remove(const char *p) { unlink(p); }
static void msc_rmdir(const char *p) { rmdir(p); }

static size_t
msc_list(const char *dir, struct msc_file *out, size_t max, int dirs)
{
   DIR *d = opendir(dir);
   struct dirent *e;
   size_t n = 0;
   if (!d)
      return 0;
   while (n < max && (e = readdir(d)) != NULL) {
      char p[MSC_PATH];
      struct stat st;
      if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof(out->name) ||
          snprintf(p, sizeof(p), "%s/%s", dir, e->d_name) >= (int)sizeof(p) || stat(p, &st) != 0 ||
          (S_ISDIR(st.st_mode) ? 1 : 0) != dirs)
         continue;
      strcpy(out[n].name, e->d_name);
      out[n].size = (uint64_t)st.st_size;
      out[n].mtime = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
      n++;
   }
   closedir(d);
   return n;
}

#endif

/* ---- the cache ---- */

static int
msc_entry_path(const struct mali_shader_cache *c, const uint8_t *key, char *out, size_t n)
{
   char hex[2 * MALI_SHADER_CACHE_KEY_SIZE + 1];
   for (int i = 0; i < MALI_SHADER_CACHE_KEY_SIZE; i++)
      snprintf(hex + 2 * i, 3, "%02x", key[i]);
   return snprintf(out, n, "%s" MSC_SEP "%s", c->dir, hex) < (int)n;
}

struct mali_shader_cache *
mali_shader_cache_open(const void *salt, size_t salt_size, const char *base_dir, uint64_t max_bytes)
{
   struct mali_shader_cache *c;
   char parent[MSC_PATH];
   char *slash;

   if (!msc_allowed())
      return NULL;
   c = calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   if (base_dir ? snprintf(c->base, sizeof(c->base), "%s", base_dir) >= (int)sizeof(c->base)
                : !msc_default_base(c->base, sizeof(c->base)))
      goto fail;
   if (snprintf(c->dir, sizeof(c->dir), "%s" MSC_SEP "%016llx", c->base,
                (unsigned long long)msc_fnv(salt, salt_size, MSC_FNV_INIT)) >= (int)sizeof(c->dir))
      goto fail;
   /* The parent of the base ("maliwddm") may be ours to make as well; a failure shows below. */
   snprintf(parent, sizeof(parent), "%s", c->base);
   slash = strrchr(parent, MSC_SEP[0]);
   if (slash && slash != parent) {
      *slash = 0;
      msc_mkdir(parent);
   }
   if (!msc_mkdir(c->base) || !msc_mkdir(c->dir))
      goto fail;
   c->max_bytes = max_bytes ? max_bytes : MALI_SHADER_CACHE_DEFAULT_MAX_BYTES;
   return c;
fail:
   free(c);
   return NULL;
}

void
mali_shader_cache_close(struct mali_shader_cache *c)
{
   free(c);
}

void *
mali_shader_cache_get(struct mali_shader_cache *c, const uint8_t *key, size_t *size)
{
   char path[MSC_PATH];
   struct msc_header h;
   size_t n = 0;
   uint8_t *buf;
   uint64_t t0, dt;

   if (!c)
      return NULL;
   t0 = msc_now_us();
   if (!msc_entry_path(c, key, path, sizeof(path)) || !(buf = msc_read(path, &n))) {
      c->stats.misses++;
      return NULL;
   }
   if (n < sizeof(h) || (memcpy(&h, buf, sizeof(h)), h.magic != MSC_MAGIC) ||
       h.size != n - sizeof(h) || memcmp(h.key, key, MALI_SHADER_CACHE_KEY_SIZE) != 0 ||
       h.checksum != msc_fnv(buf + sizeof(h), h.size, MSC_FNV_INIT)) {
      free(buf);
      msc_remove(path);
      c->stats.corrupt++;
      c->stats.misses++;
      return NULL;
   }
   memmove(buf, buf + sizeof(h), h.size);
   *size = h.size;
   c->stats.hits++;
   dt = msc_now_us() - t0;
   if (h.compile_us > dt)
      c->stats.saved_us += h.compile_us - dt;
   return buf;
}

static int
msc_older(const void *a, const void *b)
{
   const struct msc_file *x = a, *y = b;
   return x->mtime < y->mtime ? -1 : x->mtime > y->mtime;
}

/* Brings one salt's folder under `limit` by removing the oldest files; returns what stays. */
static uint64_t
msc_sweep_dir(struct mali_shader_cache *c, const char *dir, uint64_t limit)
{
   struct msc_file *f = malloc(MSC_SWEEP_MAX_FILES * sizeof(*f));
   uint64_t total = 0;
   size_t n;
   if (!f)
      return 0;
   n = msc_list(dir, f, MSC_SWEEP_MAX_FILES, 0);
   for (size_t i = 0; i < n; i++)
      total += f[i].size;
   if (total > limit) {
      qsort(f, n, sizeof(*f), msc_older);
      for (size_t i = 0; i < n && total > limit; i++) {
         char p[MSC_PATH];
         if (snprintf(p, sizeof(p), "%s" MSC_SEP "%s", dir, f[i].name) < (int)sizeof(p)) {
            msc_remove(p);
            c->stats.evicted++;
         }
         total -= f[i].size;
      }
   }
   free(f);
   return total;
}

/* The limit is for all salts together: the folders of other driver builds and settings are
 * emptied first, then ours goes down to three quarters of what is left. */
static void
msc_sweep(struct mali_shader_cache *c)
{
   struct msc_file d[64];
   size_t n = msc_list(c->base, d, 64, 1);
   const char *own = strrchr(c->dir, MSC_SEP[0]) + 1;
   uint64_t others = 0;

   for (size_t i = 0; i < n; i++) {
      char p[MSC_PATH];
      if (!strcmp(d[i].name, own) ||
          snprintf(p, sizeof(p), "%s" MSC_SEP "%s", c->base, d[i].name) >= (int)sizeof(p))
         continue;
      others += msc_sweep_dir(c, p, c->max_bytes / 4);
      msc_rmdir(p); /* goes only when empty */
   }
   if (others > c->max_bytes / 2)
      others = c->max_bytes / 2;
   msc_sweep_dir(c, c->dir, (c->max_bytes - others) / 4 * 3);
   c->swept = 1;
   c->since_sweep = 0;
}

void
mali_shader_cache_put(struct mali_shader_cache *c, const uint8_t *key, const void *data,
                      size_t size, uint32_t compile_us)
{
   char path[MSC_PATH], tmp[MSC_PATH];
   struct msc_header h;

   if (!c)
      return;
   if (!size || size > MALI_SHADER_CACHE_MAX_ENTRY || size > c->max_bytes / 4 ||
       !msc_entry_path(c, key, path, sizeof(path)) ||
       snprintf(tmp, sizeof(tmp), "%s" MSC_SEP "tmp-%x-%x-%x", c->dir, msc_pid(),
                (unsigned)((uintptr_t)&h >> 4), c->tmp_seq++) >=
          (int)sizeof(tmp)) {
      c->stats.store_failures++;
      return;
   }
   if (!c->swept || c->since_sweep >= MSC_SWEEP_EVERY || c->since_sweep >= c->max_bytes / 4)
      msc_sweep(c);

   memset(&h, 0, sizeof(h));
   h.magic = MSC_MAGIC;
   h.size = (uint32_t)size;
   h.checksum = msc_fnv(data, size, MSC_FNV_INIT);
   h.compile_us = compile_us;
   memcpy(h.key, key, MALI_SHADER_CACHE_KEY_SIZE);

   if (!msc_write_new(tmp, &h, sizeof(h), data, size)) {
      c->stats.store_failures++;
      return;
   }
   if (!msc_rename(tmp, path)) {
      /* On Windows the rename fails while another process reads the old entry: theirs stays. */
      msc_remove(tmp);
      c->stats.store_failures++;
      return;
   }
   c->stats.stores++;
   c->since_sweep += size + sizeof(h);
}

void
mali_shader_cache_clear(struct mali_shader_cache *c)
{
   struct msc_file d[64];
   size_t n;
   uint64_t evicted;
   if (!c)
      return;
   evicted = c->stats.evicted;
   n = msc_list(c->base, d, 64, 1);
   for (size_t i = 0; i < n; i++) {
      char p[MSC_PATH];
      if (snprintf(p, sizeof(p), "%s" MSC_SEP "%s", c->base, d[i].name) < (int)sizeof(p))
         msc_sweep_dir(c, p, 0);
   }
   c->stats.evicted = evicted;
}

void
mali_shader_cache_get_stats(const struct mali_shader_cache *c, struct mali_shader_cache_stats *out)
{
   memset(out, 0, sizeof(*out));
   if (c)
      *out = c->stats;
}
