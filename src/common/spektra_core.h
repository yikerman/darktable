/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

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

#define SF_GRAIN_REF_UM 10.0f
#define SF_GAUSS_MIN_SIGMA 0.3f
#define SF_GAUSS_MAX_RADIUS 512
#define SF_GAUSS_EXACT_MAX_SIGMA 3.0f
#define SF_GAUSS_MAX_IIR_SIGMA 150.0f

// the recursive filter loses precision at wide radii. Decimate on
// blocks anchored to image coordinates and compensate their variance
#define SF_WIDE_BLUR_MIN_SIGMA 16.0f
#define SF_WIDE_BLUR_LOW_SIGMA 8.0f
/* Where halation's bounces and the diffusion bank switch to the decimated
   blur. Below this the float recursion stays within 5e-3 of the reference's
   own double-precision filter, and the decimated path, a true Gaussian of the
   same width, differs from that filter's non-Gaussian shape by about 1e-2 on a
   hard edge, so there is nothing to gain. From here up the recursion drifts
   (1.2e-2 at sigma 149, and through the cascade above SF_GAUSS_MAX_IIR_SIGMA
   3e-2 to 5e-2 with a mean bias of up to 9e-3) while the decimated path stays
   within 2e-4. Every default halation and diffusion render stays below it. */
#define SF_WIDE_BLUR_EFFECT_SIGMA 100.0f
/* Returns 1 and fills k, sigma_low, and the low-resolution size and grid
   offset for a w x h buffer at (roi_x, roi_y) when sigma is wide enough to
   decimate; returns 0 otherwise. */
int sf_wide_blur_plan(float sigma,
                      int w,
                      int h,
                      int roi_x,
                      int roi_y,
                      int *k,
                      float *sigma_low,
                      int *lw,
                      int *lh,
                      int *ox,
                      int *oy);

int sf_gauss_iir_passes(float sigma, float *pass_sigma);

/* Stops of headroom above the protect threshold over which the boost is spread.
   The reference spreads it from the threshold up to the frame's own peak; that
   peak is a whole-image reduction, which a per-ROI/per-tile pixelpipe cannot
   reproduce consistently. A fixed span keeps the curve identical in every tile
   and in both pipes, and puts both controls on the same footing -- protect_ev
   sets where the boost starts, this sets how far above that it reaches full
   strength. 4 EV matches the reference's typical frame peak for a normally
   exposed scene (midgray + 4-6 EV). */
#define SF_BOOST_SPAN_EV 4.0f

typedef struct sf_boost_plan_t
{
  float raw_x0, xmax, inv_max;
  float a, scale;
  float ext, slope;
} sf_boost_plan_t;

/* Fill `plan`; returns 0 when the boost is a no-op. */
int sf_boost_build_plan(float boost_ev,
                        float boost_range,
                        float protect_ev,
                        sf_boost_plan_t *plan);

#define SF_DIFFUSION_MAX_BANK 11  /* core(2) + halo(3) + bloom(4) + margin */
typedef struct sf_diffusion_plan_t
{
  int n;                              /* number of Gaussian components */
  float sigma_um[SF_DIFFUSION_MAX_BANK];   /* blur sigma in micrometres (×scale/pixel = px) */
  float wr[SF_DIFFUSION_MAX_BANK];    /* per-channel weight (already ×group weight) */
  float wg[SF_DIFFUSION_MAX_BANK];
  float wb[SF_DIFFUSION_MAX_BANK];
  float p_s;                          /* scatter fraction */
} sf_diffusion_plan_t;

/* Fill `plan` for the given strength/warmth. Returns 0 and sets plan->p_s=0 when
   the filter is a no-op. spatial_scale/pixel are applied by the caller (sigma_px
   = sigma_um * spatial_scale / pixel_um). */
int sf_diffusion_build_plan(int family,
                            float strength,
                            float halo_warmth,
                            sf_diffusion_plan_t *plan);
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
