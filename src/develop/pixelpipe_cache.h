/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#pragma once

#include <inttypes.h>

struct dt_dev_pixelpipe_t;
struct dt_iop_buffer_dsc_t;
struct dt_dev_pixelpipe_iop_t;

/**
 * implements a simple pixel cache suitable for caching float images
 * corresponding to history items and zoom/pan settings in the develop module.
 * correctness is secured via the hash so make sure everything is included here.
 * No caching cl_mem, instead copied cache buffers are used.
 */
typedef struct dt_dev_pixelpipe_cache_t
{
  int32_t entries;
  size_t allmem;
  size_t max_allmem;
  size_t mem_fraction;
  struct dt_dev_pixelpipe_cacheline_t *lines;
  uint64_t calls;
  int32_t lastline;
  gint invalidate_from; // earliest pending order, exchanged atomically with the worker
  // profiling
  uint64_t tests;
  uint64_t hits;
} dt_dev_pixelpipe_cache_t;

typedef enum dt_dev_pixelpipe_cache_test_t
{
  DT_CACHETEST_PLAIN = 0,
  DT_CACHETEST_USED = 1,
  DT_CACHETEST_FREE = 2,
  DT_CACHETEST_INVALID = 3,
} dt_dev_pixelpipe_cache_test_t;

/** constructs a new cache with given cache line count (entries) and float buffer entry size in bytes.
  \param[out] returns 0 if fail to allocate mem cache.
*/
gboolean dt_dev_pixelpipe_cache_init(struct dt_dev_pixelpipe_t *pipe, const int entries, const size_t size, const int32_t fraction);
void dt_dev_pixelpipe_cache_cleanup(struct dt_dev_pixelpipe_t *pipe);

/** request a refresh from this order on the next attempt, safe from the GUI */
void dt_dev_pixelpipe_cache_request(struct dt_dev_pixelpipe_t *pipe, int32_t order);

/** consume pending requests before the first lookup on the worker */
void dt_dev_pixelpipe_cache_begin(struct dt_dev_pixelpipe_t *pipe);

/** seal the new cache lines only after processing and device synchronization */
void dt_dev_pixelpipe_cache_finish(struct dt_dev_pixelpipe_t *pipe, const gboolean success);

/** restore pixels and pipe descriptor together, stitching compatible regions when possible */
gboolean dt_dev_pixelpipe_cache_read(struct dt_dev_pixelpipe_t *pipe,
                                     const struct dt_dev_pixelpipe_iop_t *piece,
                                     dt_hash_t hash, size_t size, void **data);

/** return the descriptor of a pending write, or NULL on allocation failure */
struct dt_iop_buffer_dsc_t *dt_dev_pixelpipe_cache_reserve(
    struct dt_dev_pixelpipe_t *pipe, const struct dt_dev_pixelpipe_iop_t *piece,
    dt_hash_t hash, size_t size, void **data, gboolean important);

/** borrow a published image until the next cache allocation */
void *dt_dev_pixelpipe_cache_peek(const struct dt_dev_pixelpipe_t *pipe, dt_hash_t hash,
                                 size_t size, struct dt_iop_buffer_dsc_t *format);

/** test availability of a cache line without destroying another, if it is not found. */
gboolean dt_dev_pixelpipe_cache_available(struct dt_dev_pixelpipe_t *pipe, const dt_hash_t hash, const size_t size);

/** invalidate all cache lines on the worker */
void dt_dev_pixelpipe_cache_flush(struct dt_dev_pixelpipe_t *pipe);

/** invalidate this suffix immediately on the worker */
void dt_dev_pixelpipe_cache_invalidate_later(struct dt_dev_pixelpipe_t *pipe, const int32_t order, const char *info);

/** makes this buffer very important after it has been pulled from the cache. */
void dt_dev_pixelpipe_important_cacheline(const struct dt_dev_pixelpipe_t *pipe, const void *data, const size_t size);

/** mark the given cache line as invalid or to be ignored */
void dt_dev_pixelpipe_invalidate_cacheline(const struct dt_dev_pixelpipe_t *pipe, const void *data, const char *info);

/** removes cacheline and deallocates from pool. Note: use with great care! */
void dt_dev_pixelpipe_clear_cacheline(struct dt_dev_pixelpipe_t *pipe, const void *data, const char *info);

/** print out cache lines/hashes and do a cache cleanup */
void dt_dev_pixelpipe_cache_report(struct dt_dev_pixelpipe_t *pipe);
void dt_dev_pixelpipe_cache_checkmem(struct dt_dev_pixelpipe_t *pipe, const gboolean trim);

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

