/* --------------------------------------------------------------------------
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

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
* ------------------------------------------------------------------------*/

#include "common/interpolation.h"
#include "common/darktable.h"
#include "common/math.h"
#include "control/conf.h"
#include "halide/kernels.h"

#include <glib.h>
#include <stddef.h>
#include <stdint.h>

/* --------------------------------------------------------------------------
 * Interpolation kernels
 * ------------------------------------------------------------------------*/

/* --------------------------------------------------------------------------
 * Bilinear interpolation
 * ------------------------------------------------------------------------*/

static void _maketaps_bilinear(float *taps,
                                const size_t num_taps,
                                const float  width,
                                const float first_tap,
                                const float interval)
{
  static const dt_aligned_pixel_t bootstrap = { 0.0f, 1.0f, 2.0f, 3.0f };
  dt_aligned_pixel_t iter;
  dt_aligned_pixel_t vt;
  for_four_channels(c)
    iter[c] = 4.0f * interval;
  for_four_channels(c)
    vt[c] = first_tap + bootstrap[c] * interval;

  const int runs = (num_taps + 3) / 4;

  for(size_t i = 0; i < runs; i++)
  {
    // compute and store the values for the current four taps
    for_four_channels(c)
      taps[4*i + c] = 1.0f - (vt[c] < 0.0f ? -vt[c] : vt[c]);
    // prepare next iteration
    for_four_channels(c)
      vt[c] += iter[c];
  }
}

/* --------------------------------------------------------------------------
 * Bicubic interpolation
 * ------------------------------------------------------------------------*/

static void _maketaps_bicubic(float *taps,
                               const size_t num_taps,
                               const float  width,
                               const float first_tap,
                               const float interval)
{
  static const dt_aligned_pixel_t bootstrap = { 0.0f, 1.0f, 2.0f, 3.0f };
  static const dt_aligned_pixel_t half = { .5f, .5f, .5f, .5f };
  static const dt_aligned_pixel_t two = { 2.f, 2.f, 2.f, 2.f };
  static const dt_aligned_pixel_t three = { 3.f, 3.f, 3.f, 3.f };
  static const dt_aligned_pixel_t four = { 4.f, 4.f, 4.f, 4.f };
  static const dt_aligned_pixel_t five = { 5.f, 5.f, 5.f, 5.f };
  static const dt_aligned_pixel_t eight = { 8.f, 8.f, 8.f, 8.f };
  dt_aligned_pixel_t iter;
  dt_aligned_pixel_t vt;
  for_four_channels(c)
    iter[c] = 4.0f * interval;
  for_four_channels(c)
    vt[c] = first_tap + bootstrap[c] * interval;

  const int runs = (num_taps + 3) / 4;

  for(size_t i = 0; i < runs; i++)
  {
    // compute and store the values for the current four taps
    dt_aligned_pixel_t vt_abs;
    dt_aligned_pixel_t t2;   // tap-squared
    for_four_channels(c)
    {
      vt_abs[c] = vt[c] < 0.0f ? -vt[c] : vt[c];
      t2[c] = vt[c] * vt[c];
    }
    dt_aligned_pixel_t t5;
    dt_aligned_pixel_t mt2_add_t5_sub_8;
    for_four_channels(c)
    {
      t5[c] = five[c] * vt_abs[c];
      mt2_add_t5_sub_8[c] = t5[c] - eight[c] - t2[c];
    }
    dt_aligned_pixel_t b;
    dt_aligned_pixel_t r12;
    for_four_channels(c)
    {
      b[c] = vt_abs[c] * mt2_add_t5_sub_8[c] + four[c];
      r12[c] = b[c] * half[c]; // the value for 1 < t < 2
    }
    dt_aligned_pixel_t t23;
    dt_aligned_pixel_t e;
    dt_aligned_pixel_t r01;
    for_four_channels(c)
    {
      t23[c] = three[c] * t2[c] - t5[c];
      e[c] = t23[c] * vt_abs[c] + two[c];
      r01[c] = e[c] * half[c];
    }
    // combine the values depending on whether abs(tap) is less than one or not
    for_four_channels(c)
    {
      taps[4*i + c] = vt_abs[c] <= 1.0f ? r01[c] : r12[c];
    }
    // prepare next iteration
    for_four_channels(c)
      vt[c] += iter[c];
  }
}

/* --------------------------------------------------------------------------
 * Lanczos interpolation
 * ------------------------------------------------------------------------*/

#define DT_LANCZOS_EPSILON (1e-9f)

/* Reference version left here for documentation
static inline float
lanczos(const float width, const float t)
{
  float r;

  if(t<-width || t>width)
  {
    r = 0.f;
  }
  else if(t>-DT_LANCZOS_EPSILON && t<DT_LANCZOS_EPSILON)
  {
    r = 1.f;
  }
  else
  {
    r = width*sinf(M_PI*t)*sinf(M_PI*t/width)/(M_PI*M_PI*t*t);
  }
  return r;
}

 * Fast lanczos version, no calls to math.h functions, too accurate, too slow
 *
 * Based on a forum entry at
 * http://devmaster.net/forums/topic/4648-fast-and-accurate-sinecosine/
 *
 * Apart the fast sine function approximation, the only trick is to compute:
 * sin(pi.t) = sin(a.pi + r.pi) where t = a + r = trunc(t) + r
 *           = sin(a.pi).cos(r.pi) + sin(r.pi).cos(a.pi)
 *           =         0*cos(r.pi) + sin(r.pi).cos(a.pi)
 *           = sign.sin(r.pi) where sign =  1 if the a is even
 *                                       = -1 if the a is odd
 *
 * Of course we know that lanczos func will only be called for
 * the range -width < t < width so we can additionally avoid the
 * range check.
*/

static void _maketaps_lanczos(float *taps,
                               const size_t num_taps,
                               const float width,
                               const float first_tap,
                               const float interval)
{
  static const dt_aligned_pixel_t bootstrap = { 0.0f, 1.0f, 2.0f, 3.0f };
  dt_aligned_pixel_t iter;
  dt_aligned_pixel_t vt;
  for_four_channels(c)
    iter[c] = 4.0f * interval;
  for_four_channels(c)
    vt[c] = first_tap + bootstrap[c] * interval;
  dt_aligned_pixel_t vw;
  for_four_channels(c)
    vw[c] = width;

  const int runs = (num_taps + 3) / 4;

  for(size_t i = 0; i < runs; i++)
  {
    // compute and store the values for the current four taps
    static const dt_aligned_pixel_t eps
      = { DT_LANCZOS_EPSILON, DT_LANCZOS_EPSILON, DT_LANCZOS_EPSILON, DT_LANCZOS_EPSILON };
    static const dt_aligned_pixel_t pi = { M_PI_F, M_PI_F, M_PI_F, M_PI_F };
    static const dt_aligned_pixel_t pi2
      = { M_PI_F*M_PI_F, M_PI_F*M_PI_F, M_PI_F*M_PI_F, M_PI_F*M_PI_F };
    dt_aligned_pixel_t r;
    dt_aligned_pixel_t sign;
    for_four_channels(c)
    {
      const int a = (int)vt[c];
      r[c] = vt[c] - (float)a;
      sign[c] = (a & 1) ? -1.0f : 1.0f;
    }
    dt_aligned_pixel_t sine_arg1;
    dt_aligned_pixel_t sine_arg2;
    for_four_channels(c)
    {
      sine_arg1[c] = pi[c] * r[c];
      sine_arg2[c] = pi[c] * vt[c] / vw[c];
    }
    dt_aligned_pixel_t sine1;
    dt_aligned_pixel_t sine2;
    dt_vector_sin(sine_arg1, sine1);
    dt_vector_sin(sine_arg2, sine2);
    dt_aligned_pixel_t num;
    dt_aligned_pixel_t denom;
    for_four_channels(c)
    {
      num[c] = (vw[c] * sign[c] * sine1[c] * sine2[c]) + eps[c];
      denom[c] = (pi2[c] * vt[c] * vt[c]) + eps[c];
    }
    for_four_channels(c)
    {
      taps[4*i + c] = num[c] / denom[c];
    }
    // prepare next iteration
    for_four_channels(c)
      vt[c] += iter[c];
  }
}

#undef DT_LANCZOS_EPSILON

/* --------------------------------------------------------------------------
 * All our known interpolators
 * ------------------------------------------------------------------------*/

static const dt_interpolation_t dt_interpolator[] = {
  {.id = DT_INTERPOLATION_BILINEAR,
   .name = "bilinear",
   .width = 1,
   .maketaps = &_maketaps_bilinear,
  },
  {.id = DT_INTERPOLATION_BICUBIC,
   .name = "bicubic",
   .width = 2,
   .maketaps = &_maketaps_bicubic,
  },
  {.id = DT_INTERPOLATION_LANCZOS2,
   .name = "lanczos2",
   .width = 2,
   .maketaps = &_maketaps_lanczos,
  },
  {.id = DT_INTERPOLATION_LANCZOS3,
   .name = "lanczos3",
   .width = 3,
   .maketaps = &_maketaps_lanczos,
  },
};

/* --------------------------------------------------------------------------
 * Interpolation factory
 * ------------------------------------------------------------------------*/

const dt_interpolation_t *dt_interpolation_new(enum dt_interpolation_type type)
{
  if(type == DT_INTERPOLATION_USERPREF || type == DT_INTERPOLATION_USERPREF_WARP)
  {
    const gboolean warp = type == DT_INTERPOLATION_USERPREF_WARP;
    g_autofree char *name = dt_conf_get_string(warp ? "plugins/lighttable/export/pixel_interpolator_warp"
                                                    : "plugins/lighttable/export/pixel_interpolator");
    for(size_t i = 0; i < G_N_ELEMENTS(dt_interpolator); i++)
      if(!g_strcmp0(name, dt_interpolator[i].name)) return &dt_interpolator[i];
    type = warp ? DT_INTERPOLATION_DEFAULT_WARP : DT_INTERPOLATION_DEFAULT;
  }
  return &dt_interpolator[(unsigned)type < DT_INTERPOLATION_LAST ? type : DT_INTERPOLATION_DEFAULT];
}

/* --------------------------------------------------------------------------
 * Image resampling
 * ------------------------------------------------------------------------*/

typedef struct dt_resample_axis_t
{
  halide_dimension_t shape[2];
  halide_buffer_t index, weight;
} dt_resample_axis_t;

static gboolean _prepare_axis(dt_resample_axis_t *axis, const dt_interpolation_t *itor,
                              const halide_dimension_t *in, const halide_dimension_t *out,
                              const int input_origin, const int output_origin, const float scale)
{
  const float width = itor->width;
  const gboolean up = scale > 1.f;
  const int pitch = ceilf(2.f * width / MIN(scale, 1.f));
  const size_t count = (size_t)pitch * out->extent;
  const size_t index_bytes = dt_round_size(count * sizeof(int32_t), DT_CACHELINE_BYTES);
  // maketaps writes groups of four. Subsequent rows overwrite the tail of each filter
  int32_t *const index = dt_alloc_aligned(index_bytes + (count + 3) * sizeof(float));
  if(!index) return FALSE;
  float *const weight = (float *)((uint8_t *)index + index_bytes);
  const int offset = in->min - input_origin;
  const int start = out->min - output_origin;
  for(int x = 0; x < out->extent; x++)
  {
    float *const kernel = weight + (size_t)x * pitch;
    int32_t *const sample = index + (size_t)x * pitch;
    const float position = start + x;
    const int first = up ? floorf(position / scale) - width + 1 : ceilf((position - width) / scale);
    const float t = up ? position / scale - first : first * scale - position;
    const int taps = up ? pitch : (int)((width - t) / scale);
    itor->maketaps(kernel, taps, width, t, up ? -1.f : scale);

    float norm = 0.f;
    for(int k = 0; k < taps; k++) norm += kernel[k];
    norm = 1.f / norm;
    for(int k = 0; k < taps; k++)
    {
      kernel[k] *= norm;
      sample[k] = CLAMP(first + k - offset, 0, in->extent - 1);
    }
    for(int k = taps; k < pitch; k++)
    {
      kernel[k] = 0.f;
      sample[k] = sample[0];
    }
  }

  // tap coordinates belong to the input buffer, each filter to an absolute output position
  axis->shape[0] = (halide_dimension_t){ 0, pitch, 1, 0 };
  axis->shape[1] = (halide_dimension_t){ out->min, out->extent, pitch, 0 };
  axis->weight = (halide_buffer_t){
    .host = (uint8_t *)weight, .type = { .code = halide_type_float, .bits = 32 },
    .dimensions = 2, .dim = axis->shape, .flags = halide_buffer_flag_host_dirty
  };
  axis->index = axis->weight;
  axis->index.host = (uint8_t *)index;
  axis->index.type.code = halide_type_int;
  return TRUE;
}

static void _free_axis(dt_resample_axis_t *axis)
{
  halide_device_free(NULL, &axis->weight);
  halide_device_free(NULL, &axis->index);
  dt_free_align(axis->index.host);
}

int dt_interpolation_projective_halide(const dt_interpolation_t *filter, const dt_halide_call_t *call,
                                       const float inverse[3][3], float cx, float cy, float scale)
{
  const gboolean lanczos = filter->id == DT_INTERPOLATION_LANCZOS2 || filter->id == DT_INTERPOLATION_LANCZOS3;
  return call->backend->projective(call->input, DT_HALIDE_MATRIX(inverse), cx, cy, scale,
                                    filter->width, lanczos, call->output);
}

static int _resample(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                     const dt_iop_roi_t *input_grid, const dt_iop_roi_t *output_grid,
                     const gboolean gamma)
{
  const float scale = output_grid->scale;
  if(scale == 1.f)
    return call->backend->copy_window(call->input, input_grid->x - output_grid->x,
                                      input_grid->y - output_grid->y, call->output);

  const halide_dimension_t *const in = call->input->dim, *const out = call->output->dim;
  dt_resample_axis_t h, v;
  if(!_prepare_axis(&h, itor, &in[0], &out[0], input_grid->x, output_grid->x, scale))
    return halide_error_code_out_of_memory;
  int err = halide_error_code_out_of_memory;
  if(_prepare_axis(&v, itor, &in[1], &out[1], input_grid->y, output_grid->y, scale))
  {
    err = (gamma ? call->backend->resample_gamma : call->backend->resample)
      (call->input, &h.index, &v.index, &h.weight, &v.weight, call->output);
    _free_axis(&v);
  }
  _free_axis(&h);
  return err;
}

int dt_interpolation_resample_halide(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                                     const dt_iop_roi_t *input_grid, const dt_iop_roi_t *output_grid)
{
  return _resample(itor, call, input_grid, output_grid, FALSE);
}

int dt_interpolation_resample_source(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                                     const float scale, const gboolean gamma)
{
  const dt_iop_roi_t grid = { .scale = scale };
  return _resample(itor, call, &grid, &grid, gamma);
}

void dt_interpolation_resample_roi_mask(const dt_interpolation_t *itor,
                                      float *out,
                                      const dt_iop_roi_t *const roi_out,
                                      const float *const in,
                                      const dt_iop_roi_t *const roi_in)
{
  dt_halide_buffer_t src, dst;
  dt_halide_bind_channels(&src, roi_in, (void *)in, 1);
  dt_halide_bind_channels(&dst, roi_out, out, 1);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  if(dt_interpolation_resample_halide(itor, &call, roi_in, roi_out))
    dt_print_pipe(DT_DEBUG_ALWAYS, "resample mask failed", NULL, NULL, DT_DEVICE_CPU, roi_in, roi_out);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
