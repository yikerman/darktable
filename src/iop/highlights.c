/*
   This file is part of darktable,
   Copyright (C) 2010-2026 darktable developers.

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

#include <gtk/gtk.h>
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bauhaus/bauhaus.h"
#include "common/box_filters.h"
#include "common/bspline.h"
#include "common/gaussian.h"
#include "halide/kernels.h"
#include "common/imagebuf.h"
#include "common/distance_transform.h"
#include "common/interpolation.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/noise_generator.h"
#include "develop/tiling.h"
#include "develop/masks.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"


// Downsampling factor for guided-laplacian
#define DS_FACTOR 4
#define MAX_NUM_SCALES 12

DT_MODULE_INTROSPECTION(5, dt_iop_highlights_params_t)

/* As some of the internal algorithms use a smaller value for clipping than given by the UI
   the visualizing is wrong for those algos. It seems to be a a minor issue but sometimes significant.
   Please note, every mode defined in dt_iop_highlights_mode_t requires a value.
*/
static float highlights_clip_magics[6] = { 1.0f, 1.0f, 0.987f, 0.995f, 0.987f, 0.987f };

typedef enum dt_iop_highlights_mode_t
{
  DT_IOP_HIGHLIGHTS_OPPOSED = 5,   // $DESCRIPTION: "inpaint opposed"
  DT_IOP_HIGHLIGHTS_LCH = 1,       // $DESCRIPTION: "reconstruct in LCh"
  DT_IOP_HIGHLIGHTS_CLIP = 0,      // $DESCRIPTION: "clip highlights"
  DT_IOP_HIGHLIGHTS_SEGMENTS = 4,  // $DESCRIPTION: "segmentation based"
  DT_IOP_HIGHLIGHTS_LAPLACIAN = 3, // $DESCRIPTION: "guided laplacians"
  DT_IOP_HIGHLIGHTS_INPAINT = 2,   // $DESCRIPTION: "reconstruct color"
} dt_iop_highlights_mode_t;

typedef enum dt_atrous_wavelets_scales_t
{
  WAVELETS_1_SCALE = 0,   // $DESCRIPTION: "2 px"
  WAVELETS_2_SCALE = 1,   // $DESCRIPTION: "4 px"
  WAVELETS_3_SCALE = 2,   // $DESCRIPTION: "8 px"
  WAVELETS_4_SCALE = 3,   // $DESCRIPTION: "16 px"
  WAVELETS_5_SCALE = 4,   // $DESCRIPTION: "32 px"
  WAVELETS_6_SCALE = 5,   // $DESCRIPTION: "64 px"
  WAVELETS_7_SCALE = 6,   // $DESCRIPTION: "128 px (slow)"
  WAVELETS_8_SCALE = 7,   // $DESCRIPTION: "256 px (slow)"
  WAVELETS_9_SCALE = 8,   // $DESCRIPTION: "512 px (very slow)"
  WAVELETS_10_SCALE = 9,  // $DESCRIPTION: "1024 px (very slow)"
  WAVELETS_11_SCALE = 10, // $DESCRIPTION: "2048 px (insanely slow)"
  WAVELETS_12_SCALE = 11, // $DESCRIPTION: "4096 px (insanely slow)"
} dt_atrous_wavelets_scales_t;

typedef enum dt_recovery_mode_t
{
  DT_RECOVERY_MODE_OFF = 0,    // $DESCRIPTION: "off"
  DT_RECOVERY_MODE_ADAPT = 5,  // $DESCRIPTION: "generic"
  DT_RECOVERY_MODE_ADAPTF = 6, // $DESCRIPTION: "flat generic"
  DT_RECOVERY_MODE_SMALL = 1,  // $DESCRIPTION: "small segments"
  DT_RECOVERY_MODE_LARGE = 2,  // $DESCRIPTION: "large segments"
  DT_RECOVERY_MODE_SMALLF = 3, // $DESCRIPTION: "flat small segments"
  DT_RECOVERY_MODE_LARGEF = 4, // $DESCRIPTION: "flat large segments"
} dt_recovery_mode_t;
#define NUM_RECOVERY_MODES 7

typedef enum dt_highlights_mask_t
{
  DT_HIGHLIGHTS_MASK_OFF,
  DT_HIGHLIGHTS_MASK_COMBINE,
  DT_HIGHLIGHTS_MASK_CANDIDATING,
  DT_HIGHLIGHTS_MASK_STRENGTH,
  DT_HIGHLIGHTS_MASK_CLIPPED
} dt_highlights_mask_t;

typedef struct dt_iop_highlights_params_t
{
  dt_iop_highlights_mode_t mode;      // $DEFAULT: DT_IOP_HIGHLIGHTS_OPPOSED $DESCRIPTION: "method"
  float strength;                     // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "strength"
  float clip;                         // $MIN: 0.0 $MAX: 2.0 $DEFAULT: 1.0 $DESCRIPTION: "clipping threshold"
  float noise_level;                  // $MIN: 0. $MAX: 0.5 $DEFAULT: 0.00 $DESCRIPTION: "noise level"
  int iterations;                     // $MIN: 1 $MAX: 256 $DEFAULT: 30 $DESCRIPTION: "iterations"
  dt_atrous_wavelets_scales_t scales; // $DEFAULT: WAVELETS_7_SCALE $DESCRIPTION: "diameter of reconstruction"
  float candidating;                  // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.4 $DESCRIPTION: "candidating"
  float combine;                      // $MIN: 0.0 $MAX: 8.0 $DEFAULT: 2.0 $DESCRIPTION: "combine"
  dt_recovery_mode_t recovery;        // $DEFAULT: DT_RECOVERY_MODE_OFF $DESCRIPTION: "rebuild"
  float solid_color;                  // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "inpaint a flat color"
} dt_iop_highlights_params_t;

typedef struct dt_iop_highlights_gui_data_t
{
  GtkWidget *clip;
  GtkWidget *mode;
  GtkWidget *noise_level;
  GtkWidget *iterations;
  GtkWidget *scales;
  GtkWidget *solid_color;
  GtkWidget *candidating;
  GtkWidget *combine;
  GtkWidget *recovery;
  GtkWidget *strength;
  gboolean check_clipping;
} dt_iop_highlights_gui_data_t;

typedef struct dt_highlights_input_t
{
  dt_aligned_pixel_t clips, correction;
  dt_iop_roi_t domain;
  dt_iop_highlights_mode_t mode;
  uint32_t filters, xtrans[3];
  float clip;
} dt_highlights_input_t;

typedef struct dt_iop_highlights_data_t
{
  dt_iop_highlights_params_t params;
  dt_highlights_input_t input;
  gboolean clipped;
} dt_iop_highlights_data_t;

const char *name()
{
  return _("highlight reconstruction");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("avoid magenta highlights and try to recover highlights colors"),
                                      _("corrective"),
                                      _("linear, raw, scene-referred"),
                                      _("reconstruction, raw"),
                                      _("linear, raw, scene-referred"));
}

int default_group()
{
  return IOP_GROUP_BASIC | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_WRITE_RASTER;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  // This module might possible work in RAW or RGB (e.g. for TIFF files) color space
  // depending on the input but will not change it.
  return (pipe && !dt_image_is_raw(&pipe->image)) ? IOP_CS_RGB : IOP_CS_RAW;
}

void output_format(dt_iop_module_t *self,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece,
                   dt_iop_buffer_dsc_t *dsc)
{
  default_output_format(self, pipe, piece, dsc);
  const dt_iop_highlights_data_t *const data = piece->data;
  const dt_iop_highlights_mode_t mode = data->params.mode;
  if(piece->plan.display == DT_HIGHLIGHTS_MASK_CLIPPED) return;

  // opposed, segmentation and guided laplacians preserve scene-referred levels
  if(mode == DT_IOP_HIGHLIGHTS_CLIP
     || (dsc->filters && (mode == DT_IOP_HIGHLIGHTS_LCH || mode == DT_IOP_HIGHLIGHTS_INPAINT)))
  {
    const float level = dsc->filters ? max3f(dsc->processed_maximum) : min3f(dsc->processed_maximum);
    for_three_channels(c) dsc->processed_maximum[c] = fmaxf(1.f, level);
  }
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_highlights_params_v4_t
  {
    // params of v1
    dt_iop_highlights_mode_t mode;
    float blendL;
    float blendC;
    float strength;
    // params of v2
    float clip;
    // params of v3
    float noise_level;
    int iterations;
    dt_atrous_wavelets_scales_t scales;
    float candidating;
    float combine;
    dt_recovery_mode_t recovery;
    // params of v4
    float solid_color;
  } dt_iop_highlights_params_v4_t;

  typedef struct dt_iop_highlights_params_v5_t
  {
    dt_iop_highlights_mode_t mode;
    float strength;
    float clip;
    float noise_level;
    int iterations;
    dt_atrous_wavelets_scales_t scales;
    float candidating;
    float combine;
    dt_recovery_mode_t recovery;
    float solid_color;
  } dt_iop_highlights_params_v5_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_highlights_params_v1_t
    {
      dt_iop_highlights_mode_t mode;
      float blendL, blendC, blendh;
    } dt_iop_highlights_params_v1_t;

    const dt_iop_highlights_params_v1_t *o = (dt_iop_highlights_params_v1_t *)old_params;
    dt_iop_highlights_params_v4_t *n = malloc(sizeof(dt_iop_highlights_params_v4_t));
    memcpy(n, o, sizeof(dt_iop_highlights_params_v1_t));

    n->clip = 1.0f;
    n->noise_level = 0.0f;
    n->candidating = 0.4f;
    n->combine = 2.f;
    n->recovery = DT_RECOVERY_MODE_OFF;
    n->iterations = 1;
    n->scales = 5;
    n->solid_color = 0.f;
    n->strength = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_highlights_params_v4_t);
    *new_version = 4;
    return 0;
  }
  if(old_version == 2)
  {
    typedef struct dt_iop_highlights_params_v2_t
    {
      dt_iop_highlights_mode_t mode;
      float blendL, blendC, blendh;
      float clip;
    } dt_iop_highlights_params_v2_t;

    const dt_iop_highlights_params_v2_t *o = (dt_iop_highlights_params_v2_t *)old_params;
    dt_iop_highlights_params_v4_t *n = malloc(sizeof(dt_iop_highlights_params_v4_t));
    memcpy(n, o, sizeof(dt_iop_highlights_params_v2_t));

    n->noise_level = 0.0f;
    n->candidating = 0.4f;
    n->combine = 2.f;
    n->recovery = DT_RECOVERY_MODE_OFF;
    n->iterations = 1;
    n->scales = 5;
    n->solid_color = 0.f;
    n->strength = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_highlights_params_v4_t);
    *new_version = 4;
    return 0;
  }
  if(old_version == 3)
  {
    typedef struct dt_iop_highlights_params_v3_t
    {
      dt_iop_highlights_mode_t mode;
      float blendL, blendC, blendh;
      float strength;
      float noise_level;
      int iterations;
      dt_atrous_wavelets_scales_t scales;
      float candidating;
      float combine;
      dt_recovery_mode_t recovery;
    } dt_iop_highlights_params_v3_t;

    const dt_iop_highlights_params_v3_t *o = (dt_iop_highlights_params_v3_t *)old_params;
    dt_iop_highlights_params_v4_t *n = malloc(sizeof(dt_iop_highlights_params_v4_t));
    memcpy(n, o, sizeof(dt_iop_highlights_params_v3_t));

    n->solid_color = 0.f;
    n->strength = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_highlights_params_v4_t);
    *new_version = 4;
    return 0;
  }
  if(old_version == 4)
  {
    const dt_iop_highlights_params_v4_t *o = (dt_iop_highlights_params_v4_t *)old_params;
    dt_iop_highlights_params_v5_t *n = malloc(sizeof(dt_iop_highlights_params_v5_t));

    n->mode = o->mode;
    n->strength = o->strength;
    n->clip = o->clip;
    n->noise_level = o->noise_level;
    n->iterations = o->iterations;
    n->scales = o->scales;
    n->candidating = o->candidating;
    n->combine = o->combine;
    n->recovery = o->recovery;
    n->solid_color = o->solid_color;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_highlights_params_v5_t);
    *new_version = 5;
    return 0;
  }

  return 1;
}

#include "hlreconstruct/segmentation.c"
#include "hlreconstruct/segbased.c"

void distort_mask(dt_iop_module_t *self,
                  dt_dev_pixelpipe_iop_t *piece,
                  const float *const in,
                  float *const out,
                  const dt_iop_roi_t *const roi_in,
                  const dt_iop_roi_t *const roi_out)
{
  dt_halide_buffer_t src, dst;
  dt_halide_bind_channels(&src, roi_in, (void *)in, 1);
  dt_halide_bind_channels(&dst, roi_out, out, 1);
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  const dt_iop_roi_t grid = { .scale = roi_out->scale };
  piece->process_failed = (roi_out->scale == roi_in->scale
    ? call.backend->copy_window(call.input, 0, 0, call.output)
    : dt_interpolation_resample_halide(piece->pipe->warp_filter, &call, &(dt_iop_roi_t){ .scale = 1.f }, &grid)) != 0;
}

void modify_roi_out(dt_iop_module_t *self,
                    dt_dev_pixelpipe_iop_t *piece,
                    dt_iop_roi_t *roi_out,
                    const dt_iop_roi_t *const roi_in)
{
  *roi_out = *roi_in;
  // it can never hurt to make sure
  roi_out->x = MAX(0, roi_in->x);
  roi_out->y = MAX(0, roi_in->y);
}

static int _laplacian_scales(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  const dt_iop_highlights_data_t *const d = piece->data;
  const float zoom = fmaxf(DS_FACTOR * piece->iscale / scale, 1.f);
  return CLAMP((int)ceilf(log2f((1 << d->params.scales) / zoom)), 1, MAX_NUM_SCALES);
}

static dt_iop_roi_t _reduced_grid(const dt_iop_roi_t *domain)
{
  return (dt_iop_roi_t){ .width = MAX(1, domain->width / DS_FACTOR),
                         .height = MAX(1, domain->height / DS_FACTOR) };
}

static int _laplacian_radius(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  const dt_iop_highlights_data_t *const d = piece->data;
  const dt_iop_roi_t *const domain = &piece->plan.domain;
  const dt_iop_roi_t small = _reduced_grid(domain);
  const int stride = MAX((domain->width + small.width - 1) / small.width,
                         (domain->height + small.height - 1) / small.height);
  const int scales = _laplacian_scales(piece, scale);
  // both passes visit two spline taps per scale and one more neighbor at the coarsest scale
  const int support = 2 * ((1 << scales) - 1) + (1 << (scales - 1));
  // bilinear sampling in each direction, a 5x5 mask and the demosaic stencil
  return (2 * MAX(1, d->params.iterations) * support + 2) * stride + 3;
}

/* inpaint opposed and segmentation based algorithms want the whole image for proper calculation
   of chrominance correction and best candidates.
*/
void modify_roi_in(dt_iop_module_t *self,
                   dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *const roi_out,
                   dt_iop_roi_t *roi_in)
{
  *roi_in = *roi_out;

  const dt_iop_highlights_data_t *const data = piece->data;
  const dt_iop_highlights_params_t *const d = &data->params;
  const uint32_t filters = piece->pipe->image.buf_dsc.filters;
  if(d->mode == DT_IOP_HIGHLIGHTS_OPPOSED || d->mode == DT_IOP_HIGHLIGHTS_SEGMENTS
     || (!filters && d->mode != DT_IOP_HIGHLIGHTS_CLIP))
    *roi_in = (dt_iop_roi_t){ .width = piece->buf_in.width, .height = piece->buf_in.height, .scale = 1.f };
  else if(d->mode == DT_IOP_HIGHLIGHTS_LCH)
    *roi_in = dt_iop_window_input(piece, roi_out, filters == 9 ? 2 : 1);
  else if(d->mode == DT_IOP_HIGHLIGHTS_LAPLACIAN)
    *roi_in = dt_iop_window_input(piece, roi_out, _laplacian_radius(piece, roi_out->scale));
}

void tiling_callback(dt_iop_module_t *self,
                     dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in,
                     const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  const dt_iop_highlights_data_t *const data = piece->data;
  const dt_iop_highlights_params_t *const d = &data->params;
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  if(dt_iop_is_raster_mask_stored(piece, BLEND_RASTER_ID))
    tiling->factor += 2.f;

  if(d->mode == DT_IOP_HIGHLIGHTS_LAPLACIAN)
  {
    // two full-size RGBA values, two box-filter passes, and six reduced RGBA values
    tiling->factor += 4.f * (4.f + 6.f / (DS_FACTOR * DS_FACTOR));
    tiling->maxbuf = 4.f;
  }
  else if(d->mode == DT_IOP_HIGHLIGHTS_SEGMENTS)
  {
    // even if the algorithm can't tile we want to calculate memory for pixelpipe checks and a possible warning
    const int segments = roi_out->width * roi_out->height / 4000; // segments per mpix
    tiling->overhead = segments * 5 * 5 * sizeof(int); // segmentation stuff
    tiling->factor += 1.f;
  }
  else if(d->mode == DT_IOP_HIGHLIGHTS_OPPOSED)
    tiling->factor += roi_out->scale == roi_in->scale ? .5f : 1.5f;
  else if(d->mode == DT_IOP_HIGHLIGHTS_INPAINT)
    tiling->factor += 8.f;
  tiling->factor_cl = tiling->factor;
  tiling->maxbuf_cl = tiling->maxbuf;
}

#define SENSOR_ARGS(p) (p)->filters, (p)->xtrans[0], (p)->xtrans[1], (p)->xtrans[2]
#define RGB_ARGS(v) (v)[0], (v)[1], (v)[2]

static int _opposed(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_iop_highlights_data_t *const d = piece->data;
  const dt_highlights_input_t *const p = &d->input;
  const dt_halide_backend_t *const backend = call->backend;
  const dt_iop_roi_t point = { 0, 0, 1, 1, 1.f };
  dt_aligned_pixel_t result;
  dt_halide_buffer_t analysis;
  dt_halide_bind(&analysis, &point, result);

  const __typeof__(backend->highlights_analyze) analyze =
    p->filters ? backend->highlights_analyze : backend->highlights_analyze_linear;
  const __typeof__(backend->highlights_opposed) reconstruct =
    p->filters ? backend->highlights_opposed : backend->highlights_opposed_linear;
  int err = analyze(call->input, SENSOR_ARGS(p), RGB_ARGS(p->clips), RGB_ARGS(p->correction), &analysis.buffer);
  if(!err)
    err = reconstruct(call->input, SENSOR_ARGS(p), RGB_ARGS(p->clips), RGB_ARGS(p->correction),
                      &analysis.buffer, call->output);
  if(!err && piece->plan.readout)
  {
    err = halide_copy_to_host(NULL, &analysis.buffer);
    if(!err) d->clipped = result[3] != 0.f;
  }
  halide_device_free(NULL, &analysis.buffer);
  return err;
}

static int _record_clipping(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_highlights_data_t *const d = piece->data;
  dt_dev_pixelpipe_record_result(piece, &d->clipped, sizeof(d->clipped));
  return 0;
}

static int _raster(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  if(!dt_iop_is_raster_mask_stored(piece, BLEND_RASTER_ID))
  {
    dt_iop_piece_clear_raster(piece, NULL);
    return 0;
  }

  const dt_iop_highlights_data_t *const d = piece->data;
  const dt_highlights_input_t *const p = &d->input;
  const dt_iop_roi_t *const roi = &piece->processed_roi_out;
  const float *const levels = p->filters ? piece->dsc_in.processed_maximum : piece->plan.format.processed_maximum;
  float *const mask = dt_alloc_align_float((size_t)roi->width * roi->height);
  if(!mask) return halide_error_code_out_of_memory;
  dt_halide_buffer_t plane;
  dt_halide_bind_channels(&plane, roi, mask, 1);
  int err = call->backend->highlights_raster(call->output, SENSOR_ARGS(p), p->clip * levels[0],
                                             p->clip * levels[1], p->clip * levels[2], p->clip, &plane.buffer);
  if(!err) err = halide_copy_to_host(NULL, &plane.buffer);
  halide_device_free(NULL, &plane.buffer);
  if(err) dt_free_align(mask);
  else dt_iop_piece_set_raster(piece, mask, &piece->processed_roi_in, roi);
  return err;
}

static int _bilinear(const dt_halide_backend_t *backend, dt_halide_buffer_t *input,
                     const dt_iop_roi_t *from, dt_halide_buffer_t *output, const dt_iop_roi_t *to)
{
  return backend->highlights_bilinear(&input->buffer, from->x, from->y, from->width, from->height,
                                      to->x, to->y, to->width, to->height, &output->buffer);
}

static int _laplacian(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_highlights_data_t *const d = piece->data;
  const dt_highlights_input_t *const p = &d->input;
  const dt_halide_backend_t *const backend = call->backend;
  const halide_dimension_t *const in = call->input->dim;
  const dt_iop_roi_t full = { in[0].min, in[1].min, in[0].extent, in[1].extent, piece->processed_roi_in.scale };
  const dt_iop_roi_t *const domain = &p->domain;
  const dt_iop_roi_t grid = _reduced_grid(domain);
  const float sx = (float)grid.width / domain->width;
  const float sy = (float)grid.height / domain->height;
  const int left = (int)floorf((full.x - domain->x) * sx);
  const int top = (int)floorf((full.y - domain->y) * sy);
  const int right = (int)ceilf((full.x + full.width - domain->x) * sx);
  const int bottom = (int)ceilf((full.y + full.height - domain->y) * sy);
  const dt_iop_roi_t small = { left, top, MIN(right, grid.width) - left,
                               MIN(bottom, grid.height) - top, full.scale / DS_FACTOR };
  const int scales = _laplacian_scales(piece, full.scale);
  const int iterations = MAX(1, d->params.iterations);
  const float zoom = fmaxf(DS_FACTOR * piece->iscale / full.scale, 1.f);
  const float noise = d->params.noise_level / zoom;
  const float *const coeffs = piece->dsc_in.temperature.coeffs;
  const float *const wb = coeffs[0] != 0.f ? coeffs : (const float[]){ 1.f, 1.f, 1.f };
  float weight[MAX_NUM_SCALES];
  for(int s = 0; s < scales; ++s)
    weight[s] = 1.f / sqf(equivalent_sigma_at_step(B_SPLINE_SIGMA, s * DS_FACTOR));

  // the two accumulators alternate between scales, RGB and chroma, and iterations
  dt_halide_buffer_t *scratch[8] = { NULL };
  int err = halide_error_code_out_of_memory;
  for(int i = 0; i < 8; ++i)
  {
    scratch[i] = dt_halide_alloc(backend, i < 2 ? &full : &small);
    if(!scratch[i]) goto cleanup;
  }
  dt_halide_buffer_t *const rgb = scratch[0], *const coverage = scratch[1];
  dt_halide_buffer_t *const mask = scratch[2], *const high = scratch[3];
  dt_halide_buffer_t **const low = scratch + 4, **const sum = scratch + 6;
  err = backend->highlights_interpolate(call->input, p->filters, RGB_ARGS(p->clips), RGB_ARGS(wb),
                                        &rgb->buffer, &coverage->buffer);
  if(err) goto cleanup;
  err = _bilinear(backend, coverage, domain, mask, &grid);
  if(err) goto cleanup;
  err = _bilinear(backend, rgb, domain, sum[0], &grid);
  if(err) goto cleanup;

  int index = 0;
  for(int it = 0; it < iterations; ++it)
  {
    if(dt_dev_piece_shutdown(piece, iterations - it > 5))
    {
      err = halide_error_code_generic_error;
      goto cleanup;
    }
    for(int pass = 0; pass < 2; ++pass)
    {
      struct halide_buffer_t *current = &sum[index]->buffer;
      for(int s = 0; s < scales; ++s)
      {
        const int step = 1 << s;
        const gboolean last = s == scales - 1;
        struct halide_buffer_t *const blur = &low[s % 2]->buffer;
        struct halide_buffer_t *const previous = &sum[index]->buffer;
        struct halide_buffer_t *const next = &sum[1-index]->buffer;
        err = backend->diffuse_decompose(current, step, blur, &high->buffer);
        if(err) goto cleanup;
        if(pass == 0)
          err = backend->highlights_guide(&high->buffer, blur, &mask->buffer, previous, step, last,
                                          weight[s], noise, it == iterations - 1, next);
        else
          err = backend->highlights_heat(&high->buffer, blur, &mask->buffer, previous, step, last,
                                         1.f / B_SPLINE_TO_LAPLACIAN, d->params.solid_color, next);
        if(err) goto cleanup;
        current = blur;
        index = 1 - index;
      }
    }
  }
  err = _bilinear(backend, sum[index], &grid, rgb, domain);
  if(!err)
    err = backend->highlights_remosaic(call->input, &rgb->buffer, &coverage->buffer,
                                       p->filters, RGB_ARGS(wb), call->output);

cleanup:
  for(int i = 0; i < 8; ++i) dt_halide_free(scratch[i]);
  return err;
}

static int _reconstruct(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_highlights_data_t *const d = piece->data;
  const dt_highlights_input_t *const p = &d->input;
  const dt_halide_backend_t *const backend = call->backend;
  const gboolean visualize = piece->plan.display == DT_HIGHLIGHTS_MASK_CLIPPED;
  if(visualize || p->mode == DT_IOP_HIGHLIGHTS_CLIP)
    return backend->highlights_clip(call->input, SENSOR_ARGS(p), RGB_ARGS(p->clips), p->clips[3],
                                    visualize, call->output);

  if(p->mode == DT_IOP_HIGHLIGHTS_LAPLACIAN)
    return _laplacian(piece, call);
  if(p->mode == DT_IOP_HIGHLIGHTS_LCH)
    return (p->filters == 9 ? backend->highlights_lch_xtrans : backend->highlights_lch)
      (call->input, SENSOR_ARGS(p), p->clip, call->output);
  if(p->mode == DT_IOP_HIGHLIGHTS_INPAINT)
    return backend->highlights_inpaint(call->input, SENSOR_ARGS(p), RGB_ARGS(p->clips), call->output);
  return _opposed(piece, call);
}

#undef SENSOR_ARGS
#undef RGB_ARGS

static int _resample(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_roi_t sensor = { .scale = 1.f };
  const dt_iop_roi_t grid = { .scale = piece->processed_roi_out.scale };
  return dt_interpolation_resample_halide(piece->pipe->scale_filter, call, &sensor, &grid);
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_highlights_data_t *const d = piece->data;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const gboolean scaled = !d->input.filters && piece->processed_roi_out.scale != in->scale;
  if(piece->pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU)
    return scaled ? _resample(piece, call) : call->backend->copy_window(call->input, 0, 0, call->output);

  if(piece->plan.display != DT_HIGHLIGHTS_MASK_OFF)
    piece->pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;

  int err;
  if(scaled)
  {
    dt_halide_buffer_t *const image = dt_halide_alloc(call->backend, in);
    if(!image) return halide_error_code_out_of_memory;
    const dt_halide_call_t reconstruct = { call->backend, call->input, &image->buffer };
    const dt_halide_call_t resample = { call->backend, &image->buffer, call->output };
    err = _reconstruct(piece, &reconstruct);
    if(!err) err = _resample(piece, &resample);
    dt_halide_free(image);
  }
  else
    err = _reconstruct(piece, call);
  if(err) return err;
  if(piece->plan.display == DT_HIGHLIGHTS_MASK_CLIPPED)
  {
    dt_iop_piece_clear_raster(piece, NULL);
    return 0;
  }
  return _raster(piece, call);
}

void process(dt_iop_module_t *self,
             dt_dev_pixelpipe_iop_t *piece,
             const void *const ivoid,
             void *const ovoid,
             const dt_iop_roi_t *const roi_in,
             const dt_iop_roi_t *const roi_out)
{
  if(piece->process_halide)
  {
    dt_iop_process_halide_cpu(self, piece, ivoid, ovoid, roi_in, roi_out);
    return;
  }

  const dt_iop_highlights_data_t *const d = piece->data;
  const dt_halide_backend_t *const cpu = dt_halide_backend(NULL);
  dt_halide_buffer_t src, dst;
  dt_halide_bind_channels(&src, roi_in, (void *)ivoid, 1);
  dt_halide_bind_channels(&dst, roi_out, ovoid, 1);
  const dt_halide_call_t call = { cpu, &src.buffer, &dst.buffer };
  if(piece->pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU)
  {
    piece->process_failed = cpu->copy_window(call.input, 0, 0, call.output) != 0;
    return;
  }
  if(piece->plan.display != DT_HIGHLIGHTS_MASK_OFF)
    piece->pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;

  // flood fill consumes the reconstructed sensor before cropping and may leave it unchanged
  dt_halide_buffer_t *const sensor = dt_halide_alloc_channels(cpu, roi_in, 1);
  if(!sensor)
  {
    piece->process_failed = TRUE;
    return;
  }
  const dt_halide_call_t reconstruct = { cpu, &src.buffer, &sensor->buffer };
  piece->process_failed = _opposed(piece, &reconstruct)
                          || cpu->copy_window(&sensor->buffer, 0, 0, &dst.buffer);
  if(!piece->process_failed)
    _process_segmentation(piece, ivoid, ovoid, roi_in, roi_out, &d->params, piece->plan.display, sensor->storage);
  dt_halide_free(sensor);
  if(!piece->process_failed) piece->process_failed = _raster(piece, &call) != 0;
}

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_highlights_data_t *const d = piece->data;
  dt_highlights_input_t *const p = &d->input;
  const dt_dev_wb_t *const wb = &piece->pipe->wb;
  const gboolean late = dt_dev_wb_late_correction(wb, input);
  const gboolean visualize = piece->plan.display == DT_HIGHLIGHTS_MASK_CLIPPED;
  *p = (dt_highlights_input_t){ .mode = d->params.mode, .filters = input->filters };
  if(p->mode == DT_IOP_HIGHLIGHTS_SEGMENTS && dt_pipe_is_fast(piece->pipe))
    p->mode = DT_IOP_HIGHLIGHTS_OPPOSED;
  p->clip = d->params.clip * highlights_clip_magics[visualize ? d->params.mode : p->mode];
  if(!p->filters && p->mode != DT_IOP_HIGHLIGHTS_CLIP) p->mode = DT_IOP_HIGHLIGHTS_OPPOSED;
  if(p->filters == 9)
    for(int y = 0; y < 6; ++y)
      for(int x = 0; x < 6; ++x)
        p->xtrans[y/2] |= (uint32_t)input->xtrans[y][x] << (2 * (6 * (y & 1) + x));

  dt_dev_wb_get_rgb_correction(wb, late, p->correction);
  for_three_channels(c)
  {
    const float coefficient = input->temperature.coeffs[c];
    if(visualize)
      p->clips[c] = p->clip * (coefficient > 0.f ? coefficient : 1.f);
    else if(p->mode == DT_IOP_HIGHLIGHTS_CLIP)
      p->clips[c] = p->clip * (p->filters && late ? wb->coeffs[c] / wb->D65coeffs[c] : 1.f);
    else if(p->mode == DT_IOP_HIGHLIGHTS_OPPOSED || p->mode == DT_IOP_HIGHLIGHTS_SEGMENTS)
      p->clips[c] = p->clip * (input->temperature.enabled ? coefficient : 1.f);
    else
      p->clips[c] = p->clip * input->processed_maximum[c];
  }
  p->clips[3] = visualize ? p->clips[GREEN] : p->clip;
  if(p->mode == DT_IOP_HIGHLIGHTS_LAPLACIAN) p->domain = piece->plan.domain;
  if(!visualize && p->mode == DT_IOP_HIGHLIGHTS_SEGMENTS)
    piece->process_halide = NULL;
  else if(!piece->process_halide)
    piece->process_halide = piece->module->process_halide;
}

void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *p1,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_highlights_data_t *const data = piece->data;
  dt_iop_highlights_params_t *const d = &data->params;
  *d = *(const dt_iop_highlights_params_t *)p1;

  const dt_image_t *img = &piece->pipe->image;
  const uint32_t filters = img->buf_dsc.filters;
  const gboolean rawprep = dt_image_is_rawprepare_supported(img);
  const gboolean linear = filters == 0;
  const gboolean is_4bayer = img->flags & DT_IMAGE_4BAYER;

  // for non-raws always use clip; an unknown stored mode would index
  // highlights_clip_magics[] out of bounds, and processing treats it as clip anyway
  if(!rawprep || is_4bayer || (unsigned)d->mode > DT_IOP_HIGHLIGHTS_OPPOSED)
    d->mode = DT_IOP_HIGHLIGHTS_CLIP;

  const gboolean opposed = d->mode == DT_IOP_HIGHLIGHTS_OPPOSED;
  piece->readout_source = opposed && !linear ? DT_DEV_READOUT_FULL_IMAGE : DT_DEV_READOUT_NONE;
  if(d->mode == DT_IOP_HIGHLIGHTS_INPAINT && !linear)
    piece->region = DT_DEV_REGION_WHOLE;
  else if(d->mode != DT_IOP_HIGHLIGHTS_CLIP)
    piece->region = DT_DEV_REGION_WINDOW;
  else
    piece->region = DT_DEV_REGION_EXACT;
  if(opposed || d->mode == DT_IOP_HIGHLIGHTS_SEGMENTS || (linear && d->mode != DT_IOP_HIGHLIGHTS_CLIP))
    piece->process_tiling_ready = FALSE;
}

static void _ui_pipe_done(gpointer instance, dt_iop_module_t *self)
{
  dt_iop_highlights_gui_data_t *const g = self->gui_data;
  dt_develop_t *const dev = self->dev;
  gboolean clipped;
  if(!g->check_clipping || !self->enabled
     || !dt_dev_pixelpipe_read_result(self, &clipped, sizeof(clipped))) return;

  g->check_clipping = FALSE;
  if(clipped || dev->altered_at_load) return;
  DT_TRY_GUI_UPDATE();
  self->enabled = FALSE;
  dt_iop_gui_set_enable_button(self);
  DT_LEAVE_GUI_UPDATE();
  dt_dev_add_history_item(dev, self, FALSE);
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_highlights_data_t *const d = dt_calloc1_align_type(dt_iop_highlights_data_t);
  piece->data = d;
  piece->resolve = _resolve;
  piece->resolved = &d->input;
  piece->resolved_size = sizeof(d->input);
  piece->record_readout = _record_clipping;
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_free_align(piece->data);
  piece->data = NULL;
}

static void _set_display(dt_iop_module_t *self, const dt_highlights_mask_t display)
{
  const dt_iop_highlights_gui_data_t *const g = self->gui_data;
  dt_iop_request_operation_display(self, display);
  dt_bauhaus_widget_set_quad_active(g->clip, display == DT_HIGHLIGHTS_MASK_CLIPPED);
  dt_bauhaus_widget_set_quad_active(g->candidating, display == DT_HIGHLIGHTS_MASK_CANDIDATING);
  dt_bauhaus_widget_set_quad_active(g->combine, display == DT_HIGHLIGHTS_MASK_COMBINE);
  dt_bauhaus_widget_set_quad_active(g->strength, display == DT_HIGHLIGHTS_MASK_STRENGTH);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_highlights_gui_data_t *g = self->gui_data;
  dt_iop_highlights_params_t *p = self->params;

  const dt_image_t *img = &self->dev->image_storage;
  const uint32_t filters = img->buf_dsc.filters;
  const gboolean bayer = (filters != 0) && (filters != 9u);
  const gboolean rawprep = dt_image_is_rawprepare_supported(img);
  const gboolean is_4bayer = img->flags & DT_IMAGE_4BAYER;

  /* Sanitize mode if wrongfully
   - copied as part of the history of another pic or by preset / style or
   - by old edits that allowed opposed for non-raws
  */
  if(!rawprep || is_4bayer)
  {
    p->mode = DT_IOP_HIGHLIGHTS_CLIP;
    dt_bauhaus_combobox_set_from_value(g->mode, p->mode);
    // not reported visually as so common and not relevant
  }

  if((!bayer && (p->mode == DT_IOP_HIGHLIGHTS_LAPLACIAN))
    || ((filters == 0) && (p->mode == DT_IOP_HIGHLIGHTS_LCH
        || p->mode == DT_IOP_HIGHLIGHTS_INPAINT
        || p->mode == DT_IOP_HIGHLIGHTS_SEGMENTS)))
  {
    p->mode = DT_IOP_HIGHLIGHTS_OPPOSED;
    dt_bauhaus_combobox_set_from_value(g->mode, p->mode);
    dt_control_log(_("highlights: mode not available for this type of image. falling back to inpaint opposed."));
  }

  const gboolean use_laplacian = bayer && p->mode == DT_IOP_HIGHLIGHTS_LAPLACIAN;
  const gboolean use_segmentation = p->mode == DT_IOP_HIGHLIGHTS_SEGMENTS;
  const gboolean use_recovery = use_segmentation && (p->recovery != DT_RECOVERY_MODE_OFF);

  gtk_widget_set_visible(g->noise_level, use_laplacian || use_recovery);
  gtk_widget_set_visible(g->iterations, use_laplacian);
  gtk_widget_set_visible(g->scales, use_laplacian);
  gtk_widget_set_visible(g->solid_color, use_laplacian);

  gtk_widget_set_visible(g->candidating, use_segmentation);
  gtk_widget_set_visible(g->combine, use_segmentation);
  gtk_widget_set_visible(g->recovery, use_segmentation);
  gtk_widget_set_visible(g->strength, use_recovery);
  dt_bauhaus_widget_set_quad_visibility(g->strength, use_recovery);

  if(w == g->mode || (!use_recovery && self->request_operation_display == DT_HIGHLIGHTS_MASK_STRENGTH))
    _set_display(self, DT_HIGHLIGHTS_MASK_OFF);
}

void gui_update(dt_iop_module_t *self)
{
  const dt_image_t *img = &self->dev->image_storage;
  const gboolean monochrome = dt_image_is_monochrome(img);
  // enable this per default if raw or sraw if not real monochrome
  self->default_enabled = dt_image_is_rawprepare_supported(img) && !monochrome;
  self->hide_enable_button = monochrome;
  gtk_stack_set_visible_child_name(GTK_STACK(self->widget), !monochrome ? "default" : "notapplicable");
  _set_display(self, DT_HIGHLIGHTS_MASK_OFF);

  gui_changed(self, NULL, NULL);
}

void reload_defaults(dt_iop_module_t *self)
{
  // we might be called from presets update infrastructure => there is no image
  if(!self->dev || !dt_is_valid_imgid(self->dev->image_storage.id)) return;

  const dt_image_t *img = &self->dev->image_storage;
  const gboolean monochrome = dt_image_is_monochrome(img);
  const gboolean is_4bayer = img->flags & DT_IMAGE_4BAYER;
  const uint32_t filters = img->buf_dsc.filters;
  const gboolean rawprep = dt_image_is_rawprepare_supported(img);
  const gboolean sraw = rawprep && (filters == 0);
  const gboolean xtrans = rawprep && (filters == 9u);

  // enable this per default if raw or sraw if not real monochrome
  self->default_enabled = rawprep && !monochrome;
  self->hide_enable_button = monochrome;

  if(self->widget)
    gtk_stack_set_visible_child_name(GTK_STACK(self->widget), !monochrome ? "default" : "notapplicable");

  dt_iop_highlights_params_t *d = self->default_params;
  dt_iop_highlights_gui_data_t *g = self->gui_data;
  if(self->dev->gui_attached && g)
  {
    // rebuild the complete menu depending on sensor type and possibly active but obsolete mode
    dt_bauhaus_combobox_clear(g->mode);

    dt_introspection_type_enum_tuple_t *values = self->so->get_f("mode")->Enum.values;

    if(!rawprep || is_4bayer)
    {
      dt_bauhaus_combobox_add_introspection(g->mode, NULL, values, DT_IOP_HIGHLIGHTS_CLIP,
                                                                   DT_IOP_HIGHLIGHTS_OPPOSED);
      // As we only have clip available we remove all other options
      for(int i = 0; i < 6; i++) dt_bauhaus_combobox_remove_at(g->mode, 1);
    }
    else if(sraw)
    {
      dt_bauhaus_combobox_add_introspection(g->mode, NULL, values, DT_IOP_HIGHLIGHTS_OPPOSED,
                                                                   DT_IOP_HIGHLIGHTS_OPPOSED);
      dt_bauhaus_combobox_add_introspection(g->mode, NULL, values, DT_IOP_HIGHLIGHTS_CLIP,
                                                                   DT_IOP_HIGHLIGHTS_CLIP);
    }
    else
    {
      dt_bauhaus_combobox_add_introspection(g->mode, NULL, values, DT_IOP_HIGHLIGHTS_OPPOSED,
                                                                   xtrans
                                                                   ? DT_IOP_HIGHLIGHTS_SEGMENTS
                                                                   : DT_IOP_HIGHLIGHTS_LAPLACIAN);
    }

    g->check_clipping = TRUE;
    _set_display(self, DT_HIGHLIGHTS_MASK_OFF);
  }
  d->clip = MIN(d->clip, img->linear_response_limit);
  d->mode = rawprep && !is_4bayer ? DT_IOP_HIGHLIGHTS_OPPOSED : DT_IOP_HIGHLIGHTS_CLIP;
}

static void _quad_callback(GtkWidget *quad, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_request_focus(self);
  const dt_iop_highlights_gui_data_t *const g = self->gui_data;
  _set_display(self, !dt_bauhaus_widget_get_quad_active(quad) ? DT_HIGHLIGHTS_MASK_OFF
                     : quad == g->clip ? DT_HIGHLIGHTS_MASK_CLIPPED
                     : quad == g->combine ? DT_HIGHLIGHTS_MASK_COMBINE
                     : quad == g->strength ? DT_HIGHLIGHTS_MASK_STRENGTH
                     : DT_HIGHLIGHTS_MASK_CANDIDATING);
}

void gui_focus(dt_iop_module_t *self, gboolean in)
{
  if(!in) _set_display(self, DT_HIGHLIGHTS_MASK_OFF);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_highlights_gui_data_t *g = IOP_GUI_ALLOC(highlights);
  GtkWidget *box_raw = self->widget = dt_gui_vbox();
  g->check_clipping = TRUE;
  g->mode = dt_bauhaus_combobox_from_params(self, "mode");
  gtk_widget_set_tooltip_text(g->mode, _("highlight reconstruction method"));

  g->clip = dt_bauhaus_slider_from_params(self, "clip");
  dt_bauhaus_slider_set_digits(g->clip, 3);
  gtk_widget_set_tooltip_text(g->clip,
                              _("manually adjust the clipping threshold mostly used against magenta highlights.\n"
                                "you might use this for tuning 'laplacian', 'inpaint opposed' or 'segmentation' modes,\n"
                                "especially if camera white point is incorrect."));
  dt_bauhaus_widget_set_quad(g->clip, self, dtgtk_cairo_paint_showmask, TRUE, _quad_callback,
    _("visualize clipped highlights in a false color representation.\n"
      "the effective clipping level also depends on the reconstruction method."));

  g->combine = dt_bauhaus_slider_from_params(self, "combine");
  dt_bauhaus_slider_set_digits(g->combine, 0);
  gtk_widget_set_tooltip_text(g->combine, _("combine closely related clipped segments by morphological operations.\n"
                                            "this often leads to improved color reconstruction for tiny segments before dark background."));
  dt_bauhaus_widget_set_quad(g->combine, self, dtgtk_cairo_paint_showmask, TRUE, _quad_callback,
    _("visualize the combined segments in a false color representation."));

  g->candidating = dt_bauhaus_slider_from_params(self, "candidating");
  gtk_widget_set_tooltip_text(g->candidating, _("select inpainting after segmentation analysis.\n"
                                                "increase to favor candidates found in segmentation analysis, decrease for opposed means inpainting."));
  dt_bauhaus_slider_set_format(g->candidating, "%");
  dt_bauhaus_slider_set_digits(g->candidating, 0);
  dt_bauhaus_widget_set_quad(g->candidating, self, dtgtk_cairo_paint_showmask, TRUE, _quad_callback,
    _("visualize segments that are considered to have a good candidate in a false color representation."));

  g->recovery = dt_bauhaus_combobox_from_params(self, "recovery");
  gtk_widget_set_tooltip_text(g->recovery, _("approximate lost data in regions with all photosites clipped, the effect depends on segment size and border gradients.\n"
                                             "choose a mode tuned for segment size or the generic mode that tries to find best settings for every segment.\n"
                                             "small means areas with a diameter less than 25 pixels, large is best for greater than 100.\n"
                                             "the flat modes ignore narrow unclipped structures (like powerlines) to keep highlights rebuilt and avoid gradients."));

  g->strength = dt_bauhaus_slider_from_params(self, "strength");
  gtk_widget_set_tooltip_text(g->strength, _("set strength of rebuilding in regions with all photosites clipped."));
  dt_bauhaus_slider_set_format(g->strength, "%");
  dt_bauhaus_slider_set_digits(g->strength, 0);
  dt_bauhaus_widget_set_quad(g->strength, self, dtgtk_cairo_paint_showmask, TRUE, _quad_callback,
    _("show the effect that is added to already reconstructed data."));

  g->noise_level = dt_bauhaus_slider_from_params(self, "noise_level");
  gtk_widget_set_tooltip_text(g->noise_level, _("add noise to visually blend the reconstructed areas\n"
                                                "into the rest of the noisy image. useful at high ISO."));

  g->iterations = dt_bauhaus_slider_from_params(self, "iterations");
  gtk_widget_set_tooltip_text(g->iterations, _("increase if magenta highlights don't get fully corrected\n"
                                               "each new iteration brings a performance penalty."));

  g->solid_color = dt_bauhaus_slider_from_params(self, "solid_color");
  dt_bauhaus_slider_set_format(g->solid_color, "%");
  gtk_widget_set_tooltip_text(g->solid_color, _("increase if magenta highlights don't get fully corrected.\n"
                                                "this may produce non-smooth boundaries between valid and clipped regions."));

  g->scales = dt_bauhaus_combobox_from_params(self, "scales");
  gtk_widget_set_tooltip_text(g->scales, _("increase to correct larger clipped areas.\n"
                                           "large values bring huge performance penalties"));

  GtkWidget *notapplicable = dt_ui_label_new(_("not applicable"));
  gtk_widget_set_tooltip_text(notapplicable, _("this module does not work with monochrome RAW files"));

  // start building top level widget
  self->widget = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(self->widget), FALSE);
  gtk_stack_add_named(GTK_STACK(self->widget), notapplicable, "notapplicable");
  gtk_stack_add_named(GTK_STACK(self->widget), box_raw, "default");

  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_UI_PIPE_FINISHED, _ui_pipe_done);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
