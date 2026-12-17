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
#include "common/colorspaces.h"
#include "common/hdr-transfer.h"
#include "common/colorspaces_inline_conversions.h"
#include "common/dttypes.h"
#include "common/iop_profile.h"
#include "common/utility.h"
#include "control/conf.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/imageop_math.h"
#include "gui/accelerators.h"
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
  dt_colorspaces_color_mode_t mode;
  int hdr_transfer;
  float lut[3][LUT_SAMPLES];
  dt_colormatrix_t cmatrix;
  cmsHTRANSFORM xform;
  dt_halide_trc_t shaper;
  float unbounded_coeffs[3][3]; // for extrapolation of shaper curves
  // a presented pipe renders as an export to its target, and its output
  // clips where an integer export clips (output_clip of the pipe, which
  // gamma applies). the gamut check marks the colors that the clip
  // changes: from their linear values, within gamut_tolerance of
  // their magnitude and gamut_black, on the matrix path and for PQ and HLG,
  // where gamut_scale takes the linear value at which each channel's
  // encoding reaches 1 to 1; elsewhere by littlecms' gamut check
  // (gamut_xform)
  float gamut_scale[4];
  float gamut_tolerance;
  float gamut_black;
  // what the gamut check paints: device cyan of the window, rendered as
  // the pixels are (see _gamut_mark())
  float gamut_mark[4];
  cmsContext gamut_context;
  cmsHTRANSFORM gamut_xform;
} dt_iop_colorout_data_t;

typedef struct dt_iop_colorout_params_t
{
  dt_colorspaces_color_profile_type_t type; // $DEFAULT: DT_COLORSPACE_SRGB
  char filename[DT_IOP_COLOR_ICC_LEN];
  dt_iop_color_intent_t intent; // $DEFAULT: DT_INTENT_PERCEPTUAL
  // above reference white, for a PQ profile: 1000 nits by default
  float headroom; // $MIN: 1.0 $MAX: 49.261084 $DEFAULT: 4.9261084 $DESCRIPTION: "PQ peak"
} dt_iop_colorout_params_t;

typedef struct dt_iop_colorout_gui_data_t
{
  GtkWidget *output_intent, *output_profile, *pq_peak;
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
    typedef struct dt_iop_colorout_params_v6_t
    {
      dt_colorspaces_color_profile_type_t type;
      char filename[DT_IOP_COLOR_ICC_LEN];
      dt_iop_color_intent_t intent;
      float headroom;
    } dt_iop_colorout_params_v6_t;

    const dt_iop_colorout_params_v5_t *o = (dt_iop_colorout_params_v5_t *)old_params;
    dt_iop_colorout_params_v6_t *n = calloc(1, sizeof(dt_iop_colorout_params_v6_t));

    n->type = o->type;
    memcpy(n->filename, o->filename, sizeof(n->filename));
    n->intent = o->intent;
    // the PQ peak default, 1000 nits
    n->headroom = 1000.0f / DT_HDR_REFERENCE_WHITE_NITS;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_colorout_params_v6_t);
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

static void _intent_changed(GtkWidget *widget, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_colorout_params_t *p = self->params;
  p->intent = (dt_iop_color_intent_t)dt_bauhaus_combobox_get(widget);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

// the peak is a PQ profile's
static void _update_pq_peak_visibility(dt_iop_module_t *self)
{
  const dt_iop_colorout_gui_data_t *g = self->gui_data;
  const dt_iop_colorout_params_t *p = self->params;
  gtk_widget_set_visible(g->pq_peak, dt_colorspaces_hdr_transfer(p->type) == DT_HDR_PQ);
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
      _update_pq_peak_visibility(self);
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
  const float ft = CLAMPS(v * (LUT_SAMPLES - 1), 0, LUT_SAMPLES - 1);
  const int t = ft < LUT_SAMPLES - 2 ? ft : LUT_SAMPLES - 2;
  const float f = ft - t;
  const float l1 = lut[t];
  const float l2 = lut[t + 1];
  return mixf(l1, l2, f);
}

// the matrix proof is tested before its tone curves clip. LittleCMS instead supplies
// its own gamut alarm for a non-matrix SDR proof
#define OUTPUT_ARGS(d, check) (d)->hdr_transfer, (check), DT_HALIDE_RGB((d)->gamut_scale), \
  DT_HALIDE_RGB((d)->gamut_mark), (d)->gamut_tolerance, (d)->gamut_black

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
  return _matrix_output(d, call, d->mode == DT_PROFILE_GAMUTCHECK);
}

#define PROOF_BLOCK 256

static void _gamut_alarm(const dt_iop_colorout_data_t *d, const float *in, float *out, const size_t count)
{
  cmsUInt16Number lab[3 * PROOF_BLOCK] = { 0 }, gamut[3 * PROOF_BLOCK];
  for(size_t j = 0; j < count; j++)
  {
    const float *const l = in + 4 * j;
    const cmsCIELab ref = { l[0], l[1], l[2] };
    cmsFloat2LabEncoded(lab + 3 * j, &ref);
  }
  cmsDoTransform(d->gamut_xform, lab, gamut, count);
  for(size_t j = 0; j < count; j++)
  {
    const cmsUInt16Number *const g = gamut + 3 * j;
    if(!(g[0] | g[1] | g[2]))
      for(int c = 0; c < 3; c++) out[4 * j + c] = d->gamut_mark[c];
  }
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
  if(check)
  {
    DT_OMP_FOR()
    for(size_t k = 0; k < count; k += PROOF_BLOCK)
      _gamut_alarm(d, in + 4*k, out + 4*k, MIN(PROOF_BLOCK, count - k));
  }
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
  piece->process_failed = !d->xform || _lcms_output(d, ivoid, ovoid, roi_out, d->mode == DT_PROFILE_GAMUTCHECK);
}

// littlecms takes Lab to an RGB matrix profile as the matrix path does,
// for intent and black point compensation (cmscnvrt.c, 2.16). every
// intent but absolute colorimetric reads the same curves and matrix
// (_cmsReadOutputLUT(), with no table for the matrix path to ignore), and
// the compensation, which littlecms forces for perceptual and saturation
// into a v4 profile, changes nothing where the profile's black point as
// littlecms detects it is the Lab profile's: 0, as an abstract profile's
static gboolean _matrix_like_lcms(const cmsHPROFILE profile,
                                  const dt_iop_color_intent_t intent,
                                  const gboolean bpc)
{
  if(intent == DT_INTENT_ABSOLUTE_COLORIMETRIC) return FALSE;
  const gboolean forced = cmsGetEncodedICCversion(profile) >= 0x4000000
    && (intent == DT_INTENT_PERCEPTUAL || intent == DT_INTENT_SATURATION);
  if(!bpc && !forced) return TRUE;
  cmsCIEXYZ black;
  cmsDetectDestinationBlackPoint(&black, profile, intent, 0);
  return black.X == 0.0 && black.Y == 0.0 && black.Z == 0.0;
}

static gboolean _matrix_path(dt_iop_colorout_data_t *d,
                             const cmsHPROFILE output,
                             const dt_iop_color_intent_t intent,
                             const gboolean bpc,
                             const gboolean force_lcms2)
{
  if(force_lcms2 || !_matrix_like_lcms(output, intent, bpc)) return FALSE;
  dt_colormatrix_t matrix;
  if(dt_colorspaces_get_matrix_from_output_profile(output, matrix, d->lut[0], d->lut[1], d->lut[2],
                                                   LUT_SAMPLES))
    return FALSE;
  dt_colormatrix_transpose(d->cmatrix, matrix);
  return TRUE;
}

// 1 over the linear value at which channel c of the matrix path's encoding
// exceeds 1: the curve's table up to 1, its extrapolation above
static float _encoding_scale(const dt_iop_colorout_data_t *const d, const int c)
{
  const float *const lut = d->lut[c];
  if(lut[0] < 0.0f) return 1.0f;
  if(lut[0] > 1.0f) return INFINITY;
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
    return (LUT_SAMPLES - 1) / (lo + f);
  }
  // dt_iop_eval_exp(): a[1] * (x * a[0])^a[2]
  const float *const a = d->unbounded_coeffs[c];
  if(!(a[0] > 0.0f && a[1] > 0.0f && a[2] > 0.0f)) return 0.0f;
  return 1.0f / MAX(1.0f, powf(1.0f / a[1], 1.0f / a[2]) / a[0]);
}

static void _delete_transforms(dt_iop_colorout_data_t *d)
{
  if(d->xform) cmsDeleteTransform(d->xform);
  if(d->gamut_xform) cmsDeleteTransform(d->gamut_xform);
  if(d->gamut_context) cmsDeleteContext(d->gamut_context);
  d->xform = NULL;
  d->gamut_xform = NULL;
  d->gamut_context = NULL;
}

// Lab to output, with the intent and black point compensation of the
// export or the soft proof, with an optional gamut check
static void _create_transforms(dt_iop_colorout_data_t *d,
                               const cmsHPROFILE Lab,
                               const cmsHPROFILE output,
                               const cmsUInt32Number output_format,
                               const dt_iop_color_intent_t intent,
                               const gboolean bpc,
                               const gboolean alarm)
{
  const uint32_t flags = bpc ? cmsFLAGS_BLACKPOINTCOMPENSATION : 0;
  d->xform = cmsCreateTransform(Lab, TYPE_LabA_FLT, output, output_format, intent,
                                flags | cmsFLAGS_COPY_ALPHA);

  // littlecms' own gamut check, from its proofing transform: it rates a
  // LUT profile, a printer's, by a relative colorimetric round trip, which
  // a round trip with the proof's intent does not reproduce under a
  // perceptual table. it samples that rating on a grid, the only measure
  // there. on 16 bits every littlecms version writes the context's alarm
  // codes in place of such a color, where a float transform writes -1 in
  // 2.16 and the codes in 2.19
  if(alarm)
  {
    static const cmsUInt16Number codes[cmsMAXCHANNELS] = { 0 };
    d->gamut_context = cmsCreateContext(NULL, NULL);
    if(d->gamut_context)
    {
      cmsSetAlarmCodesTHR(d->gamut_context, codes);
      d->gamut_xform = cmsCreateProofingTransformTHR
        (d->gamut_context, Lab, TYPE_Lab_16, Lab, TYPE_Lab_16, output, intent,
         INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOCACHE | flags | cmsFLAGS_GAMUTCHECK);
    }
  }

  if(!d->xform || (alarm && !d->gamut_xform))
    _delete_transforms(d);
}

// the gamut check's mark is a UI tone, as gamma's views are: device
// (0, 1, 1) of the window, rendered to the output as the pixels are, so a
// proof narrower than the device clips it
static void _gamut_mark(dt_iop_colorout_data_t *d,
                        const dt_dev_pixelpipe_t *pipe,
                        const cmsHPROFILE Lab)
{
  const dt_color_encoding_t *const device = &pipe->output.device;
  if(!device->profile) return;
  cmsHTRANSFORM to_lab = cmsCreateTransform(device->profile, TYPE_RGBA_FLT, Lab, TYPE_LabA_FLT,
                                            device->intent, cmsFLAGS_NOCACHE);
  if(!to_lab) return;
  const dt_aligned_pixel_t cyan = { 0.0f, 1.0f, 1.0f, 0.0f };
  dt_aligned_pixel_t lab = { 0.0f }, mark = { 0.0f };
  cmsDoTransform(to_lab, cyan, lab, 1);
  cmsDeleteTransform(to_lab);

  const dt_iop_roi_t sample = { .width = 1, .height = 1, .scale = 1.f };
  if(d->xform)
  {
    if(_lcms_output(d, lab, mark, &sample, FALSE)) return;
  }
  else
  {
    dt_halide_buffer_t src, dst;
    dt_halide_bind(&src, &sample, lab);
    dt_halide_bind(&dst, &sample, mark);
    const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
    if(_matrix_output(d, &call, FALSE)) return;
  }
  for(int c = 0; c < 3; c++) d->gamut_mark[c] = mark[c];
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
    // no target: nothing above reference white, nothing to clip
    piece->pipe->output_headroom = 1.0f;
    piece->pipe->output_clip = FALSE;
  }
}

// what a pipe asks colorout to render to (_request_output())
typedef struct dt_iop_colorout_request_t
{
  dt_color_target_t target;
  // the preference to always use LittleCMS 2
  gboolean force_lcms2;
  // a presented RGB target's output clips where an integer export clips,
  // at the end of the pipe (output_clip)
  gboolean clip;
  // a soft proof, with or without the gamut check, or none
  dt_colorspaces_color_mode_t mode;
  gboolean presented;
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

// the image's target: colorout's params, which an override then
// normalizes (dt_color_target_override())
static void _image_target(dt_color_target_t *const t,
                          const dt_iop_colorout_params_t *const p)
{
  memset(t, 0, sizeof(*t));
  t->type = p->type;
  dt_strlcpy_fixed_to_fixed(t->filename, sizeof(t->filename), p->filename, sizeof(p->filename));
  t->intent = p->intent;
  t->headroom = p->headroom;
}

static void _request_output(dt_iop_colorout_request_t *const req,
                            const dt_color_target_t *const image,
                            dt_dev_pixelpipe_t *const pipe)
{
  memset(req, 0, sizeof(*req));
  req->force_lcms2 = dt_conf_get_bool("plugins/lighttable/export/force_lcms2");
  req->presented = !dt_pipe_is_export(pipe) && !dt_pipe_is_thumb(pipe);
  const dt_proof_settings_t *proof = &pipe->proof;
  const gboolean proofing = (dt_pipe_is_full(pipe) || dt_pipe_is_preview(pipe))
                            && proof->mode != DT_PROFILE_NORMAL;
  if(proofing) req->mode = dt_pipe_is_full(pipe) ? proof->mode : DT_PROFILE_SOFTPROOF;

  dt_color_target_t override = proofing ? proof->output : pipe->icc;
  if(dt_pipe_is_thumb(pipe))
  {
    dt_display_output_t window;
    dt_colorspaces_get_display_output(DT_COLORSPACE_DISPLAY, &window);
    override.type = dt_mipmap_cache_get_colorspace();
    override.intent = window.device.intent;
  }
  dt_color_delivery_t *delivery = &pipe->delivery;
  dt_color_delivery_resolve(delivery, image, &override);
  if(req->presented)
    pipe->resolved_proof = dt_color_proof_resolve(delivery, proof, req->mode);
  req->target = delivery->target;
  const cmsColorSpaceSignature space = delivery->profile
    ? cmsGetColorSpace(delivery->profile->profile) : cmsSigRgbData;
  req->clip = req->presented && space == cmsSigRgbData
              && !pipe->resolved_proof.unbounded;

  // borders and watermarks still operate on RGB. Separate after them,
  // using the same wide linear intermediate for the file and its proof
  if(delivery->separation.profile || (req->presented && space != cmsSigRgbData))
    req->target = (dt_color_target_t){ .type = DT_COLORSPACE_LIN_REC2020,
                                       .intent = DT_INTENT_RELATIVE_COLORIMETRIC, .headroom = 1.f };

  if(pipe->resolved_proof.device.profile && !pipe->resolved_proof.direct_rgb)
    req->mode = DT_PROFILE_NORMAL;
  else if(req->mode == DT_PROFILE_GAMUTCHECK && !req->clip)
    req->mode = DT_PROFILE_SOFTPROOF;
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
  const gboolean gamutcheck = req->mode == DT_PROFILE_GAMUTCHECK;
  const dt_iop_color_intent_t intent = req->target.intent;
  const gboolean bpc = req->target.bpc;
  const gboolean force_lcms2 = req->force_lcms2;

  d->mode = req->mode;
  d->shaper = (dt_halide_trc_t){ 0 };
  _delete_transforms(d);
  dt_mark_colormatrix_invalid(&d->cmatrix[0][0]);
  d->lut[0][0] = -1.0f;
  d->lut[1][0] = -1.0f;
  d->lut[2][0] = -1.0f;
  for(int c = 0; c < 4; c++) d->gamut_scale[c] = 1.0f;
  d->gamut_tolerance = 0.0f;
  d->gamut_black = 0.0f;
  // the output's own cyan where no conversion of the device's can be built
  d->gamut_mark[0] = 0.0f;
  d->gamut_mark[1] = d->gamut_mark[2] = 1.0f;
  d->gamut_mark[3] = 0.0f;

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
    if(req->mode != DT_PROFILE_NORMAL)
    {
      dt_control_log(_("missing softproof profile has been replaced by sRGB!"));
      dt_print(DT_DEBUG_ALWAYS, "missing softproof profile `%s' has been replaced by sRGB!",
               dt_colorspaces_get_name(req->target.type, req->target.filename));
    }
    else
    {
      dt_control_log(_("missing output profile has been replaced by sRGB!"));
      dt_print(DT_DEBUG_ALWAYS, "missing output profile `%s' has been replaced by sRGB!",
               dt_colorspaces_get_name(req->target.type, req->target.filename));
    }
  }

  b->profile = output;

  if(d->hdr_transfer)
  {
    hdr_linear = dt_colorspaces_linearize_profile(output);
    // nothing to build a transform on
    if(!hdr_linear) goto done;
    output = hdr_linear;
  }

  // the transfer function of a PQ or HLG proof clips past what
  // littlecms' gamut check sees: its linear values tell
  const gboolean alarm = gamutcheck && !d->hdr_transfer;

  if(!_matrix_path(d, output, intent, bpc, force_lcms2))
  {
    dt_mark_colormatrix_invalid(&d->cmatrix[0][0]);
    _create_transforms(d, Lab, output, output_format, intent, bpc, alarm);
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

    if(!_matrix_path(d, output, intent, bpc, force_lcms2))
    {
      dt_mark_colormatrix_invalid(&d->cmatrix[0][0]);

      _create_transforms(d, Lab, output, output_format, intent, bpc, alarm);
    }
  }

  // the gamut check on linear values: a matrix path's, or littlecms' for
  // PQ and HLG. profiles store their primaries as s15Fixed16 numbers,
  // rounded by up to half a 2^-16 step: a primary the input and the proof
  // share comes out up to 2^-16 times a row of |M^-1| off the range,
  // relative to the color's magnitude. black comes out of the float Lab
  // conversions in and out (dt_XYZ_to_Lab(), dt_Lab_to_XYZ()) up to a
  // float step of 16 each off zero in 116 f(Y) - 16, 2^-18 together,
  // which is 2^-18 / kappa in XYZ, times a row of |M^-1|: no gamut limit
  // either
  if(gamutcheck && !d->gamut_xform)
  {
    dt_colormatrix_t to_rgb;
    const gboolean matrix = dt_is_valid_colormatrix(d->cmatrix[0][0]);
    if(matrix) dt_colormatrix_transpose(to_rgb, d->cmatrix);
    if(matrix || !dt_colorspaces_get_matrix_from_output_profile(output, to_rgb, NULL, NULL, NULL, 0))
    {
      float rows = 0.0f;
      for(int k = 0; k < 3; k++)
        rows = MAX(rows, fabsf(to_rgb[k][0]) + fabsf(to_rgb[k][1]) + fabsf(to_rgb[k][2]));
      d->gamut_tolerance = rows / 65536.0f;
      d->gamut_black = rows * (27.0f / 24389.0f) / 262144.0f;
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
    for(int k = 0; k < 3; k++) d->shaper.lut[k] = dt_iop_bind_table(piece, d->lut[k], LUT_SAMPLES);

  if(gamutcheck && dt_is_valid_colormatrix(d->cmatrix[0][0]) && !d->hdr_transfer)
    for(int c = 0; c < 3; c++) d->gamut_scale[c] = _encoding_scale(d, c);

  if(gamutcheck && (d->xform || dt_is_valid_colormatrix(d->cmatrix[0][0])))
    _gamut_mark(d, pipe, Lab);

  dt_colorspaces_cleanup_profile(hdr_linear);

  b->built = d->xform || dt_is_valid_colormatrix(d->cmatrix[0][0]);
}

// the one place that tells the pipe what colorout renders: the profile
// info and headroom the modules after it read, the encoding of its
// output, and whether colorout runs
static void _publish_output(dt_iop_module_t *self,
                            dt_dev_pixelpipe_iop_t *piece,
                            const dt_iop_color_intent_t info_intent,
                            const dt_iop_colorout_request_t *const req,
                            const dt_iop_colorout_built_t *const b)
{
  dt_dev_pixelpipe_t *const pipe = piece->pipe;

  // without a transform there is no output encoding to publish
  dt_color_encoding_t *const encoding = &pipe->colorout_encoding;
  memset(encoding, 0, sizeof(*encoding));
  encoding->type = DT_COLORSPACE_NONE;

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
                                        b->requested, info_intent);
  // sRGB, which replaces a missing or unusable profile, has no headroom
  pipe->output_headroom = b->type == req->target.type ? req->target.headroom : 1.0f;
  pipe->output_clip = req->clip;

  // the requested HDR transfer still applies after profile fallback,
  // which no profile describes once sRGB has replaced its profile
  if(b->built && !(dt_colorspaces_hdr_transfer(req->target.type) && b->type != req->target.type))
  {
    encoding->type = b->type;
    g_strlcpy(encoding->filename, b->filename, sizeof(encoding->filename));
    encoding->profile = b->profile;
    encoding->intent = req->target.intent;
    encoding->headroom = pipe->output_headroom;
  }
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  piece->region = DT_DEV_REGION_POINTWISE;
  dt_iop_colorout_params_t *p = (dt_iop_colorout_params_t *)p1;
  dt_iop_colorout_data_t *d = piece->data;

  // AgX uses the primaries chosen in this module even when the export
  // format or proof requests a different delivery profile
  dt_color_target_t image;
  _image_target(&image, p);
  dt_ioppr_set_pipe_export_profile_info(self->dev, pipe, image.type, image.filename, DT_INTENT_PERCEPTUAL);
  dt_iop_colorout_request_t req;
  _request_output(&req, &image, pipe);

  // every field of the request
  dt_hash_t request = dt_hash(DT_INITHASH, &req.target.type, sizeof(req.target.type));
  request = dt_hash(request, req.target.filename, strlen(req.target.filename));
  request = dt_hash(request, &req.target.intent, sizeof(req.target.intent));
  request = dt_hash(request, &req.target.headroom, sizeof(req.target.headroom));
  request = dt_hash(request, &req.target.bpc, sizeof(req.target.bpc));
  request = dt_hash(request, &req.clip, sizeof(req.clip));
  const dt_color_proof_t *proof = &pipe->resolved_proof;
  request = dt_hash(request, &proof->rgb_bits, sizeof(proof->rgb_bits));
  request = dt_hash(request, &proof->gain_map, sizeof(proof->gain_map));
  request = dt_hash(request, &proof->headroom, sizeof(proof->headroom));
  request = dt_hash(request, &proof->paper, sizeof(proof->paper));
  request = dt_hash(request, &proof->alarm, sizeof(proof->alarm));
  request = dt_hash(request, &proof->direct_rgb, sizeof(proof->direct_rgb));
  const dt_color_device_t *device = &proof->device;
  request = dt_hash(request, &device->profile, sizeof(device->profile));
  request = dt_hash(request, &device->intent, sizeof(device->intent));
  request = dt_hash(request, &device->bpc, sizeof(device->bpc));
  request = dt_hash(request, &device->bits, sizeof(device->bits));
  request = dt_hash(request, &req.mode, sizeof(req.mode));
  request = dt_hash(request, &req.force_lcms2, sizeof(req.force_lcms2));
  pipe->colorout_request = request;
  dt_iop_colorout_built_t built;
  _build_transforms(d, piece, &req, &built);
  piece->process_halide = built.built && !d->xform ? process_halide : NULL;
  _publish_output(self, piece, req.target.intent, &req, &built);
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = dt_calloc1_align_type(dt_iop_colorout_data_t);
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
  _update_pq_peak_visibility(self);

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
  dt_iop_colorout_gui_data_t *g = self->gui_data;

  const gboolean force_lcms2 = dt_conf_get_bool("plugins/lighttable/export/force_lcms2");
  if(force_lcms2)
  {
    gtk_widget_set_no_show_all(g->output_intent, FALSE);
    gtk_widget_set_visible(g->output_intent, TRUE);
  }
  else
  {
    gtk_widget_set_no_show_all(g->output_intent, TRUE);
    gtk_widget_set_visible(g->output_intent, FALSE);
  }
}

void gui_init(dt_iop_module_t *self)
{
  const gboolean force_lcms2 = dt_conf_get_bool("plugins/lighttable/export/force_lcms2");

  dt_iop_colorout_gui_data_t *g = IOP_GUI_ALLOC(colorout);

  DT_BAUHAUS_COMBOBOX_NEW_FULL(g->output_intent, self, NULL, N_("output intent"),
                               _("rendering intent"),
                               0, _intent_changed, self,
                               N_("perceptual"),
                               N_("relative colorimetric"),
                               NC_("rendering intent", "saturation"),
                               N_("absolute colorimetric"));

  if(!force_lcms2)
  {
    gtk_widget_set_no_show_all(g->output_intent, TRUE);
    gtk_widget_set_visible(g->output_intent, FALSE);
  }

  g->output_profile = dt_bauhaus_combobox_new(self);
  dt_bauhaus_widget_set_label(g->output_profile, NULL, N_("export profile"));
  for(GList *l = darktable.color_profiles->profiles; l; l = g_list_next(l))
  {
    dt_colorspaces_color_profile_t *prof = l->data;
    if(prof->out_pos > -1) dt_bauhaus_combobox_add(g->output_profile, prof->name);
  }

  char *tooltip = dt_ioppr_get_location_tooltip("out", _("export ICC profiles"));
  gtk_widget_set_tooltip_markup(g->output_profile, tooltip);
  g_free(tooltip);

  self->widget = dt_gui_vbox(g->output_intent, g->output_profile);

  g->pq_peak = dt_bauhaus_slider_from_params(self, "headroom");
  dt_bauhaus_slider_set_factor(g->pq_peak, DT_HDR_REFERENCE_WHITE_NITS);
  dt_bauhaus_slider_set_digits(g->pq_peak, 0);
  dt_bauhaus_slider_set_format(g->pq_peak, _(" nits"));
  dt_bauhaus_slider_set_log_curve(g->pq_peak);
  gtk_widget_set_tooltip_text(g->pq_peak,
                              _("the brightest highlight of the PQ (HDR) output, in nits.\n"
                                "tone mappers that follow the output map their white to it."));
  gtk_widget_set_no_show_all(g->pq_peak, TRUE);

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
