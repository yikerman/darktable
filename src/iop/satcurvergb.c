/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
    GNU General Public License for more details.
*/

// our includes go first:
#include <math.h>
#include <string.h>

#include "bauhaus/bauhaus.h"
#include "common/chromatic_adaptation.h"
#include "common/color_picker.h"
#include "common/gamut_mapping.h"
#include "common/gdk_event_utils.h"
#include "common/guided_filter.h"
#include "common/math.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/openmp_maths.h"
#include "develop/preview_data.h"
#include "develop/tiling.h"
#include "dtgtk/button.h"
#include "dtgtk/drawingarea.h"
#include "gui/color_picker_proxy.h"
#include "gui/draw.h"
#include "gui/gtk.h"
#include "gui/accelerators.h"
#include "gui/presets.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#define DT_IOP_SATCURVE_MAXNODES 20
#define DT_IOP_SATCURVE_RES 256
#define DT_IOP_SATCURVE_HIST_RES 256
#define DT_IOP_SATCURVE_INSET DT_PIXEL_APPLY_DPI(5)
#define DT_IOP_SATCURVE_GRADIENT_SIZE DT_PIXEL_APPLY_DPI(8)
#define DT_IOP_SATCURVE_GRADIENT_GAP DT_PIXEL_APPLY_DPI(2)
#define DT_IOP_SATCURVE_MIN_X_DISTANCE 0.0025f
#define DT_IOP_SATCURVE_GAMUT_STEPS 92
#define DT_IOP_SATCURVE_CHANNELS 2
// squared normalized distance below which a curve node is considered grabbed by
// the pointer (radius ~0.05). Shared by the button-press and motion handlers so
// a node that is hovered is also the one a click picks up and drags.
#define DT_IOP_SATCURVE_NODE_GRAB_SQ 0.0025f

DT_MODULE_INTROSPECTION(1, dt_iop_satcurve_params_t)

typedef enum dt_iop_satcurve_formula_t
{
  DT_IOP_SATCURVE_JZAZBZ = 0,
  DT_IOP_SATCURVE_DTUCS = 1
} dt_iop_satcurve_formula_t;

typedef enum dt_iop_satcurve_channel_t
{
  DT_IOP_SATCURVE_CHANNEL_SATURATION = 0,
  DT_IOP_SATCURVE_CHANNEL_BRILLIANCE = 1
} dt_iop_satcurve_channel_t;

typedef struct dt_iop_satcurve_node_t
{
  float x, y;
} dt_iop_satcurve_node_t;

typedef struct dt_iop_satcurve_channel_params_t
{
  dt_iop_satcurve_node_t curve[DT_IOP_SATCURVE_MAXNODES];
  int curve_num_nodes;
  int curve_type;
} dt_iop_satcurve_channel_params_t;

typedef struct dt_iop_satcurve_params_t
{
  dt_iop_satcurve_channel_params_t channel[DT_IOP_SATCURVE_CHANNELS];
  dt_iop_satcurve_formula_t formula; // $DEFAULT: 1 $DESCRIPTION: "saturation formula"

  // fast scalar guided filter controls
  gboolean use_guided_filter; // $DEFAULT: FALSE $DESCRIPTION: "use guided filter"
  float gf_radius;            // $MIN: 0.5 $MAX: 200.0 $DEFAULT: 10.0 $DESCRIPTION: "filter radius"
  float gf_feathering;        // $MIN: 0.1 $MAX: 50.0 $DEFAULT: 1.0 $DESCRIPTION: "edge feathering"
  float gf_protect_from;      // $MIN: 0.0 $MAX: 0.5 $DEFAULT: 0.00 $DESCRIPTION: "protect near-neutrals from"
  float gf_protect_to;        // $MIN: 0.0 $MAX: 0.5 $DEFAULT: 0.00 $DESCRIPTION: "protect near-neutrals to"
  float noise_protection;     // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "noise protection"
} dt_iop_satcurve_params_t;

typedef struct dt_iop_satcurve_channel_data_t
{
  dt_draw_curve_t *curve;
  int curve_num_nodes;
  int curve_type;
  float *lut;
} dt_iop_satcurve_channel_data_t;

typedef struct dt_iop_satcurve_data_t
{
  dt_iop_satcurve_formula_t formula;
  dt_iop_satcurve_channel_data_t channel[DT_IOP_SATCURVE_CHANNELS];
  float gamut_lut[LUT_ELEM] DT_ALIGNED_ARRAY;

  dt_colormatrix_t from_pipe, to_pipe;
  gboolean neutral;
  int radius;
  float feathering;
  float gf_protect_from;
  float gf_protect_to;
  float noise_protection;
} dt_iop_satcurve_data_t;

typedef struct dt_iop_satcurve_gui_channel_t
{
  dt_draw_curve_t *curve;
  int curve_num_nodes;
  int curve_type;
  float draw_ys[DT_IOP_SATCURVE_RES];
} dt_iop_satcurve_gui_channel_t;

typedef struct dt_iop_satcurve_gui_data_t
{
  GtkDrawingArea *area;
  GtkWidget *colorpicker;
  GtkWidget *formula;
  GtkWidget *show_saturation_mask;
  GtkNotebook *notebook;

  GtkWidget *use_guided_filter;
  GtkWidget *gf_radius;
  GtkWidget *gf_feathering;
  GtkWidget *gf_protect_center;
  GtkWidget *gf_protect_width;
  GtkWidget *noise_protection;
  dt_gui_collapsible_section_t gf_section;

  dt_iop_satcurve_gui_channel_t channel[DT_IOP_SATCURVE_CHANNELS];
  dt_iop_satcurve_channel_t active_channel;
  int selected;
  gboolean dragging;

  dt_preview_data_t histogram;

  dt_hash_t gamut_hash;
  float gamut_lut[LUT_ELEM] DT_ALIGNED_ARRAY;
  gboolean picker_valid;
  float picked_s;
  float picked_s_min;
  float picked_s_max;
} dt_iop_satcurve_gui_data_t;

const char *name()
{
  return _("saturation curve");
}

const char *aliases()
{
  return _("sat vs sat|saturation versus saturation|brilliance curve|satcurve");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("remap saturation and brilliance with curves"),
                                _("corrective or creative"),
                                _("linear, RGB, scene-referred"),
                                _("linear, RGB, scene-referred"),
                                _("linear, RGB, scene-referred"));
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING;
}

int default_group()
{
  return IOP_GROUP_COLOR | IOP_GROUP_GRADING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

static inline void reset_channel_curve(dt_iop_satcurve_channel_params_t *c)
{
  c->curve_num_nodes = 2;
  c->curve_type = MONOTONE_HERMITE;
  c->curve[0] = (dt_iop_satcurve_node_t){0.f, .5f};
  c->curve[1] = (dt_iop_satcurve_node_t){1.f, .5f};
}

// Center/width -> from/to. Width is clamped so that from/to stay within
// [0, 0.5] and from <= to holds (identical to the previous slider bounds).
static inline void protect_center_width_to_from_to(const float center,
                                                   const float width,
                                                   float *from,
                                                   float *to)
{
  const float half = MAX(width, 0.f) * 0.5f;
  *from = CLAMP(center - half, 0.f, 0.5f);
  *to = CLAMP(center + half, 0.f, 0.5f);
  if(*to < *from)
    *to = *from;
}

// from/to -> center/width; used when loading existing params (presets,
// history, old .xmp files) to correctly initialize the new sliders.
static inline void protect_from_to_to_center_width(const float from,
                                                   const float to,
                                                   float *center,
                                                   float *width)
{
  *center = 0.5f * (from + to);
  *width = MAX(0.f, to - from);
}

static inline void reset_params(dt_iop_satcurve_params_t *p)
{
  reset_channel_curve(&p->channel[DT_IOP_SATCURVE_CHANNEL_SATURATION]);
  reset_channel_curve(&p->channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE]);
  p->formula = DT_IOP_SATCURVE_DTUCS;

  p->use_guided_filter = FALSE;
  p->gf_radius = 10.0f;
  p->gf_feathering = 1.0f;
  p->gf_protect_from = 0.00f;
  p->gf_protect_to = 0.00f;
  p->noise_protection = 0.0f;
}

static inline dt_iop_satcurve_channel_params_t *get_active_channel_params(dt_iop_module_t *self)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_params_t *p = self->params;
  return &p->channel[g->active_channel];
}

static inline dt_iop_satcurve_gui_channel_t *get_active_gui_channel(dt_iop_module_t *self)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  return &g->channel[g->active_channel];
}

static inline gboolean channel_is_neutral(const dt_iop_satcurve_channel_data_t *c)
{
  return c->curve_num_nodes == 2 && fabsf(c->lut[0] - .5f) < 1e-6f && fabsf(c->lut[DT_IOP_SATCURVE_RES - 1] - .5f) < 1e-6f;
}

static gboolean _sat_readout(dt_dev_pixelpipe_iop_t *piece, const float *input, const float *output)
{
  const dt_iop_satcurve_data_t *const d = piece->data;
  float *const counts = dt_alloc_align_float(DT_IOP_SATCURVE_HIST_RES);
  if(!counts) return FALSE;
  dt_halide_buffer_t src;
  dt_halide_bind(&src, &piece->processed_roi_in, (void *)input);
  dt_halide_buffer_t *const gamut = dt_halide_table(d->gamut_lut, LUT_ELEM);
  dt_halide_buffer_t *const bins = dt_halide_table(counts, DT_IOP_SATCURVE_HIST_RES);
  const int err = dt_halide_backend(NULL)->satcurve_histogram(
    &src.buffer, &gamut->buffer, DT_HALIDE_MATRIX(d->from_pipe), Y_to_dt_UCS_L_star(1.f),
    d->formula == DT_IOP_SATCURVE_DTUCS, &bins->buffer);
  dt_halide_free(bins);
  dt_halide_free(gamut);
  if(err)
  {
    dt_free_align(counts);
    return FALSE;
  }
  dt_preview_data_record(piece, counts, DT_IOP_SATCURVE_HIST_RES, 1, 1);
  return TRUE;
}

static int _guided(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                   halide_buffer_t *gamut, halide_buffer_t *sat, halide_buffer_t *bri)
{
  const dt_iop_satcurve_data_t *const d = piece->data;
  const halide_dimension_t *const dim = call->input->dim;
  const dt_iop_roi_t roi = { dim[0].min, dim[1].min, dim[0].extent, dim[1].extent, 1.f };
  const size_t stride = dt_round_size((size_t)roi.width * roi.height, 16);
  float *const guide = dt_alloc_align_float(6 * stride);
  if(!guide) return -1;
  float *const raw = guide + 4 * stride;
  float *const filtered = raw + stride;
  dt_halide_buffer_t rgb, mask, control;
  dt_halide_bind(&rgb, &roi, guide);
  dt_halide_bind_channels(&mask, &roi, raw, 1);
  dt_halide_bind_channels(&control, &roi, filtered, 1);

  // the shared guided filter consumes the guide and mask on the host
  const float white = Y_to_dt_UCS_L_star(1.f);
  int err = call->backend->satcurve_guide(call->input, gamut, DT_HALIDE_MATRIX(d->from_pipe),
                                         white, TRUE, &rgb.buffer, &mask.buffer);
  if(!err) err = halide_copy_to_host(NULL, &rgb.buffer);
  if(!err) err = halide_copy_to_host(NULL, &mask.buffer);
  if(!err)
  {
    guided_filter(guide, raw, filtered, roi.width, roi.height, 4, d->radius,
                  d->feathering, 1.f, 0.f, 1.f);
    control.buffer.flags = halide_buffer_flag_host_dirty;
    err = call->backend->satcurvergb_guided(
      call->input, gamut, DT_HALIDE_MATRIX(d->from_pipe), white, DT_HALIDE_MATRIX(d->to_pipe),
      sat, bri, piece->plan.display, FALSE, &rgb.buffer, &mask.buffer, &control.buffer,
      d->gf_protect_from, d->gf_protect_to, d->noise_protection, call->output);
  }
  halide_device_free(NULL, &control.buffer);
  halide_device_free(NULL, &mask.buffer);
  halide_device_free(NULL, &rgb.buffer);
  dt_free_align(guide);
  return err;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_satcurve_data_t *const d = piece->data;
  dt_halide_buffer_t *const gamut = dt_halide_table(d->gamut_lut, LUT_ELEM);
  dt_halide_buffer_t *const sat = dt_halide_table(d->channel[0].lut, DT_IOP_SATCURVE_RES);
  dt_halide_buffer_t *const bri = dt_halide_table(d->channel[1].lut, DT_IOP_SATCURVE_RES);
  int err;
  if(d->radius && (piece->plan.display || !d->neutral))
    err = _guided(piece, call, &gamut->buffer, &sat->buffer, &bri->buffer);
  else
  {
    const __typeof__(call->backend->satcurvergb_jz) kernel = d->formula == DT_IOP_SATCURVE_JZAZBZ
      ? call->backend->satcurvergb_jz : call->backend->satcurvergb_ucs;
    err = kernel(call->input, &gamut->buffer, DT_HALIDE_MATRIX(d->from_pipe), Y_to_dt_UCS_L_star(1.f),
                 DT_HALIDE_MATRIX(d->to_pipe), &sat->buffer, &bri->buffer, piece->plan.display,
                 d->neutral, call->output);
  }
  dt_halide_free(bri);
  dt_halide_free(sat);
  dt_halide_free(gamut);
  if(!err && piece->plan.display) piece->pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;
  return err;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  const dt_iop_satcurve_data_t *const d = piece->data;
  // two box means for the guided filter and a one-pixel noise estimate
  *roi_in = d->radius ? dt_iop_window_input(piece, roi_out, 2 * d->radius + 1) : *roi_out;
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     struct dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  const dt_iop_satcurve_data_t *const d = piece->data;
  if(d->radius) tiling->factor += 1.5f;
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->readout_source = DT_DEV_READOUT_PREVIEW_INPUT;
  piece->record_readout = _sat_readout;
  dt_iop_satcurve_data_t *d = dt_calloc_align_type(dt_iop_satcurve_data_t, 1);

  for(int ch = 0; ch < DT_IOP_SATCURVE_CHANNELS; ch++)
  {
    d->channel[ch].lut = dt_alloc_align_float(DT_IOP_SATCURVE_RES);
    d->channel[ch].curve = dt_draw_curve_new(0.f, 1.f, MONOTONE_HERMITE);
    d->channel[ch].curve_type = MONOTONE_HERMITE;
    d->channel[ch].curve_num_nodes = 0;
  }

  piece->data = d;
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_satcurve_data_t *d = piece->data;
  if(!d)
    return;

  for(int ch = 0; ch < DT_IOP_SATCURVE_CHANNELS; ch++)
  {
    if(d->channel[ch].curve)
      dt_draw_curve_destroy(d->channel[ch].curve);
    dt_free_align(d->channel[ch].lut);
  }

  dt_free_align(d);
  piece->data = NULL;
}

static void _build_jzazbz(dt_colormatrix_t inputmatrix, float *lut)
{
  dt_colormatrix_t inputmatrix_trans;
  dt_colormatrix_transpose(inputmatrix_trans, inputmatrix);

  float sampler[LUT_ELEM] DT_ALIGNED_ARRAY = { 0.f };

  DT_OMP_FOR(reduction(max : sampler[:LUT_ELEM]) collapse(3))
  for(int r = 0; r < DT_IOP_SATCURVE_GAMUT_STEPS; r++)
    for(int g = 0; g < DT_IOP_SATCURVE_GAMUT_STEPS; g++)
      for(int b = 0; b < DT_IOP_SATCURVE_GAMUT_STEPS; b++)
      {
        const dt_aligned_pixel_t rgb = {
            r / (float)(DT_IOP_SATCURVE_GAMUT_STEPS - 1),
            g / (float)(DT_IOP_SATCURVE_GAMUT_STEPS - 1),
            b / (float)(DT_IOP_SATCURVE_GAMUT_STEPS - 1),
            0.f};

        dt_aligned_pixel_t xyz, jab;
        dt_apply_transposed_color_matrix(rgb, inputmatrix_trans, xyz);
        dt_XYZ_2_JzAzBz(xyz, jab);

        const float sat = jab[0] > 1e-6f ? dt_fast_hypotf(jab[1], jab[2]) / jab[0] : 0.f;
        int index = roundf((LUT_ELEM - 1) * (atan2f(jab[2], jab[1]) + M_PI_F) / DT_2PI_F);
        index = index < 0 ? LUT_ELEM - 1 : (index >= LUT_ELEM ? 0 : index);
        sampler[index] = MAX(sampler[index], sat);
      }

  dt_gamut_smooth(sampler, lut);
}

static dt_gamut_builder_t _gamut_builder(const dt_iop_satcurve_formula_t formula)
{
  return formula == DT_IOP_SATCURVE_DTUCS ? dt_UCS_22_build_gamut_LUT : _build_jzazbz;
}

static void _resolve_gamut(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_satcurve_data_t *const d = piece->data;
  const dt_iop_order_iccprofile_info_t *const profile = piece->plan.profile;
  dt_gamut_resolve(&piece->analysis_hash, profile, _gamut_builder(d->formula), d->gamut_lut);
  dt_colormatrix_mul(d->from_pipe, profile->matrix_in_transposed, XYZ_D50_to_D65_CAT16_trans);
  dt_colormatrix_mul(d->to_pipe, XYZ_D65_to_D50_CAT16_trans, profile->matrix_out_transposed);
}

// Synchronizes a dt_draw_curve_t (identified by its curve/curve_type/
// curve_num_nodes triple) with the given channel params, then recomputes
// its sampled values into out_values (length res). If the curve topology
// (type or node count) changed, the curve is destroyed and rebuilt from
// scratch; otherwise the existing curve's points are just updated in place
// (cheaper, and needed so the GUI curve keeps its identity while dragging).
// Shared by the pipe-data LUT sync (sync_channel_curve) and the GUI preview
// sync (_sync_gui_curve), which previously duplicated this verbatim.
static void _sync_curve_and_calc_values(dt_draw_curve_t **curve,
                                        int *curve_type,
                                        int *curve_num_nodes,
                                        const dt_iop_satcurve_channel_params_t *src,
                                        float *const restrict out_values,
                                        const int res)
{
  if(*curve_type != src->curve_type || *curve_num_nodes != src->curve_num_nodes)
  {
    if(*curve)
      dt_draw_curve_destroy(*curve);
    *curve = dt_draw_curve_new(0.f, 1.f, src->curve_type);
    *curve_type = src->curve_type;
    *curve_num_nodes = src->curve_num_nodes;

    for(int i = 0; i < src->curve_num_nodes; i++)
      dt_draw_curve_add_point(*curve, src->curve[i].x, src->curve[i].y);
  }
  else
  {
    for(int i = 0; i < src->curve_num_nodes; i++)
      dt_draw_curve_set_point(*curve, i, src->curve[i].x, src->curve[i].y);
  }

  dt_draw_curve_calc_values(*curve, 0.f, 1.f, res, NULL, out_values);
}

static void sync_channel_curve(dt_iop_satcurve_channel_data_t *dst,
                               const dt_iop_satcurve_channel_params_t *src)
{
  _sync_curve_and_calc_values(&dst->curve, &dst->curve_type, &dst->curve_num_nodes,
                              src, dst->lut, DT_IOP_SATCURVE_RES);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_satcurve_data_t *d = piece->data;
  const dt_iop_satcurve_params_t *p = (const dt_iop_satcurve_params_t *)p1;

  piece->resolve = _resolve_gamut;
  d->formula = p->formula;

  for(int ch = 0; ch < DT_IOP_SATCURVE_CHANNELS; ch++)
    sync_channel_curve(&d->channel[ch], &p->channel[ch]);

  d->neutral = channel_is_neutral(&d->channel[0]) && channel_is_neutral(&d->channel[1]);
  d->radius = p->formula == DT_IOP_SATCURVE_DTUCS && p->use_guided_filter && p->gf_radius >= .5f
    ? MAX(1, (int)p->gf_radius) : 0;
  d->feathering = MAX(.01f, p->gf_feathering * .01f);
  d->gf_protect_from = p->gf_protect_from;
  d->gf_protect_to = p->gf_protect_to;
  d->noise_protection = p->noise_protection;
  piece->region = d->radius ? DT_DEV_REGION_WINDOW : DT_DEV_REGION_POINTWISE;
}

void init_presets(dt_iop_module_so_t *self)
{
  dt_iop_satcurve_params_t p = {0};

  reset_params(&p);
  dt_gui_presets_add_generic(_("neutral"), self->op, self->version(),
                             &p, sizeof(p), TRUE, DEVELOP_BLEND_CS_RGB_SCENE);

  reset_params(&p);
  p.channel[DT_IOP_SATCURVE_CHANNEL_SATURATION].curve[0].y = .60f;
  p.channel[DT_IOP_SATCURVE_CHANNEL_SATURATION].curve[1].y = .55f;
  dt_gui_presets_add_generic(_("gentle saturation"), self->op, self->version(),
                             &p, sizeof(p), TRUE, DEVELOP_BLEND_CS_RGB_SCENE);

  reset_params(&p);
  p.channel[DT_IOP_SATCURVE_CHANNEL_SATURATION].curve_num_nodes = 3;
  p.channel[DT_IOP_SATCURVE_CHANNEL_SATURATION].curve[1] = (dt_iop_satcurve_node_t){.45f, .62f};
  p.channel[DT_IOP_SATCURVE_CHANNEL_SATURATION].curve[2] = (dt_iop_satcurve_node_t){1.f, .42f};
  dt_gui_presets_add_generic(_("protect saturated colors"), self->op, self->version(),
                             &p, sizeof(p), TRUE, DEVELOP_BLEND_CS_RGB_SCENE);

  reset_params(&p);
  p.channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE].curve[0].y = .56f;
  p.channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE].curve[1].y = .54f;
  dt_gui_presets_add_generic(_("gentle brilliance"), self->op, self->version(),
                             &p, sizeof(p), TRUE, DEVELOP_BLEND_CS_RGB_SCENE);

  reset_params(&p);
  p.channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE].curve_num_nodes = 3;
  p.channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE].curve[1] = (dt_iop_satcurve_node_t){.40f, .58f};
  p.channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE].curve[2] = (dt_iop_satcurve_node_t){1.f, .48f};
  dt_gui_presets_add_generic(_("bright mids, protect extremes"), self->op, self->version(),
                             &p, sizeof(p), TRUE, DEVELOP_BLEND_CS_RGB_SCENE);
}

static inline int add_node_to_channel(dt_iop_satcurve_channel_params_t *c, const float x, const float y)
{
  if(c->curve_num_nodes >= DT_IOP_SATCURVE_MAXNODES)
    return -1;

  int at = 0;
  while(at < c->curve_num_nodes && c->curve[at].x < x)
    at++;

  if((at && x - c->curve[at - 1].x < DT_IOP_SATCURVE_MIN_X_DISTANCE) || (at < c->curve_num_nodes && c->curve[at].x - x < DT_IOP_SATCURVE_MIN_X_DISTANCE))
    return -1;

  for(int i = c->curve_num_nodes; i > at; i--)
    c->curve[i] = c->curve[i - 1];
  c->curve[at] = (dt_iop_satcurve_node_t){x, y};
  c->curve_num_nodes++;
  return at;
}

static void _get_graph_geometry(const GtkAllocation *a, float *x0, float *y0, float *w, float *h)
{
  *x0 = DT_IOP_SATCURVE_INSET;
  *y0 = DT_IOP_SATCURVE_INSET;
  *w = MAX(1, a->width - 2 * DT_IOP_SATCURVE_INSET);
  *h = MAX(1, a->height - 2 * DT_IOP_SATCURVE_INSET - DT_IOP_SATCURVE_GRADIENT_GAP - DT_IOP_SATCURVE_GRADIENT_SIZE);
}

static void _histogram_changed(dt_iop_module_t *self)
{
  const dt_iop_satcurve_gui_data_t *const g = self->gui_data;
  gtk_widget_queue_draw(GTK_WIDGET(g->area));
}

static void _draw_sat_histogram(cairo_t *cr, const dt_iop_satcurve_gui_data_t *g, const int w, const int h)
{
  if(!g->histogram.buf) return;
  const float *const counts = g->histogram.buf;
  float maximum = 0.f;
  for(int i = 0; i < DT_IOP_SATCURVE_HIST_RES; i++)
    maximum = MAX(maximum, counts[i]);
  const float hist_max = log1pf(maximum);
  cairo_save(cr);
  cairo_set_source_rgba(cr, .8, .8, .8, .30);
  cairo_move_to(cr, 0, h);

  for(int i = 0; i < DT_IOP_SATCURVE_HIST_RES; i++)
  {
    const float x = w * i / (float)(DT_IOP_SATCURVE_HIST_RES - 1);
    const float y = h * (1.f - log1pf(counts[i]) / hist_max);
    cairo_line_to(cr, x, y);
  }

  cairo_line_to(cr, w, h);
  cairo_close_path(cr);
  cairo_fill(cr);
  cairo_restore(cr);

}

static void _draw_sat_picker(cairo_t *cr, dt_iop_module_t *self, const int w, const int h)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  if(!g->picker_valid)
    return;
  if(self->request_color_pick != DT_REQUEST_COLORPICK_MODULE)
    return;

  const float x_mean = CLAMP(g->picked_s, 0.f, 1.f) * w;
  const float x_min = CLAMP(g->picked_s_min, 0.f, 1.f) * w;
  const float x_max = CLAMP(g->picked_s_max, 0.f, 1.f) * w;

  cairo_save(cr);

  cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.20);
  cairo_rectangle(cr, x_min, 0, MAX(1.f, x_max - x_min), h);
  cairo_fill(cr);

  cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 1.0);
  cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(1.2));
  cairo_move_to(cr, x_mean, 0);
  cairo_line_to(cr, x_mean, h);
  cairo_stroke(cr);

  cairo_restore(cr);
}

static void _draw_channel_curve(cairo_t *cr,
                                const dt_iop_satcurve_channel_params_t *cp,
                                const dt_iop_satcurve_gui_channel_t *gc,
                                const int selected,
                                const gboolean active,
                                const int w, const int h,
                                const double r, const double g, const double b)
{
  cairo_save(cr);

  cairo_set_source_rgba(cr, r, g, b, active ? .95 : .50);
  cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(active ? 2.0 : 1.2));
  cairo_move_to(cr, 0, h * (1.f - gc->draw_ys[0]));
  for(int i = 1; i < DT_IOP_SATCURVE_RES; i++)
  {
    const float x = w * i / (float)(DT_IOP_SATCURVE_RES - 1);
    const float y = h * (1.f - gc->draw_ys[i]);
    cairo_line_to(cr, x, y);
  }
  cairo_stroke(cr);

  if(active)
  {
    cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(1.0));
    for(int i = 0; i < cp->curve_num_nodes; i++)
    {
      const float px = w * cp->curve[i].x;
      const float py = h * (1.f - cp->curve[i].y);
      cairo_arc(cr, px, py, DT_PIXEL_APPLY_DPI(i == selected ? 5 : 3), 0, DT_2PI_F);
      cairo_stroke(cr);
    }
  }

  cairo_restore(cr);
}

static void _sync_gui_curve(dt_iop_satcurve_gui_channel_t *gc,
                            const dt_iop_satcurve_channel_params_t *cp)
{
  _sync_curve_and_calc_values(&gc->curve, &gc->curve_type, &gc->curve_num_nodes,
                              cp, gc->draw_ys, DT_IOP_SATCURVE_RES);
}

static gboolean area_draw(GtkWidget *widget, cairo_t *cr, dt_iop_module_t *self)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_params_t *p = self->params;

  GtkAllocation a;
  gtk_widget_get_allocation(widget, &a);

  float gx0, gy0, gw, gh;
  _get_graph_geometry(&a, &gx0, &gy0, &gw, &gh);

  cairo_set_source_rgb(cr, .15, .15, .15);
  cairo_paint(cr);

  cairo_save(cr);
  cairo_translate(cr, gx0, gy0);

  for(int ch = 0; ch < DT_IOP_SATCURVE_CHANNELS; ch++)
    _sync_gui_curve(&g->channel[ch], &p->channel[ch]);

  _draw_sat_histogram(cr, g, (int)gw, (int)gh);
  _draw_sat_picker(cr, self, (int)gw, (int)gh);

  cairo_set_source_rgba(cr, 1, 1, 1, .08);
  cairo_set_line_width(cr, 1.0);
  for(int i = 0; i <= 4; i++)
  {
    const float y = gh * i / 4.f;
    cairo_move_to(cr, 0, y);
    cairo_line_to(cr, gw, y);
  }
  for(int i = 0; i <= 4; i++)
  {
    const float x = gw * i / 4.f;
    cairo_move_to(cr, x, 0);
    cairo_line_to(cr, x, gh);
  }
  cairo_stroke(cr);

  _draw_channel_curve(cr,
                      &p->channel[DT_IOP_SATCURVE_CHANNEL_SATURATION],
                      &g->channel[DT_IOP_SATCURVE_CHANNEL_SATURATION],
                      g->active_channel == DT_IOP_SATCURVE_CHANNEL_SATURATION ? g->selected : -1,
                      g->active_channel == DT_IOP_SATCURVE_CHANNEL_SATURATION,
                      (int)gw, (int)gh,
                      .90, .90, .90);

  _draw_channel_curve(cr,
                      &p->channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE],
                      &g->channel[DT_IOP_SATCURVE_CHANNEL_BRILLIANCE],
                      g->active_channel == DT_IOP_SATCURVE_CHANNEL_BRILLIANCE ? g->selected : -1,
                      g->active_channel == DT_IOP_SATCURVE_CHANNEL_BRILLIANCE,
                      (int)gw, (int)gh,
                      1.00, .65, .20);

  cairo_restore(cr);

  // Saturation axis gradient: white at zero saturation, purple/magenta
  // {0.5, 0.0, 0.5} at full saturation, matching the mask preview and the
  // chroma gradient end color in blend_gui.c.
  cairo_pattern_t *grad = cairo_pattern_create_linear(gx0, 0.0, gx0 + gw, 0.0);
  cairo_pattern_add_color_stop_rgba(grad, 0.0, 1.0, 1.0, 1.0, 1.0);
  cairo_pattern_add_color_stop_rgba(grad, 1.0, 0.5, 0.0, 0.5, 1.0);
  cairo_rectangle(cr, gx0, gy0 + gh + DT_IOP_SATCURVE_GRADIENT_GAP, gw, DT_IOP_SATCURVE_GRADIENT_SIZE);
  cairo_set_source(cr, grad);
  cairo_fill(cr);
  cairo_pattern_destroy(grad);

  return FALSE;
}

// Returns the index of the curve node nearest to (x, y) in normalized graph
// coordinates, within the shared grab radius, or -1 if none is close enough.
// Picking the nearest (rather than the first within range) avoids ambiguities
// when two nodes sit close together. This is what makes a node moveable on
// hover: the motion handler drags g->selected, the scroll handler nudges it,
// and the draw code renders it larger.
static inline int _node_hit_at(const dt_iop_satcurve_channel_params_t *cp,
                               const float x, const float y)
{
  int nearest = -1;
  float best = DT_IOP_SATCURVE_NODE_GRAB_SQ;
  for(int i = 0; i < cp->curve_num_nodes; i++)
  {
    const float dx = x - cp->curve[i].x;
    const float dy = y - cp->curve[i].y;
    const float d2 = dx * dx + dy * dy;
    if(d2 < best)
    {
      best = d2;
      nearest = i;
    }
  }
  return nearest;
}

static void area_button_press(GtkGestureSingle *gesture,
                              gint n_press,
                              gdouble x,
                              gdouble y,
                              dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  const int button = gtk_gesture_single_get_current_button(gesture);
  if(button != GDK_BUTTON_PRIMARY && button != GDK_BUTTON_SECONDARY)
    return;

  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_channel_params_t *cp = get_active_channel_params(self);
  dt_iop_satcurve_gui_channel_t *gc = get_active_gui_channel(self);

  GtkWidget *widget = dt_gui_get_widget(gesture);
  GtkAllocation a;
  gtk_widget_get_allocation(widget, &a);

  // keep the existing resize-handle guard: pointer-position based, so it
  // still applies regardless of whether the handle strip's own gesture
  // claims the event first.
  if(y >= a.height - DT_RESIZE_HANDLE_SIZE)
    return;

  float gx0, gy0, w, h;
  _get_graph_geometry(&a, &gx0, &gy0, &w, &h);

  const float nx = CLAMP((x - gx0) / w, 0.f, 1.f);
  const float ny = CLAMP(1.f - (y - gy0) / h, 0.f, 1.f);

  int hit = _node_hit_at(cp, nx, ny);

  if(button == GDK_BUTTON_PRIMARY)
  {
    // a double-click resets the curve of the active channel
    if(n_press >= 2)
    {
      reset_channel_curve(cp);
      g->selected = -1;
      dt_dev_add_history_item(darktable.develop, self, TRUE);
      gtk_widget_queue_draw(widget);
    }
    else
    {
      if(hit < 0 && cp->curve_num_nodes < DT_IOP_SATCURVE_MAXNODES)
        hit = add_node_to_channel(cp, nx, CLAMP(dt_draw_curve_calc_value(gc->curve, nx), 0.f, 1.f));

      g->selected = hit;
      g->dragging = hit >= 0;
    }
    return;
  }

  // right-click: reset the node to neutral, or delete it (Ctrl keeps it)
  if(hit >= 0)
  {
    if(dt_modifier_is(dt_key_modifier_state(), GDK_CONTROL_MASK) || cp->curve_num_nodes <= 2)
    {
      cp->curve[hit].y = .5f;
    }
    else
    {
      for(int i = hit; i < cp->curve_num_nodes - 1; i++)
        cp->curve[i] = cp->curve[i + 1];
      cp->curve_num_nodes--;
    }
    g->selected = -1;
    dt_dev_add_history_item(darktable.develop, self, TRUE);
    gtk_widget_queue_draw(widget);
  }
}

static void area_button_release(GtkGestureSingle *gesture,
                                gint n_press,
                                gdouble x,
                                gdouble y,
                                dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  if(g->dragging)
  {
    g->dragging = FALSE;
    dt_dev_add_history_item(darktable.develop, self, TRUE);
  }
}

static void area_scroll_notify(GtkEventControllerScroll *controller, gdouble dx, gdouble dy,
                               dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_channel_params_t *cp = get_active_channel_params(self);

  if(g->selected < 0 || dy == 0.0)
    return;

  const float step = 0.02f * (dt_modifier_is(dt_key_modifier_state(), GDK_CONTROL_MASK) ? 5.0f : 1.0f);
  const int n = g->selected;
  cp->curve[n].y = CLAMP(cp->curve[n].y - dy * step, 0.f, 1.f);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
  gtk_widget_queue_draw(dt_gui_get_widget(controller));
}

static void area_motion_notify(GtkEventControllerMotion *controller, gdouble x, gdouble y,
                               dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_channel_params_t *cp = get_active_channel_params(self);

  GtkWidget *widget = dt_gui_get_widget(controller);
  GtkAllocation a;
  gtk_widget_get_allocation(widget, &a);

  float gx0, gy0, w, h;
  _get_graph_geometry(&a, &gx0, &gy0, &w, &h);

  // Dragging a node that was grabbed by a button press.
  if(g->dragging && g->selected >= 0)
  {
    const float nx = CLAMP((x - gx0) / w, 0.f, 1.f);
    const int n = g->selected;

    if(n == 0)
      cp->curve[n].x = 0.f;
    else if(n == cp->curve_num_nodes - 1)
      cp->curve[n].x = 1.f;
    else
      cp->curve[n].x = CLAMP(nx,
                             cp->curve[n - 1].x + DT_IOP_SATCURVE_MIN_X_DISTANCE,
                             cp->curve[n + 1].x - DT_IOP_SATCURVE_MIN_X_DISTANCE);

    cp->curve[n].y = CLAMP(1.f - (y - gy0) / h, 0.f, 1.f);
    dt_dev_add_history_item(darktable.develop, self, FALSE);
    gtk_widget_queue_draw(widget);
    return;
  }

  // Otherwise, pick up the node under the pointer so it becomes moveable: a
  // subsequent press drags it, the scroll wheel nudges it, and it is drawn
  // highlighted. Hit-test only inside the graph rectangle -- clamping would
  // otherwise grab an endpoint node from the inset/gradient margin.
  const gboolean inside = x >= gx0 && x <= gx0 + w && y >= gy0 && y <= gy0 + h;

  int hit = -1;
  if(inside)
  {
    const float nx = (x - gx0) / w;
    const float ny = 1.f - (y - gy0) / h;
    hit = _node_hit_at(cp, nx, ny);
  }

  if(hit != g->selected)
  {
    g->selected = hit;
    gtk_widget_queue_draw(widget);
    if(g->selected >= 0)
      gtk_widget_grab_focus(widget);
  }
}

void color_picker_apply(dt_iop_module_t *self, GtkWidget *widget, dt_dev_pixelpipe_t *pipe)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  if(!g)
    return;

  const dt_iop_order_iccprofile_info_t *work_profile =
      dt_ioppr_get_iop_work_profile_info(self, self->dev->iop);
  if(!work_profile)
    return;

  dt_colormatrix_t from_pipe;
  dt_colormatrix_mul(from_pipe, work_profile->matrix_in_transposed, XYZ_D50_to_D65_CAT16_trans);
  const dt_iop_satcurve_formula_t formula = ((const dt_iop_satcurve_params_t *)self->params)->formula;
  dt_gamut_resolve(&g->gamut_hash, work_profile, _gamut_builder(formula), g->gamut_lut);

  const dt_iop_roi_t roi = { .width = 3, .height = 1, .scale = 1.f };
  dt_aligned_pixel_t values[3], guide[3];
  copy_pixel(values[0], self->picked_color);
  copy_pixel(values[1], self->picked_color_min);
  copy_pixel(values[2], self->picked_color_max);
  float coordinates[3];
  dt_halide_buffer_t src, rgb, mask;
  dt_halide_bind(&src, &roi, values);
  dt_halide_bind(&rgb, &roi, guide);
  dt_halide_bind_channels(&mask, &roi, coordinates, 1);
  dt_halide_buffer_t *const gamut = dt_halide_table(g->gamut_lut, LUT_ELEM);
  const int err = dt_halide_backend(NULL)->satcurve_guide(
    &src.buffer, &gamut->buffer, DT_HALIDE_MATRIX(from_pipe), Y_to_dt_UCS_L_star(1.f),
    formula == DT_IOP_SATCURVE_DTUCS, &rgb.buffer, &mask.buffer);
  dt_halide_free(gamut);
  g->picker_valid = !err;
  if(!err)
  {
    g->picked_s = coordinates[0];
    g->picked_s_min = coordinates[1];
    g->picked_s_max = coordinates[2];
  }

  gtk_widget_queue_draw(GTK_WIDGET(g->area));
}

// Toggle the saturation-mask preview, following the standard pattern used by
// other mask preview controls in darktable.
static void show_saturation_mask_callback(GtkToggleButton *button, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_request_focus(self);

  if(self->request_mask_display)
  {
    dt_control_log(_("cannot display saturation masks while the blending mask is displayed"));
    DT_ENTER_GUI_UPDATE();
    gtk_toggle_button_set_active(button, FALSE);
    DT_LEAVE_GUI_UPDATE();
    dt_iop_request_operation_display(self, FALSE);
    return;
  }

  const gboolean display = gtk_toggle_button_get_active(button);
  if(display && !self->enabled)
    dt_dev_add_history_item(darktable.develop, self, TRUE);
  dt_iop_request_operation_display(self, display);
}

void gui_focus(dt_iop_module_t *self, gboolean in)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  if(!in)
  {
    dt_iop_color_picker_reset(self, FALSE);

    // Reset the mask preview when leaving the module.
    if(self->request_operation_display)
    {
      dt_iop_request_operation_display(self, FALSE);
      DT_ENTER_GUI_UPDATE();
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->show_saturation_mask), FALSE);
      DT_LEAVE_GUI_UPDATE();
    }
  }
}

static void _channel_tabs_switch_callback(GtkNotebook *notebook,
                                          GtkWidget *page,
                                          guint page_num,
                                          dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  if(!g)
    return;

  g->active_channel = (page_num == 1)
                          ? DT_IOP_SATCURVE_CHANNEL_BRILLIANCE
                          : DT_IOP_SATCURVE_CHANNEL_SATURATION;
  g->selected = -1;

  gtk_widget_queue_draw(GTK_WIDGET(g->area));
}

static void _protect_center_width_changed(GtkWidget *widget, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();

  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_params_t *p = self->params;

  const float center = dt_bauhaus_slider_get(g->gf_protect_center);
  const float width = dt_bauhaus_slider_get(g->gf_protect_width);

  protect_center_width_to_from_to(center, width, &p->gf_protect_from, &p->gf_protect_to);

  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *widget, void *previous)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  dt_iop_satcurve_params_t *p = self->params;
  if(!g)
    return;

  // g->formula is a _from_params widget: the framework already commits
  // the history item internally after this callback returns (Path A).
  // No manual dt_dev_add_history_item() needed here.
  if(!widget || widget == g->formula)
    gtk_widget_queue_draw(GTK_WIDGET(g->area));

  if(!widget || widget == g->use_guided_filter || widget == g->formula)
  {
    const gboolean guided_filter_available = p->formula == DT_IOP_SATCURVE_DTUCS;
    gtk_widget_set_sensitive(g->use_guided_filter, guided_filter_available);
    gtk_widget_set_sensitive(g->gf_radius, guided_filter_available && p->use_guided_filter);
    gtk_widget_set_sensitive(g->gf_feathering, guided_filter_available && p->use_guided_filter);
    gtk_widget_set_sensitive(g->gf_protect_center, guided_filter_available && p->use_guided_filter);
    gtk_widget_set_sensitive(g->gf_protect_width, guided_filter_available && p->use_guided_filter);
    gtk_widget_set_sensitive(g->noise_protection, guided_filter_available && p->use_guided_filter);
  }
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  const dt_iop_satcurve_params_t *p = self->params;
  if(!g)
    return;

  if(g->formula)
    dt_bauhaus_combobox_set(g->formula, p->formula);

  dt_bauhaus_toggle_set(g->use_guided_filter, p->use_guided_filter);

  if(g->notebook)
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g->notebook),
                                  g->active_channel == DT_IOP_SATCURVE_CHANNEL_BRILLIANCE ? 1 : 0);

  float center, width;
  protect_from_to_to_center_width(p->gf_protect_from, p->gf_protect_to, &center, &width);
  dt_bauhaus_slider_set(g->gf_protect_center, center);
  dt_bauhaus_slider_set(g->gf_protect_width, width);

  if(g->area)
    gtk_widget_queue_draw(GTK_WIDGET(g->area));

  gui_changed(self, NULL, NULL);
}

void gui_cleanup(dt_iop_module_t *self)
{
  dt_iop_satcurve_gui_data_t *g = self->gui_data;
  if(!g)
    return;

  for(int ch = 0; ch < DT_IOP_SATCURVE_CHANNELS; ch++)
    if(g->channel[ch].curve)
      dt_draw_curve_destroy(g->channel[ch].curve);

  dt_preview_data_free(&g->histogram);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_satcurve_gui_data_t *g = IOP_GUI_ALLOC(satcurve);
  const dt_iop_satcurve_params_t *p = self->default_params;

  g->selected = -1;
  g->dragging = FALSE;
  g->active_channel = DT_IOP_SATCURVE_CHANNEL_SATURATION;

  for(int ch = 0; ch < DT_IOP_SATCURVE_CHANNELS; ch++)
  {
    g->channel[ch].curve_type = p->channel[ch].curve_type;
    g->channel[ch].curve_num_nodes = p->channel[ch].curve_num_nodes;
    g->channel[ch].curve = dt_draw_curve_new(0.f, 1.f, p->channel[ch].curve_type);

    for(int i = 0; i < p->channel[ch].curve_num_nodes; i++)
      dt_draw_curve_add_point(g->channel[ch].curve,
                              p->channel[ch].curve[i].x,
                              p->channel[ch].curve[i].y);
  }

  dt_preview_data_alloc(&g->histogram, self);
  g->histogram.changed = _histogram_changed;

  g->picker_valid = FALSE;
  g->picked_s = g->picked_s_min = g->picked_s_max = 0.f;

  self->widget = dt_gui_vbox();
  GtkWidget *curve_box = dt_gui_vbox();

  static dt_action_def_t notebook_def = {};

  g->notebook = dt_ui_notebook_new(&notebook_def);
  gtk_notebook_set_show_border(g->notebook, FALSE);
  gtk_notebook_set_scrollable(g->notebook, FALSE);
  gtk_notebook_popup_disable(g->notebook);

  GtkWidget *page_sat = dt_ui_notebook_page(g->notebook, N_("saturation"), NULL);
  GtkWidget *page_bri = dt_ui_notebook_page(g->notebook, N_("brilliance"), NULL);
  gtk_widget_set_size_request(page_sat, -1, 0);
  gtk_widget_set_size_request(page_bri, -1, 0);

  gtk_notebook_set_current_page(g->notebook, 0);

  g_signal_connect(G_OBJECT(g->notebook), "switch-page",
                   G_CALLBACK(_channel_tabs_switch_callback), self);

  dt_action_define_iop(self, NULL, N_("page"), GTK_WIDGET(g->notebook), &notebook_def);

  dt_gui_box_add(curve_box, GTK_WIDGET(g->notebook));

  g->area = GTK_DRAWING_AREA(dt_ui_resize_wrap(NULL, 0, "plugins/darkroom/satcurve/graph_height"));
  gtk_widget_set_size_request(GTK_WIDGET(g->area), -1, DT_PIXEL_APPLY_DPI(180));
  g_signal_connect(G_OBJECT(g->area), "draw", G_CALLBACK(area_draw), self);
  dt_gui_connect_click(GTK_WIDGET(g->area), area_button_press, area_button_release, self);
  dt_gui_connect_motion(GTK_WIDGET(g->area), area_motion_notify, NULL, NULL, self);
  dt_gui_connect_scroll(GTK_WIDGET(g->area), GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE,
                        area_scroll_notify, self);
  dt_gui_box_add(curve_box, GTK_WIDGET(g->area));
  dt_action_define_iop(self, NULL, N_("curve"), curve_box, NULL);
  dt_gui_box_add(self->widget, curve_box);

  GtkWidget *main_vbox = self->widget;

  GtkWidget *controls_hbox = dt_gui_hbox();
  gtk_box_set_spacing(GTK_BOX(controls_hbox), DT_PIXEL_APPLY_DPI(5));

  g->colorpicker = dt_color_picker_new_with_cst(self, DT_COLOR_PICKER_POINT, NULL, IOP_CS_RGB);
  gtk_widget_set_tooltip_text(g->colorpicker, _("pick saturation from image"));

  // Toggle button for the saturation-mask preview.
  g->show_saturation_mask = dtgtk_togglebutton_new(dtgtk_cairo_paint_showmask, 0, NULL);
  gtk_widget_set_tooltip_text(g->show_saturation_mask, _("display saturation mask"));
  g_signal_connect(G_OBJECT(g->show_saturation_mask), "toggled",
                   G_CALLBACK(show_saturation_mask_callback), self);

  gtk_box_pack_start(GTK_BOX(controls_hbox), g->colorpicker, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(controls_hbox), g->show_saturation_mask, FALSE, FALSE, 0);

  // Temporarily set packing target to controls_hbox
  self->widget = controls_hbox;

  g->formula = dt_bauhaus_combobox_from_params(self, "formula");
  dt_bauhaus_combobox_add(g->formula, _("JzAzBz"));
  dt_bauhaus_combobox_add(g->formula, _("darktable UCS"));
  gtk_widget_set_tooltip_text(g->formula,
                              _("choose the perceptual saturation definition used by both curves"));

  // Expand to fill remaining horizontal space and align the widget to the right end
  gtk_widget_set_hexpand(g->formula, TRUE);
  gtk_widget_set_halign(g->formula, GTK_ALIGN_END);

  // Restore main container packing target
  self->widget = main_vbox;
  dt_gui_box_add(self->widget, controls_hbox);

  GtkWidget *gf_box = dt_gui_vbox();
  dt_gui_new_collapsible_section(&g->gf_section,
                                 "plugins/darkroom/satcurve/expand_guided_filter",
                                 _("guided filter"),
                                 GTK_BOX(gf_box), DT_ACTION(self));

  dt_iop_module_t *gf_section =
      DT_IOP_SECTION_FOR_PARAMS(self, NULL, g->gf_section.container);

  g->use_guided_filter = dt_bauhaus_toggle_from_params(gf_section, "use_guided_filter");
  gtk_widget_set_tooltip_text(g->use_guided_filter,
                              _("spatially modulate the strength of the curves with an edge-aware "
                                "guided filter, based on local saturation, to reduce halos"));

  g->gf_radius = dt_bauhaus_slider_from_params(gf_section, "gf_radius");
  dt_bauhaus_slider_set_format(g->gf_radius, _("px"));
  dt_bauhaus_slider_set_digits(g->gf_radius, 1);
  gtk_widget_set_tooltip_text(g->gf_radius, _("size of the neighborhood used to guide the filter"));

  g->gf_feathering = dt_bauhaus_slider_from_params(gf_section, "gf_feathering");
  dt_bauhaus_slider_set_digits(g->gf_feathering, 1);
  gtk_widget_set_tooltip_text(g->gf_feathering,
                              _("precision of the feathering: higher values produce softer, "
                                "less edge-sensitive transitions"));

  g->gf_protect_center = dt_bauhaus_slider_new_with_range(
      self, 0.0f, 0.5f, 0.f, 0.0f, 3);
  dt_bauhaus_widget_set_label(g->gf_protect_center, NULL, _("protect near-neutrals"));
  dt_bauhaus_slider_set_factor(g->gf_protect_center, 100.0f);
  dt_bauhaus_slider_set_format(g->gf_protect_center, "%");
  dt_bauhaus_slider_set_digits(g->gf_protect_center, 1);
  gtk_widget_set_tooltip_text(g->gf_protect_center,
                              _("center of the saturation range protected from the guided filter"));
  g_signal_connect(G_OBJECT(g->gf_protect_center), "value-changed",
                   G_CALLBACK(_protect_center_width_changed), self);
  gtk_box_pack_start(GTK_BOX(gf_section->widget), g->gf_protect_center, TRUE, TRUE, 0);

  g->gf_protect_width = dt_bauhaus_slider_new_with_range(
      self, 0.0f, 0.3f, 0.f, 0.00f, 3);
  dt_bauhaus_widget_set_label(g->gf_protect_width, NULL, _("protection transition width"));
  dt_bauhaus_slider_set_format(g->gf_protect_width, "%");
  dt_bauhaus_slider_set_digits(g->gf_protect_width, 0);
  gtk_widget_set_tooltip_text(g->gf_protect_width,
                              _("width of the smooth transition around the protected center; wider "
                                "values give a gentler, less abrupt protection falloff"));
  g_signal_connect(G_OBJECT(g->gf_protect_width), "value-changed",
                   G_CALLBACK(_protect_center_width_changed), self);
  gtk_box_pack_start(GTK_BOX(gf_section->widget), g->gf_protect_width, TRUE, TRUE, 0);

  g->noise_protection = dt_bauhaus_slider_from_params(gf_section, "noise_protection");
  dt_bauhaus_slider_set_digits(g->noise_protection, 2);
  dt_bauhaus_slider_set_format(g->noise_protection, "%");
  gtk_widget_set_tooltip_text(g->noise_protection,
                              _("limit curve changes in noisy or uncertain regions"));

  dt_gui_box_add(self->widget, gf_box);
}

void init(dt_iop_module_t *self)
{
  self->params = calloc(1, sizeof(dt_iop_satcurve_params_t));
  self->default_params = calloc(1, sizeof(dt_iop_satcurve_params_t));
  self->params_size = sizeof(dt_iop_satcurve_params_t);
  self->gui_data = NULL;

  reset_params(self->params);
  reset_params(self->default_params);
}

void cleanup(dt_iop_module_t *self)
{
  free(self->params);
  self->params = NULL;
  free(self->default_params);
  self->default_params = NULL;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
