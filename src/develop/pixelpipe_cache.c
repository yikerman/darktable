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

#include "develop/pixelpipe_cache.h"
#include "develop/format.h"
#include "develop/pixelpipe.h"
#include <stdlib.h>

typedef struct dt_dev_pixelpipe_cacheline_t
{
  dt_halide_buffer_t *pixels;
  size_t size;
  dt_iop_buffer_dsc_t dsc;
  dt_hash_t hash;
  int32_t ioporder;
  gboolean pending;
} dt_dev_pixelpipe_cacheline_t;

static inline size_t _get_pipe_cache_mem(const dt_dev_pixelpipe_t *pipe)
{
  return  pipe->cache.allmem
        + pipe->cache.source_bytes
        + pipe->scharr.size
        + pipe->mask_cache_size;
}

static size_t _cache_limit(const dt_dev_pixelpipe_t *pipe)
{
  const size_t fraction = pipe->cache.mem_fraction;
  return fraction ? dt_get_available_mem() / fraction : SIZE_MAX;
}

// only live readers own a decode. The list holds no reference of its own
typedef struct dt_dev_decode_t
{
  uint32_t id;
  const dt_halide_backend_t *target;
  guint users;
  GMutex upload;
  dt_halide_buffer_t *pixels;
} dt_dev_decode_t;

static GSList *_decodes;
G_LOCK_DEFINE_STATIC(decodes);

static dt_dev_decode_t *_acquire_decode(uint32_t id, const dt_halide_backend_t *target)
{
  G_LOCK(decodes);
  for(GSList *n = _decodes; n; n = n->next)
  {
    dt_dev_decode_t *const d = n->data;
    if(d->id == id && d->target == target)
    {
      d->users++;
      G_UNLOCK(decodes);
      return d;
    }
  }
  dt_dev_decode_t *const d = g_new0(dt_dev_decode_t, 1);
  d->id = id;
  d->target = target;
  d->users = 1;
  g_mutex_init(&d->upload);
  _decodes = g_slist_prepend(_decodes, d);
  G_UNLOCK(decodes);
  return d;
}

static void _release_source(dt_dev_pixelpipe_cache_t *cache)
{
  dt_dev_decode_t *const d = g_steal_pointer(&cache->decode);
  if(d)
  {
    // each worker owns its host view. Only the decode owns the device allocation
    if(cache->source)
    {
      cache->source->buffer.device = 0;
      cache->source->buffer.device_interface = NULL;
    }
    G_LOCK(decodes);
    const gboolean last = --d->users == 0;
    if(last) _decodes = g_slist_remove(_decodes, d);
    G_UNLOCK(decodes);
    if(last)
    {
      dt_halide_free(d->pixels);
      g_mutex_clear(&d->upload);
      g_free(d);
    }
  }
  g_clear_pointer(&cache->source, dt_halide_free);
  cache->source_bytes = 0;
  cache->source_key = DT_INVALID_HASH;
}

static void _free_cacheline(dt_dev_pixelpipe_cache_t *cache, const int k)
{
  dt_dev_pixelpipe_cacheline_t *const line = &cache->lines[k];
  dt_halide_free(line->pixels);
  cache->allmem -= line->size;
  *line = (dt_dev_pixelpipe_cacheline_t){ 0 };
}

gboolean dt_dev_pixelpipe_cache_init(dt_dev_pixelpipe_t *pipe,
                                     const int entries,
                                     const int32_t fraction)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  *cache = (dt_dev_pixelpipe_cache_t){ .lastline = -1,
                                       .mem_fraction = fraction, .invalidate_from = INT_MAX };
  if(!entries) return TRUE;
  cache->lines = dt_calloc_align_type(dt_dev_pixelpipe_cacheline_t, entries);
  if(!cache->lines) return FALSE;
  cache->entries = entries;
  return TRUE;
}

void dt_dev_pixelpipe_cache_cleanup(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cache_t *cache = &pipe->cache;

  if(dt_pipe_is_full(pipe))
  {
    dt_print(DT_DEBUG_PIPE, "Session fullpipe cache report. Maximum=%zuMB. hits/run=%.2f, hits/test=%.3f",
      cache->max_allmem / DT_MEGA,
      (double)(cache->hits) / fmax(1.0, pipe->runs),
      (double)(cache->hits) / fmax(1.0, cache->tests));
  }

  _release_source(cache);
  for(int k = 0; k < cache->entries; k++) _free_cacheline(cache, k);
  dt_free_align(cache->lines);
  *cache = (dt_dev_pixelpipe_cache_t){ 0 };
}

// an earlier order covers every later request, including a redraw
// (INT_MAX) that needs no invalidation of its own
void dt_dev_pixelpipe_cache_request(dt_dev_pixelpipe_t *pipe, const int32_t order)
{
  gint *const pending = &pipe->cache.invalidate_from;
  gint current;
  do
  {
    current = g_atomic_int_get(pending);
    if(order >= current) return;
  } while(!g_atomic_int_compare_and_exchange(pending, current, order));
}

void dt_dev_pixelpipe_cache_begin(dt_dev_pixelpipe_t *pipe)
{
  pipe->cache.retain = DT_INVALID_HASH;
  pipe->cache.lastline = -1;
  // with only two slots, every invocation computes its own measurements
  pipe->nocache = dt_pipe_is_image(pipe) || pipe->cache.entries == DT_PIPECACHE_MIN;
  gint *const pending = &pipe->cache.invalidate_from;
  gint order;
  do
  {
    order = g_atomic_int_get(pending);
  } while(!g_atomic_int_compare_and_exchange(pending, order, INT_MAX));
  if(order != INT_MAX) dt_dev_pixelpipe_cache_invalidate_later(pipe, order, "refresh");

  // join before resolving a nested image. It can read the parent's decode first
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  if(cache->decode && (cache->decode->id != pipe->decode_id || cache->decode->target != pipe->halide))
    _release_source(cache);
  if(pipe->decode_id && !cache->decode && dt_halide_on_device(pipe->halide))
  {
    _release_source(cache);
    cache->decode = _acquire_decode(pipe->decode_id, pipe->halide);
  }
}

void dt_dev_pixelpipe_cache_finish(dt_dev_pixelpipe_t *pipe, const gboolean success)
{
  pipe->plan_complete = success;
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  // the mipmap lease ends with the job. Only an actual device copy can outlive it
  if(!success || pipe->nocache || !cache->source || !cache->source->buffer.device
     || cache->source_bytes > _cache_limit(pipe))
    _release_source(cache);
  else
    cache->source->buffer.host = NULL;
  for(int k = 0; k < cache->entries; k++)
  {
    if(!cache->lines[k].pending) continue;
    if(!success) _free_cacheline(cache, k);
    cache->lines[k].pending = FALSE;
  }

  // a screen frame owns its pixels, while export still borrows the final buffer
  if(dt_pipe_is_screen(pipe) && _get_pipe_cache_mem(pipe) > _cache_limit(pipe))
    dt_dev_pixelpipe_cache_checkmem(pipe, FALSE);
}

static int _find(const dt_dev_pixelpipe_t *pipe, const dt_hash_t hash, const size_t size)
{
  if(pipe->mask_display || pipe->nocache || hash == DT_INVALID_HASH) return -1;
  const dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  for(int k = 0; k < cache->entries; k++)
    if(!cache->lines[k].pending && cache->lines[k].size == size && cache->lines[k].hash == hash)
      return k;
  return -1;
}

gboolean dt_dev_pixelpipe_cache_available(dt_dev_pixelpipe_t *pipe,
                                          const dt_hash_t hash,
                                          const size_t size)
{
  pipe->cache.tests++;
  return _find(pipe, hash, size) >= 0;
}

static size_t _planned_bytes(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_roi_t *const roi = &piece->processed_roi_out;
  return piece->plan.bpp * roi->width * roi->height;
}

dt_halide_buffer_t *dt_dev_pixelpipe_cache_read(dt_dev_pixelpipe_t *pipe, const dt_hash_t hash,
                                                const size_t size, dt_iop_buffer_dsc_t *format)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  cache->tests++;
  const int hit = _find(pipe, hash, size);
  if(hit < 0) return NULL;

  cache->hits++;
  cache->lastline = hit;
  *format = cache->lines[hit].dsc;
  return cache->lines[hit].pixels;
}

static int _write_slot(dt_dev_pixelpipe_t *pipe, const dt_hash_t key)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  const gboolean keep = key && key == cache->retain && !pipe->mask_display && !pipe->nocache;
  if(!keep) return cache->lastline == 0;
  if(cache->lastline == DT_PIPECACHE_MIN)
  {
    // the previous retained value is still the live input. Rotate it into the working pair
    const dt_dev_pixelpipe_cacheline_t previous = cache->lines[DT_PIPECACHE_MIN];
    cache->lines[DT_PIPECACHE_MIN] = cache->lines[0];
    cache->lines[0] = previous;
    cache->lastline = 0;
  }
  return DT_PIPECACHE_MIN;
}

static void _stage(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece, const dt_hash_t key,
                   const size_t size, const dt_iop_buffer_dsc_t *format, dt_halide_buffer_t *pixels)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  const int index = _write_slot(pipe, key);
  _free_cacheline(cache, index);
  cache->lines[index] = (dt_dev_pixelpipe_cacheline_t){
    .pixels = pixels, .size = size, .dsc = *format,
    .hash = pipe->mask_display || pipe->nocache ? DT_INVALID_HASH : key,
    .ioporder = piece ? piece->iop_order : 0, .pending = TRUE
  };
  cache->lastline = index;
  cache->allmem += size;
  cache->max_allmem = MAX(cache->max_allmem, cache->allmem);
}

dt_halide_buffer_t *dt_dev_pixelpipe_cache_reserve(
    dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece, const dt_hash_t key,
    const dt_iop_roi_t *roi, const dt_iop_buffer_dsc_t *format)
{
  const size_t size = dt_iop_buffer_dsc_to_bpp(format) * roi->width * roi->height;
  dt_dev_pixelpipe_cacheline_t *const slot = &pipe->cache.lines[_write_slot(pipe, key)];
  // only the last owner can recycle a host allocation for a new value
  float *data = slot->size == size && slot->pixels->refs == 1
    ? g_steal_pointer(&slot->pixels->storage) : NULL;
  if(!data) data = dt_alloc_aligned(size);
  if(!data) return NULL;
  dt_halide_buffer_t *const pixels = dt_halide_wrap(roi, data, format);
  pixels->storage = data;
  _stage(pipe, piece, key, size, format, pixels);
  return pixels;
}

void dt_dev_pixelpipe_cache_invalidate_later(dt_dev_pixelpipe_t *pipe,
                                             const int32_t order,
                                             const char *info)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  if(!order)
  {
    _release_source(cache);
    _discard_all_drawn(pipe);
  }
  int invalidated = 0;
  for(int k = 0; k < cache->entries; k++)
  {
    if((cache->lines[k].ioporder >= order) && (cache->lines[k].hash != DT_INVALID_HASH))
    {
      _free_cacheline(cache, k);
      invalidated++;
    }
  }

  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    if(piece->iop_order >= order)
    {
      piece->histogram_hash = piece->analysis_hash = piece->raster_hash = DT_INVALID_HASH;
      if(piece == pipe->detail_source) pipe->scharr.hash = DT_INVALID_HASH;
      g_clear_pointer(&piece->readout, dt_dev_readout_free);
    }
  }
  if(invalidated)
    dt_print_pipe(DT_DEBUG_PIPE,
    order ? "pipecache invalidate" : "pipecache flush",
    pipe, NULL, NULL, NULL,
    "%s%i cachelines after ioporder=%i",
    info ? info : "",
    invalidated, order);
}

void dt_dev_pixelpipe_cache_flush(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cache_invalidate_later(pipe, 0, "flush: ");
}

void dt_dev_pixelpipe_cache_checkmem(dt_dev_pixelpipe_t *pipe, const gboolean trim)
{
  if(!dt_pipe_is_screen(pipe)) return;
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  size_t limit = _cache_limit(pipe);
  const size_t before = _get_pipe_cache_mem(pipe);
  if(trim) limit = dt_get_available_mem() < 6000 * DT_MEGA ? 0 : limit / 4;
  for(int k = 0; k < cache->entries; k++)
    if((trim && k < DT_PIPECACHE_MIN) || _get_pipe_cache_mem(pipe) > limit)
      _free_cacheline(cache, k);
  if(_get_pipe_cache_mem(pipe) > limit) _release_source(cache);
  if(_get_pipe_cache_mem(pipe) > limit) _discard_all_drawn(pipe);

  const size_t now = _get_pipe_cache_mem(pipe);
  if(now < before)
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_MEMORY, trim ? "pipe cache trim" : "pipe cache check",
      pipe, NULL, NULL, NULL, "freed %zu MB, now %zu MB, limit %zu MB",
      (before - now) / DT_MEGA, now / DT_MEGA, limit / DT_MEGA);
}

void dt_dev_pixelpipe_cache_report(dt_dev_pixelpipe_t *pipe)
{
  const dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  size_t working = 0;
  for(int k = 0; k < DT_PIPECACHE_MIN; k++) working += cache->lines[k].size;
  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_MEMORY, "cache report", pipe, NULL, NULL, NULL,
    "working %zu MB, retained %zu MB, auxiliary %zu MB, peak pixel storage %zu MB, hits/run %.2f, hits/test %.3f",
    working / DT_MEGA, (cache->allmem - working) / DT_MEGA,
    (_get_pipe_cache_mem(pipe) - cache->allmem) / DT_MEGA, cache->max_allmem / DT_MEGA,
    (double)cache->hits / MAX(1, pipe->runs), (double)cache->hits / MAX(1, cache->tests));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
