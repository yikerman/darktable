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

#include "common/darktable.h"
#include <inttypes.h>

struct dt_dev_pixelpipe_t;
struct dt_halide_buffer_t;
struct dt_iop_roi_t;
struct dt_iop_buffer_dsc_t;
struct dt_dev_pixelpipe_iop_t;

// the first pair rotates during execution. Each additional slot has a
// consumer across frames and allocates storage only for a distinct value
enum
{
  DT_PIPECACHE_MIN = 2,
  DT_PIPECACHE_EDIT = DT_PIPECACHE_MIN,
  DT_PIPECACHE_PREPARED,
  DT_PIPECACHE_DRAG,
  DT_PIPECACHE_SCREEN
};

typedef struct dt_dev_pixelpipe_cache_t
{
  int32_t entries;
  size_t allmem;
  size_t max_allmem;
  struct dt_dev_pixelpipe_cacheline_t *lines;
  struct dt_halide_buffer_t *source;
  struct dt_dev_decode_t *decode;
  dt_hash_t source_key;
  size_t source_bytes;
  dt_hash_t retain[DT_PIPECACHE_SCREEN];
  int32_t lastline;
  gint invalidate_from; // earliest pending order, exchanged atomically with the worker
  // profiling
  uint64_t tests;
  uint64_t hits;
} dt_dev_pixelpipe_cache_t;

gboolean dt_dev_pixelpipe_cache_init(struct dt_dev_pixelpipe_t *pipe, int entries);
void dt_dev_pixelpipe_cache_cleanup(struct dt_dev_pixelpipe_t *pipe);

/** request a refresh from this order on the next attempt, safe from the GUI */
void dt_dev_pixelpipe_cache_request(struct dt_dev_pixelpipe_t *pipe, int32_t order);

/** consume pending requests before the first lookup on the worker */
void dt_dev_pixelpipe_cache_begin(struct dt_dev_pixelpipe_t *pipe);

/** seal the new cache lines only after processing and device synchronization */
void dt_dev_pixelpipe_cache_finish(struct dt_dev_pixelpipe_t *pipe, const gboolean success);

/** borrow the value in a slot. Take a reference to keep it across writes */
struct dt_halide_buffer_t *dt_dev_pixelpipe_cache_read(struct dt_dev_pixelpipe_t *pipe,
                                                        dt_hash_t hash, size_t size,
                                                        struct dt_iop_buffer_dsc_t *format);
struct dt_halide_buffer_t *dt_dev_pixelpipe_cache_reserve(
    struct dt_dev_pixelpipe_t *pipe, const struct dt_dev_pixelpipe_iop_t *piece, dt_hash_t hash,
    const struct dt_iop_roi_t *roi, const struct dt_iop_buffer_dsc_t *format);

/** read a value into a reference of its own, freeing a slot that no later frame needs */
struct dt_halide_buffer_t *dt_dev_pixelpipe_cache_take(struct dt_dev_pixelpipe_t *pipe,
                                                        dt_hash_t hash, size_t size,
                                                        struct dt_iop_buffer_dsc_t *format);

/** complete the reserved host slot, or retain a device image that a later frame needs */
void dt_dev_pixelpipe_cache_store(struct dt_dev_pixelpipe_t *pipe, const struct dt_dev_pixelpipe_iop_t *piece,
                                  dt_hash_t hash, size_t size, const struct dt_iop_buffer_dsc_t *format,
                                  struct dt_halide_buffer_t *pixels);

/** put a value back if other writes have rotated it out */
void dt_dev_pixelpipe_cache_keep(struct dt_dev_pixelpipe_t *pipe, const struct dt_dev_pixelpipe_iop_t *piece,
                                 dt_hash_t hash, size_t size, const struct dt_iop_buffer_dsc_t *format,
                                 struct dt_halide_buffer_t *pixels);

/** reference the pipe's input for a device, sharing one upload between the pipes of an image */
struct dt_halide_buffer_t *dt_dev_pixelpipe_cache_source(struct dt_dev_pixelpipe_t *pipe, dt_hash_t hash,
                                                         const struct dt_iop_roi_t *roi,
                                                         const struct dt_iop_buffer_dsc_t *format);
void dt_dev_pixelpipe_cache_release_source(struct dt_dev_pixelpipe_t *pipe);

/** all pixel and mask storage held for later frames */
size_t dt_dev_pixelpipe_cache_bytes(const struct dt_dev_pixelpipe_t *pipe);

/** test availability of a cache line without destroying another, if it is not found. */
gboolean dt_dev_pixelpipe_cache_available(struct dt_dev_pixelpipe_t *pipe, const dt_hash_t hash, const size_t size);

/** invalidate all cache lines on the worker */
void dt_dev_pixelpipe_cache_flush(struct dt_dev_pixelpipe_t *pipe);

/** invalidate this suffix immediately on the worker */
void dt_dev_pixelpipe_cache_invalidate_later(struct dt_dev_pixelpipe_t *pipe, const int32_t order, const char *info);

void dt_dev_pixelpipe_cache_report(struct dt_dev_pixelpipe_t *pipe);

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

