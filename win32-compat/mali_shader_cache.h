/* SPDX-License-Identifier: GPL-2.0 */
/*
 * A cache of compiled shader binaries on disk for the Mali user mode drivers on Windows.
 *
 * Mesa's own disk cache (util/disk_cache) does not build for Windows, so this is a small one of
 * our own with the properties a driver that is loaded into every process needs:
 *
 *  - it never waits: no lock is taken anywhere. A file that cannot be opened, is short, or fails
 *    its checksum is a miss, and a write that fails is dropped;
 *  - an entry becomes visible by a rename of a finished temporary file, so a reader never sees a
 *    half written entry and two processes may write the same entry at once;
 *  - the folder has a size limit; the oldest entries go first;
 *  - it stays closed for the system accounts and while Windows setup runs.
 */
#ifndef MALI_SHADER_CACHE_H
#define MALI_SHADER_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MALI_SHADER_CACHE_KEY_SIZE 20
#define MALI_SHADER_CACHE_DEFAULT_MAX_BYTES (64u * 1024 * 1024)
/* One entry larger than this is not stored. */
#define MALI_SHADER_CACHE_MAX_ENTRY (4u * 1024 * 1024)

struct mali_shader_cache;

struct mali_shader_cache_stats {
   uint64_t hits;
   uint64_t misses;
   uint64_t stores;
   uint64_t store_failures; /* full disk, no permission, entry too large */
   uint64_t corrupt;        /* entries that failed their check and were removed */
   uint64_t evicted;
   uint64_t saved_us;       /* compile time the hits stood for, less the time the reads took */
};

/*
 * salt: everything that changes generated code for all shaders alike: the GPU id, the driver
 * build, compiler options, settings such as UmdD3D11Fixes. Entries of another salt are never read.
 * base_dir: NULL for the per user default (%LOCALAPPDATA%\maliwddm\shader-cache; on the host
 * $MALI_SHADER_CACHE_DIR). max_bytes: 0 for the default.
 * Returns NULL when there is to be no cache; every other call accepts NULL.
 */
struct mali_shader_cache *mali_shader_cache_open(const void *salt, size_t salt_size,
                                                 const char *base_dir, uint64_t max_bytes);
void mali_shader_cache_close(struct mali_shader_cache *c);

/* malloc'ed binary or NULL. */
void *mali_shader_cache_get(struct mali_shader_cache *c,
                            const uint8_t *key, size_t *size);
/* compile_us: what the compile cost, kept with the entry for the "saved" counter. */
void mali_shader_cache_put(struct mali_shader_cache *c,
                           const uint8_t *key,
                           const void *data, size_t size, uint32_t compile_us);

/* Removes every entry of every salt below the base folder. */
void mali_shader_cache_clear(struct mali_shader_cache *c);

void mali_shader_cache_get_stats(const struct mali_shader_cache *c,
                                 struct mali_shader_cache_stats *out);

#ifdef __cplusplus
}
#endif
#endif
