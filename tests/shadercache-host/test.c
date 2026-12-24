// SPDX-License-Identifier: GPL-2.0-only
/*
 * The shader cache on disk: the same binaries from a cold and a warm cache, a damaged entry, a
 * full disk (/dev/full), two processes writing the same entries, a folder without write
 * permission, the size limit, another salt, the system accounts, and emptying it.
 */
#include "mali_shader_cache.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(x)                                                                                   \
   do {                                                                                            \
      if (!(x)) {                                                                                  \
         printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                       \
         failures++;                                                                               \
      }                                                                                            \
   } while (0)

static char root[256];

static void
key_of(unsigned i, uint8_t key[MALI_SHADER_CACHE_KEY_SIZE])
{
   for (unsigned k = 0; k < MALI_SHADER_CACHE_KEY_SIZE; k++)
      key[k] = (uint8_t)(k * 7 + (i >> (8 * (k & 1))) * (k + 1));
}

/* Stands for a compiled shader: its bytes follow from the index alone. */
static size_t
binary_of(unsigned i, uint8_t *out, size_t scale)
{
   size_t n = (200 + (i * 37) % 3000) * scale;
   for (size_t k = 0; k < n; k++)
      out[k] = (uint8_t)(i + k * 13 + (k >> 8));
   return n;
}

static unsigned
files_in(const char *dir)
{
   DIR *d = opendir(dir);
   struct dirent *e;
   unsigned n = 0;
   if (!d)
      return 0;
   while ((e = readdir(d)))
      n += e->d_name[0] != '.';
   closedir(d);
   return n;
}

static void
salt_dir(const char *base, char *out, size_t n)
{
   DIR *d = opendir(base);
   struct dirent *e;
   out[0] = 0;
   while (d && (e = readdir(d)))
      if (e->d_name[0] != '.')
         snprintf(out, n, "%s/%s", base, e->d_name);
   if (d)
      closedir(d);
}

static void
entry_path(const char *dir, unsigned i, char *out, size_t n)
{
   uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
   int at = snprintf(out, n, "%s/", dir);
   key_of(i, key);
   for (unsigned k = 0; k < MALI_SHADER_CACHE_KEY_SIZE; k++)
      at += snprintf(out + at, n - (size_t)at, "%02x", key[k]);
}

static void
cold_and_warm(void)
{
   char base[300];
   static uint8_t bin[8192];
   struct mali_shader_cache_stats st;
   snprintf(base, sizeof(base), "%s/warm", root);

   for (int pass = 0; pass < 2; pass++) {
      struct mali_shader_cache *c = mali_shader_cache_open("salt", 4, base, 0);
      CHECK(c);
      for (unsigned i = 0; i < 100; i++) {
         uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
         size_t n = binary_of(i, bin, 1), got = 0;
         key_of(i, key);
         uint8_t *p = mali_shader_cache_get(c, key, &got);
         if (pass == 0) {
            CHECK(!p);
            mali_shader_cache_put(c, key, bin, n, 5000);
         } else {
            CHECK(p && got == n && !memcmp(p, bin, n));
         }
         free(p);
      }
      mali_shader_cache_get_stats(c, &st);
      if (pass == 0)
         CHECK(st.hits == 0 && st.misses == 100 && st.stores == 100 && st.saved_us == 0);
      else
         CHECK(st.hits == 100 && st.misses == 0 && st.stores == 0 && st.saved_us > 100 * 4000);
      mali_shader_cache_close(c);
   }

   /* Another salt (another driver build, another UmdD3D11Fixes) reads none of it. */
   struct mali_shader_cache *c = mali_shader_cache_open("tlas", 4, base, 0);
   uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
   size_t got;
   key_of(3, key);
   CHECK(c && !mali_shader_cache_get(c, key, &got));

   /* Emptying takes every salt's entries. */
   mali_shader_cache_clear(c);
   mali_shader_cache_close(c);
   c = mali_shader_cache_open("salt", 4, base, 0);
   CHECK(c && !mali_shader_cache_get(c, key, &got));
   mali_shader_cache_get_stats(c, &st);
   CHECK(st.corrupt == 0);
   mali_shader_cache_close(c);
}

static void
corrupted(void)
{
   char base[300], dir[400], path[600];
   static uint8_t bin[8192];
   uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
   struct mali_shader_cache_stats st;
   size_t got;
   snprintf(base, sizeof(base), "%s/corrupt", root);
   struct mali_shader_cache *c = mali_shader_cache_open("salt", 4, base, 0);
   CHECK(c);
   salt_dir(base, dir, sizeof(dir));

   /* 0: a flipped byte in the binary, 1: cut short, 2: empty, 3: rubbish, 4: a folder in its
    * place, 5: another entry's file under this name. */
   for (unsigned kind = 0; kind < 6; kind++) {
      size_t n = binary_of(kind, bin, 1);
      key_of(kind, key);
      mali_shader_cache_put(c, key, bin, n, 100);
      entry_path(dir, kind, path, sizeof(path));
      if (kind == 0) {
         int fd = open(path, O_RDWR);
         uint8_t b;
         CHECK(pread(fd, &b, 1, 100) == 1);
         b ^= 0x40;
         CHECK(pwrite(fd, &b, 1, 100) == 1);
         close(fd);
      } else if (kind == 1) {
         CHECK(!truncate(path, 60));
      } else if (kind == 2) {
         CHECK(!truncate(path, 0));
      } else if (kind == 3) {
         int fd = open(path, O_WRONLY | O_TRUNC);
         memset(bin, 0xa5, 4000);
         CHECK(write(fd, bin, 4000) == 4000);
         close(fd);
      } else if (kind == 4) {
         CHECK(!unlink(path) && !mkdir(path, 0700));
      } else {
         uint8_t other[MALI_SHADER_CACHE_KEY_SIZE];
         char path2[600];
         key_of(77, other);
         mali_shader_cache_put(c, other, bin, n, 100);
         entry_path(dir, 77, path2, sizeof(path2));
         CHECK(!rename(path2, path));
      }
      CHECK(!mali_shader_cache_get(c, key, &got));
      /* and the entry can be stored again, except below a folder */
      n = binary_of(kind, bin, 1);
      mali_shader_cache_put(c, key, bin, n, 100);
      uint8_t *p = mali_shader_cache_get(c, key, &got);
      if (kind != 4)
         CHECK(p && got == n && !memcmp(p, bin, n));
      else
         CHECK(!p);
      free(p);
   }
   mali_shader_cache_get_stats(c, &st);
   CHECK(st.corrupt == 4); /* kinds 2 and 4 cannot be read at all: plain misses */
   mali_shader_cache_close(c);
}

static void
no_permission_and_full_disk(void)
{
   char base[300], dir[400];
   static uint8_t bin[8192];
   uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
   struct mali_shader_cache_stats st;
   size_t got, n = binary_of(1, bin, 1);
   key_of(1, key);

   /* A base that cannot be made: no cache, and every call takes the NULL. */
   CHECK(!mali_shader_cache_open("salt", 4, "/proc/nowhere/cache", 0));
   CHECK(!mali_shader_cache_open("salt", 4, "/dev/full/cache", 0));
   mali_shader_cache_put(NULL, key, bin, n, 1);
   CHECK(!mali_shader_cache_get(NULL, key, &got));
   mali_shader_cache_clear(NULL);
   mali_shader_cache_get_stats(NULL, &st);
   CHECK(st.misses == 0);

   if (geteuid() == 0) {
      printf("  (root: the read-only folder is not tried)\n");
   } else {
      /* The folder turns read-only under an open cache: what is there still reads, nothing
       * new is stored, nothing waits. */
      snprintf(base, sizeof(base), "%s/readonly", root);
      struct mali_shader_cache *c = mali_shader_cache_open("salt", 4, base, 0);
      CHECK(c);
      mali_shader_cache_put(c, key, bin, n, 1);
      salt_dir(base, dir, sizeof(dir));
      CHECK(!chmod(dir, 0500));
      uint8_t k2[MALI_SHADER_CACHE_KEY_SIZE];
      key_of(2, k2);
      mali_shader_cache_put(c, k2, bin, n, 1);
      CHECK(!mali_shader_cache_get(c, k2, &got));
      uint8_t *p = mali_shader_cache_get(c, key, &got);
      CHECK(p && got == n);
      free(p);
      mali_shader_cache_get_stats(c, &st);
      CHECK(st.store_failures == 1 && st.stores == 1);
      mali_shader_cache_close(c);
      /* and a new process finds a base it may not write into */
      CHECK(!chmod(base, 0500));
      CHECK(!mali_shader_cache_open("other", 5, base, 0));
      CHECK(!chmod(base, 0700) && !chmod(dir, 0700));
   }

   /* The system accounts and Windows setup: MALI_SHADER_CACHE_DENY stands for both here. */
   setenv("MALI_SHADER_CACHE_DENY", "1", 1);
   snprintf(base, sizeof(base), "%s/denied", root);
   CHECK(!mali_shader_cache_open("salt", 4, base, 0));
   CHECK(access(base, F_OK) != 0);
   unsetenv("MALI_SHADER_CACHE_DENY");

   /* No per user folder known: no cache. */
   unsetenv("MALI_SHADER_CACHE_DIR");
   CHECK(!mali_shader_cache_open("salt", 4, NULL, 0));
}

static void
size_limit(void)
{
   char base[300], dir[400];
   static uint8_t bin[65536];
   struct mali_shader_cache_stats st;
   size_t got;
   unsigned present = 0;
   snprintf(base, sizeof(base), "%s/limit", root);

   /* An older build's folder is there with 300 KiB. */
   struct mali_shader_cache *old = mali_shader_cache_open("old build", 9, base, 1024 * 1024);
   for (unsigned i = 0; i < 30; i++) {
      uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
      key_of(i, key);
      memset(bin, i, 10000);
      mali_shader_cache_put(old, key, bin, 10000, 1);
   }
   mali_shader_cache_close(old);

   struct mali_shader_cache *c = mali_shader_cache_open("salt", 4, base, 1024 * 1024);
   CHECK(c);
   for (unsigned i = 0; i < 400; i++) { /* about 5 MiB through a 1 MiB cache */
      uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
      key_of(i, key);
      mali_shader_cache_put(c, key, bin, binary_of(i, bin, 8), 1);
   }
   /* too large for the cache: refused */
   uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
   key_of(999, key);
   static uint8_t big[300 * 1024];
   mali_shader_cache_put(c, key, big, sizeof(big), 1);
   CHECK(!mali_shader_cache_get(c, key, &got));

   mali_shader_cache_get_stats(c, &st);
   CHECK(st.evicted > 0 && st.store_failures == 1);

   uint64_t total = 0;
   DIR *d = opendir(base);
   struct dirent *e;
   while ((e = readdir(d))) {
      if (e->d_name[0] == '.')
         continue;
      snprintf(dir, sizeof(dir), "%s/%s", base, e->d_name);
      DIR *d2 = opendir(dir);
      struct dirent *e2;
      while ((e2 = readdir(d2))) {
         char p[800];
         struct stat s;
         snprintf(p, sizeof(p), "%s/%s", dir, e2->d_name);
         if (e2->d_name[0] != '.' && !stat(p, &s))
            total += (uint64_t)s.st_size;
      }
      closedir(d2);
   }
   closedir(d);
   printf("  limit 1024 KiB, on disk %llu KiB, evicted %llu\n", (unsigned long long)total / 1024,
          (unsigned long long)st.evicted);
   /* Between two sweeps a quarter of the limit may be added. */
   CHECK(total <= 1024 * 1024 + 1024 * 1024 / 4);

   /* The newest entries are the ones that stayed, and they read back right. */
   for (unsigned i = 0; i < 400; i++) {
      key_of(i, key);
      size_t n = binary_of(i, bin, 8);
      uint8_t *p = mali_shader_cache_get(c, key, &got);
      if (p) {
         CHECK(got == n && !memcmp(p, bin, n));
         present++;
         CHECK(i >= 200);
      }
      free(p);
   }
   CHECK(present > 10 && present < 400);
   mali_shader_cache_close(c);
}

/* Four processes store and read the same 200 entries at once, one of them clearing the cache
 * in between. Whatever is read must be right; nothing may hang (alarm). */
static void
processes(void)
{
   char base[300];
   snprintf(base, sizeof(base), "%s/procs", root);
   pid_t pid[4];
   for (int w = 0; w < 4; w++) {
      pid[w] = fork();
      if (pid[w] == 0) {
         static uint8_t bin[8192];
         int bad = 0;
         alarm(60);
         struct mali_shader_cache *c = mali_shader_cache_open("salt", 4, base, 256 * 1024);
         if (!c)
            _exit(2);
         for (int round = 0; round < 10; round++) {
            for (unsigned i = 0; i < 200; i++) {
               uint8_t key[MALI_SHADER_CACHE_KEY_SIZE];
               size_t got = 0, n = binary_of(i, bin, 1);
               key_of(i, key);
               uint8_t *p = mali_shader_cache_get(c, key, &got);
               if (p && (got != n || memcmp(p, bin, n)))
                  bad++;
               if (!p)
                  mali_shader_cache_put(c, key, bin, n, 1);
               free(p);
            }
            if (w == 3 && round % 3 == 1)
               mali_shader_cache_clear(c);
         }
         struct mali_shader_cache_stats st;
         mali_shader_cache_get_stats(c, &st);
         if (st.corrupt)
            bad++;
         mali_shader_cache_close(c);
         _exit(bad ? 1 : 0);
      }
   }
   for (int w = 0; w < 4; w++) {
      int status = -1;
      waitpid(pid[w], &status, 0);
      CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
   }
   /* no temporary file is left behind */
   char dir[400];
   salt_dir(base, dir, sizeof(dir));
   DIR *d = opendir(dir);
   struct dirent *e;
   while (d && (e = readdir(d)))
      CHECK(strncmp(e->d_name, "tmp-", 4) != 0);
   if (d)
      closedir(d);
   (void)files_in;
}

int
main(void)
{
   snprintf(root, sizeof(root), "/tmp/shadercache-host-%d", (int)getpid());
   CHECK(!mkdir(root, 0700));
   alarm(120);

   cold_and_warm();
   corrupted();
   no_permission_and_full_disk();
   size_limit();
   processes();

   char cmd[300];
   snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
   if (system(cmd))
      failures++;
   printf(failures ? "shadercache-host: %d FAILED\n" : "shadercache-host: PASS\n", failures);
   return failures != 0;
}
