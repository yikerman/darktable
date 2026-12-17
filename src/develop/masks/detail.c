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

  dt_dev_distort_detail_mask() applies the transforms from that grid
  through the consuming operation on the processing target.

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
#include "common/imagebuf.h"
#include "develop/masks.h"
#include "halide/kernels.h"

int dt_masks_calc_scharr_mask(const dt_iop_buffer_dsc_t *format, const dt_halide_call_t *call,
                               const gboolean rawmode)
{
  dt_aligned_pixel_t wb = { 1.f, 1.f, 1.f, 1.f };
  if(format->temperature.enabled && rawmode)
    for(int c = 0; c < 3; c++) wb[c] /= format->temperature.coeffs[c];

  return call->backend->scharr(call->input, wb[0], wb[1], wb[2], call->output);
}

int dt_dev_write_scharr_mask_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                                     const dt_iop_roi_t *roi, const gboolean rawmode)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_dev_clear_scharr_mask(pipe);
  dt_dev_detail_mask_t *const mask = &pipe->scharr;
  dt_halide_buffer_t *const output = dt_halide_alloc_channels(call->backend, roi, 1);
  if(!output) return halide_error_code_out_of_memory;
  const dt_halide_call_t gradient = { call->backend, call->input, &output->buffer };
  const int err = dt_masks_calc_scharr_mask(&piece->plan.format, &gradient, rawmode);
  if(err)
  {
    dt_halide_free(output);
    return err;
  }
  mask->data = output;
  mask->size = sizeof(float) * roi->width * roi->height;
  mask->roi = *roi;
  mask->hash = dt_dev_pixelpipe_piece_hash(piece, roi, TRUE);
  return 0;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
