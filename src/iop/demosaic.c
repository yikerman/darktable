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

#include "bauhaus/bauhaus.h"
#include "common/colorspaces.h"
#include "common/darktable.h"
#include "common/dng_opcode.h"
#include "common/interpolation.h"
#include "common/image_cache.h"
#include "common/math.h"
#include "common/imagebuf.h"
#include "common/gaussian.h"
#include "control/conf.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/masks.h"
#include "develop/blend.h"
#include "common/colorspaces_inline_conversions.h"
#include "develop/tiling.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <glib.h>
#include <memory.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

DT_MODULE_INTROSPECTION(8, dt_iop_demosaic_params_t)

#define DT_DEMOSAIC_XTRANS 1024 // masks for non-Bayer demosaic ops
#define DT_DEMOSAIC_DUAL 2048   // masks for dual demosaicing methods

typedef enum dt_iop_demosaic_method_t
{
  // methods for Bayer images
  DT_IOP_DEMOSAIC_PPG = 0,   // $DESCRIPTION: "PPG"
  DT_IOP_DEMOSAIC_AMAZE = 1, // $DESCRIPTION: "AMaZE"
  DT_IOP_DEMOSAIC_VNG4 = 2,  // $DESCRIPTION: "VNG4"
  DT_IOP_DEMOSAIC_RCD = 5,   // $DESCRIPTION: "RCD"
  DT_IOP_DEMOSAIC_LMMSE = 6, // $DESCRIPTION: "LMMSE"
  DT_IOP_DEMOSAIC_RCD_DUAL = DT_DEMOSAIC_DUAL | DT_IOP_DEMOSAIC_RCD, // $DESCRIPTION: "RCD (dual)"
  DT_IOP_DEMOSAIC_AMAZE_DUAL = DT_DEMOSAIC_DUAL | DT_IOP_DEMOSAIC_AMAZE, // $DESCRIPTION: "AMaZE (dual)""
  DT_IOP_DEMOSAIC_PASSTHROUGH_MONOCHROME = 3, // $DESCRIPTION: "passthrough (monochrome)"
  DT_IOP_DEMOSAIC_PASSTHROUGH_COLOR = 4, // $DESCRIPTION: "photosite color (debug)"
  // methods for x-trans images
  DT_IOP_DEMOSAIC_VNG = DT_DEMOSAIC_XTRANS | 0,           // $DESCRIPTION: "VNG"
  DT_IOP_DEMOSAIC_MARKESTEIJN = DT_DEMOSAIC_XTRANS | 1,   // $DESCRIPTION: "Markesteijn 1-pass"
  DT_IOP_DEMOSAIC_MARKESTEIJN_3 = DT_DEMOSAIC_XTRANS | 2, // $DESCRIPTION: "Markesteijn 3-pass"
  DT_IOP_DEMOSAIC_FDC = DT_DEMOSAIC_XTRANS | 4,           // $DESCRIPTION: "frequency domain chroma"
  DT_IOP_DEMOSAIC_MARKEST3_DUAL = DT_DEMOSAIC_DUAL | DT_IOP_DEMOSAIC_MARKESTEIJN_3, // $DESCRIPTION: "Markesteijn 3-pass (dual)"
  DT_IOP_DEMOSAIC_PASSTHR_MONOX = DT_DEMOSAIC_XTRANS | 3, // $DESCRIPTION: "passthrough (monochrome)"
  DT_IOP_DEMOSAIC_PASSTHR_COLORX = DT_DEMOSAIC_XTRANS | 5, // $DESCRIPTION: "photosite color (debug)"
  // dummy for true monochromes
  DT_IOP_DEMOSAIC_MONO = 7,                                // $DESCRIPTION: "Monochrome"
} dt_iop_demosaic_method_t;

typedef enum dt_iop_demosaic_greeneq_t
{
  DT_IOP_GREEN_EQ_NO = 0,    // $DESCRIPTION: "disabled"
  DT_IOP_GREEN_EQ_LOCAL = 1, // $DESCRIPTION: "local average"
  DT_IOP_GREEN_EQ_FULL = 2,  // $DESCRIPTION: "full average"
  DT_IOP_GREEN_EQ_BOTH = 3   // $DESCRIPTION: "full and local average"
} dt_iop_demosaic_greeneq_t;

typedef enum dt_iop_demosaic_smooth_t
{
  DT_DEMOSAIC_SMOOTH_OFF = 0, // $DESCRIPTION: "disabled"
  DT_DEMOSAIC_SMOOTH_1 = 1,   // $DESCRIPTION: "once"
  DT_DEMOSAIC_SMOOTH_2 = 2,   // $DESCRIPTION: "twice"
  DT_DEMOSAIC_SMOOTH_3 = 3,   // $DESCRIPTION: "three times"
  DT_DEMOSAIC_SMOOTH_4 = 4,   // $DESCRIPTION: "four times"
  DT_DEMOSAIC_SMOOTH_5 = 5,   // $DESCRIPTION: "five times"
} dt_iop_demosaic_smooth_t;

typedef enum dt_iop_demosaic_lmmse_t
{
  DT_LMMSE_REFINE_0 = 0,   // $DESCRIPTION: "basic"
  DT_LMMSE_REFINE_1 = 1,   // $DESCRIPTION: "median"
  DT_LMMSE_REFINE_2 = 2,   // $DESCRIPTION: "3x median"
  DT_LMMSE_REFINE_3 = 3,   // $DESCRIPTION: "refine & medians"
  DT_LMMSE_REFINE_4 = 4,   // $DESCRIPTION: "2x refine + medians"
} dt_iop_demosaic_lmmse_t;

typedef struct dt_iop_demosaic_params_t
{
  dt_iop_demosaic_greeneq_t green_eq;           // $DEFAULT: DT_IOP_GREEN_EQ_NO $DESCRIPTION: "match greens"
  float median_thrs;                            // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "edge threshold"
  dt_iop_demosaic_smooth_t color_smoothing;     // $DEFAULT: DT_DEMOSAIC_SMOOTH_OFF $DESCRIPTION: "color smoothing"

  /** Note that the default DT_IOP_DEMOSAIC_RCD is safe for all sensors as it falls back to
      DT_IOP_DEMOSAIC_MARKESTEIJN on xtrans and DT_IOP_DEMOSAIC_MONO on true monochromes
  */
  dt_iop_demosaic_method_t demosaicing_method;  // $DEFAULT: DT_IOP_DEMOSAIC_RCD $DESCRIPTION: "method"
  dt_iop_demosaic_lmmse_t lmmse_refine;         // $DEFAULT: DT_LMMSE_REFINE_1 $DESCRIPTION: "LMMSE refine"
  float dual_thrs;                              // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.2 $DESCRIPTION: "dual threshold"

  // allmost all tested sensor/lens combination have a radius of at least 0.5 so let's use that as default.
  float cs_radius;                              // $MIN: 0.0 $MAX: 1.5 $DEFAULT: 0.5 $DESCRIPTION: "radius"

  /** 0.4 as default is pretty much on the high side, it's corrected to a more realistic value
      based on ISO and sensor resolution.
      Those values are safe for almost all sensors so no artifacts because of high chroma noise are introduced.
  */
  float cs_thrs;                                // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.4 $DESCRIPTION: "contrast sensitivity"

  // Currently we can't auto-calculate such border data
  float cs_boost;                               // $MIN: 0.0 $MAX: 1.5 $DEFAULT: 0.0 $DESCRIPTION: "corner boost"
  int cs_iter;                                  // $MIN: 1 $MAX: 25 $DEFAULT: 8 $DESCRIPTION: "iterations"
  float cs_center;                              // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "sharp center"
  gboolean cs_enabled;                          // $DEFAULT: FALSE $DESCRIPTION: "enabled"
  float moire_thrs;                             // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "moire threshold"
  float moire_mix;                              // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "moire mix"
  gboolean dng_gainmap;                         // $DEFAULT: TRUE $DESCRIPTION: "DNG GainMap"
} dt_iop_demosaic_params_t;

typedef enum dt_iop_demosaic_display_t
{
  DT_DEMOSAIC_DISPLAY_NONE,
  DT_DEMOSAIC_DISPLAY_DUAL,
  DT_DEMOSAIC_DISPLAY_CAPTURE,
  DT_DEMOSAIC_DISPLAY_RADIUS
} dt_iop_demosaic_display_t;

typedef struct dt_iop_demosaic_gui_data_t
{
  GtkWidget *median_thrs;
  GtkWidget *greeneq;
  GtkWidget *color_smoothing;
  GtkWidget *demosaic_method_bayer;
  GtkWidget *demosaic_method_xtrans;
  GtkWidget *demosaic_method_bayerfour;
  GtkWidget *demosaic_method_mono;
  GtkWidget *dual_thrs;
  GtkWidget *lmmse_refine;
  GtkWidget *cs_thrs;
  GtkWidget *cs_radius;
  GtkWidget *cs_boost;
  GtkWidget *cs_iter;
  GtkWidget *cs_center;
  GtkWidget *cs_enabled;
  dt_gui_collapsible_section_t capture;
  gboolean autotune_request;
} dt_iop_demosaic_gui_data_t;

typedef struct dt_iop_demosaic_global_data_t
{
  float *gauss_coeffs;
} dt_iop_demosaic_global_data_t;

typedef struct dt_capture_settings_t
{
  float radius;
  float threshold;
} dt_capture_settings_t;

typedef struct dt_iop_demosaic_data_t
{
  dt_iop_demosaic_greeneq_t green_eq;
  dt_iop_demosaic_smooth_t color_smoothing;
  uint32_t demosaicing_method;
  dt_iop_demosaic_lmmse_t lmmse_refine;
  float median_thrs;
  double CAM_to_RGB[3][4];
  float dual_thrs;
  struct
  {
    gboolean fullscale;
    int method;
    int origin_x, origin_y;
    uint32_t xtrans[3];
    int sgx, sgy;
    gboolean fdc_pure;
    gboolean sharpen;
    gboolean automatic;
    dt_capture_settings_t capture;
  } run;
  float cs_boost;
  int cs_iter;
  float cs_center;
  gboolean cs_enabled;
  gboolean dng_gainmap;
  const dt_dng_gain_map_t *gain_map;
} dt_iop_demosaic_data_t;

static gboolean _get_thumb_quality(const int width, const int height)
{
  // we check if we need ultra-high quality thumbnail for this size
  const dt_mipmap_size_t level = dt_mipmap_cache_get_matching_size(width, height);
  const char *min = dt_conf_get_string_const("plugins/lighttable/thumbnail_hq_min_level");
  const dt_mipmap_size_t min_s = dt_mipmap_cache_get_min_mip_from_pref(min);

  return (level >= min_s);
}

#include "iop/demosaicing/basics.c"
#include "iop/demosaicing/capture.c"
#include "iop/demosaicing/dual.c"

const char *name()
{
  return _("demosaic");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("reconstruct full RGB pixels from a sensor color filter array reading"),
                                      _("mandatory"),
                                      _("linear, raw, scene-referred"),
                                      _("linear, raw"),
                                      _("linear, RGB, scene-referred"));
}

int default_group()
{
  return IOP_GROUP_BASIC | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_FENCE | IOP_FLAGS_WRITE_DETAILS;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RAW;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_demosaic_params_v8_t
  {
    dt_iop_demosaic_greeneq_t green_eq;
    float median_thrs;
    dt_iop_demosaic_smooth_t color_smoothing;
    dt_iop_demosaic_method_t demosaicing_method;
    dt_iop_demosaic_lmmse_t lmmse_refine;
    float dual_thrs;
    float cs_radius;
    float cs_thrs;
    float cs_boost;
    int cs_iter;
    float cs_center;
    gboolean cs_enabled;
    float moire_thrs;
    float moire_mix;
    gboolean dng_gainmap;
  } dt_iop_demosaic_params_v8_t;

  typedef struct dt_iop_demosaic_params_v7_t
  {
    dt_iop_demosaic_greeneq_t green_eq;
    float median_thrs;
    dt_iop_demosaic_smooth_t color_smoothing;
    dt_iop_demosaic_method_t demosaicing_method;
    dt_iop_demosaic_lmmse_t lmmse_refine;
    float dual_thrs;
    float cs_radius;
    float cs_thrs;
    float cs_boost;
    int cs_iter;
    float cs_center;
    gboolean cs_enabled;
    float moire_thrs;
    float moire_mix;
  } dt_iop_demosaic_params_v7_t;

  typedef struct dt_iop_demosaic_params_v6_t
  {
    dt_iop_demosaic_greeneq_t green_eq;
    float median_thrs;
    dt_iop_demosaic_smooth_t color_smoothing;
    dt_iop_demosaic_method_t demosaicing_method;
    dt_iop_demosaic_lmmse_t lmmse_refine;
    float dual_thrs;
    float cs_radius;
    float cs_thrs;
    float cs_boost;
    int cs_iter;
    float cs_center;
    gboolean cs_enabled;
  } dt_iop_demosaic_params_v6_t;

  typedef struct dt_iop_demosaic_params_v5_t
  {
    dt_iop_demosaic_greeneq_t green_eq;
    float median_thrs;
    dt_iop_demosaic_smooth_t color_smoothing;
    dt_iop_demosaic_method_t demosaicing_method;
    dt_iop_demosaic_lmmse_t lmmse_refine;
    float dual_thrs;
    float cs_radius;
    float cs_thrs;
    float cs_boost;
    int cs_iter;
    float cs_center;
  } dt_iop_demosaic_params_v5_t;

  typedef struct dt_iop_demosaic_params_v4_t
  {
    dt_iop_demosaic_greeneq_t green_eq;
    float median_thrs;
    dt_iop_demosaic_smooth_t color_smoothing;
    dt_iop_demosaic_method_t demosaicing_method;
    dt_iop_demosaic_lmmse_t lmmse_refine;
    float dual_thrs;
  } dt_iop_demosaic_params_v4_t;

  if(old_version == 2)
  {
    typedef struct dt_iop_demosaic_params_v2_t
    {
      dt_iop_demosaic_greeneq_t green_eq;
      float median_thrs;
    } dt_iop_demosaic_params_v2_t;

    const dt_iop_demosaic_params_v2_t *o = (dt_iop_demosaic_params_v2_t *)old_params;
    dt_iop_demosaic_params_v4_t *n = malloc(sizeof(dt_iop_demosaic_params_v4_t));
    n->green_eq = o->green_eq;
    n->median_thrs = o->median_thrs;
    n->color_smoothing = DT_DEMOSAIC_SMOOTH_OFF;
    n->demosaicing_method = DT_IOP_DEMOSAIC_PPG;
    n->lmmse_refine = DT_LMMSE_REFINE_1;
    n->dual_thrs = 0.20f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_demosaic_params_v4_t);
    *new_version = 4;
    return 0;
  }

  if(old_version == 3)
  {
    typedef struct dt_iop_demosaic_params_v3_t
    {
      dt_iop_demosaic_greeneq_t green_eq;
      float median_thrs;
      uint32_t color_smoothing;
      dt_iop_demosaic_method_t demosaicing_method;
      dt_iop_demosaic_lmmse_t lmmse_refine;
    } dt_iop_demosaic_params_v3_t;

    const dt_iop_demosaic_params_v3_t *o = (dt_iop_demosaic_params_v3_t *)old_params;
    dt_iop_demosaic_params_v4_t *n = malloc(sizeof(dt_iop_demosaic_params_v4_t));
    memcpy(n, o, sizeof *o);
    n->dual_thrs = 0.20f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_demosaic_params_v4_t);
    *new_version = 4;
    return 0;
  }

  if(old_version == 4)
  {
    const dt_iop_demosaic_params_v4_t *o = (dt_iop_demosaic_params_v4_t *)old_params;
    dt_iop_demosaic_params_v5_t *n = malloc(sizeof(dt_iop_demosaic_params_v5_t));
    memcpy(n, o, sizeof *o);
    n->cs_radius = 0.0f;
    n->cs_thrs = 0.4f;
    n->cs_boost = 0.0f;
    n->cs_iter = 0;
    n->cs_center = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_demosaic_params_v5_t);
    *new_version = 5;
    return 0;
  }

  if(old_version == 5)
  {
    const dt_iop_demosaic_params_v5_t *o = (dt_iop_demosaic_params_v5_t *)old_params;
    dt_iop_demosaic_params_v6_t *n = malloc(sizeof(dt_iop_demosaic_params_v6_t));
    memcpy(n, o, sizeof *o);

    n->cs_iter = o->cs_iter > 0 ? o->cs_iter : 8;
    n->cs_enabled = o->cs_iter > 0;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_demosaic_params_v6_t);
    *new_version = 6;
   return 0;
  }

  if(old_version == 6)
  {
    const dt_iop_demosaic_params_v6_t *o = (dt_iop_demosaic_params_v6_t *)old_params;
    dt_iop_demosaic_params_v7_t *n = malloc(sizeof(dt_iop_demosaic_params_v7_t));
    memcpy(n, o, sizeof *o);

    n->moire_thrs = 0.0f;
    n->moire_mix = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_demosaic_params_v7_t);
    *new_version = 7;
   return 0;
  }

  if(old_version == 7)
  {
    const dt_iop_demosaic_params_v7_t *o = (dt_iop_demosaic_params_v7_t *)old_params;
    dt_iop_demosaic_params_v8_t *n = malloc(sizeof(dt_iop_demosaic_params_v8_t));
    memcpy(n, o, sizeof *o);

    /* An existing edit was developed without the OpcodeList3 GainMap, so leave
       it alone: switching it on here would silently change how every already
       processed file carrying one looks. New edits default to TRUE. */
    n->dng_gainmap = FALSE;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_demosaic_params_v8_t);
    *new_version = 8;
    return 0;
  }

  return 1;
}

dt_iop_colorspace_type_t input_colorspace(dt_iop_module_t *self,
                                          dt_dev_pixelpipe_t *pipe,
                                          dt_dev_pixelpipe_iop_t *piece)
{
  return dt_image_is_mono_sraw(&pipe->image) ? IOP_CS_RGB : IOP_CS_RAW;
}

dt_iop_colorspace_type_t output_colorspace(dt_iop_module_t *self,
                                           dt_dev_pixelpipe_t *pipe,
                                           dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

void output_format(dt_iop_module_t *self,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece,
                   dt_iop_buffer_dsc_t *dsc)
{
  default_output_format(self, pipe, piece, dsc);
  const dt_iop_demosaic_data_t *const d = piece->data;
  if((pipe->image.flags & DT_IMAGE_4BAYER) && d->demosaicing_method == DT_IOP_DEMOSAIC_VNG4)
    dt_colorspaces_cygm_to_rgb(dsc->processed_maximum, 1, d->CAM_to_RGB);
}

void distort_mask(dt_iop_module_t *self,
                  dt_dev_pixelpipe_iop_t *piece,
                  const float *const in,
                  float *const out,
                  const dt_iop_roi_t *const roi_in,
                  const dt_iop_roi_t *const roi_out)
{
  if(roi_out->scale != roi_in->scale)
  {
    const dt_interpolation_t *itor = piece->pipe->warp_filter;
    dt_interpolation_resample_roi_mask(itor, out, roi_out, in, roi_in);
  }
  else
    dt_iop_copy_image_roi(out, in, 1, roi_in, roi_out);
}

void modify_roi_out(dt_iop_module_t *self,
                    dt_dev_pixelpipe_iop_t *piece,
                    dt_iop_roi_t *roi_out,
                    const dt_iop_roi_t *const roi_in)
{
  *roi_out = *roi_in;
  roi_out->x = 0;
  roi_out->y = 0;
}

static gboolean _passthrough(const int method)
{
  return method == DT_IOP_DEMOSAIC_PASSTHROUGH_MONOCHROME || method == DT_IOP_DEMOSAIC_PASSTHROUGH_COLOR;
}

static gboolean _reconstruction_fits(const int method, const dt_iop_roi_t *roi)
{
  return method == DT_IOP_DEMOSAIC_MONO || _passthrough(method) || (roi->width >= 16 && roi->height >= 16);
}

static int _reconstruction_radius(const dt_iop_demosaic_data_t *d)
{
  switch(d->demosaicing_method & ~DT_DEMOSAIC_DUAL)
  {
    // red and blue reach four pixels into a mosaic whose outer three skip the median
    case DT_IOP_DEMOSAIC_PPG: return d->median_thrs > 0.f ? 7 : 4;
    case DT_IOP_DEMOSAIC_VNG:
    case DT_IOP_DEMOSAIC_VNG4: return 2;
    // RCD reaches three pixels beyond its seven-pixel diagonal estimate
    case DT_IOP_DEMOSAIC_RCD: return 10;
    case DT_IOP_DEMOSAIC_AMAZE: return 16;
    // LMMSE reaches 11 pixels plus three median passes and two three-step refinements
    case DT_IOP_DEMOSAIC_LMMSE: return 20;
    // Markesteijn uses VNG linear interpolation inside these margins
    case DT_IOP_DEMOSAIC_MARKESTEIJN: return 12;
    case DT_IOP_DEMOSAIC_FDC: return 13;
    case DT_IOP_DEMOSAIC_MARKESTEIJN_3: return 17;
    default: return 0;
  }
}

static gboolean _reconstruction_window(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *out)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  return out->scale == 1.f && !dt_pipe_is_thumb(piece->pipe)
      && _reconstruction_fits(d->demosaicing_method, &piece->plan.domain);
}

void modify_roi_in(dt_iop_module_t *self,
                   dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out,
                   dt_iop_roi_t *roi_in)
{
  if(_reconstruction_window(piece, roi_out))
  {
    const dt_iop_demosaic_data_t *const d = piece->data;
    const gboolean correct = !dt_pipe_is_fast(piece->pipe) && !dt_pipe_is_preview(piece->pipe);
    if(correct && ((d->green_eq & DT_IOP_GREEN_EQ_FULL) || d->cs_enabled))
    {
      *roi_in = piece->plan.domain;
      return;
    }
    const int radius = _reconstruction_radius(d) + (correct && d->green_eq == DT_IOP_GREEN_EQ_LOCAL ? 2 : 0);
    // dual uses one Scharr neighbor and a four-pixel blur after reconstruction
    const int blend = correct && (d->demosaicing_method & DT_DEMOSAIC_DUAL) ? 5 : 0;
    const int smooth = correct ? d->color_smoothing : 0;
    const int extra = blend + MAX(smooth, piece == piece->pipe->detail_source);
    if((d->demosaicing_method & ~DT_DEMOSAIC_DUAL) == DT_IOP_DEMOSAIC_AMAZE)
    {
      // AMaZE's directional scans depend on the whole block and its halo
      const int block = 128;
      dt_iop_roi_t window = dt_iop_window_input(piece, roi_out, extra);
      const int dx = (window.x - piece->plan.domain.x) % block;
      const int dy = (window.y - piece->plan.domain.y) % block;
      window.x -= dx;
      window.y -= dy;
      window.width = dt_round_size(window.width + dx, block);
      window.height = dt_round_size(window.height + dy, block);
      *roi_in = dt_iop_window_input(piece, &window, radius);
    }
    else
      *roi_in = dt_iop_window_input(piece, roi_out, radius + extra);
    return;
  }
  *roi_in = *roi_out;
  roi_in->x = MAX(0, roi_out->x / roi_out->scale);
  roi_in->y = MAX(0, roi_out->y / roi_out->scale);

  roi_in->width = MAX(8, roi_out->width / roi_out->scale);
  roi_in->height = MAX(8, roi_out->height / roi_out->scale);
  roi_in->scale = 1.0f;
}

static int _gain_map_halide(const dt_dev_pixelpipe_iop_t *piece,
                            const dt_dng_gain_map_t *gm,
                            const dt_halide_call_t *call,
                            const dt_iop_roi_t *roi)
{
  const dt_image_t *const image = &piece->pipe->image;
  const float x0 = (float)image->crop_x + roi->x / roi->scale;
  const float y0 = (float)image->crop_y + roi->y / roi->scale;
  const float step = 1.0f / roi->scale;
  dt_print_pipe(DT_DEBUG_PIPE, "dng gainmap", piece->pipe, piece->module, DT_DEVICE_NONE, roi, NULL,
                "OpcodeList3 %ux%u map, %u planes; raw origin=%.1f,%.1f step=%.3f",
                gm->map_points_h, gm->map_points_v, gm->map_planes, x0, y0, step);

  return dt_dng_gain_map_apply_halide(gm, image, call, x0, y0, step);
}

static void _apply_gain_map(dt_dev_pixelpipe_iop_t *piece,
                            const dt_dng_gain_map_t *gm,
                            float *buf,
                            const dt_iop_roi_t *roi)
{
  const dt_halide_backend_t *const cpu = dt_halide_backend("cpu");
  dt_halide_buffer_t input;
  dt_halide_bind(&input, roi, buf);
  dt_halide_buffer_t *const output = dt_halide_alloc(cpu, roi);
  if(output)
  {
    const dt_halide_call_t call = { cpu, &input.buffer, &output->buffer };
    if(!_gain_map_halide(piece, gm, &call, roi))
      dt_iop_image_copy_by_size(buf, (const float *)output->buffer.host, roi->width, roi->height, 4);
    else
      piece->process_failed = TRUE;
    dt_halide_free(output);
  }
  else
    piece->process_failed = TRUE;
}

static int _reconstruct(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                        const int method)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  const uint32_t filters = piece->dsc_in.filters;
  if(method == DT_IOP_DEMOSAIC_MONO)
    return call->backend->copy_window(call->input, 0, 0, call->output);
  if(method == DT_IOP_DEMOSAIC_PPG)
    return call->backend->demosaic_ppg(call->input, filters, d->median_thrs, call->output);
  if(method == DT_IOP_DEMOSAIC_AMAZE)
    return call->backend->demosaic_amaze(call->input, filters, dt_iop_get_processed_minimum(piece),
                                        d->run.origin_x, d->run.origin_y, call->output);
  if(method == DT_IOP_DEMOSAIC_LMMSE)
    return call->backend->demosaic_lmmse(call->input, filters, dt_iop_get_processed_maximum(piece),
                                        d->lmmse_refine, call->output);
  if(method == DT_IOP_DEMOSAIC_RCD)
    return call->backend->demosaic_rcd(call->input, filters, dt_iop_get_processed_maximum(piece),
                                      d->run.origin_x, call->output);

  const uint32_t *const xt = d->run.xtrans;
  if(_passthrough(method))
    return call->backend->demosaic_passthrough(call->input, filters, xt[0], xt[1], xt[2],
                                              method == DT_IOP_DEMOSAIC_PASSTHROUGH_COLOR, call->output);
  if(method == DT_IOP_DEMOSAIC_VNG || method == DT_IOP_DEMOSAIC_VNG4)
  {
    const double (*const m)[4] = d->CAM_to_RGB;
    return call->backend->demosaic_vng(call->input, filters, xt[0], xt[1], xt[2],
                                       piece->pipe->image.flags & DT_IMAGE_4BAYER,
                                       m[0][0], m[1][0], m[2][0], m[0][1], m[1][1], m[2][1],
                                       m[0][2], m[1][2], m[2][2], m[0][3], m[1][3], m[2][3],
                                       call->output);
  }

  if(method == DT_IOP_DEMOSAIC_FDC)
    return call->backend->demosaic_fdc(call->input, filters, xt[0], xt[1], xt[2], d->run.sgx, d->run.sgy,
                                       d->run.fdc_pure, call->output);
  return (method == DT_IOP_DEMOSAIC_MARKESTEIJN_3
            ? call->backend->demosaic_markesteijn3 : call->backend->demosaic_markesteijn)
    (call->input, filters, xt[0], xt[1], xt[2], d->run.sgx, d->run.sgy, call->output);
}

static void _resolve_demosaic(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  dt_iop_demosaic_data_t *const d = piece->data;
  const gboolean hq = !dt_pipe_is_thumb(pipe) || _get_thumb_quality(pipe->final_width, pipe->final_height);
  const gboolean four = pipe->image.flags & DT_IMAGE_4BAYER;
  const int method = d->demosaicing_method & ~DT_DEMOSAIC_DUAL;
  d->run.fullscale = hq || four || dt_image_is_mono_sraw(&pipe->image) || pipe->detail_source == piece;
  d->run.sharpen = d->cs_enabled && hq && !four && !dt_pipe_is_fast(pipe) && !dt_pipe_is_preview(pipe)
    && piece->plan.display != DT_DEMOSAIC_DISPLAY_DUAL && !_passthrough(method);
  // OpcodeList3 follows demosaicing on CFA raws. Linear DNGs use rawprepare
  d->gain_map = d->dng_gainmap && input->filters ? dt_dng_gain_map_opcode3(&pipe->image) : NULL;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const gboolean large_enough = _reconstruction_fits(method, in);
  const dt_iop_roi_t *const origin = _reconstruction_window(piece, &piece->processed_roi_out)
                                    ? &piece->plan.domain : in;
  d->run.fdc_pure = method == DT_IOP_DEMOSAIC_FDC
    && (int)pipe->image.exif_iso > dt_conf_get_int("plugins/darkroom/demosaic/fdc_xover_iso");
  d->run.origin_x = origin->x;
  d->run.origin_y = origin->y;
  if(input->filters == 9)
  {
    const uint8_t (*const xt)[6] = input->xtrans;
    dt_halide_pack_xtrans(d->run.xtrans, xt);
    // the solitary green is the only green in its three-pixel row
    for(int y = 0; y < 3; y++)
      for(int x = 0; x < 3; x++)
        if(xt[y][x] == 1 && xt[y][x+1] != 1 && xt[y][x+2] != 1)
        {
          d->run.sgx = x;
          d->run.sgy = y;
        }
  }
  d->run.method = large_enough || _reconstruction_window(piece, &piece->processed_roi_out)
                  ? method : input->filters == 9 ? DT_IOP_DEMOSAIC_VNG : DT_IOP_DEMOSAIC_VNG4;
  piece->process_halide = d->run.fullscale && !d->run.sharpen ? piece->module->process_halide : NULL;
  piece->readout_source = d->run.sharpen && d->run.automatic ? DT_DEV_READOUT_FULL : DT_DEV_READOUT_NONE;
}

static dt_iop_demosaic_display_t _display_mask(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  const dt_iop_demosaic_display_t display = piece->plan.display;
  if(display != DT_DEMOSAIC_DISPLAY_DUAL && !d->cs_enabled) return DT_DEMOSAIC_DISPLAY_NONE;
  if(display) piece->pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_MASK;
  return display;
}

static void _advance(dt_halide_call_t *call)
{
  halide_buffer_t *const previous = call->input;
  call->input = call->output;
  call->output = previous;
}

static int _full_scale(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                       dt_dev_pixelpipe_iop_t *host)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_roi_t *const in = &piece->processed_roi_in;
  const dt_iop_roi_t *const out = &piece->processed_roi_out;
  const dt_halide_backend_t *const backend = call->backend;
  const dt_iop_demosaic_display_t display = _display_mask(piece);
  const gboolean mask = pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;
  const gboolean fast = dt_pipe_is_fast(pipe) || dt_pipe_is_preview(pipe);
  const gboolean correct = !fast && dt_pipe_no_mask_display(pipe);
  const gboolean show_dual = display == DT_DEMOSAIC_DISPLAY_DUAL;
  const gboolean dual = !fast && !mask && (d->demosaicing_method & DT_DEMOSAIC_DUAL)
    && (show_dual || (!display && d->dual_thrs > 0.f)) && in->width >= 16 && in->height >= 16;
  const int smooth = correct ? d->color_smoothing : 0;
  const gboolean detail = piece == pipe->detail_source;
  const gboolean scaled = out->scale != 1.f;
  const dt_iop_roi_t *const grid = scaled || detail || dual || smooth || d->run.sharpen ? in : out;
  const gboolean resample = scaled || grid->width != out->width || grid->height != out->height;

  // alternate the two RGB images so the last pass lands on the destination grid
  const int passes = dual + (d->gain_map != NULL) + smooth;
  dt_halide_buffer_t *const full = resample ? dt_halide_alloc(backend, grid) : NULL;
  dt_halide_buffer_t *const spare = passes ? dt_halide_alloc(backend, grid) : NULL;
  dt_halide_buffer_t *green = NULL;
  int err = halide_error_code_out_of_memory;
  if((resample && !full) || (passes && !spare)) goto cleanup;

  if(correct && d->green_eq)
  {
    err = _match_greens(piece, call, in, &green);
    if(err) goto cleanup;
  }

  halide_buffer_t *const cfa = green ? &green->buffer : call->input;
  dt_halide_call_t rgb = { backend, full ? &full->buffer : call->output, spare ? &spare->buffer : NULL };
  if(passes & 1) _advance(&rgb);
  const dt_halide_call_t reconstruct = { backend, cfa, rgb.input };
  if(mask && d->run.method != DT_IOP_DEMOSAIC_MONO)
  {
    const uint32_t *const xt = d->run.xtrans;
    err = backend->demosaic_box(cfa, piece->dsc_in.filters, xt[0], xt[1], xt[2], rgb.input);
  }
  else
    err = _reconstruct(piece, &reconstruct, d->run.method);

  if(!err && d->run.sharpen)
  {
    dt_capture_settings_t capture = d->run.capture;
    if(d->run.automatic)
    {
      capture.radius = _calc_auto_radius((float *)call->input->host, &pipe->image, in, piece->filters,
                                         piece->xtrans, &piece->dsc_in);
      if(piece->plan.readout) dt_dev_pixelpipe_record_result(host, &capture, sizeof(capture));
    }
    _capture_sharpen(piece->module, host, capture, (const float *)cfa->host, (float *)rgb.input->host,
                     grid->width, grid->height, grid->x, grid->y,
                     display == DT_DEMOSAIC_DISPLAY_CAPTURE, display == DT_DEMOSAIC_DISPLAY_RADIUS,
                     piece->xtrans, piece->filters);
    if(host->process_failed) err = halide_error_code_generic_error;
  }
  if(!err && dual)
  {
    err = _dual_demosaic(piece, &rgb, cfa, grid, show_dual);
    _advance(&rgb);
  }
  if(!err && d->gain_map)
  {
    err = _gain_map_halide(piece, d->gain_map, &rgb, grid);
    _advance(&rgb);
  }
  if(!err && detail)
    err = dt_dev_write_scharr_mask_halide(piece, &rgb, grid, TRUE);
  for(int pass = 0; !err && pass < smooth; pass++)
  {
    err = backend->demosaic_smooth(rgb.input, rgb.output);
    _advance(&rgb);
  }
  if(!err && resample)
  {
    rgb.output = call->output;
    err = dt_interpolation_resample_halide(pipe->scale_filter, &rgb, scaled ? in : out, out);
  }

cleanup:
  dt_halide_free(green);
  dt_halide_free(full);
  dt_halide_free(spare);
  return err;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  return _full_scale(piece, call, NULL);
}

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, const void *i, void *o,
             const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  if(d->run.fullscale)
  {
    dt_halide_buffer_t src, dst;
    dt_halide_bind_image(&src, roi_in, (void *)i, &piece->dsc_in);
    dt_halide_bind(&dst, roi_out, o);
    const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
    piece->process_failed = _full_scale(piece, &call, piece) != 0;
    return;
  }

  if(_passthrough(d->run.method))
    dt_iop_clip_and_zoom_demosaic_passthrough_monochrome_f(o, i, roi_out, roi_in, roi_out->width, roi_in->width);
  else if(piece->filters == 9)
    dt_iop_clip_and_zoom_demosaic_third_size_xtrans_f(o, i, roi_out, roi_in, roi_out->width, roi_in->width,
                                                    piece->xtrans);
  else
    dt_iop_clip_and_zoom_demosaic_half_size_f(o, i, roi_out, roi_in, roi_out->width, roi_in->width, piece->filters);

  if(d->gain_map) _apply_gain_map(piece, d->gain_map, o, roi_out);
}

void init_global(dt_iop_module_so_t *self)
{
  dt_iop_demosaic_global_data_t *gd = malloc(sizeof(dt_iop_demosaic_global_data_t));
  self->data = gd;

  gd->gauss_coeffs = dt_alloc_align_float(CAPTURE_KERNEL_ALIGN * (UCHAR_MAX+1));
  for(int i = 0; i <= UCHAR_MAX; i++)
    _calc_9x9_gauss_coeffs(&gd->gauss_coeffs[i * CAPTURE_KERNEL_ALIGN], MAX(1e-7f, (float)i * CAPTURE_GAUSS_FRACTION));
}

void cleanup_global(dt_iop_module_so_t *self)
{
  dt_iop_demosaic_global_data_t *gd = self->data;
  dt_free_align(gd->gauss_coeffs);
  free(self->data);
  self->data = NULL;
}

void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *params,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_demosaic_params_t *const p = (dt_iop_demosaic_params_t *)params;
  dt_iop_demosaic_data_t *d = piece->data;
  const dt_image_t *img = &pipe->image;
  const gboolean true_monochrome = dt_image_is_mono_sraw(img);
  if(!(dt_image_is_raw(img) || true_monochrome))
    piece->enabled = FALSE;
  d->green_eq = p->green_eq;
  d->color_smoothing = p->color_smoothing;
  d->median_thrs = p->median_thrs;
  d->dual_thrs = p->dual_thrs;
  d->lmmse_refine = p->lmmse_refine;
  dt_iop_demosaic_method_t use_method = p->demosaicing_method;
  // a zero-radius preset on an unedited image requests automatic capture
  gboolean requested = FALSE;
  if(dt_pipe_is_full(pipe) && self->gui_data)
  {
    dt_iop_gui_enter_critical_section(self);
    requested = ((dt_iop_demosaic_gui_data_t *)self->gui_data)->autotune_request;
    dt_iop_gui_leave_critical_section(self);
  }
  d->run.automatic = p->cs_enabled && (requested || (p->cs_radius == 0.f && !self->dev->altered_at_load));
  d->run.capture = (dt_capture_settings_t){ p->cs_radius, d->run.automatic ? _capture_noise(img) : p->cs_thrs };
  d->cs_boost = p->cs_boost;
  d->cs_center = p->cs_center;
  d->cs_enabled = p->cs_enabled;
  d->dng_gainmap = p->dng_gainmap;
  // magic function to have CS iterations with fine granularity for values <= 11 and then rising up to 50
  d->cs_iter = p->cs_iter + (int)(0.000065f * powf((float)p->cs_iter, 4.0f));
  const gboolean xmethod = use_method & DT_DEMOSAIC_XTRANS;
  const gboolean is_dual = use_method & DT_DEMOSAIC_DUAL;
  const gboolean bayer4  = img->flags & DT_IMAGE_4BAYER;
  const gboolean xtrans  = img->buf_dsc.filters == 9u;
  const gboolean bayer   = !xtrans && !bayer4 && !true_monochrome;
  const gboolean passing = _passthrough(use_method);

  // if there is a xtrans/bayer mismatch due to presets/historycopy we still want to keep dual mode
  if(bayer && xmethod)
    use_method = is_dual ? DT_IOP_DEMOSAIC_RCD_DUAL : DT_IOP_DEMOSAIC_RCD;
  if(xtrans && !xmethod)
    use_method = is_dual ? DT_IOP_DEMOSAIC_MARKEST3_DUAL : DT_IOP_DEMOSAIC_MARKESTEIJN;
  if(bayer4 && !passing)
    use_method = DT_IOP_DEMOSAIC_VNG4;
  if(true_monochrome)
    use_method = DT_IOP_DEMOSAIC_MONO;

  if(use_method == DT_IOP_DEMOSAIC_PASSTHR_MONOX)
    use_method = DT_IOP_DEMOSAIC_PASSTHROUGH_MONOCHROME;
  if(use_method == DT_IOP_DEMOSAIC_PASSTHR_COLORX)
    use_method = DT_IOP_DEMOSAIC_PASSTHROUGH_COLOR;

  if(use_method != DT_IOP_DEMOSAIC_PPG)
    d->median_thrs = 0.0f;

  // make sure we have no crazy stuff
  if(d->green_eq < DT_IOP_GREEN_EQ_NO || d->green_eq > DT_IOP_GREEN_EQ_BOTH)
    d->green_eq = DT_IOP_GREEN_EQ_NO;

  // only bayer have green equil
  if(passing || !bayer)
    d->green_eq = DT_IOP_GREEN_EQ_NO;

  // color smoothing for bayer and xtrans
  if(passing || bayer4 || true_monochrome)
    d->color_smoothing = DT_DEMOSAIC_SMOOTH_OFF;

  if(use_method & DT_DEMOSAIC_DUAL)
    d->color_smoothing = DT_DEMOSAIC_SMOOTH_OFF;

  d->demosaicing_method = use_method;
  piece->region = DT_DEV_REGION_WINDOW;

  if(bayer4)
  {
    // Get and store the matrix to go from camera to RGB for 4Bayer images
    if(!dt_colorspaces_conversion_matrices_rgb(img->adobe_XYZ_to_CAM, NULL, d->CAM_to_RGB,
                                               img->d65_color_matrix, NULL))
    {
      const char *camera = img->camera_makermodel;
      dt_print(DT_DEBUG_ALWAYS, "[colorspaces] `%s' color matrix not found for 4bayer image!", camera);
      dt_control_log(_("`%s' color matrix not found for 4bayer image!"), camera);
    }
  }
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_demosaic_data_t *const d = calloc(1, sizeof(*d));
  piece->data = d;
  piece->resolve = _resolve_demosaic;
  piece->resolved = &d->run;
  piece->resolved_size = sizeof(d->run);
  piece->detail_roi = &piece->processed_roi_in;
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  free(piece->data);
  piece->data = NULL;
}

void reload_defaults(dt_iop_module_t *self)
{
  dt_iop_demosaic_params_t *d = self->default_params;
  const dt_image_t *img = &self->dev->image_storage;

  if(dt_image_is_monochrome(img))
    d->demosaicing_method = dt_image_is_mono_sraw(img) ? DT_IOP_DEMOSAIC_MONO : DT_IOP_DEMOSAIC_PASSTHROUGH_MONOCHROME;
  else if(img->buf_dsc.filters == 9u)
    d->demosaicing_method = DT_IOP_DEMOSAIC_MARKESTEIJN;
  else if(img->flags & DT_IMAGE_4BAYER)
    d->demosaicing_method = DT_IOP_DEMOSAIC_VNG4;
  else
    d->demosaicing_method = DT_IOP_DEMOSAIC_RCD;

  d->cs_thrs = _get_variance_threshold(img);

  self->hide_enable_button = TRUE;

  self->default_enabled = dt_image_is_raw(img) || dt_image_is_mono_sraw(img);
  if(self->widget)
    gtk_stack_set_visible_child_name(GTK_STACK(self->widget), self->default_enabled ? "raw" : "non_raw");

  dt_iop_demosaic_gui_data_t *g = self->gui_data;
  if(g)
  {
    dt_iop_gui_enter_critical_section(self);
    g->autotune_request = FALSE;
    dt_iop_gui_leave_critical_section(self);
  }
}

static void _set_display(dt_iop_module_t *self, const dt_iop_demosaic_display_t display)
{
  const dt_iop_demosaic_gui_data_t *const g = self->gui_data;
  dt_iop_request_operation_display(self, display);
  dt_bauhaus_widget_set_quad_active(g->dual_thrs, display == DT_DEMOSAIC_DISPLAY_DUAL);
  dt_bauhaus_widget_set_quad_active(g->cs_thrs, display == DT_DEMOSAIC_DISPLAY_CAPTURE);
  dt_bauhaus_widget_set_quad_active(g->cs_boost, display == DT_DEMOSAIC_DISPLAY_RADIUS);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_demosaic_gui_data_t *g = self->gui_data;
  dt_iop_demosaic_params_t *p = self->params;

  if(w == g->cs_radius || w == g->cs_thrs || w == g->cs_enabled)
  {
    dt_iop_gui_enter_critical_section(self);
    g->autotune_request = FALSE;
    dt_iop_gui_leave_critical_section(self);
  }

  const dt_image_t *oimg = &self->dev->image_storage;
  const gboolean true_monochrome = dt_image_is_mono_sraw(oimg);
  const gboolean bayer4 = oimg->flags & DT_IMAGE_4BAYER;
  const gboolean bayer  = oimg->buf_dsc.filters != 9u && !bayer4 && !true_monochrome;
  const gboolean xtrans = oimg->buf_dsc.filters == 9u;

  dt_iop_demosaic_method_t use_method = p->demosaicing_method;
  const gboolean xmethod = use_method & DT_DEMOSAIC_XTRANS;
  const gboolean is_dual = use_method & DT_DEMOSAIC_DUAL;

  if(bayer && xmethod)
    use_method = is_dual ? DT_IOP_DEMOSAIC_RCD_DUAL : DT_IOP_DEMOSAIC_RCD;
  if(xtrans && !xmethod)
    use_method = is_dual ? DT_IOP_DEMOSAIC_MARKEST3_DUAL : DT_IOP_DEMOSAIC_MARKESTEIJN;
  if(true_monochrome)
    use_method = DT_IOP_DEMOSAIC_MONO;

  const gboolean bayerpassing =
      use_method == DT_IOP_DEMOSAIC_PASSTHROUGH_MONOCHROME
   || use_method == DT_IOP_DEMOSAIC_PASSTHROUGH_COLOR;

  if(bayer4 && !bayerpassing)
    use_method = DT_IOP_DEMOSAIC_VNG4;

  const gboolean isppg = use_method == DT_IOP_DEMOSAIC_PPG;
  const gboolean isdual = (use_method & DT_DEMOSAIC_DUAL) && !bayer4 && !true_monochrome;
  const gboolean islmmse = use_method == DT_IOP_DEMOSAIC_LMMSE;
  const gboolean passing = bayerpassing
    || use_method == DT_IOP_DEMOSAIC_PASSTHR_MONOX
    || use_method == DT_IOP_DEMOSAIC_PASSTHR_COLORX;

  const gboolean capture_support = !passing && !bayer4;
  const gboolean do_capture = capture_support && p->cs_enabled;

  gtk_widget_set_visible(g->demosaic_method_bayer, bayer);
  gtk_widget_set_visible(g->demosaic_method_bayerfour, bayer4);
  gtk_widget_set_visible(g->demosaic_method_xtrans, xtrans);
  gtk_widget_set_visible(g->demosaic_method_mono, true_monochrome);

  gtk_widget_set_sensitive(g->cs_radius, do_capture);
  gtk_widget_set_sensitive(g->cs_thrs, do_capture);
  gtk_widget_set_sensitive(g->cs_boost, do_capture);
  gtk_widget_set_sensitive(g->cs_center, do_capture && p->cs_boost);
  gtk_widget_set_sensitive(g->cs_iter, do_capture);

  dt_bauhaus_toggle_set(g->cs_enabled, p->cs_enabled);
  gtk_widget_set_sensitive(g->cs_enabled, capture_support);

  // we might have a wrong method due to xtrans/bayer - mode mismatch
  const gboolean method_mismatch = use_method != p->demosaicing_method;
  if(method_mismatch)
  {
    if(bayer)
      dt_bauhaus_combobox_set_from_value(g->demosaic_method_bayer, use_method);
    else if(xtrans)
      dt_bauhaus_combobox_set_from_value(g->demosaic_method_xtrans, use_method);
    else if(bayer4)
      dt_bauhaus_combobox_set_from_value(g->demosaic_method_bayerfour, use_method);
    else
      dt_bauhaus_combobox_set_from_value(g->demosaic_method_mono, use_method);

    /*  If auto-applied from a preset/style from a different sensor type it's demosaicer
        method was added to the current sensor specific demosaicer combobox.
        As we know the bad method here, we can remove it from the combobox by testing for it's position.
    */
    GtkWidget *demosaicers =  bayer  ? g->demosaic_method_bayer :
                              xtrans ? g->demosaic_method_xtrans :
                              bayer4 ? g->demosaic_method_bayerfour : g->demosaic_method_mono;
    const int pos = dt_bauhaus_combobox_get_from_value(demosaicers, p->demosaicing_method);
    if(pos >= 0) dt_bauhaus_combobox_remove_at(demosaicers, pos);
  }

  p->demosaicing_method = use_method;

  gtk_widget_set_visible(g->median_thrs, bayer && isppg);
  gtk_widget_set_visible(g->greeneq, !passing && !bayer4 && !xtrans && !true_monochrome);
  gtk_widget_set_visible(g->color_smoothing, !passing && !bayer4 && !isdual && !true_monochrome);
  gtk_widget_set_visible(g->dual_thrs, isdual);
  gtk_widget_set_visible(g->lmmse_refine, islmmse);

  const gboolean monomode = use_method == DT_IOP_DEMOSAIC_PASSTHROUGH_MONOCHROME
                        ||  use_method == DT_IOP_DEMOSAIC_PASSTHR_MONOX;
  const gboolean was_monomode = oimg->flags & DT_IMAGE_MONOCHROME_BAYER;
  if((w == g->demosaic_method_bayer || w == g->demosaic_method_xtrans) && monomode != was_monomode)
  {
    dt_image_t *img = dt_image_cache_get(self->dev->image_storage.id, 'w');
    if(monomode)
      img->flags |= DT_IMAGE_MONOCHROME_BAYER;
    else
      img->flags &= ~DT_IMAGE_MONOCHROME_BAYER;

    const int mask_bw = dt_image_monochrome_flags(img);
    dt_image_cache_write_release(img, DT_IMAGE_CACHE_RELAXED);
    dt_imageio_update_monochrome_workflow_tag(self->dev->image_storage.id, mask_bw);
    dt_dev_reload_image(self->dev, self->dev->image_storage.id);
  }

  const int display = self->request_operation_display;
  if((display == DT_DEMOSAIC_DISPLAY_DUAL && w != g->dual_thrs)
     || (display == DT_DEMOSAIC_DISPLAY_CAPTURE && w != g->cs_thrs))
    _set_display(self, DT_DEMOSAIC_DISPLAY_NONE);
}

void gui_update(dt_iop_module_t *self)
{
  gui_changed(self, NULL, NULL);
  gtk_stack_set_visible_child_name(GTK_STACK(self->widget), self->default_enabled ? "raw" : "non_raw");
}

static void _display_callback(GtkWidget *quad, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_request_focus(self);
  const dt_iop_demosaic_gui_data_t *const g = self->gui_data;
  _set_display(self, !dt_bauhaus_widget_get_quad_active(quad) ? DT_DEMOSAIC_DISPLAY_NONE
                     : quad == g->dual_thrs ? DT_DEMOSAIC_DISPLAY_DUAL
                     : quad == g->cs_thrs ? DT_DEMOSAIC_DISPLAY_CAPTURE
                     : DT_DEMOSAIC_DISPLAY_RADIUS);
}

static void _cs_radius_callback(GtkWidget *quad, dt_iop_module_t *self)
{
  dt_iop_gui_enter_critical_section(self);
  dt_iop_demosaic_gui_data_t *g = self->gui_data;
  g->autotune_request = TRUE;
  dt_iop_gui_leave_critical_section(self);
  dt_dev_reprocess_center(self->dev, self->iop_order);
}

static void _ui_pipe_done(gpointer instance, dt_iop_module_t *self)
{
  dt_capture_settings_t capture;
  if(!dt_dev_pixelpipe_read_result(self, &capture, sizeof(capture))) return;
  dt_iop_demosaic_gui_data_t *const g = self->gui_data;
  dt_iop_demosaic_params_t *const p = self->params;
  if(!p->cs_enabled || (!g->autotune_request && p->cs_radius != 0.f)) return;

  DT_TRY_GUI_UPDATE();
  dt_iop_gui_enter_critical_section(self);
  g->autotune_request = FALSE;
  dt_iop_gui_leave_critical_section(self);
  p->cs_radius = capture.radius;
  p->cs_thrs = capture.threshold;
  dt_bauhaus_slider_set_val(g->cs_radius, p->cs_radius);
  dt_bauhaus_slider_set_val(g->cs_thrs, p->cs_thrs);
  DT_LEAVE_GUI_UPDATE();
  dt_dev_add_history_item(self->dev, self, TRUE);
}

static void _preset_applied_callback(gpointer instance, dt_iop_module_t *self)
{
  const dt_iop_demosaic_params_t *const p = self->params;
  if(dt_view_get_current() == DT_VIEW_DARKROOM && self->enabled && p->cs_enabled && p->cs_radius == 0.f)
    _cs_radius_callback(NULL, self);
}

void gui_focus(dt_iop_module_t *self, const gboolean in)
{
  if(!in) _set_display(self, DT_DEMOSAIC_DISPLAY_NONE);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_demosaic_gui_data_t *g = IOP_GUI_ALLOC(demosaic);

  GtkWidget *box_raw = self->widget = dt_gui_vbox();

  g->demosaic_method_bayer = dt_bauhaus_combobox_from_params(self, "demosaicing_method");

  const int xtranspos = dt_bauhaus_combobox_get_from_value(g->demosaic_method_bayer, DT_DEMOSAIC_XTRANS);

  for(int i=0;i<8;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_bayer, xtranspos);
  gtk_widget_set_tooltip_text(g->demosaic_method_bayer, _("Bayer sensor demosaicing method, PPG and RCD are fast, AMaZE and LMMSE are slow.\nLMMSE is suited best for high ISO images.\nVNG4 is good in rare cases avoiding maze patterns.\ndual demosaicers increase processing time by blending a VNG variant in a second pass."));

  g->demosaic_method_xtrans = dt_bauhaus_combobox_from_params(self, "demosaicing_method");
  for(int i=0;i<xtranspos;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_xtrans, 0);
  dt_bauhaus_combobox_remove_at(g->demosaic_method_xtrans, 7);
  gtk_widget_set_tooltip_text(g->demosaic_method_xtrans, _("X-Trans sensor demosaicing method, Markesteijn 3-pass and frequency domain chroma are slow.\ndual demosaicers increase processing time by blending a VNG variant in a second pass."));

  g->demosaic_method_bayerfour = dt_bauhaus_combobox_from_params(self, "demosaicing_method");
  for(int i=0;i<8;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_bayerfour, xtranspos);
  for(int i=0;i<2;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_bayerfour, 0);
  for(int i=0;i<4;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_bayerfour, 1);
  gtk_widget_set_tooltip_text(g->demosaic_method_bayerfour, _("Bayer4 sensor demosaicing methods."));

  g->demosaic_method_mono = dt_bauhaus_combobox_from_params(self, "demosaicing_method");
  for(int i=0;i<7;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_mono, xtranspos);
  for(int i=0;i<xtranspos;i++) dt_bauhaus_combobox_remove_at(g->demosaic_method_mono, 0);
  gtk_widget_set_tooltip_text(g->demosaic_method_mono, _("monochrome sensor demosaicing methods."));

  g->dual_thrs = dt_bauhaus_slider_from_params(self, "dual_thrs");
  dt_bauhaus_slider_set_digits(g->dual_thrs, 2);
  gtk_widget_set_tooltip_text(g->dual_thrs, _("contrast threshold for dual demosaic.\nset to 0.0 for high frequency content\n"
                                                "set to 1.0 for flat content"));
  dt_bauhaus_widget_set_quad(g->dual_thrs, self, dtgtk_cairo_paint_showmask, TRUE, _display_callback,
                             _("toggle mask visualization"));

  g->median_thrs = dt_bauhaus_slider_from_params(self, "median_thrs");
  dt_bauhaus_slider_set_digits(g->median_thrs, 3);
  gtk_widget_set_tooltip_text(g->median_thrs, _("threshold for edge-aware median.\nset to 0.0 to switch off\n"
                                                "set to 1.0 to ignore edges"));
  g->lmmse_refine = dt_bauhaus_combobox_from_params(self, "lmmse_refine");
  gtk_widget_set_tooltip_text(g->lmmse_refine, _("LMMSE refinement steps. the median steps average the output,\nrefine adds some recalculation of red & blue channels"));

  g->color_smoothing = dt_bauhaus_combobox_from_params(self, "color_smoothing");
  gtk_widget_set_tooltip_text(g->color_smoothing, _("how many color smoothing median steps after demosaicing"));

  g->greeneq = dt_bauhaus_combobox_from_params(self, "green_eq");
  gtk_widget_set_tooltip_text(g->greeneq, _("green channels matching method. only applies for some old sensors"));

  dt_gui_box_add(self->widget, dt_ui_section_label_new(_("capture sharpen controls")));

  g->cs_enabled = dt_bauhaus_toggle_from_params(self, "cs_enabled");
  gtk_widget_set_tooltip_text(g->cs_enabled, _("capture sharpen recovers details lost due to in-camera blurring\n"
                                            "which can be caused by diffraction, the anti-aliasing filter or other\n"
                                            "sources of gaussian-type blur"));

  g->cs_iter = dt_bauhaus_slider_from_params(self, "cs_iter");
  gtk_widget_set_tooltip_text(g->cs_iter, _("set effect strength by iterations"));

  g->cs_radius = dt_bauhaus_slider_from_params(self, "cs_radius");
  dt_bauhaus_slider_set_digits(g->cs_radius, 2);
  dt_bauhaus_slider_set_format(g->cs_radius, _(_(" px")));
  gtk_widget_set_tooltip_text(g->cs_radius, _("capture sharpen radius should reflect the overall gaussian type blur\n"
                                              "of the camera sensor, possibly the anti-aliasing filter and the lens.\n"
                                              "increasing this too far will soon lead to artifacts like halos and\n"
                                              "ringing especially when used with a large 'iterations' setting.\n"
                                              "set it to zero for presets that should enforce auto calculation"));
  dt_bauhaus_widget_set_quad(g->cs_radius, self, dtgtk_cairo_paint_reset, FALSE, _cs_radius_callback,
                                            _("calculate the capture sharpen radius from raw sensor data"));

  g->cs_thrs = dt_bauhaus_slider_from_params(self, "cs_thrs");
  gtk_widget_set_tooltip_text(g->cs_thrs, _("restrict capture sharpening to areas with high local contrast,\n"
                                            "increase to exclude flat areas in very dark or noisy images,\n"
                                            "decrease for well exposed and low noise images"));
  dt_bauhaus_widget_set_quad(g->cs_thrs, self, dtgtk_cairo_paint_showmask, TRUE, _display_callback, _("visualize sharpened areas"));

  g->cs_boost = dt_bauhaus_slider_from_params(self, "cs_boost");
  dt_bauhaus_slider_set_digits(g->cs_boost, 2);
  dt_bauhaus_slider_set_format(g->cs_boost, _(_(" px")));
  gtk_widget_set_tooltip_text(g->cs_boost, _("further increase sharpen radius at image corners,\n"
                                             "the sharp center of the image will not be affected"));
  dt_bauhaus_widget_set_quad(g->cs_boost, self, dtgtk_cairo_paint_showmask, TRUE, _display_callback, _("visualize the overall radius"));

  g->cs_center = dt_bauhaus_slider_from_params(self, "cs_center");
  dt_bauhaus_slider_set_format(g->cs_center, "%");
  dt_bauhaus_slider_set_digits(g->cs_center, 0);
  gtk_widget_set_tooltip_text(g->cs_center, _("adjust to the sharp image center"));

  // start building top level widget
  self->widget = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(self->widget), FALSE);

  GtkWidget *label_non_raw = dt_ui_label_new(_("not applicable"));
  gtk_widget_set_tooltip_text(label_non_raw, _("demosaicing is only used for color raw images"));

  gtk_stack_add_named(GTK_STACK(self->widget), label_non_raw, "non_raw");
  gtk_stack_add_named(GTK_STACK(self->widget), box_raw, "raw");
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_UI_PIPE_FINISHED, _ui_pipe_done);
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_PRESET_APPLIED, _preset_applied_callback);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
