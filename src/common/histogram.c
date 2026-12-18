/*
    This file is part of darktable,
    Copyright (C) 2014-2026 darktable developers.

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

#include "common/darktable.h"
#include "common/histogram.h"
#include "develop/format.h"
#include "halide/trc.h"

static int _count(const dt_halide_call_t *call, const dt_iop_colorspace_type_t cst,
                  const dt_iop_colorspace_type_t cst_to,
                  const dt_iop_order_iccprofile_info_t *const profile)
{
  const dt_halide_backend_t *const backend = call->backend;
  halide_buffer_t *const input = call->input;
  halide_buffer_t *const bins = call->output;
  if(cst == IOP_CS_RAW) return backend->histogram_raw(input, bins);
  if(cst == IOP_CS_LAB)
    return cst_to == IOP_CS_LCH ? backend->histogram_lch(input, bins)
                                : backend->histogram_lab(input, bins);
  if(!profile) return backend->histogram_rgb(input, bins);

  const int hdr = dt_colorspaces_hdr_transfer(profile->type);
  if(hdr)
    return backend->histogram_grey_hdr(input, DT_HALIDE_MATRIX(profile->matrix_in_transposed), hdr, bins);
  if(!dt_halide_has_trc(profile->lut_in))
    return backend->histogram_grey(input, DT_HALIDE_MATRIX(profile->matrix_in_transposed), bins);

  GSList *local = NULL;
  const dt_halide_trc_t trc = dt_halide_profile_trc(call->profile_tables ? call->profile_tables : &local,
                                                    profile, TRUE);
  const int err = backend->histogram_grey_trc(input, DT_HALIDE_MATRIX(profile->matrix_in_transposed),
                                               DT_HALIDE_TRC(trc, profile->unbounded_coeffs_in), bins);
  dt_halide_clear_tables(&local);
  return err;
}

static void _histogram_max(const dt_dev_histogram_stats_t *stats,
                           const dt_iop_colorspace_type_t cst,
                           const dt_iop_colorspace_type_t cst_to,
                           const uint32_t *const hist,
                           uint32_t *maximum)
{
  DT_ALIGNED_PIXEL uint32_t m[4] = { 0 };
  // include the zero bin for Lab a and b and LCh hue only
  if(cst == IOP_CS_LAB)
  {
    if(cst_to != IOP_CS_LCH) m[1] = hist[1];
    m[2] = hist[2];
  }
  const uint32_t stride = cst == IOP_CS_RAW ? 1 : 4;
  for(uint32_t k = stride; k < stride * stats->bins_count; k += stride)
    for(uint32_t ch = 0; ch < stats->ch; ch++)
      m[ch] = MAX(m[ch], hist[k+ch]);

  for_each_channel(ch,aligned(m:16))
    maximum[ch] = m[ch];
}

int dt_histogram_collect(dt_halide_call_t call,
                         const uint32_t bins_count, dt_dev_histogram_stats_t *stats,
                         const dt_iop_colorspace_type_t cst, const dt_iop_colorspace_type_t cst_to,
                         uint32_t **histogram, uint32_t *maximum,
                         const dt_iop_order_iccprofile_info_t *compensation)
{
  dt_times_t start_time = { 0 };
  dt_get_perf_times(&start_time);

  const int stride = cst == IOP_CS_RAW ? 1 : 4;
  const size_t size = (size_t)stride * bins_count * sizeof(uint32_t);
  if(!*histogram || stats->buf_size < size)
  {
    dt_free_align(*histogram);
    *histogram = dt_alloc_aligned(size);
    if(!*histogram) return halide_error_code_out_of_memory;
    stats->buf_size = size;
  }

  halide_dimension_t shape[] = { { 0, stride, 1, 0 }, { 0, bins_count, stride, 0 } };
  halide_buffer_t bins = { .host = (uint8_t *)*histogram, .type = { .code = halide_type_uint, .bits = 32 },
                           .dimensions = 2, .dim = shape };
  call.output = &bins;
  int err = _count(&call, cst, cst_to, compensation);
  err = dt_halide_readback(err, &bins);
  if(err) return err;

  stats->ch = cst == IOP_CS_RAW ? 1 : 3;
  stats->bins_count = bins_count;
  stats->pixels = call.input->dim[0].extent * call.input->dim[1].extent;
  if(maximum) _histogram_max(stats, cst, cst_to, *histogram, maximum);

  dt_print(DT_DEBUG_PERF,
           "histogram calculation on %s %u bins %d -> %d"
           " compensate %d %u channels %u pixels took %.3f secs (%.3f CPU)",
           dt_halide_name(call.backend), bins_count, cst, cst_to, compensation != NULL,
           stats->ch, stats->pixels, dt_get_lap_time(&start_time.clock), dt_get_lap_utime(&start_time.user));
  return 0;
}

void dt_histogram_helper(dt_dev_histogram_collection_params_t *histogram_params,
                         dt_dev_histogram_stats_t *histogram_stats,
                         const dt_iop_colorspace_type_t cst,
                         const dt_iop_colorspace_type_t cst_to,
                         const void *pixel,
                         uint32_t **histogram,
                         uint32_t *histogram_max,
                         const gboolean compensate_middle_grey,
                         const dt_iop_order_iccprofile_info_t *const profile_info)
{
  const dt_histogram_roi_t *const roi = histogram_params->roi;
  const dt_iop_roi_t area = { .x = roi->crop_x, .y = roi->crop_y,
                              .width = roi->width - roi->crop_x - roi->crop_right,
                              .height = roi->height - roi->crop_y - roi->crop_bottom };
  const dt_iop_buffer_dsc_t format = { .channels = cst == IOP_CS_RAW ? 1 : 4,
                                       .datatype = cst == IOP_CS_RAW ? TYPE_UINT16 : TYPE_FLOAT };
  const size_t offset = ((size_t)area.y * roi->width + area.x) * dt_iop_buffer_dsc_to_bpp(&format);
  dt_halide_buffer_t image;
  dt_halide_bind_image(&image, &area, (uint8_t *)pixel + offset, &format);
  image.shape[1].stride = roi->width * format.channels;

  if(dt_histogram_collect((dt_halide_call_t){ dt_halide_backend(NULL), &image.buffer }, histogram_params->bins_count,
                          histogram_stats, cst, cst_to, histogram, histogram_max,
                          compensate_middle_grey ? profile_info : NULL))
    g_clear_pointer(histogram, dt_free_align_ptr);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
