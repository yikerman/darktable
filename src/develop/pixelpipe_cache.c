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
  void *data;
  size_t size;
  dt_iop_buffer_dsc_t dsc;
  dt_iop_roi_t roi;
  dt_hash_t hash, grid;
  int32_t used, ioporder;
  gboolean pending;
} dt_dev_pixelpipe_cacheline_t;

static inline size_t _get_pipe_cache_mem(const dt_dev_pixelpipe_t *pipe)
{
  return  pipe->cache.allmem
        + pipe->scharr.size
        + pipe->bcache_size
        + pipe->mask_distort_buf_size[0]
        + pipe->mask_distort_buf_size[1]
        + pipe->mask_cache_size;
}

static size_t _cache_limit(const dt_dev_pixelpipe_t *pipe)
{
  const size_t fraction = pipe->cache.mem_fraction;
  return fraction ? dt_get_available_mem() / fraction : SIZE_MAX;
}

static void _free_blend_cache(dt_dev_pixelpipe_t *pipe)
{
  dt_free_align(pipe->bcache_data);
  pipe->bcache_data = NULL;
  pipe->bcache_size = 0;
  pipe->bcache_hash = DT_INVALID_HASH;
}

gboolean dt_dev_pixelpipe_cache_init(dt_dev_pixelpipe_t *pipe,
                                     const int entries,
                                     const size_t size,
                                     const int32_t fraction)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  *cache = (dt_dev_pixelpipe_cache_t){ .mem_fraction = fraction, .invalidate_from = INT_MAX };
  if(!entries) return TRUE;
  cache->lines = dt_calloc_align_type(dt_dev_pixelpipe_cacheline_t, entries);
  if(!cache->lines) return FALSE;
  cache->entries = entries;
  for(int k = 0; k < entries; k++)
  {
    dt_dev_pixelpipe_cacheline_t *const line = &cache->lines[k];
    line->used = 64 + k;
    if(!size) continue;
    line->data = dt_alloc_aligned(size);
    if(!line->data)
    {
      dt_dev_pixelpipe_cache_cleanup(pipe);
      return FALSE;
    }
    line->size = size;
    cache->allmem += size;
  }
  cache->max_allmem = cache->allmem;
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

  for(int k = 0; k < cache->entries; k++)
    dt_free_align(cache->lines[k].data);
  dt_free_align(cache->lines);
  _free_blend_cache(pipe);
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
  // the two working buffers carry no results across attempts
  pipe->nocache = dt_pipe_is_image(pipe) || pipe->cache.entries == DT_PIPECACHE_MIN;
  gint *const pending = &pipe->cache.invalidate_from;
  gint order;
  do
  {
    order = g_atomic_int_get(pending);
    if(order == INT_MAX) return;
  } while(!g_atomic_int_compare_and_exchange(pending, order, INT_MAX));

  dt_dev_pixelpipe_cache_invalidate_later(pipe, order, "refresh");
}

void dt_dev_pixelpipe_cache_finish(dt_dev_pixelpipe_t *pipe, const gboolean success)
{
  pipe->plan_complete = success;
  if(!success) pipe->bcache_hash = DT_INVALID_HASH;
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    if(!cache->lines[k].pending) continue;
    if(!success) cache->lines[k].hash = DT_INVALID_HASH;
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
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
    if(!cache->lines[k].pending && cache->lines[k].size == size && cache->lines[k].hash == hash)
      return k;
  return -1;
}

void *dt_dev_pixelpipe_cache_peek(const dt_dev_pixelpipe_t *pipe, const dt_hash_t hash,
                                 const size_t size, dt_iop_buffer_dsc_t *format)
{
  const int k = _find(pipe, hash, size);
  if(k < 0) return NULL;
  *format = pipe->cache.lines[k].dsc;
  return pipe->cache.lines[k].data;
}

gboolean dt_dev_pixelpipe_cache_available(dt_dev_pixelpipe_t *pipe,
                                          const dt_hash_t hash,
                                          const size_t size)
{
  pipe->cache.tests++;
  return _find(pipe, hash, size) >= 0;
}

// While looking for the oldest cacheline we always ignore the first two lines as they are used
// for swapping buffers while in entries==DT_PIPECACHE_MIN or masking mode
static int _get_oldest_cacheline(dt_dev_pixelpipe_cache_t *cache,
                                 const dt_dev_pixelpipe_cache_test_t mode)
{
  // between attempts the last input and important results can be freed
  const gboolean idle = mode == DT_CACHETEST_USED;
  int age = idle ? INT_MIN : 1;
  int id = 0;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    gboolean older = cache->lines[k].used > age && (idle || k != cache->lastline);
    if(older)
    {
      if(mode == DT_CACHETEST_USED)         older = cache->lines[k].data != NULL;
      else if(mode == DT_CACHETEST_FREE)    older = cache->lines[k].data == NULL;
      else if(mode == DT_CACHETEST_INVALID) older = cache->lines[k].hash == DT_INVALID_HASH;
      if(older)
      {
        age = cache->lines[k].used;
        id = k;
      }
    }
  }
  return id;
}

static int _get_c_cacheline(dt_dev_pixelpipe_cache_t *cache)
{
  int oldest = _get_oldest_cacheline(cache, DT_CACHETEST_INVALID);
  if(oldest > 0) return oldest;

  oldest = _get_oldest_cacheline(cache, DT_CACHETEST_FREE);
  if(oldest > 0) return oldest;

  oldest = _get_oldest_cacheline(cache, DT_CACHETEST_PLAIN);
  return (oldest == 0) ? cache->calls & 1 : oldest;
}

static int _get_cacheline(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cache_t *cache = &pipe->cache;
  // If pipe has only two cachelines or we are in masking or nocache mode
  // we just toggle between the first two cachelines.
  // These are also taken if there is no valid cacheline returned
  if((cache->entries == DT_PIPECACHE_MIN) || pipe->mask_display || pipe->nocache)
    return cache->calls & 1;

  cache->lastline = _get_c_cacheline(cache);
  return cache->lastline;
}

static void _age(dt_dev_pixelpipe_cache_t *cache)
{
  cache->calls++;
  for(int k = 0; k < cache->entries; k++)
    cache->lines[k].used++;
}

static gboolean _resize(dt_dev_pixelpipe_cache_t *cache, dt_dev_pixelpipe_cacheline_t *line,
                        const size_t size)
{
  if(line->size == size || (cache->entries == DT_PIPECACHE_MIN && line->size > size)) return TRUE;
  dt_free_align(line->data);
  cache->allmem -= line->size;
  line->hash = DT_INVALID_HASH;
  line->data = dt_alloc_aligned(size);
  line->size = line->data ? size : 0;
  cache->allmem += line->size;
  cache->max_allmem = MAX(cache->max_allmem, cache->allmem);
  return line->data != NULL;
}

// choose the longest available span at (x,y) on the requested grid
static dt_dev_pixelpipe_cacheline_t *_span(dt_dev_pixelpipe_cache_t *cache,
                                           const dt_hash_t grid, const int x, const int y)
{
  dt_dev_pixelpipe_cacheline_t *best = NULL;
  int end = x;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    dt_dev_pixelpipe_cacheline_t *const line = &cache->lines[k];
    if(line->pending || !line->hash || line->grid != grid) continue;
    const dt_iop_roi_t *const r = &line->roi;
    if(y >= r->y && y < r->y + r->height && x >= r->x && end < r->x + r->width)
    {
      end = r->x + r->width;
      best = line;
    }
  }
  return best;
}

// plan complete horizontal bands first. A gap, a pending write or
// incompatible metadata must leave the request to normal processing
static gboolean _cover(dt_dev_pixelpipe_cache_t *cache, const dt_dev_pixelpipe_iop_t *piece,
                       const size_t size)
{
  typedef struct dt_span_t
  {
    dt_dev_pixelpipe_cacheline_t *line;
    int x, y, width, height;
  } dt_span_t;
  const dt_iop_roi_t *const r = &piece->processed_roi_out;
  const dt_iop_buffer_dsc_t *format = NULL;
  GArray *spans = NULL;
  for(int y = 0, rows; y < r->height; y += rows)
  {
    const guint start = spans ? spans->len : 0;
    rows = r->height - y;
    for(int x = 0; x < r->width; )
    {
      dt_dev_pixelpipe_cacheline_t *const line = _span(cache, piece->plan.grid, r->x + x, r->y + y);
      if(!line) goto miss;
      if(!spans)
      {
        spans = g_array_new(FALSE, FALSE, sizeof(dt_span_t));
        format = &line->dsc;
      }
      else if(memcmp(format, &line->dsc, sizeof(*format))) goto miss;
      const int width = MIN(line->roi.x + line->roi.width - r->x, r->width) - x;
      rows = MIN(rows, line->roi.y + line->roi.height - r->y - y);
      const dt_span_t span = { line, x, y, width, 0 };
      g_array_append_val(spans, span);
      x += width;
    }
    for(guint i = start; i < spans->len; i++)
      g_array_index(spans, dt_span_t, i).height = rows;
  }

  // a swap slot cannot evict one of the contributors
  _age(cache);
  cache->lastline = cache->calls & 1;
  dt_dev_pixelpipe_cacheline_t *const scratch = &cache->lines[cache->lastline];
  if(!_resize(cache, scratch, size)) goto miss;
  scratch->dsc = *format;
  float *const out = scratch->data;
  for(guint i = 0; i < spans->len; i++)
  {
    const dt_span_t *const span = &g_array_index(spans, dt_span_t, i);
    const dt_iop_roi_t *const src = &span->line->roi;
    const int dx = r->x + span->x - src->x;
    const int dy = r->y + span->y - src->y;
    const float *const in = span->line->data;
    for(int j = 0; j < span->height; j++)
      memcpy(out + 4 * ((size_t)(span->y + j) * r->width + span->x),
             in + 4 * ((size_t)(dy + j) * src->width + dx), 4 * sizeof(float) * span->width);
    span->line->used = -cache->entries;
  }
  g_array_free(spans, TRUE);
  return TRUE;

miss:
  if(spans) g_array_free(spans, TRUE);
  return FALSE;
}

gboolean dt_dev_pixelpipe_cache_read(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
                                     const dt_hash_t hash, const size_t size, void **data)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  cache->tests++;
  const int hit = _find(pipe, hash, size);
  if(hit >= 0)
  {
    _age(cache);
    cache->lastline = hit;
    cache->lines[hit].used = -cache->entries;
  }
  else
  {
    if(!piece || !piece->plan.grid || hash == DT_INVALID_HASH || pipe->nocache
       || pipe->mask_display || cache->entries <= DT_PIPECACHE_MIN)
      return FALSE;

    if(!_cover(cache, piece, size)) return FALSE;
    dt_print_pipe(DT_DEBUG_PIPE, "covered region", pipe, piece->module, DT_DEVICE_NONE,
                  NULL, &piece->processed_roi_out);
  }

  cache->hits++;
  *data = cache->lines[cache->lastline].data;
  pipe->dsc = cache->lines[cache->lastline].dsc;
  return TRUE;
}

dt_iop_buffer_dsc_t *dt_dev_pixelpipe_cache_reserve(
    dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
    const dt_hash_t hash, const size_t size, void **data, const gboolean important)
{
  dt_dev_pixelpipe_cache_t *const cache = &pipe->cache;
  _age(cache);
  const int index = _get_cacheline(pipe);
  dt_dev_pixelpipe_cacheline_t *const line = &cache->lines[index];
  if(!_resize(cache, line, size)) return NULL;
  line->dsc = pipe->dsc;
  *data = line->data;
  line->hash = pipe->mask_display || pipe->nocache ? DT_INVALID_HASH : hash;
  line->grid = piece ? piece->plan.grid : DT_INVALID_HASH;
  if(piece) line->roi = piece->processed_roi_out;
  line->pending = TRUE;
  line->used = !pipe->mask_display && important ? -cache->entries : 0;
  line->ioporder = piece ? piece->module->iop_order : 0;
  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE, "pipe cache get",
                pipe, piece ? piece->module : NULL, DT_DEVICE_NONE, NULL, NULL,
                "line %d at %p, hash=%" PRIx64, index, line->data, line->hash);
  return &line->dsc;
}

/* Note about cacheline invalidation, once allocated they will stay until the next
   pipe run to be possibly freed via dt_dev_pixelpipe_cache_checkmem().
*/
void dt_dev_pixelpipe_cache_invalidate_later(dt_dev_pixelpipe_t *pipe,
                                             const int32_t order,
                                             const char *info)
{
  const dt_dev_pixelpipe_cache_t *cache = &pipe->cache;
  int invalidated = 0;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    if((cache->lines[k].ioporder >= order) && (cache->lines[k].hash != DT_INVALID_HASH))
    {
      cache->lines[k].hash = DT_INVALID_HASH;
      invalidated++;
    }
  }

  for(GList *n = pipe->nodes; n; n = n->next)
  {
    dt_dev_pixelpipe_iop_t *const piece = n->data;
    if(piece->module->iop_order >= order)
      piece->histogram_hash = piece->analysis_hash = DT_INVALID_HASH;
  }
  pipe->bcache_hash = DT_INVALID_HASH;
  if(invalidated)
    dt_print_pipe(DT_DEBUG_PIPE,
    order ? "pipecache invalidate" : "pipecache flush",
    pipe, NULL, DT_DEVICE_NONE, NULL, NULL,
    "%s%i cachelines after ioporder=%i",
    info ? info : "",
    invalidated, order);
}

void dt_dev_pixelpipe_cache_flush(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cache_invalidate_later(pipe, 0, "flush: ");
}

void dt_dev_pixelpipe_important_cacheline(const dt_dev_pixelpipe_t *pipe,
                                          const void *data,
                                          const size_t size)
{
  const dt_dev_pixelpipe_cache_t *cache = &pipe->cache;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    if((cache->lines[k].data == data)
        && (size == cache->lines[k].size)
        && (cache->lines[k].hash != DT_INVALID_HASH))
      cache->lines[k].used = -cache->entries;
  }
}

void dt_dev_pixelpipe_invalidate_cacheline(const dt_dev_pixelpipe_t *pipe,
                                           const void *data,
                                           const char *info)
{
  const dt_dev_pixelpipe_cache_t *cache = &pipe->cache;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    if(cache->lines[k].data == data && cache->lines[k].hash != DT_INVALID_HASH)
    {
      cache->lines[k].hash = DT_INVALID_HASH;
      if(info)
        dt_print_pipe(DT_DEBUG_PIPE, "invalidate cacheline", pipe, NULL, pipe->devid, NULL, NULL,
          "iop_order=%d '%s'", cache->lines[k].ioporder, info);
    }
  }
}

static size_t _free_cacheline(dt_dev_pixelpipe_cache_t *cache, const int k)
{
  dt_dev_pixelpipe_cacheline_t *const line = &cache->lines[k];
  const size_t removed = line->size;
  dt_free_align(line->data);
  cache->allmem -= removed;
  *line = (dt_dev_pixelpipe_cacheline_t){ .used = line->used };
  return removed;
}

void dt_dev_pixelpipe_clear_cacheline(dt_dev_pixelpipe_t *pipe,
                                      const void *data,
                                      const char *info)
{
  dt_dev_pixelpipe_cache_t *cache = &pipe->cache;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    if(cache->lines[k].data == data)
    {
      _free_cacheline(cache, k);
      if(info)
        dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE,
          "clear cacheline", pipe, NULL, pipe->devid, NULL, NULL, "'%s'", info);
    }
  }
}

static inline int _used(const dt_dev_pixelpipe_cache_t *cache)
{
  int cnt = 0;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
    if(cache->lines[k].data && cache->lines[k].hash != DT_INVALID_HASH) cnt++;
  return cnt;
}
static inline int _important(const dt_dev_pixelpipe_cache_t *cache)
{
  int cnt = 0;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
    if(cache->lines[k].used < 0 && cache->lines[k].data && cache->lines[k].hash != DT_INVALID_HASH) cnt++;
  return cnt;
}
static inline int _invalid(const dt_dev_pixelpipe_cache_t *cache)
{
  int cnt = 0;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
    if(cache->lines[k].data && cache->lines[k].hash == DT_INVALID_HASH) cnt++;
  return cnt;
}

void dt_dev_pixelpipe_cache_checkmem(dt_dev_pixelpipe_t *pipe, const gboolean trim)
{
  dt_dev_pixelpipe_cache_t *cache = &pipe->cache;

  if(!dt_pipe_is_screen(pipe)) return;
  size_t limit = _cache_limit(pipe);
  if(trim)
  {
    limit = dt_get_available_mem() < 6000 * DT_MEGA ? 0 : limit / 4;
    _free_blend_cache(pipe);
  }

  // reclaim idle working storage before dropping expensive results
  for(int k = 0; k < MIN(cache->entries, DT_PIPECACHE_MIN); k++)
    if(trim || _get_pipe_cache_mem(pipe) > limit)
      _free_cacheline(cache, k);

  // We always free cachelines marked as not valid
  size_t freed = 0;
  size_t freed_invalid = 0;
  int free_cnt = 0;
  int free_invalid_cnt = 0;
  for(int k = DT_PIPECACHE_MIN; k < cache->entries; k++)
  {
    if(cache->lines[k].hash == DT_INVALID_HASH && cache->lines[k].data)
    {
      freed_invalid += _free_cacheline(cache, k);
      free_invalid_cnt++;
    }
  }

  while(_get_pipe_cache_mem(pipe) > limit)
  {
    const int k = _get_oldest_cacheline(cache, DT_CACHETEST_USED);
    if(k == 0) break;

    freed += _free_cacheline(cache, k);
    free_cnt++;
  }

  if(_get_pipe_cache_mem(pipe) > limit)
    _free_blend_cache(pipe);

  if(free_cnt + free_invalid_cnt)
    dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_MEMORY, trim ? "pipe cache trim" : "pipe cache check",
      pipe, NULL, DT_DEVICE_NONE, NULL, NULL,
      "freed %i lines (%zu MB), invalid %i (%zu MB), now %zu MB, limit %zu MB",
      free_cnt, freed / DT_MEGA, free_invalid_cnt, freed_invalid / DT_MEGA,
      _get_pipe_cache_mem(pipe) / DT_MEGA, limit / DT_MEGA);
}

void dt_dev_pixelpipe_cache_report(dt_dev_pixelpipe_t *pipe)
{
  dt_dev_pixelpipe_cache_t *cache = &pipe->cache;
  const size_t limit = cache->mem_fraction == 0 ? 0 : dt_get_available_mem() / cache->mem_fraction;

  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_MEMORY, "cache report", pipe, NULL, DT_DEVICE_NONE, NULL, NULL,
    "Lines=%i important=%i used=%i invalid=%i. Now=%zuMB limit=%zuMB max=%zuMB. Hits/run=%.2f. Hits/test=%.3f",
    cache->entries, _important(cache), _used(cache), _invalid(cache),
    cache->allmem / DT_MEGA, limit / DT_MEGA, cache->max_allmem / DT_MEGA,
    (double)(cache->hits) / fmax(1.0, pipe->runs),
    (double)(cache->hits) / fmax(1.0, cache->tests));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
