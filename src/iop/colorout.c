/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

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
#include "common/color_output.h"
#include "common/colorspaces.h"
#include "common/hdr-transfer.h"
#include "common/colorspaces_inline_conversions.h"
#include "common/dttypes.h"
#include "common/imagebuf.h"
#include "common/iop_profile.h"
#include "common/utility.h"
#include "control/conf.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/imageop_math.h"
#include "gui/accelerators.h"
#include "gui/color_target.h"
#include "gui/gtk.h"
#include "halide/trc.h"
#include "iop/iop_api.h"

#include <gdk/gdkkeysyms.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// max iccprofile file name length
// must be in synch with dt_colorspaces_color_profile_t
#define DT_IOP_COLOR_ICC_LEN 512
#define LUT_SAMPLES 0x10000

DT_MODULE_INTROSPECTION(6, dt_iop_colorout_params_t)

typedef struct dt_iop_colorout_data_t
{
  dt_colorspaces_color_profile_type_t type;
  int hdr_transfer;
  float lut[3][LUT_SAMPLES];
  dt_colormatrix_t cmatrix;
  cmsHTRANSFORM xform;
  dt_halide_trc_t shaper;
  float unbounded_coeffs[3][3]; // for extrapolation of shaper curves
  // the gamut warning: a pixel's fourth channel takes the dt_color_fit_t
  // of its color for the volume of the output, an RGB range or else an ICC
  // profile. the end of the pipe paints it
  dt_hash_t resolved;
  gboolean warn;
  dt_color_range_t range;
  dt_color_gamut_t *gamut;
} dt_iop_colorout_data_t;

typedef struct dt_iop_colorout_params_t
{
  dt_colorspaces_color_profile_type_t type; // $DEFAULT: DT_COLORSPACE_SRGB
  char filename[DT_IOP_COLOR_ICC_LEN];
  dt_iop_color_intent_t intent; // $DEFAULT: DT_INTENT_PERCEPTUAL
  gboolean bpc; // $DEFAULT: TRUE $DESCRIPTION: "black point compensation"
  float peak; // $MIN: 203.0 $MAX: 10000.0 $DEFAULT: 203.0 $DESCRIPTION: "target peak"
} dt_iop_colorout_params_t;

typedef struct dt_iop_colorout_gui_data_t
{
  GtkWidget *output_intent, *output_profile, *bpc, *peak, *warning;
} dt_iop_colorout_gui_data_t;


const char *name()
{
  return _("output color profile");
}


const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("convert pipeline reference RGB to any display RGB\n"
                                        "using color profiles to remap RGB values"),
                                      _("mandatory"),
                                      _("linear or non-linear, Lab, display-referred"),
                                      _("defined by profile"),
                                      _("non-linear, RGB or Lab, display-referred"));
}


int default_group()
{
  return IOP_GROUP_COLOR | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_ONE_INSTANCE;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

dt_iop_colorspace_type_t input_colorspace(dt_iop_module_t *self,
                                          dt_dev_pixelpipe_t *pipe,
                                          dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

dt_iop_colorspace_type_t output_colorspace(dt_iop_module_t *self,
                                           dt_dev_pixelpipe_t *pipe,
                                           dt_dev_pixelpipe_iop_t *piece)
{
  int cst = IOP_CS_RGB;
  if(piece)
  {
    const dt_iop_colorout_data_t *const d = piece->data;
    if(d->type == DT_COLORSPACE_LAB) cst = IOP_CS_LAB;
  }
  else
  {
    dt_iop_colorout_params_t *p = self->params;
    if(p->type == DT_COLORSPACE_LAB) cst = IOP_CS_LAB;
  }
  return cst;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_colorout_params_v5_t
  {
    dt_colorspaces_color_profile_type_t type; // $DEFAULT: DT_COLORSPACE_SRGB
    char filename[DT_IOP_COLOR_ICC_LEN];
    dt_iop_color_intent_t intent; // $DEFAULT: DT_INTENT_PERCEPTUAL
  } dt_iop_colorout_params_v5_t;

#define DT_IOP_COLOR_ICC_LEN_V4 100
  /*  if(old_version == 1 && new_version == 2)
  {
    dt_iop_colorout_params_t *o = (dt_iop_colorout_params_t *)old_params;
    dt_iop_colorout_params_t *n = (dt_iop_colorout_params_t *)new_params;
    memcpy(n,o,sizeof(dt_iop_colorout_params_t));
    n->seq = 0;
    return 0;
    }*/
  if(old_version == 2 || old_version == 3)
  {
    typedef struct dt_iop_colorout_params_v3_t
    {
      char iccprofile[DT_IOP_COLOR_ICC_LEN_V4];
      char displayprofile[DT_IOP_COLOR_ICC_LEN_V4];
      dt_iop_color_intent_t intent;
      dt_iop_color_intent_t displayintent;
      char softproof_enabled;
      char softproofprofile[DT_IOP_COLOR_ICC_LEN_V4];
      dt_iop_color_intent_t softproofintent;
    } dt_iop_colorout_params_v3_t;


    const dt_iop_colorout_params_v3_t *o = (dt_iop_colorout_params_v3_t *)old_params;
    dt_iop_colorout_params_v5_t *n = malloc(sizeof(dt_iop_colorout_params_v5_t));
    memset(n, 0, sizeof(dt_iop_colorout_params_v5_t));

    if(!strcmp(o->iccprofile, "sRGB"))
      n->type = DT_COLORSPACE_SRGB;
    else if(!strcmp(o->iccprofile, "linear_rec709_rgb")
            || !strcmp(o->iccprofile, "linear_rgb"))
      n->type = DT_COLORSPACE_LIN_REC709;
    else if(!strcmp(o->iccprofile, "linear_rec2020_rgb"))
      n->type = DT_COLORSPACE_LIN_REC2020;
    else if(!strcmp(o->iccprofile, "adobergb"))
      n->type = DT_COLORSPACE_ADOBERGB;
    else if(!strcmp(o->iccprofile, "X profile"))
      n->type = DT_COLORSPACE_DISPLAY;
    else
    {
      n->type = DT_COLORSPACE_FILE;
      dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename),
                                o->iccprofile, sizeof(o->iccprofile));
    }

    n->intent = o->intent;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_colorout_params_v5_t);
    *new_version = 5;
    return 0;
  }
  if(old_version == 5)
  {
    const dt_iop_colorout_params_v5_t *o = old_params;
    dt_iop_colorout_params_t *n = calloc(1, sizeof(*n));
    n->type = o->type;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename), o->filename, sizeof(o->filename));
    n->intent = o->intent;
    n->peak = dt_color_accept_peak(dt_colorspaces_get_profile(n->type, n->filename, DT_PROFILE_DIRECTION_OUT), 0.0f);
    *new_params = n;
    *new_params_size = sizeof(*n);
    *new_version = 6;
    return 0;
  }
  if(old_version == 4)
  {
    typedef struct dt_iop_colorout_params_v4_t
    {
      dt_colorspaces_color_profile_type_t type;
      char filename[DT_IOP_COLOR_ICC_LEN_V4];
      dt_iop_color_intent_t intent;
    } dt_iop_colorout_params_v4_t;


    const dt_iop_colorout_params_v4_t *o = (dt_iop_colorout_params_v4_t *)old_params;
    dt_iop_colorout_params_v5_t *n = malloc(sizeof(dt_iop_colorout_params_v5_t));
    memset(n, 0, sizeof(dt_iop_colorout_params_v5_t));

    n->type = o->type;
    dt_strlcpy_fixed_to_fixed(n->filename, sizeof(n->filename),
                              o->filename, sizeof(o->filename));
    n->intent = o->intent;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_colorout_params_v5_t);
    *new_version = 5;
    return 0;
  }

  return 1;
#undef DT_IOP_COLOR_ICC_LEN_V4
}

static const dt_colorspaces_color_profile_t *_profile(const dt_iop_colorout_params_t *p)
{
  return dt_colorspaces_get_profile(p->type, p->filename, DT_PROFILE_DIRECTION_OUT);
}

static dt_color_target_t _target(const dt_iop_colorout_params_t *p)
{
  dt_color_target_t target = { .type = p->type, .intent = p->intent, .bpc = p->bpc, .peak = p->peak };
  dt_strlcpy_fixed_to_fixed(target.filename, sizeof(target.filename), p->filename, sizeof(p->filename));
  return target;
}

static void _update_target_widgets(dt_iop_module_t *self)
{
  const dt_iop_colorout_gui_data_t *g = self->gui_data;
  const dt_iop_colorout_params_t *p = self->params;
  dt_gui_color_target_update(&(dt_gui_color_target_t){ g->peak, g->output_intent, g->bpc }, _profile(p), p->intent);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  const dt_iop_colorout_gui_data_t *g = self->gui_data;
  const dt_iop_colorout_params_t *p = self->params;
  const dt_colorspaces_color_profile_t *profile = _profile(p);
  _update_target_widgets(self);
  gtk_widget_set_visible(g->warning, !profile);
}

static void _intent_changed(GtkWidget *widget, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_colorout_params_t *p = self->params;
  p->intent = (dt_iop_color_intent_t)dt_bauhaus_combobox_get(widget);
  DT_ENTER_GUI_UPDATE();
  gui_update(self);
  DT_LEAVE_GUI_UPDATE();
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _output_profile_changed(GtkWidget *widget, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_colorout_params_t *p = self->params;
  int pos = dt_bauhaus_combobox_get(widget);

  for(GList *profiles = darktable.color_profiles->profiles; profiles; profiles = g_list_next(profiles))
  {
    dt_colorspaces_color_profile_t *pp = profiles->data;
    if(pp->out_pos == pos)
    {
      p->type = pp->type;
      dt_strlcpy_to_fixed(p->filename, pp->filename, sizeof(p->filename));
      p->peak = dt_color_accept_peak(pp, p->peak);
      DT_ENTER_GUI_UPDATE();
      gui_update(self);
      DT_LEAVE_GUI_UPDATE();
      dt_dev_add_history_item(darktable.develop, self, TRUE);

      DT_CONTROL_SIGNAL_RAISE(DT_SIGNAL_CONTROL_PROFILE_USER_CHANGED, DT_COLORSPACES_PROFILE_TYPE_EXPORT);
      return;
    }
  }

  dt_print(DT_DEBUG_ALWAYS,
           "[colorout] color profile %s seems to have disappeared!",
           dt_colorspaces_get_name(p->type, p->filename));
}

static float _lerp_u_lut(const float *const lut, const float v)
{
  // TODO: check if optimization is worthwhile!
  const float ft = CLAMPS(v * (LUT_SAMPLES - 1), 0, LUT_SAMPLES - 1);
  const int t = ft < LUT_SAMPLES - 2 ? ft : LUT_SAMPLES - 2;
  const float f = ft - t;
  const float l1 = lut[t];
  const float l2 = lut[t + 1];
  return mixf(l1, l2, f);
}

static gboolean _warns(const dt_iop_colorout_data_t *const d,
                       const dt_dev_pixelpipe_t *const pipe)
{
  return d->warn && !pipe->mask_display;
}

#define OUTPUT_ARGS(d, check) (d)->hdr_transfer, (check), (d)->range.lower, \
  DT_HALIDE_RGB((d)->range.high), (d)->range.tolerance, (d)->range.black

static int _matrix_output(const dt_iop_colorout_data_t *d, const dt_halide_call_t *call,
                          const gboolean check)
{
  if(d->type == DT_COLORSPACE_LAB)
    return call->backend->reorient(call->input, 0, 0, 0, 1, 1, call->output);

  if(!d->shaper.lut[0])
    return call->backend->colorout_linear(call->input, DT_HALIDE_MATRIX(d->cmatrix),
                                          OUTPUT_ARGS(d, check), call->output);

  return call->backend->colorout_shaper(
    call->input, DT_HALIDE_MATRIX(d->cmatrix), DT_HALIDE_TRC(d->shaper, d->unbounded_coeffs),
    OUTPUT_ARGS(d, check), call->output);
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_colorout_data_t *const d = piece->data;
  return _matrix_output(d, call, _warns(d, piece->pipe));
}

static int _lcms_output(const dt_iop_colorout_data_t *d, const float *in, float *out,
                        const dt_iop_roi_t *roi, const gboolean check)
{
  const size_t count = (size_t)roi->width * roi->height;
  float *const linear = d->hdr_transfer ? dt_alloc_align_float(4 * count) : out;
  if(!linear) return -1;
  const size_t block = dt_cacheline_chunks(count, dt_get_num_threads());
  DT_OMP_FOR()
  for(size_t k = 0; k < count; k += block)
    cmsDoTransform(d->xform, in + 4*k, linear + 4*k, MIN(block, count - k));

  if(d->hdr_transfer)
  {
    dt_halide_buffer_t src, dst;
    dt_halide_bind(&src, roi, linear);
    dt_halide_bind(&dst, roi, out);
    const int err = dt_halide_backend(NULL)->colorout_hdr(&src.buffer, OUTPUT_ARGS(d, check), &dst.buffer);
    dt_free_align(linear);
    return err;
  }
  DT_OMP_FOR()
  for(size_t k = 0; k < count; k++) out[4*k+3] = 0.f;
  return 0;
}
#undef OUTPUT_ARGS

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, const void *const ivoid,
             void *const ovoid, const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  if(piece->process_halide)
  {
    dt_iop_process_halide_cpu(self, piece, ivoid, ovoid, roi_in, roi_out);
    return;
  }

  const dt_iop_colorout_data_t *const d = piece->data;
  if(d->xform)
    piece->process_failed = _lcms_output(d, ivoid, ovoid, roi_out, _warns(d, piece->pipe));
  else if(d->gamut)
  {
    dt_halide_buffer_t src, dst;
    dt_halide_bind(&src, roi_in, (void *)ivoid);
    dt_halide_bind(&dst, roi_out, ovoid);
    const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
    piece->process_failed = _matrix_output(d, &call, FALSE);
  }
  else
    piece->process_failed = TRUE;

  if(!piece->process_failed && d->gamut && _warns(d, piece->pipe))
  {
    const size_t count = (size_t)roi_out->width * roi_out->height;
    const float *const in = ivoid;
    float *const out = ovoid;
    DT_OMP_FOR()
    for(size_t k = 0; k < count; k += 256)
    {
      int8_t fits[256] = { 0 };
      const size_t n = MIN(count - k, 256);
      dt_color_gamut_check(d->gamut, in + 4*k, fits, n);
      for(size_t j = 0; j < n; j++) out[4*(k+j)+3] = fits[j];
    }
  }
}

static gboolean _matrix_path(dt_iop_colorout_data_t *d,
                             const cmsHPROFILE output,
                             const gboolean force_lcms2)
{
  if(force_lcms2) return FALSE;
  dt_colormatrix_t matrix;
  if(dt_colorspaces_get_matrix_from_output_profile(output, matrix, d->lut[0], d->lut[1], d->lut[2],
                                                   LUT_SAMPLES))
    return FALSE;
  dt_colormatrix_transpose(d->cmatrix, matrix);
  return TRUE;
}

// the linear value at which channel c of the matrix path's encoding exceeds
// 1: the curve's table up to 1, its extrapolation above
static float _most_light(const dt_iop_colorout_data_t *const d,
                         const int c)
{
  const float *const lut = d->lut[c];
  if(lut[0] < 0.0f) return 1.0f;
  if(lut[LUT_SAMPLES - 1] > 1.0f)
  {
    int lo = 0, hi = LUT_SAMPLES - 1;
    while(hi - lo > 1)
    {
      const int mid = (lo + hi) / 2;
      if(lut[mid] > 1.0f)
        hi = mid;
      else
        lo = mid;
    }
    const float f = (1.0f - lut[lo]) / (lut[hi] - lut[lo]);
    return (lo + f) / (LUT_SAMPLES - 1);
  }
  // dt_iop_eval_exp(): a[1] * (x * a[0])^a[2]
  const float *const a = d->unbounded_coeffs[c];
  if(!(a[0] > 0.0f && a[1] > 0.0f && a[2] > 0.0f)) return INFINITY;
  return MAX(1.0f, powf(1.0f / a[1], 1.0f / a[2]) / a[0]);
}

// the light an encoding holds, within the thresholds of the warning. profiles
// store their primaries as s15Fixed16 numbers, rounded by up to half a
// 2^-16 step: a primary the input and the output share comes out up to
// 2^-16 times a row of |M^-1| off the range, relative to the color's
// magnitude. black comes out of the float Lab conversions in and out
// (dt_XYZ_to_Lab(), dt_Lab_to_XYZ()) up to a float step of 16 each off zero
// in 116 f(Y) - 16, 2^-18 together, which is 2^-18 / kappa in XYZ, times a
// row of |M^-1|: neither is outside
static void _output_range(dt_iop_colorout_data_t *const d,
                          const cmsHPROFILE output,
                          const dt_color_warning_t *const warning)
{
  dt_colormatrix_t to_rgb;
  float rows = 0.0f;
  if(dt_is_valid_colormatrix(d->cmatrix[0][0]))
    dt_colormatrix_transpose(to_rgb, d->cmatrix);
  else if(dt_colorspaces_get_matrix_from_output_profile(output, to_rgb, NULL, NULL, NULL, 0))
    memset(to_rgb, 0, sizeof(to_rgb));
  for(int k = 0; k < 3; k++)
    rows = MAX(rows, fabsf(to_rgb[k][0]) + fabsf(to_rgb[k][1]) + fabsf(to_rgb[k][2]));

  dt_color_range_t *const range = &d->range;
  *range = (dt_color_range_t){ .lower = warning->lower,
                               .tolerance = rows / 65536.0f,
                               .black = rows * (27.0f / 24389.0f) / 262144.0f,
                               .transfer = d->hdr_transfer };
  for(int c = 0; c < 3; c++)
  {
    const float most = d->hdr_transfer == DT_HDR_PQ ? dt_hdr_pq_decode(1.0f)
                       : d->hdr_transfer            ? dt_hdr_hlg_decode(1.0f)
                                                    : _most_light(d, c);
    range->high[c] = dt_color_highest(warning, most, range->tolerance);
  }
}

static void _delete_transforms(dt_iop_colorout_data_t *d)
{
  if(d->xform) cmsDeleteTransform(d->xform);
  dt_color_gamut_free(d->gamut);
  d->xform = NULL;
  d->gamut = NULL;
}

// colorout filtered out: the pixels stay in the working RGB, which the run
// resolves as its output
static void _leave_out(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece)
{
  piece->enabled = FALSE;
  const dt_iop_order_iccprofile_info_t *const work =
    dt_ioppr_get_pipe_work_profile_info(piece->pipe);
  if(work)
  {
    dt_ioppr_set_pipe_output_profile_info(self->dev, piece->pipe, work->type,
                                          work->filename, work->profile, work->intent);
    piece->pipe->output_clip = FALSE;
  }
}

// what a pipe asks colorout to render to (_request_output())
typedef struct dt_iop_colorout_request_t
{
  dt_color_target_t target;
  // the preference to always use LittleCMS 2
  gboolean force_lcms2;
  // a file holds the output clipped to [0, 1]
  gboolean clip;
  gboolean presented;
  dt_color_warning_t warning;
} dt_iop_colorout_request_t;

// what _build_transforms() built
typedef struct dt_iop_colorout_built_t
{
  // the profile the transform converts to, once the fallbacks have
  // replaced a missing or unsupported one
  dt_colorspaces_color_profile_type_t type;
  const char *filename;
  cmsHPROFILE profile;
  // the requested profile, NULL where it is missing, which the profile
  // info records
  cmsHPROFILE requested;
  // process() has what it writes the output with: a transform or matrix,
  // or a Lab output, which it passes on unconverted
  gboolean built;
} dt_iop_colorout_built_t;

static void _request_output(dt_iop_colorout_request_t *const req,
                            const dt_iop_colorout_params_t *const p,
                            dt_develop_t *const dev,
                            dt_dev_pixelpipe_t *const pipe)
{
  memset(req, 0, sizeof(*req));
  req->force_lcms2 = dt_conf_get_bool("plugins/lighttable/export/force_lcms2");
  req->presented = !dt_pipe_is_export(pipe) && !dt_pipe_is_thumb(pipe);

  const dt_color_target_t image = _target(p);
  dt_color_delivery_t *const delivery = &pipe->delivery;
  dt_color_delivery_resolve(delivery, &image, &pipe->icc);
  const dt_color_target_t *const target = &delivery->target;
  const dt_colorspaces_color_profile_t *const profile = delivery->profile;
  pipe->resolved_proof = dt_color_proof_resolve(delivery, &pipe->proof);

  // what the tone mappers aim for: the peak and the primaries of the output
  pipe->image_headroom = target->peak / DT_HDR_REFERENCE_WHITE_NITS;
  // a press is reached from the wide intermediate
  pipe->image_profile_info = delivery->separation.profile
    ? dt_ioppr_add_profile_info_to_list(dev, DT_COLORSPACE_LIN_REC2020, "", DT_INTENT_RELATIVE_COLORIMETRIC)
    : dt_ioppr_get_matrix_profile_info(dev, target->type, target->filename, profile ? profile->profile : NULL);
  req->target = *target;
  const cmsColorSpaceSignature space = profile ? cmsGetColorSpace(profile->profile) : cmsSigRgbData;
  // a linear output is for another editor and holds any color. PQ and HLG
  // clip in their transfer function
  req->clip = space == cmsSigRgbData && !dt_color_profile_is_linear_rgb(profile);
  req->warning = pipe->gamut_warning.enabled && (req->clip || delivery->separation.profile)
    ? pipe->gamut_warning : (dt_color_warning_t){ 0 };

  // borders and watermarks still operate on RGB. Separate after them,
  // using the same wide linear intermediate for the file and the screen
  if(delivery->separation.profile || (req->presented && space != cmsSigRgbData))
    req->target = (dt_color_target_t){ .type = DT_COLORSPACE_LIN_REC2020,
                                       .intent = DT_INTENT_RELATIVE_COLORIMETRIC };
}

// the transform to what req asks for, into d: sRGB where its profile is
// missing or unsupported, the matrix path or littlecms, and the gamut
// check. nothing goes to the pipe, which _publish_output() tells
static void _build_transforms(dt_iop_colorout_data_t *const d,
                              dt_dev_pixelpipe_iop_t *const piece,
                              const dt_iop_colorout_request_t *const req,
                              dt_iop_colorout_built_t *const b)
{
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const dt_iop_color_intent_t intent = req->target.intent;
  const gboolean bpc = req->target.bpc;
  const gboolean force_lcms2 = req->force_lcms2;

  d->warn = req->warning.enabled;
  d->shaper = (dt_halide_trc_t){ 0 };
  _delete_transforms(d);
  dt_mark_colormatrix_invalid(&d->cmatrix[0][0]);
  d->lut[0][0] = -1.0f;
  d->lut[1][0] = -1.0f;
  d->lut[2][0] = -1.0f;
  *b = (dt_iop_colorout_built_t){ .type = req->target.type,
                                  .filename = req->target.filename };

  const cmsHPROFILE Lab = dt_colorspaces_get_profile(DT_COLORSPACE_LAB, "", DT_PROFILE_DIRECTION_ANY)->profile;

  // when the output type is Lab then process is a nop, so we can avoid
  // creating a transform and the subsequent error messages
  d->type = req->target.type;
  d->hdr_transfer = dt_colorspaces_hdr_transfer(req->target.type);
  if(req->target.type == DT_COLORSPACE_LAB)
  {
    b->profile = b->requested = Lab;
    b->built = TRUE;
    return;
  }

  cmsHPROFILE hdr_linear = NULL;
  cmsUInt32Number output_format = TYPE_RGBA_FLT;

  /* creating output profile */
  const gboolean lookup_display =
    req->target.type == DT_COLORSPACE_DISPLAY || req->target.type == DT_COLORSPACE_DISPLAY2;
  if(lookup_display)
    pthread_rwlock_rdlock(&darktable.color_profiles->xprofile_lock);

  const dt_colorspaces_color_profile_t *out_profile
      = dt_colorspaces_get_profile(req->target.type, req->target.filename,
                                   DT_PROFILE_DIRECTION_OUT
                                   | DT_PROFILE_DIRECTION_DISPLAY
                                   | DT_PROFILE_DIRECTION_DISPLAY2);
  cmsHPROFILE output = out_profile ? out_profile->profile : NULL;
  b->requested = output;
  if(output)
  {
    if(req->target.type == DT_COLORSPACE_XYZ) output_format = TYPE_XYZA_FLT;
  }
  else
  {
    output = dt_colorspaces_get_profile(DT_COLORSPACE_SRGB, "",
                                        DT_PROFILE_DIRECTION_OUT
                                        | DT_PROFILE_DIRECTION_DISPLAY
                                        | DT_PROFILE_DIRECTION_DISPLAY2)
                 ->profile;
    b->type = DT_COLORSPACE_SRGB;
    b->filename = "";
    dt_control_log(_("missing output profile has been replaced by sRGB!"));
    dt_print(DT_DEBUG_ALWAYS, "missing output profile `%s' has been replaced by sRGB!",
             dt_colorspaces_get_name(req->target.type, req->target.filename));
  }

  b->profile = output;

  if(d->hdr_transfer)
  {
    hdr_linear = dt_colorspaces_linearize_profile(output);
    // nothing to build a transform on
    if(!hdr_linear) goto done;
    output = hdr_linear;
  }

  if(!_matrix_path(d, output, force_lcms2))
  {
    dt_mark_colormatrix_invalid(&d->cmatrix[0][0]);
    d->xform = cmsCreateTransform(Lab, TYPE_LabA_FLT, output, output_format, intent,
                                  bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0);
  }

  // user selected a non-supported output profile, check that:
  if(!d->xform && !dt_is_valid_colormatrix(d->cmatrix[0][0]))
  {
    dt_control_log(_("unsupported output profile has been replaced by sRGB!"));
    dt_print(DT_DEBUG_ALWAYS,
             "unsupported output profile `%s' has been replaced by sRGB!",
             out_profile ? out_profile->name
                         : dt_colorspaces_get_name(req->target.type, req->target.filename));
    output = dt_colorspaces_get_profile(DT_COLORSPACE_SRGB, "", DT_PROFILE_DIRECTION_OUT)->profile;
    b->type = DT_COLORSPACE_SRGB;
    b->filename = "";
    b->profile = output;

    if(!_matrix_path(d, output, force_lcms2))
    {
      dt_mark_colormatrix_invalid(&d->cmatrix[0][0]);

      d->xform = cmsCreateTransform(Lab, TYPE_LabA_FLT, output, output_format, intent,
                                  bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0);
    }
  }

done:
  if(lookup_display)
    pthread_rwlock_unlock(&darktable.color_profiles->xprofile_lock);

  // now try to initialize unbounded mode:
  // we do extrapolation for input values above 1.0f.
  // unfortunately we can only do this if we got the computation
  // in our hands, i.e. for the fast builtin-dt-matrix-profile path.
  for(int k = 0; k < 3; k++)
  {
    // omit luts marked as linear (negative as marker)
    if(d->lut[k][0] >= 0.0f)
    {
      const float x[4] = { 0.7f, 0.8f, 0.9f, 1.0f };
      const float y[4] = { _lerp_u_lut(d->lut[k], x[0]),
                           _lerp_u_lut(d->lut[k], x[1]),
                           _lerp_u_lut(d->lut[k], x[2]),
                           _lerp_u_lut(d->lut[k], x[3]) };
      dt_iop_estimate_exp(x, y, 4, d->unbounded_coeffs[k]);
    }
    else
      d->unbounded_coeffs[k][0] = -1.0f;
  }

  // preserve the linear path for profiles with a mix of linear and nonlinear channels
  if(d->lut[0][0] >= 0.f && d->lut[1][0] >= 0.f && d->lut[2][0] >= 0.f)
    d->shaper = dt_halide_bind_trc(&piece->tables, DT_HALIDE_RGB(d->lut), LUT_SAMPLES);

  b->built = d->xform || dt_is_valid_colormatrix(d->cmatrix[0][0]);
  if(d->warn && b->built)
  {
    // an RGB range is known where the values are linear before a curve.
    // the volume of a profile with tables is known only by a round trip
    const cmsHPROFILE separation = pipe->delivery.separation.profile;
    if(separation || (d->xform && !d->hdr_transfer))
    {
      d->gamut = dt_color_gamut_new(separation ? separation : b->profile, &req->warning);
      d->warn = d->gamut != NULL;
    }
    else
      _output_range(d, output, &req->warning);
  }

  dt_colorspaces_cleanup_profile(hdr_linear);
}

// publish the transform that was built, including any profile fallback
static void _publish_output(dt_iop_module_t *self,
                            dt_dev_pixelpipe_iop_t *piece,
                            const dt_iop_colorout_request_t *const req,
                            const dt_iop_colorout_built_t *const b)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;

  // a failure records nothing: no profile describes what process() then writes
  dt_color_encoding_t *const encoding = &pipe->colorout_encoding;
  memset(encoding, 0, sizeof(*encoding));
  encoding->type = DT_COLORSPACE_NONE;

  // a sink without an encoding takes the working RGB. the overlay filters
  // colorout out as well, but only where the history has it
  if(req->presented && pipe->output.image.type == DT_COLORSPACE_NONE)
  {
    _leave_out(self, piece);
    return;
  }

  // with no transform process() has nothing to convert with. a presented
  // pipe's frame says what its pixels are; an export's file would claim
  // the requested profile, so process() fails it
  if(!b->built)
  {
    dt_print(DT_DEBUG_ALWAYS, "[colorout] no transform to `%s', %s",
             dt_colorspaces_get_name(req->target.type, req->target.filename),
             req->presented ? "output left in the working RGB" : "the export fails");
    if(req->presented)
    {
      _leave_out(self, piece);
      return;
    }
  }

  dt_ioppr_set_pipe_output_profile_info(self->dev, pipe, req->target.type, req->target.filename,
                                        b->requested, req->target.intent);
  pipe->output_clip = req->clip;

  // process() encodes for the requested type's HDR transfer function,
  // which no profile describes once sRGB has replaced its profile
  if(b->built && !(dt_colorspaces_hdr_transfer(req->target.type) && b->type != req->target.type))
  {
    encoding->type = b->type;
    g_strlcpy(encoding->filename, b->filename, sizeof(encoding->filename));
    encoding->profile = b->profile;
    encoding->intent = req->target.intent;
    encoding->headroom = pipe->image_headroom;
  }
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  piece->region = DT_DEV_REGION_POINTWISE;
  const dt_iop_colorout_params_t *p = (const dt_iop_colorout_params_t *)p1;
  dt_iop_colorout_data_t *d = piece->data;

  dt_iop_colorout_request_t req;
  _request_output(&req, p, self->dev, pipe);

  // the request, and what the end of the pipe does with it. presented never
  // changes for a pipe
  dt_hash_t request = dt_color_target_hash(DT_INITHASH, &req.target);
  request = dt_hash(request, &req.force_lcms2, sizeof(req.force_lcms2));
  request = dt_hash(request, &req.clip, sizeof(req.clip));
  request = dt_hash(request, &req.warning, sizeof(req.warning));
  request = dt_color_target_hash(request, &pipe->delivery.target);
  d->resolved = request;

  dt_iop_colorout_built_t built;
  _build_transforms(d, piece, &req, &built);
  piece->process_halide = built.built && !d->xform && !d->gamut ? process_halide : NULL;
  _publish_output(self, piece, &req, &built);
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  // the matrix is aligned, which malloc() does not promise
  dt_iop_colorout_data_t *const d = piece->data = dt_calloc1_align_type(dt_iop_colorout_data_t);
  piece->resolved = &d->resolved;
  piece->resolved_size = sizeof(d->resolved);
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  _delete_transforms(piece->data);

  dt_free_align(piece->data);
  piece->data = NULL;
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_colorout_gui_data_t *g = self->gui_data;
  dt_iop_colorout_params_t *p = self->params;

  // the GUI handlers read the stored file name as a C string
  p->filename[sizeof(p->filename) - 1] = '\0';

  dt_bauhaus_combobox_set(g->output_intent, (int)p->intent);
  dt_bauhaus_toggle_set(g->bpc, p->bpc);
  _update_target_widgets(self);
  dt_bauhaus_slider_set(g->peak, p->peak);
  gui_changed(self, NULL, NULL);

  for(GList *iter = darktable.color_profiles->profiles; iter; iter = g_list_next(iter))
  {
    dt_colorspaces_color_profile_t *pp = iter->data;
    if(pp->out_pos > -1 &&
       p->type == pp->type && (p->type != DT_COLORSPACE_FILE || !strcmp(p->filename, pp->filename)))
    {
      dt_bauhaus_combobox_set(g->output_profile, pp->out_pos);
      return;
    }
  }

  dt_bauhaus_combobox_set(g->output_profile, 0);
  dt_print(DT_DEBUG_ALWAYS,
           "[colorout] could not find requested profile `%s'!",
           dt_colorspaces_get_name(p->type, p->filename));
}

void init(dt_iop_module_t *self)
{
  dt_iop_default_init(self);

  self->hide_enable_button = TRUE;
  self->default_enabled = TRUE;
}

static void _preference_changed(gpointer instance, dt_iop_module_t *self)
{
  gui_changed(self, NULL, NULL);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_colorout_gui_data_t *g = IOP_GUI_ALLOC(colorout);

  DT_BAUHAUS_COMBOBOX_NEW_FULL(g->output_intent, self, NULL, N_("output intent"),
                               _("rendering intent"),
                               0, _intent_changed, self,
                               N_("perceptual"),
                               N_("relative colorimetric"),
                               NC_("rendering intent", "saturation"),
                               N_("absolute colorimetric"));

  gtk_widget_set_no_show_all(g->output_intent, TRUE);

  g->output_profile = dt_bauhaus_combobox_new(self);
  dt_bauhaus_widget_set_label(g->output_profile, NULL, N_("output profile"));
  for(GList *l = darktable.color_profiles->profiles; l; l = g_list_next(l))
  {
    dt_colorspaces_color_profile_t *prof = l->data;
    if(prof->out_pos > -1) dt_bauhaus_combobox_add(g->output_profile, prof->name);
  }

  g_autofree char *tooltip = dt_ioppr_get_location_tooltip("out", _("output ICC profiles"));
  gtk_widget_set_tooltip_markup(g->output_profile, tooltip);

  self->widget = dt_gui_vbox(g->output_profile, g->output_intent);
  g->bpc = dt_bauhaus_toggle_from_params(self, "bpc");
  gtk_widget_set_tooltip_text(g->bpc, _("map black to the darkest tone of the output profile"));
  gtk_widget_set_no_show_all(g->bpc, TRUE);
  g->peak = dt_bauhaus_slider_from_params(self, "peak");
  dt_bauhaus_slider_set_format(g->peak, _(" nits"));
  dt_bauhaus_slider_set_digits(g->peak, 0);
  dt_bauhaus_slider_set_log_curve(g->peak);
  gtk_widget_set_tooltip_text(g->peak, _("peak brightness for tone mapping\n203 nits - SDR white"));
  gtk_widget_set_no_show_all(g->peak, TRUE);

  g->warning = dt_ui_label_new(_("output profile not found"));
  gtk_label_set_ellipsize(GTK_LABEL(g->warning), PANGO_ELLIPSIZE_NONE);
  gtk_label_set_line_wrap(GTK_LABEL(g->warning), TRUE);
  gtk_widget_set_no_show_all(g->warning, TRUE);
  dt_gui_box_add(self->widget, g->warning);

  g_signal_connect(G_OBJECT(g->output_profile), "value-changed",
                   G_CALLBACK(_output_profile_changed), (gpointer)self);

  // update the gui when the preferences changed (i.e. show intent when using lcms2)
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_PREFERENCES_CHANGE, _preference_changed);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
