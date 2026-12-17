/*
    This file is part of darktable,
    Copyright (C) 2010-2025 darktable developers.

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

/*
   Dual demosaicing has been implemented by Ingo Weyrich <heckflosse67@gmx.de> for
   rawtherapee under GNU General Public License Version 3
   and has been modified to work for darktable by Hanno Schwalm (hanno@schwalm-bremen.de).
*/

static float _slider2contrast(const float slider)
{
  return 0.005f * powf(slider, 1.1f);
}

static void dual_demosaic(dt_dev_pixelpipe_iop_t *piece,
                          float *const restrict high_data,
                          float *const restrict raw_data,
                          const dt_iop_roi_t *const band,
                          const gboolean dual_mask,
                          const float dual_threshold)
{
  const int width = band->width, height = band->height;
  if(width < 16 || height < 16) return;

  // If the threshold is zero and we don't want to see the blend mask we don't do anything
  if(dual_threshold <= 0.0f && !dual_mask) return;

  const size_t msize = (size_t)width * height;
  const float contrastf = _slider2contrast(dual_threshold);

  float *mask = dt_masks_calc_scharr_mask(&piece->plan.format, high_data, width, height, TRUE);
  float *tmp = dt_iop_image_alloc(width, height, 1);
  if(!mask || !tmp)
  {
    piece->process_failed = TRUE;
    dt_free_align(mask);
    dt_free_align(tmp);
    return;
  }
  dt_masks_calc_detail_blend(mask, tmp, msize, contrastf, TRUE);
  dt_gaussian_fast_blur(tmp, mask, width, height, 2.0f, 0.0f, 1.0f, 1);

  if(dual_mask)
  {
    DT_OMP_FOR_SIMD(aligned(mask : 64))
    for(size_t idx = 0; idx < msize; idx++)
      high_data[idx * 4 + 3] = mask[idx];
  }
  else
  {
    const dt_iop_demosaic_data_t *const d = piece->data;
    const uint32_t *const xt = d->run.xtrans;
    const dt_halide_backend_t *const cpu = dt_halide_backend("cpu");
    dt_halide_buffer_t src;
    dt_halide_bind_channels(&src, band, raw_data, 1);
    dt_halide_buffer_t *const low = dt_halide_alloc(cpu, band);
    if(!low || cpu->demosaic_linear(&src.buffer, piece->dsc_in.filters, xt[0], xt[1], xt[2], &low->buffer))
      piece->process_failed = TRUE;
    else
    {
      float *const vng_image = low->storage;
      color_smoothing(vng_image, width, height, DT_DEMOSAIC_SMOOTH_2);

      DT_OMP_FOR_SIMD(aligned(mask, vng_image : 64))
      for(size_t idx = 0; idx < msize; idx++)
      {
        const size_t oidx = idx * 4;
        for(int c = 0; c < 3; c++)
          high_data[oidx + c] = mixf(vng_image[oidx + c], high_data[oidx + c], mask[idx]);
        high_data[oidx + 3] = 0.0f;
      }
    }
    dt_halide_free(low);
  }
  dt_free_align(mask);
  dt_free_align(tmp);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
