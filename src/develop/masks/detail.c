/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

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

/* How are "detail masks" implemented?

  The detail masks (DM) are used by the dual demosaicer and as a
  further refinement step for shape / parametric masks.  They contain
  threshold weighed values of pixel-wise local signal changes so they
  can be understood as "areas with or without local detail".

  As the DM using algorithms (like dual demosaicing, sharpening ...)
  are all pixel peeping we want the "original data" from the sensor to
  calculate it.  (Calculating the mask from the modules roi might not
  detect such regions at all because of scaling / rotating artifacts,
  some blurring earlier in the pipeline, color changes ...)

  In all cases the user interface is pretty simple, we just pass a
  threshold value, which is in the range of -1.0 to 1.0 by an
  additional slider in the masks refinement section.  Positive values
  will select regions with lots of local detail, negatives select for
  flat areas.  (The dual demosaicer only wants positives as we always
  look for high frequency content.)  A threshold value of 0.0 means
  bypassing.

  The planner selects one source of detail. Demosaic produces it on the
  input grid before resampling. Rawprepare produces it after cropping.
  The pipe retains the Scharr response on that grid so each refinement
  can apply its own threshold and blur at a constant scale.

  dt_dev_distort_detail_mask() then applies exactly the transforms from
  that grid through the consuming operation. The result is borrowed
  until the next mask lookup.

  Some additional comments:

  1. intentionally this details mask refinement has only been
     implemented for raws. Especially for compressed inmages like
     jpegs or 8bit input the algo didn't work as good because of input
     precision and compression artifacts.

  2. In the gui the slider is above the rest of the refinemt sliders
     to emphasize that blurring & feathering use the mask corrected by
     detail refinement.

  3. Of course credit goes to Ingo @heckflosse from rt team for the
     original idea. (in the rt world this is known as details mask)

  4. Thanks to rawfiner for pointing out how to use Y0 and scharr for better maths.

  hanno@schwalm-bremen.de 21/04/29
*/

#include "common/darktable.h"
#include "common/gaussian.h"
#include "common/imagebuf.h"
#include "common/math.h"
#include "develop/masks.h"
#include "halide/kernels.h"

static int _scharr(const dt_iop_buffer_dsc_t *format, const dt_halide_call_t *call,
                   const dt_iop_roi_t *roi, const gboolean rawmode, float **result)
{
  float *const samples = dt_iop_image_alloc(roi->width, roi->height, 1);
  if(!samples) return halide_error_code_out_of_memory;
  dt_aligned_pixel_t wb = { 1.f, 1.f, 1.f, 1.f };
  if(format->temperature.enabled && rawmode)
    for(int c = 0; c < 3; c++) wb[c] /= format->temperature.coeffs[c];

  // the host mask refinements consume just the detail plane
  dt_halide_buffer_t mask;
  dt_halide_bind_channels(&mask, roi, samples, 1);
  int err = call->backend->scharr(call->input, wb[0], wb[1], wb[2], &mask.buffer);
  if(!err) err = halide_copy_to_host(NULL, &mask.buffer);
  halide_device_free(NULL, &mask.buffer);
  if(err) dt_free_align(samples);
  else *result = samples;
  return err;
}

float *dt_masks_calc_scharr_mask(const dt_iop_buffer_dsc_t *format,
                                 float *const restrict src,
                                 const int width,
                                 const int height,
                                 const gboolean rawmode)
{
  const dt_iop_roi_t roi = { .width = width, .height = height, .scale = 1.f };
  dt_halide_buffer_t input;
  dt_halide_bind(&input, &roi, src);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &input.buffer, NULL };
  float *mask = NULL;
  _scharr(format, &call, &roi, rawmode, &mask);
  return mask;
}

int dt_dev_write_scharr_mask_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                                     const dt_iop_roi_t *roi, const gboolean rawmode)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_dev_clear_scharr_mask(pipe);
  dt_dev_detail_mask_t *const mask = &pipe->scharr;
  const int err = _scharr(&piece->plan.format, call, roi, rawmode, &mask->data);
  if(err) return err;
  mask->size = sizeof(float) * roi->width * roi->height;
  mask->roi = *roi;
  mask->hash = dt_dev_pixelpipe_piece_hash(piece, roi, TRUE);
  return 0;
}

static inline float _calcBlendFactor(const float val, const float ithreshold)
{
    // sigmoid function
    // result is in ]0;1] range
    // inflexion point is at (x, y) (threshold, 0.5)
    return 1.0f / (1.0f + dt_fast_expf(16.0f - ithreshold * val));
}

void dt_masks_calc_detail_blend(float *const restrict src,
                                float *out,
                                const size_t msize,
                                const float threshold,
                                const gboolean detail)
{
  if(!src || !out) return;

  const float ithreshold = 16.0f / MAX(1e-7f, threshold);
  DT_OMP_FOR_SIMD(aligned(src, out : 64))
  for(size_t idx = 0; idx < msize; idx++)
  {
    const float blend = CLIP(_calcBlendFactor(src[idx], ithreshold));
    out[idx] = detail ? blend : 1.0f - blend;
  }
}

float *dt_masks_calc_detail_mask(dt_dev_pixelpipe_iop_t *piece,
                                 const float threshold,
                                 const gboolean detail)
{
  dt_dev_pixelpipe_t *pipe = piece->pipe;
  dt_dev_detail_mask_t *details = &pipe->scharr;

  if(!details->data)
    return NULL;

  const size_t msize = (size_t) details->roi.width * details->roi.height;
  float *tmp = dt_alloc_align_float(msize);
  float *mask = dt_alloc_align_float(msize);
  if(!tmp || !mask)
  {
    dt_free_align(tmp);
    dt_free_align(mask);
    return NULL;
  }

  dt_masks_calc_detail_blend(details->data, tmp, msize, threshold, detail);
  dt_gaussian_fast_blur(tmp, mask, details->roi.width, details->roi.height, 2.0f, 0.0f, 1.0f, 1);
  dt_free_align(tmp);
  return mask;
}


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
