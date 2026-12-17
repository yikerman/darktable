/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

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

#include "develop/tiling.h"
#include "control/control.h"
#include "develop/pixelpipe.h"

#include <assert.h>
#include <math.h>
#include <string.h>

// each output pixel belongs to one tile. Kernels also see the surrounding
// overlap. Only the interior of the result reaches the destination
typedef struct dt_tile_t
{
  dt_iop_roi_t in, out, interior;
} dt_tile_t;

typedef struct dt_tile_job_t
{
  dt_dev_pixelpipe_iop_t *piece;
  const dt_iop_roi_t *in, *out;
  const uint8_t *input;
  uint8_t *output;
  size_t ibpp, obpp;
  size_t max_pixels;
  int align;
  int overlap;
  int remaining;
} dt_tile_job_t;

static size_t _pixels(const dt_iop_roi_t *roi)
{
  return (size_t)roi->width * roi->height;
}

static size_t _offset(const dt_iop_roi_t *image, const dt_iop_roi_t *window)
{
  const dt_iop_roi_t local = dt_iop_roi_relative(image, window);
  return (size_t)local.y * image->width + local.x;
}

static gboolean _host_tile(const dt_tile_job_t *job, const dt_tile_t *tile)
{
  dt_dev_pixelpipe_iop_t *const piece = job->piece;
  const dt_iop_roi_t *const in = &tile->in;
  const dt_iop_roi_t *const out = &tile->out;
  const dt_iop_roi_t *const interior = &tile->interior;
  uint8_t *const input = dt_alloc_aligned(job->ibpp * _pixels(in));
  uint8_t *const output = dt_alloc_aligned(job->obpp * _pixels(out));
  if(input && output)
  {
    // strides are in bytes because the sensor input can be uint16
    const uint8_t *const src = job->input + job->ibpp * _offset(job->in, in);
    DT_OMP_FOR()
    for(size_t row = 0; row < in->height; row++)
      memcpy(input + row * job->ibpp * in->width, src + row * job->ibpp * job->in->width,
             job->ibpp * in->width);

    piece->module->process(piece->module, piece, input, output, in, out);
    if(!piece->process_failed)
    {
      const uint8_t *const result = output + job->obpp * _offset(out, interior);
      uint8_t *const dst = job->output + job->obpp * _offset(job->out, interior);
      DT_OMP_FOR()
      for(size_t row = 0; row < interior->height; row++)
        memcpy(dst + row * job->obpp * job->out->width, result + row * job->obpp * out->width,
               job->obpp * interior->width);
    }
  }
  const gboolean success = input && output && !piece->process_failed;
  dt_free_align(input);
  dt_free_align(output);
  return success;
}

static dt_iop_roi_t _pad(const dt_iop_roi_t *roi, const dt_iop_roi_t *bounds, const int overlap)
{
  const int x = MAX(bounds->x, roi->x - overlap);
  const int y = MAX(bounds->y, roi->y - overlap);
  const int right = MIN(bounds->x + bounds->width, roi->x + roi->width + overlap);
  const int bottom = MIN(bounds->y + bounds->height, roi->y + roi->height + overlap);
  return (dt_iop_roi_t){ x, y, right - x, bottom - y, roi->scale };
}

dt_iop_roi_t dt_iop_window_input(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *out,
                                  const int radius)
{
  return _pad(out, &piece->plan.domain, radius);
}

// a distortion need not have an inverse on rectangles. Split in output
// coordinates and ask the operation for the exact input of each candidate
static gboolean _run_tiles(dt_tile_job_t *job, const dt_iop_roi_t *interior)
{
  dt_dev_pixelpipe_iop_t *const piece = job->piece;
  dt_iop_module_t *const module = piece->module;
  if(dt_dev_piece_shutdown(piece, TRUE)) return FALSE;
  dt_tile_t tile = { .interior = *interior, .out = _pad(interior, job->out, job->overlap) };
  tile.in = tile.out;
  module->modify_roi_in(module, piece, &tile.out, &tile.in);
  // rounding at a tile edge can request padding beyond the full request
  tile.in = _pad(&tile.in, job->in, 0);
  if(tile.in.width <= 0 || tile.in.height <= 0)
  {
    dt_print_pipe(DT_DEBUG_TILING, "tile outside input", piece->pipe, module, job->in, &tile.out);
    return FALSE;
  }
  if(_pixels(&tile.in) <= job->max_pixels && _pixels(&tile.out) <= job->max_pixels)
  {
    dt_print_pipe(DT_DEBUG_TILING | DT_DEBUG_VERBOSE, "tile", piece->pipe, module,
                  &tile.in, &tile.out, "write %d,%d %dx%d",
                  interior->x, interior->y, interior->width, interior->height);
    dt_dev_prepare_piece_cfa(piece, &tile.in);
    return _host_tile(job, &tile);
  }

  // one split adds one tile. Only the far edge can have a short final part
  const gboolean can_x = interior->width > job->align;
  const gboolean can_y = interior->height > job->align;
  if((!can_x && !can_y) || --job->remaining == 0)
  {
    dt_print_pipe(DT_DEBUG_TILING, "tile does not fit", piece->pipe, module,
                  &tile.in, &tile.out, "limit %zu pixels, %d tiles left", job->max_pixels, job->remaining);
    return FALSE;
  }
  dt_iop_roi_t first = *interior, second = *interior;
  if(can_x && (!can_y || interior->width > interior->height))
  {
    first.width = dt_round_size(interior->width / 2, job->align);
    second.x += first.width;
    second.width -= first.width;
  }
  else
  {
    first.height = dt_round_size(interior->height / 2, job->align);
    second.y += first.height;
    second.height -= first.height;
  }
  return _run_tiles(job, &first) && _run_tiles(job, &second);
}

void default_process_tiling(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                            const void *const ivoid, void *const ovoid,
                            const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out,
                            const int in_bpp)
{
  dt_develop_tiling_t t = { 0 };
  self->tiling_callback(self, piece, roi_in, roi_out, &t);
  assert(t.align);
  const size_t bpp = MAX(in_bpp, piece->plan.bpp);
  // the full host input and output remain live while the tiles run
  if(t.factor >= 2.2f || t.overhead >= 0.2f * _pixels(roi_in) * bpp)
  {
    const double available = dt_get_available_pipe_mem(piece->pipe);
    const double fixed = _pixels(roi_in) * in_bpp + _pixels(roi_out) * piece->plan.bpp + t.overhead;
    const double single = fmax((available - fixed) / MAX(t.factor, 1.f), dt_get_singlebuffer_mem());
    const float radius = t.overlap * fmaxf(1.f, roi_out->scale / roi_in->scale);
    dt_tile_job_t job = {
      .piece = piece, .in = roi_in, .out = roi_out, .input = ivoid, .output = ovoid,
      .ibpp = in_bpp, .obpp = piece->plan.bpp, .align = t.align,
      .overlap = dt_round_size(ceilf(radius), t.align),
      .max_pixels = single / (MAX(t.maxbuf, 1.f) * bpp),
      .remaining = darktable.dtresources.level == 3 ? 0x40000000 : 10000
    };
    piece->pipe->tiling = TRUE;
    const gboolean success = _run_tiles(&job, roi_out);
    dt_dev_prepare_piece_cfa(piece, roi_in);
    piece->pipe->tiling = FALSE;
    if(success || piece->process_failed || dt_dev_piece_shutdown(piece, TRUE)) return;
    dt_control_log(_("tiling failed for module '%s%s'. the output most likely will be OK, but you might want to check."),
                   self->op, dt_iop_get_instance_id(self));
  }

  dt_print_pipe(DT_DEBUG_TILING, "tiling fallback", piece->pipe, self, roi_in, roi_out);
  dt_dev_prepare_piece_cfa(piece, roi_in);
  self->process(self, piece, ivoid, ovoid, roi_in, roi_out);
}

/* If a module does not implement tiling_callback() by itself, this function is called instead.
   Default is an image size factor of 2 (i.e. input + output buffer needed), no overhead (1),
   no overlap between tiles, and an pixel alignment of 1 in x and y direction, i.e. no special
   alignment required. Simple pixel to pixel modules (take tonecurve as an example) can happily
   live with that.
   (1) Small overhead like look-up-tables can be ignored safely. */
void default_tiling_callback(dt_iop_module_t *self,
                             dt_dev_pixelpipe_iop_t *piece,
                             const dt_iop_roi_t *roi_in,
                             const dt_iop_roi_t *roi_out,
                             struct dt_develop_tiling_t *tiling)
{
  const float ioratio
      = ((float)roi_out->width * (float)roi_out->height) / ((float)roi_in->width * (float)roi_in->height);

  tiling->factor = 1.0f + ioratio;
  tiling->maxbuf = 1.0f;
  tiling->overhead = 0;
  tiling->overlap = 0;
  tiling->align = 1;

  if((self->flags() & IOP_FLAGS_TILING_FULL_ROI) == IOP_FLAGS_TILING_FULL_ROI) tiling->overlap = 4;
}

gboolean dt_tiling_piece_fits_host_memory(const dt_dev_pixelpipe_iop_t *piece,
                                          const size_t width,
                                          const size_t height,
                                          const unsigned bpp,
                                          const float factor,
                                          const size_t overhead)
{
  const size_t available = dt_get_available_pipe_mem(piece->pipe);
  const size_t total = factor * width * height * bpp + overhead;

  return total <= available;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
