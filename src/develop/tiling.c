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
#include "common/opencl.h"
#include "control/control.h"
#include "develop/pixelpipe.h"

#include <assert.h>
#include <math.h>
#include <string.h>

#ifdef HAVE_OPENCL
/* greatest common divisor */
static unsigned _gcd(unsigned a, unsigned b)
{
  unsigned t;
  while(b != 0)
  {
    t = b;
    b = a % b;
    a = t;
  }
  return MAX(a, 1);
}

/* least common multiple */
static unsigned _lcm(const unsigned a, const unsigned b)
{
  return (((unsigned long)a * b) / _gcd(a, b));
}
#endif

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
#ifdef HAVE_OPENCL
  cl_mem device_in, device_out;
#endif
  size_t ibpp, obpp;
  int devid;
  int max_width, max_height;
  size_t max_pixels;
  int align_x, align_y;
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

#ifdef HAVE_OPENCL
static int _device_tile(const dt_tile_job_t *job, const dt_tile_t *tile)
{
  const int devid = job->devid;
  dt_dev_pixelpipe_iop_t *const piece = job->piece;
  const dt_iop_roi_t *const in = &tile->in;
  const dt_iop_roi_t *const out = &tile->out;
  const dt_iop_roi_t *const interior = &tile->interior;
  const size_t region_in[2] = { in->width, in->height };
  const size_t region_out[2] = { interior->width, interior->height };
  const size_t origin[2] = { interior->x - out->x, interior->y - out->y };
  cl_mem input = dt_opencl_alloc_device(devid, in->width, in->height, job->ibpp);
  cl_mem output = dt_opencl_alloc_device(devid, out->width, out->height, job->obpp);
  cl_int err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
  if(input && output)
  {
    if(job->device_in)
    {
      const size_t src[2] = { in->x - job->in->x, in->y - job->in->y };
      err = dt_opencl_enqueue_copy_image(devid, job->device_in, input, src, CLIMG_ORIGIN, region_in);
    }
    else
    {
      const uint8_t *const src = job->input + job->ibpp * _offset(job->in, in);
      err = dt_opencl_write_host_to_image_raw(devid, src, input, CLIMG_ORIGIN, region_in,
                                             job->ibpp * job->in->width, TRUE);
    }
  }
  if(err == CL_SUCCESS)
    err = piece->module->process_cl(piece->module, piece, input, output, in, out);
  if(err == CL_SUCCESS && piece->process_failed) err = DT_OPENCL_PROCESS_CL;
  if(err == CL_SUCCESS)
  {
    if(job->device_out)
    {
      const size_t dst[2] = { interior->x - job->out->x, interior->y - job->out->y };
      err = dt_opencl_enqueue_copy_image(devid, output, job->device_out, origin, dst, region_out);
    }
    else
    {
      uint8_t *const dst = job->output + job->obpp * _offset(job->out, interior);
      err = dt_opencl_read_host_from_image_raw(devid, dst, output, origin, region_out,
                                             job->obpp * job->out->width, TRUE);
    }
  }
  if(err == CL_SUCCESS && !dt_opencl_finish_sync_pipe(devid, piece->pipe->type))
    err = DT_OPENCL_PROCESS_CL;
  dt_opencl_release_mem_object(input);
  dt_opencl_release_mem_object(output);
  return err;
}
#endif

static gboolean _fits(const dt_tile_job_t *job, const dt_iop_roi_t *roi)
{
  return roi->width <= job->max_width && roi->height <= job->max_height
      && _pixels(roi) <= job->max_pixels;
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
static int _run_tiles(dt_tile_job_t *job, const dt_iop_roi_t *interior)
{
  dt_dev_pixelpipe_iop_t *const piece = job->piece;
  dt_iop_module_t *const module = piece->module;
  if(dt_dev_piece_shutdown(piece, TRUE)) return DT_OPENCL_PROCESS_CL;
  dt_tile_t tile = { .interior = *interior, .out = _pad(interior, job->out, job->overlap) };
  tile.in = tile.out;
  module->modify_roi_in(module, piece, &tile.out, &tile.in);
  // rounding at a tile edge can request padding beyond the full request
  tile.in = _pad(&tile.in, job->in, 0);
  if(tile.in.width <= 0 || tile.in.height <= 0)
  {
    dt_print_pipe(DT_DEBUG_TILING, "tile outside input", piece->pipe, module, job->devid, job->in, &tile.out);
    return DT_OPENCL_PROCESS_CL;
  }
  if(_fits(job, &tile.in) && _fits(job, &tile.out))
  {
    dt_print_pipe(DT_DEBUG_TILING | DT_DEBUG_VERBOSE, "tile", piece->pipe, module, job->devid,
                  &tile.in, &tile.out, "write %d,%d %dx%d",
                  interior->x, interior->y, interior->width, interior->height);
    dt_dev_prepare_piece_cfa(piece, &tile.in);
#ifdef HAVE_OPENCL
    if(job->devid > DT_DEVICE_CPU) return _device_tile(job, &tile);
#endif
    return _host_tile(job, &tile) ? 0 : DT_OPENCL_PROCESS_CL;
  }

  // one split adds one tile. Only the far edge can have a short final part
  const gboolean can_x = interior->width > job->align_x;
  const gboolean can_y = interior->height > job->align_y;
  if((!can_x && !can_y) || --job->remaining == 0)
  {
    dt_print_pipe(DT_DEBUG_TILING, "tile does not fit", piece->pipe, module, job->devid,
                  &tile.in, &tile.out, "limit %zu pixels, %d tiles left", job->max_pixels, job->remaining);
    return DT_OPENCL_PROCESS_CL;
  }
  dt_iop_roi_t first = *interior, second = *interior;
  if(can_x && (!can_y || interior->width > interior->height))
  {
    first.width = dt_round_size(interior->width / 2, job->align_x);
    second.x += first.width;
    second.width -= first.width;
  }
  else
  {
    first.height = dt_round_size(interior->height / 2, job->align_y);
    second.y += first.height;
    second.height -= first.height;
  }
  const int err = _run_tiles(job, &first);
  return err ? err : _run_tiles(job, &second);
}

static dt_develop_tiling_t _tile_requirements(dt_dev_pixelpipe_iop_t *piece,
                                              const dt_iop_roi_t *in, const dt_iop_roi_t *out)
{
  dt_develop_tiling_t t = { .factor_cl = -1.f, .maxbuf_cl = -1.f };
  piece->module->tiling_callback(piece->module, piece, in, out, &t);
  return t;
}

static dt_tile_job_t _tile_job(dt_dev_pixelpipe_iop_t *piece,
                               const dt_iop_roi_t *in, const dt_iop_roi_t *out, const int ibpp,
                               const dt_develop_tiling_t *tiling)
{
  assert(tiling->align);
  // keep the requested support on both grids, including when upscaling
  const float radius = tiling->overlap * fmaxf(1.f, out->scale / in->scale);
  return (dt_tile_job_t){
    .piece = piece, .in = in, .out = out,
    .ibpp = ibpp, .obpp = piece->plan.bpp, .devid = DT_DEVICE_CPU,
    .align_x = tiling->align, .align_y = tiling->align,
    .overlap = dt_round_size(ceilf(radius), tiling->align)
  };
}

static int _process_tiles(dt_tile_job_t *job)
{
  dt_dev_pixelpipe_t *const pipe = job->piece->pipe;
  pipe->tiling = TRUE;
  const int err = _run_tiles(job, job->out);
  dt_dev_prepare_piece_cfa(job->piece, job->in);
  pipe->tiling = FALSE;
  return err;
}

void default_process_tiling(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                            const void *const ivoid, void *const ovoid,
                            const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out,
                            const int in_bpp)
{
  const dt_develop_tiling_t t = _tile_requirements(piece, roi_in, roi_out);
  dt_tile_job_t job = _tile_job(piece, roi_in, roi_out, in_bpp, &t);
  job.input = ivoid;
  job.output = ovoid;
  const size_t bpp = MAX(job.ibpp, job.obpp);

  // the full host input and output remain live while the tiles run
  if(t.factor >= 2.2f || t.overhead >= 0.2f * _pixels(roi_in) * bpp)
  {
    const double available = dt_get_available_pipe_mem(piece->pipe);
    const double fixed = _pixels(roi_in) * job.ibpp + _pixels(roi_out) * job.obpp + t.overhead;
    const double single = fmax((available - fixed) / MAX(t.factor, 1.f), dt_get_singlebuffer_mem());
    job.max_pixels = single / (MAX(t.maxbuf, 1.f) * bpp);
    job.max_width = job.max_height = INT_MAX;
    job.remaining = darktable.dtresources.level == 3 ? 0x40000000 : 10000;
    if(!_process_tiles(&job) || piece->process_failed || dt_dev_piece_shutdown(piece, TRUE)) return;
    dt_control_log(_("tiling failed for module '%s%s'. the output most likely will be OK, but you might want to check."),
                   self->op, dt_iop_get_instance_id(self));
  }

  dt_print_pipe(DT_DEBUG_TILING, "tiling fallback", piece->pipe, self, DT_DEVICE_CPU, roi_in, roi_out);
  dt_dev_prepare_piece_cfa(piece, roi_in);
  self->process(self, piece, ivoid, ovoid, roi_in, roi_out);
}

#ifdef HAVE_OPENCL
static int _device_tiles(dt_tile_job_t *job, const dt_develop_tiling_t *t)
{
  const size_t bpp = MAX(job->ibpp, job->obpp);
  const double factor = t->factor_cl < 0.f ? t->factor : t->factor_cl;
  const double maxbuf = t->maxbuf_cl < 0.f ? t->maxbuf : t->maxbuf_cl;
  job->devid = job->piece->pipe->devid;
  const dt_opencl_device_t *const dev = &darktable.opencl->dev[job->devid];
  const double available = dt_opencl_get_device_available(job->devid);
  const double resident = job->device_in
    ? _pixels(job->in) * job->ibpp + _pixels(job->out) * job->obpp : 0;
  job->max_pixels = fmax(0., available - resident - t->overhead) / (MAX(factor, 2.) * MAX(maxbuf, 1.) * bpp);
  job->max_width = dev->max_image_width;
  job->max_height = dev->max_image_height;
  job->align_x = _lcm(t->align, dt_opencl_tiling_align(job->devid));
  job->remaining = 5000;
  return _process_tiles(job);
}

int default_process_tiling_cl(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                              const void *const ivoid, void *const ovoid,
                              const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out,
                              const int in_bpp)
{
  const dt_develop_tiling_t t = _tile_requirements(piece, roi_in, roi_out);
  dt_tile_job_t job = _tile_job(piece, roi_in, roi_out, in_bpp, &t);
  job.input = ivoid;
  job.output = ovoid;
  return _device_tiles(&job, &t);
}

int process_tiling_cl_fast(dt_dev_pixelpipe_iop_t *piece, void *cl_in, void *cl_out,
                           const dt_iop_roi_t *roi, const int ibpp, const int obpp,
                           const dt_develop_tiling_t *tiling)
{
  dt_tile_job_t job = _tile_job(piece, roi, roi, ibpp, tiling);
  job.device_in = cl_in;
  job.device_out = cl_out;
  job.obpp = obpp;
  return _device_tiles(&job, tiling);
}

#else
int default_process_tiling_cl(dt_iop_module_t *self,
                              dt_dev_pixelpipe_iop_t *piece,
                              const void *const ivoid,
                              void *const ovoid,
                              const dt_iop_roi_t *const roi_in,
                              const dt_iop_roi_t *const roi_out,
                              const int in_bpp)
{
  return DT_OPENCL_DEFAULT_ERROR;
}

int process_tiling_cl_fast(dt_dev_pixelpipe_iop_t *piece,
                        void *cl_in,
                        void *cl_out,
                        const dt_iop_roi_t *roi,
                        const int ibpp,
                        const int obpp,
                        const dt_develop_tiling_t *tiling)
{
  return DT_OPENCL_DEFAULT_ERROR;
}
#endif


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
  tiling->factor_cl = tiling->factor;
  tiling->maxbuf = 1.0f;
  tiling->maxbuf_cl = tiling->maxbuf;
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
