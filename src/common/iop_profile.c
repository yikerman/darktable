/*
    This file is part of darktable,
    Copyright (C) 2020-2026 darktable developers.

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

#include "common/colorspaces.h"
#include "common/darktable.h"
#include "common/iop_profile.h"
#include "common/debug.h"
#include "common/imagebuf.h"
#include "common/matrices.h"
#include "common/image_cache.h"
#include "control/control.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/develop.h"
#include "develop/pixelpipe.h"
#include "halide/trc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static void _mark_as_nonmatrix_profile(dt_iop_order_iccprofile_info_t *const profile_info)
{
  dt_mark_colormatrix_invalid(&profile_info->matrix_in[0][0]);
  dt_mark_colormatrix_invalid(&profile_info->matrix_in_transposed[0][0]);
  dt_mark_colormatrix_invalid(&profile_info->matrix_out[0][0]);
  dt_mark_colormatrix_invalid(&profile_info->matrix_out_transposed[0][0]);
}

static void _clear_lut_curves(dt_iop_order_iccprofile_info_t *const profile_info)
{
  for(int i = 0; i < 3; i++)
  {
    profile_info->lut_in[i][0] = -1.0f;
    profile_info->lut_out[i][0] = -1.0f;
  }
}

static void _transform_hdr_lcms(cmsHTRANSFORM xform,
                                const float *const image_in,
                                float *const image_out,
                                const int width, const int height,
                                const int hdr_from, const int hdr_to)
{
  size_t padded_size = 0;
  float *scratchlines = hdr_from ? dt_alloc_perthread_float(4 * width, &padded_size) : NULL;
  if(hdr_from && !scratchlines) return;
  DT_OMP_FOR()
  for(int y = 0; y < height; y++)
  {
    const size_t offset = (size_t)4 * y * width;
    const float *in = image_in + offset;
    float *const out = image_out + offset;
    if(hdr_from)
    {
      float *const scratch = dt_get_perthread(scratchlines, padded_size);
      for(int x = 0; x < width; x++)
      {
        copy_pixel(scratch + 4*x, in + 4*x);
        dt_hdr_decode(scratch + 4*x, hdr_from);
      }
      in = scratch;
    }
    cmsDoTransform(xform, in, out, width);
    if(hdr_to)
      for(int x = 0; x < width; x++) dt_hdr_encode(out + 4*x, hdr_to);
  }
  dt_free_align(scratchlines);
}

// a Lab or XYZ output (allow_lab_output) holds littlecms' float encoding
// of it, as colorout writes it
static cmsUInt32Number _float_format(const cmsColorSpaceSignature space)
{
  switch(space)
  {
    case cmsSigRgbData: return TYPE_RGBA_FLT;
    case cmsSigLabData: return TYPE_LabA_FLT;
    case cmsSigXYZData: return TYPE_XYZA_FLT;
    default: return 0;
  }
}

static void _transform_from_to_rgb_lab_lcms2(const float *const image_in,
                                             float *const image_out,
                                             const int width,
                                             const int height,
                                             const dt_iop_order_iccprofile_info_t *const profile_info,
                                             const int direction)
{
  cmsHTRANSFORM xform = NULL;
  cmsHPROFILE rgb_profile = NULL;
  cmsHPROFILE lab_profile = NULL;
  const dt_colorspaces_color_profile_type_t type = profile_info->type;
  const char *filename = profile_info->filename;
  const int intent = profile_info->intent;

  if(type != DT_COLORSPACE_NONE)
    rgb_profile = profile_info->profile;
  else
    rgb_profile = dt_colorspaces_get_profile(DT_COLORSPACE_LIN_REC2020, "",
                                             DT_PROFILE_DIRECTION_WORK)->profile;
  if(rgb_profile)
  {
    cmsColorSpaceSignature rgb_color_space = cmsGetColorSpace(rgb_profile);
    if(!_float_format(rgb_color_space))
    {
      dt_print(DT_DEBUG_ALWAYS,
               "working profile color space `%c%c%c%c' not supported",
               (char)(rgb_color_space>>24),
               (char)(rgb_color_space>>16),
               (char)(rgb_color_space>>8),
               (char)(rgb_color_space));
        rgb_profile = NULL;
    }
  }
  if(rgb_profile == NULL)
  {
    rgb_profile = dt_colorspaces_get_profile(DT_COLORSPACE_LIN_REC2020, "",
                                             DT_PROFILE_DIRECTION_WORK)->profile;
    dt_print(DT_DEBUG_ALWAYS,
             "[transform_from_to_rgb_lab_lcms2] unsupported working profile %s"
             " has been replaced by Rec2020 RGB!",
             filename);
  }

  const int hdr = dt_colorspaces_hdr_transfer(type);
  cmsHPROFILE linear = hdr ? dt_colorspaces_linearize_profile(rgb_profile) : NULL;
  if(hdr) rgb_profile = linear;

  lab_profile = dt_colorspaces_get_profile(DT_COLORSPACE_LAB, "", DT_PROFILE_DIRECTION_ANY)->profile;

  cmsHPROFILE input_profile = NULL;
  cmsHPROFILE output_profile = NULL;
  const cmsUInt32Number rgb_format = _float_format(cmsGetColorSpace(rgb_profile));
  cmsUInt32Number input_format = rgb_format;
  cmsUInt32Number output_format = TYPE_LabA_FLT;

  if(direction == 1) // rgb --> lab
  {
    input_profile = rgb_profile;
    output_profile = lab_profile;
  }
  else // lab -->rgb
  {
    input_profile = lab_profile;
    input_format = TYPE_LabA_FLT;
    output_profile = rgb_profile;
    output_format = rgb_format;
  }

  xform = cmsCreateTransform(input_profile, input_format, output_profile, output_format, intent, cmsFLAGS_COPY_ALPHA);

  if(xform)
    _transform_hdr_lcms(xform, image_in, image_out, width, height,
                        direction == 1 ? hdr : DT_HDR_NONE,
                        direction == 1 ? DT_HDR_NONE : hdr);
  else
    dt_print(DT_DEBUG_ALWAYS,
             "[_transform_from_to_rgb_lab_lcms2] cannot create transform");

  if(xform) cmsDeleteTransform(xform);
  dt_colorspaces_cleanup_profile(linear);
}

static void _transform_rgb_to_rgb_lcms2
  (const float *const image_in,
   float *const image_out,
   const int width,
   const int height,
   const dt_iop_order_iccprofile_info_t *const profile_info_from,
   const dt_iop_order_iccprofile_info_t *const profile_info_to,
   const int intent)
{
  cmsHTRANSFORM xform = NULL;
  cmsHPROFILE from_rgb_profile = NULL;
  cmsHPROFILE to_rgb_profile = NULL;
  const dt_colorspaces_color_profile_type_t type_from = profile_info_from->type;
  const dt_colorspaces_color_profile_type_t type_to = profile_info_to->type;

  if(type_from != DT_COLORSPACE_NONE)
    from_rgb_profile = profile_info_from->profile;
  else
  {
    dt_print(DT_DEBUG_ALWAYS, "[_transform_rgb_to_rgb_lcms2] invalid *from profile* `%s`",
       dt_colorspaces_get_name(type_from, NULL));
  }

  if(type_to != DT_COLORSPACE_NONE)
    to_rgb_profile = profile_info_to->profile;
  else
  {
    dt_print(DT_DEBUG_ALWAYS,
             "[_transform_rgb_to_rgb_lcms2] invalid *to profile* `%s`",
       dt_colorspaces_get_name(type_to, NULL));
  }

  const cmsColorSpaceSignature rgb_to_color_space = to_rgb_profile ? cmsGetColorSpace(to_rgb_profile) : 0;
  const cmsColorSpaceSignature rgb_from_color_space = from_rgb_profile ? cmsGetColorSpace(from_rgb_profile) : 0;
  const gboolean to_is_cmyk = rgb_to_color_space == cmsSigCmykData;
  const cmsUInt32Number from_format = _float_format(rgb_from_color_space);
  const cmsUInt32Number to_format = _float_format(rgb_to_color_space);

  if(!from_format)
  {
    dt_print(DT_DEBUG_ALWAYS,
             "[_transform_rgb_to_rgb_lcms2] *from profile* color space `%c%c%c%c' not supported",
             (char)(rgb_from_color_space >> 24),
             (char)(rgb_from_color_space >> 16),
             (char)(rgb_from_color_space >> 8),
             (char)(rgb_from_color_space));
    from_rgb_profile = NULL;
  }

  if(!to_format && !to_is_cmyk)
  {
    dt_print(DT_DEBUG_ALWAYS,
      "[_transform_rgb_to_rgb_lcms2] *to profile* color space `%c%c%c%c' not supported",
      (char)(rgb_to_color_space >> 24),
      (char)(rgb_to_color_space >> 16),
      (char)(rgb_to_color_space >> 8),
      (char)(rgb_to_color_space));
    to_rgb_profile = NULL;
  }

  const int hdr_from = dt_colorspaces_hdr_transfer(type_from);
  const int hdr_to = dt_colorspaces_hdr_transfer(type_to);
  cmsHPROFILE linear_from = hdr_from ? dt_colorspaces_linearize_profile(from_rgb_profile) : NULL;
  cmsHPROFILE linear_to = hdr_to ? dt_colorspaces_linearize_profile(to_rgb_profile) : NULL;
  if(hdr_from) from_rgb_profile = linear_from;
  if(hdr_to) to_rgb_profile = linear_to;

  if(from_rgb_profile && to_rgb_profile && to_is_cmyk)  // softproofing cmyk profile
  {
    cmsHPROFILE tmp_rgb_profile = dt_colorspaces_get_profile(DT_COLORSPACE_LIN_REC2020, "", DT_PROFILE_DIRECTION_ANY)->profile;

    uint32_t transformFlags = cmsFLAGS_SOFTPROOFING | cmsFLAGS_BLACKPOINTCOMPENSATION | cmsFLAGS_COPY_ALPHA;
    xform = cmsCreateProofingTransform(
        from_rgb_profile, from_format,
        tmp_rgb_profile, TYPE_RGBA_FLT,
        to_rgb_profile,
        intent, intent, transformFlags);
  }
  else if(from_rgb_profile && to_rgb_profile)
  {
    xform = cmsCreateTransform(from_rgb_profile, from_format, to_rgb_profile, to_format, intent, cmsFLAGS_COPY_ALPHA);
  }

  if(xform)
    _transform_hdr_lcms(xform, image_in, image_out, width, height, hdr_from, hdr_to);
  else
    dt_print(DT_DEBUG_ALWAYS, "[_transform_rgb_to_rgb_lcms2] cannot create transform");

  if(xform) cmsDeleteTransform(xform);
  dt_colorspaces_cleanup_profile(linear_from);
  dt_colorspaces_cleanup_profile(linear_to);
}

static void _transform_lcms2(struct dt_iop_module_t *self,
                             const float *const image_in,
                             float *const image_out,
                             const int width,
                             const int height,
                             const int cst_from,
                             const int cst_to,
                             int *converted_cst,
                             const dt_iop_order_iccprofile_info_t *const profile_info)
{
  *converted_cst = cst_to;

  if(cst_from == IOP_CS_RGB && cst_to == IOP_CS_LAB)
  {
    dt_print(DT_DEBUG_DEV,
             "[_transform_lcms2] transfoming from RGB to Lab (%s %s)",
             self->op, self->multi_name);
    _transform_from_to_rgb_lab_lcms2(image_in, image_out, width, height, profile_info, 1);
  }
  else if(cst_from == IOP_CS_LAB && cst_to == IOP_CS_RGB)
  {
    dt_print(DT_DEBUG_DEV,
             "[_transform_lcms2] transfoming from Lab to RGB (%s %s)",
             self->op, self->multi_name);
    _transform_from_to_rgb_lab_lcms2(image_in, image_out, width, height, profile_info, -1);
  }
  else
  {
    *converted_cst = cst_from;
    dt_print(DT_DEBUG_ALWAYS,
             "[_transform_lcms2] invalid conversion from %s to %s",
             dt_colorspaces_get_name(cst_from, NULL),
             dt_colorspaces_get_name(cst_to, NULL));
  }
}

static inline void _transform_lcms2_rgb(const float *const image_in,
                                        float *const image_out,
                                        const int width,
                                        const int height,
                                        const dt_iop_order_iccprofile_info_t *const profile_info_from,
                                        const dt_iop_order_iccprofile_info_t *const profile_info_to)
{
  _transform_rgb_to_rgb_lcms2(image_in, image_out, width, height,
                              profile_info_from, profile_info_to, profile_info_to->intent);
}


// a linear channel is marked by its first coefficient. AOT kernels take the whole triple by value
static inline void _linear_coeffs(float coeff[3])
{
  coeff[0] = -1.f;
  coeff[1] = coeff[2] = 0.f;
}

static inline int _init_unbounded_coeffs(float *const lutr,
                                         float *const lutg,
                                         float *const lutb,
                                         float *const unbounded_coeffsr,
                                         float *const unbounded_coeffsg,
                                         float *const unbounded_coeffsb,
                                         const int lutsize)
{
  int nonlinearlut = 0;
  float *lut[3] = { lutr, lutg, lutb };
  float *unbounded_coeffs[3] = { unbounded_coeffsr, unbounded_coeffsg, unbounded_coeffsb };

  for(int k = 0; k < 3; k++)
  {
    // omit luts marked as linear (negative as marker)
    if(lut[k][0] >= 0.0f)
    {
      const dt_aligned_pixel_t x = { 0.7f, 0.8f, 0.9f, 1.0f };
      const dt_aligned_pixel_t y = { extrapolate_lut(lut[k], x[0], lutsize),
                                     extrapolate_lut(lut[k], x[1], lutsize),
                                     extrapolate_lut(lut[k], x[2], lutsize),
                                     extrapolate_lut(lut[k], x[3], lutsize) };
      dt_iop_estimate_exp(x, y, 4, unbounded_coeffs[k]);

      nonlinearlut++;
    }
    else
      _linear_coeffs(unbounded_coeffs[k]);
  }

  return nonlinearlut;
}


// each RGB endpoint has a matrix profile. Lab has none
static gboolean _transform_matrix(const float *image_in, float *image_out, int width, int height,
                                   const dt_iop_order_iccprofile_info_t *from,
                                   const dt_iop_order_iccprofile_info_t *to)
{
  // legacy callers also convert in place. Keep Halide inputs separate and limit scratch to a strip
  const gboolean inplace = image_in == image_out;
  const int rows = inplace ? MIN(height, 64) : height;
  float *const result = inplace ? dt_iop_image_alloc(width, rows, 4) : image_out;
  if(!result) return FALSE;

  dt_halide_buffer_t src, dst;
  const dt_halide_call_t call = { dt_halide_backend(NULL), &src.buffer, &dst.buffer };
  int err = 0;
  for(int y = 0; y < height; y += rows)
  {
    const size_t offset = (size_t)4 * y * width;
    const dt_iop_roi_t roi = { .width = width, .height = MIN(height - y, rows), .scale = 1.f };
    dt_halide_bind(&src, &roi, (void *)(image_in + offset));
    dt_halide_bind(&dst, &roi, result);
    err = from && to ? dt_halide_rgb(&call, from, to)
                     : dt_halide_lab(&call, from ? from : to, !to);
    if(err) break;
    if(inplace) dt_iop_image_copy_by_size(image_out + offset, result, width, roi.height, 4);
  }
  if(inplace) dt_free_align(result);
  return !err;
}

#define DT_IOPPR_LUT_SAMPLES_FALLBACK 0x10000
void dt_ioppr_init_profile_info(dt_iop_order_iccprofile_info_t *profile_info,
                                const int lutsize)
{
  profile_info->type = DT_COLORSPACE_NONE;
  profile_info->filename[0] = '\0';
  profile_info->profile = NULL;
  profile_info->intent = DT_INTENT_PERCEPTUAL;
  _mark_as_nonmatrix_profile(profile_info);
  profile_info->nonlinearlut = 0;
  profile_info->grey = 0.f;
  profile_info->lutsize = (lutsize > 0) ? lutsize: DT_IOPPR_LUT_SAMPLES_FALLBACK;
  for(int i = 0; i < 3; i++)
  {
    _linear_coeffs(profile_info->unbounded_coeffs_in[i]);
    _linear_coeffs(profile_info->unbounded_coeffs_out[i]);
    profile_info->lut_in[i] = dt_alloc_align_float(profile_info->lutsize);
    profile_info->lut_in[i][0] = -1.0f;
    profile_info->lut_out[i] = dt_alloc_align_float(profile_info->lutsize);
    profile_info->lut_out[i][0] = -1.0f;
  }
}
#undef DT_IOPPR_LUT_SAMPLES_FALLBACK

void dt_ioppr_cleanup_profile_info(dt_iop_order_iccprofile_info_t *profile_info)
{
  for(int i = 0; i < 3; i++)
  {
    if(profile_info->lut_in[i]) dt_free_align(profile_info->lut_in[i]);
    if(profile_info->lut_out[i]) dt_free_align(profile_info->lut_out[i]);
  }
}

/** generate the info for the profile (type, filename) of this content if matrix can be
 * retrieved from lcms2
 * it can be called multiple time between init and cleanup
 * return TRUE in case of an error
 */
static gboolean _ioppr_generate_profile_info(dt_iop_order_iccprofile_info_t *profile_info,
                                             const int type,
                                             const char *filename,
                                             cmsHPROFILE profile,
                                             const int intent)
{
  _mark_as_nonmatrix_profile(profile_info);
  _clear_lut_curves(profile_info);

  profile_info->nonlinearlut = 0;
  profile_info->grey = 0.1842f;

  // a profile loaded into the registry outlives its file
  if(type == DT_COLORSPACE_FILE && !profile
    && (!filename || !filename[0] || !g_file_test(filename, G_FILE_TEST_IS_REGULAR)))
  {
    dt_print(DT_DEBUG_PARAMS, "[generate_profile_info] icc profile '%s' not available",
      filename ? filename : "???");
    return TRUE;
  }

  profile_info->type = type;
  g_strlcpy(profile_info->filename, filename, sizeof(profile_info->filename));
  profile_info->profile = profile;
  profile_info->intent = intent;

  cmsHPROFILE *rgb_profile = profile;

  cmsColorSpaceSignature rgb_profile_color_space = rgb_profile ? cmsGetColorSpace(rgb_profile) : 0;

  // get the matrix
  if(rgb_profile)
  {
    if(dt_colorspaces_get_matrix_from_input_profile(rgb_profile, profile_info->matrix_in,
                                                    profile_info->lut_in[0],
                                                    profile_info->lut_in[1],
                                                    profile_info->lut_in[2],
                                                    profile_info->lutsize) == 0
       && dt_is_valid_colormatrix(profile_info->matrix_in[0][0])
       && dt_colorspaces_get_matrix_from_output_profile(rgb_profile, profile_info->matrix_out,
                                                        profile_info->lut_out[0],
                                                        profile_info->lut_out[1],
                                                        profile_info->lut_out[2],
                                                        profile_info->lutsize) == 0
       && dt_is_valid_colormatrix(profile_info->matrix_out[0][0]))
    {
      transpose_3xSSE(profile_info->matrix_in, profile_info->matrix_in_transposed);
      transpose_3xSSE(profile_info->matrix_out, profile_info->matrix_out_transposed);
      dt_colorspaces_get_primaries_and_whitepoint_from_profile(rgb_profile, profile_info->primaries,
                                                               profile_info->whitepoint);
    }
    else
    {
      _mark_as_nonmatrix_profile(profile_info);
      _clear_lut_curves(profile_info);
    }
  }

  // now try to initialize unbounded mode:
  // we do extrapolation for input values above 1.0f.
  // unfortunately we can only do this if we got the computation
  // in our hands, i.e. for the fast builtin-dt-matrix-profile path.
  if(dt_is_valid_colormatrix(profile_info->matrix_in[0][0])
     && dt_is_valid_colormatrix(profile_info->matrix_out[0][0]))
  {
    profile_info->nonlinearlut = _init_unbounded_coeffs(profile_info->lut_in[0],
                                                        profile_info->lut_in[1],
                                                        profile_info->lut_in[2],
                                                        profile_info->unbounded_coeffs_in[0],
                                                        profile_info->unbounded_coeffs_in[1],
                                                        profile_info->unbounded_coeffs_in[2],
                                                        profile_info->lutsize);
    _init_unbounded_coeffs(profile_info->lut_out[0],
                           profile_info->lut_out[1],
                           profile_info->lut_out[2],
                           profile_info->unbounded_coeffs_out[0],
                           profile_info->unbounded_coeffs_out[1],
                           profile_info->unbounded_coeffs_out[2],
                           profile_info->lutsize);
  }

  if(dt_is_valid_colormatrix(profile_info->matrix_in[0][0])
     && dt_is_valid_colormatrix(profile_info->matrix_out[0][0])
     && profile_info->nonlinearlut)
  {
    const dt_aligned_pixel_t rgb = { 0.1842f, 0.1842f, 0.1842f };
    dt_aligned_pixel_t linear;
    dt_ioppr_decode_rgb(rgb, linear, profile_info);
    profile_info->grey = profile_info->matrix_in[1][0] * linear[0]
                      + profile_info->matrix_in[1][1] * linear[1]
                      + profile_info->matrix_in[1][2] * linear[2];
  }

  if(type == DT_COLORSPACE_FILE)
    dt_print(DT_DEBUG_PIPE, "[generate_profile_info] profile `%s': color space %c%c%c%c%s%s",
      filename,
      (char)(rgb_profile_color_space>>24),
      (char)(rgb_profile_color_space>>16),
      (char)(rgb_profile_color_space>>8),
      (char)(rgb_profile_color_space),
      dt_is_valid_colormatrix(profile_info->matrix_in[0][0]) ? "" : " NO matrix provided",
      profile_info->nonlinearlut ? " nonlinearlut" : "");

  return FALSE;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_get_profile_info_from_list(struct dt_develop_t *dev,
                                    const dt_colorspaces_color_profile_type_t profile_type,
                                    const char *profile_filename,
                                    cmsHPROFILE profile)
{
  dt_iop_order_iccprofile_info_t *profile_info = NULL;

  for(GList *profiles = dev->allprofile_info; profiles; profiles = g_list_next(profiles))
  {
    dt_iop_order_iccprofile_info_t *prof = profiles->data;
    if(prof->type == profile_type
       && prof->profile == profile
       && strcmp(prof->filename, profile_filename) == 0)
    {
      profile_info = prof;
      break;
    }
  }

  return profile_info;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_new_profile_info(const dt_colorspaces_color_profile_type_t profile_type,
                          const char *profile_filename,
                          cmsHPROFILE profile,
                          const int intent)
{
  dt_iop_order_iccprofile_info_t *profile_info =
    dt_alloc1_align_type(dt_iop_order_iccprofile_info_t);
  if(!profile_info) return NULL;
  dt_ioppr_init_profile_info(profile_info, 0);
  if(_ioppr_generate_profile_info(profile_info, profile_type, profile_filename, profile, intent))
  {
    dt_ioppr_free_profile_info(profile_info);
    return NULL;
  }
  return profile_info;
}

void dt_ioppr_free_profile_info(dt_iop_order_iccprofile_info_t *profile_info)
{
  if(!profile_info) return;
  dt_ioppr_cleanup_profile_info(profile_info);
  dt_free_align(profile_info);
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_add_profile_info_for_content(struct dt_develop_t *dev,
                                      const dt_colorspaces_color_profile_type_t profile_type,
                                      const char *profile_filename,
                                      cmsHPROFILE profile,
                                      const int intent)
{
  dt_iop_order_iccprofile_info_t *profile_info =
    dt_ioppr_get_profile_info_from_list(dev, profile_type, profile_filename, profile);
  if(profile_info == NULL)
  {
    profile_info = dt_ioppr_new_profile_info(profile_type, profile_filename, profile, intent);
    if(profile_info)
      dev->allprofile_info = g_list_append(dev->allprofile_info, profile_info);
  }
  return profile_info;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_add_profile_info_to_list(struct dt_develop_t *dev,
                                  const dt_colorspaces_color_profile_type_t profile_type,
                                  const char *profile_filename,
                                  const int intent)
{
  const gboolean display = dt_colorspaces_replaced_in_session(profile_type);
  if(display) pthread_rwlock_rdlock(&darktable.color_profiles->xprofile_lock);
  const dt_colorspaces_color_profile_t *entry =
    dt_colorspaces_get_profile(profile_type, profile_filename, DT_PROFILE_DIRECTION_ANY);
  cmsHPROFILE profile = entry ? entry->profile : NULL;
  if(display) pthread_rwlock_unlock(&darktable.color_profiles->xprofile_lock);

  return dt_ioppr_add_profile_info_for_content(dev, profile_type, profile_filename, profile, intent);
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_iop_work_profile_info(const struct dt_iop_module_t *module,
                                                                   GList *iop_list)
{
  dt_iop_order_iccprofile_info_t *profile = NULL;

  // first check if the module is between colorin and colorout
  gboolean in_between = FALSE;

  for(GList *modules = iop_list; modules; modules = g_list_next(modules))
  {
    dt_iop_module_t *mod = modules->data;

    // we reach the module, that's it
    if(dt_iop_module_is(mod, module->op)) break;

    // if we reach colorout means that the module is after it
    if(dt_iop_module_is(mod, "colorout"))
    {
      in_between = FALSE;
      break;
    }

    // we reach colorin, so far we're good
    if(dt_iop_module_is(mod, "colorin"))
    {
      in_between = TRUE;
      break;
    }
  }

  if(in_between)
  {
    dt_colorspaces_color_profile_type_t type = DT_COLORSPACE_NONE;
    const char *filename = NULL;
    dt_develop_t *dev = module->dev;

    dt_ioppr_get_work_profile_type(dev, &type, &filename);
    if(filename)
      profile = dt_ioppr_add_profile_info_to_list(dev, type, filename, DT_INTENT_PERCEPTUAL);
  }

  return profile;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_set_pipe_work_profile_info(struct dt_develop_t *dev,
                                    struct dt_dev_pixelpipe_t *pipe,
                                    const dt_colorspaces_color_profile_type_t type,
                                    const char *filename,
                                    const int intent)
{
  dt_iop_order_iccprofile_info_t *profile_info =
    dt_ioppr_add_profile_info_to_list(dev, type, filename, intent);

  if(!profile_info && dt_pipe_is_preview(pipe) && (type == DT_COLORSPACE_FILE))
      dt_control_log(_("work icc profile '%s' missing"), filename);

  if(profile_info == NULL
     || !dt_is_valid_colormatrix(profile_info->matrix_in[0][0])
     || !dt_is_valid_colormatrix(profile_info->matrix_out[0][0]))
  {
    dt_print(DT_DEBUG_ALWAYS,
             "[dt_ioppr_set_pipe_work_profile_info] unsupported working profile %s %s, "
             "it will be replaced with linear Rec2020",
             dt_colorspaces_get_name(type, NULL), filename);
    profile_info = dt_ioppr_add_profile_info_to_list(dev, DT_COLORSPACE_LIN_REC2020, "", intent);
  }
  if(pipe->work_profile_info != profile_info) dt_halide_clear_tables(&pipe->profile_tables);
  pipe->work_profile_info = profile_info;

  return profile_info;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_set_pipe_input_profile_info(struct dt_develop_t *dev,
                                     struct dt_dev_pixelpipe_t *pipe,
                                     const dt_colorspaces_color_profile_type_t type,
                                     const char *filename,
                                     const int intent,
                                     const dt_colormatrix_t matrix_in)
{
  dt_iop_order_iccprofile_info_t *profile_info =
    dt_ioppr_add_profile_info_to_list(dev, type, filename, intent);

  if(profile_info == NULL)
  {
    if(dt_pipe_is_preview(pipe) && (type == DT_COLORSPACE_FILE))
      dt_control_log(_("input icc profile '%s' missing"), filename);

    dt_print(DT_DEBUG_PIPE,
             "[dt_ioppr_set_pipe_input_profile_info] profile `%s' in `%s'"
             " replaced by linear Rec2020",
             dt_colorspaces_get_name(type, NULL), filename);
    profile_info = dt_ioppr_add_profile_info_to_list(dev, DT_COLORSPACE_LIN_REC2020, "", intent);
  }

  const dt_imgid_t imgid = dev->image_storage.id;
  const dt_image_t *cimg = dt_image_cache_get(imgid, 'r');
  const dt_image_colorspace_t ocsp = cimg->colorspace;
  dt_image_cache_read_release(cimg);

  const dt_colorspaces_color_profile_type_t ptype = profile_info->type;
  const gboolean exif_rgb = ocsp == DT_IMAGE_COLORSPACE_SRGB || ocsp == DT_IMAGE_COLORSPACE_ADOBE_RGB;
  const gboolean new_rgb = ptype == DT_COLORSPACE_SRGB || ptype == DT_COLORSPACE_ADOBERGB;
  const gboolean user_rgb = ocsp == DT_IMAGE_COLORSPACE_USER_RGB;
  if(!exif_rgb                       // don't fiddle with existing exif data
      && ((new_rgb && !user_rgb) || (!new_rgb && user_rgb)))
  {
    dt_image_t *wimg = dt_image_cache_get(imgid, 'w');
    wimg->colorspace = new_rgb ? DT_IMAGE_COLORSPACE_USER_RGB : DT_IMAGE_COLORSPACE_NONE;
    dt_image_cache_write_release_info(wimg, DT_IMAGE_CACHE_RELAXED, NULL);
  }

  if((ptype >= DT_COLORSPACE_EMBEDDED_ICC
      && ptype <= DT_COLORSPACE_ALTERNATE_MATRIX)
     || ptype == DT_COLORSPACE_FORWARD_MATRIX
     || ptype == DT_COLORSPACE_DNG_LOOK)
  {
    /* We have a camera input matrix, these are not generated from files but in colorin,
    * so we need to fetch and replace them from somewhere.
    */
    memcpy(profile_info->matrix_in, matrix_in, sizeof(profile_info->matrix_in));
    mat3SSEinv(profile_info->matrix_out, profile_info->matrix_in);
    transpose_3xSSE(profile_info->matrix_in, profile_info->matrix_in_transposed);
    transpose_3xSSE(profile_info->matrix_out, profile_info->matrix_out_transposed);
  }
  pipe->input_profile_info = profile_info;

  return profile_info;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_set_pipe_output_profile_info(struct dt_develop_t *dev,
                                      struct dt_dev_pixelpipe_t *pipe,
                                      const dt_colorspaces_color_profile_type_t type,
                                      const char *filename,
                                      cmsHPROFILE profile,
                                      const int intent)
{
  dt_iop_order_iccprofile_info_t *profile_info =
    dt_ioppr_add_profile_info_for_content(dev, type, filename, profile, intent);

  if(!profile_info && dt_pipe_is_preview(pipe) && (type == DT_COLORSPACE_FILE))
    dt_control_log(_("output icc profile '%s' missing"), filename);

  if(profile_info == NULL
     || !dt_is_valid_colormatrix(profile_info->matrix_in[0][0])
     || !dt_is_valid_colormatrix(profile_info->matrix_out[0][0]))
  {
    if(type != DT_COLORSPACE_DISPLAY)
    {
      // ??? this error output has been disabled for a display profile.
      // see discussion in https://github.com/darktable-org/darktable/issues/6774
      dt_print(DT_DEBUG_PIPE,
         "[dt_ioppr_set_pipe_output_profile_info] profile `%s' in `%s' replaced by sRGB",
         dt_colorspaces_get_name(type, NULL), filename);
    }
    profile_info = dt_ioppr_add_profile_info_to_list(dev, DT_COLORSPACE_SRGB, "", intent);
  }
  pipe->output_profile_info = profile_info;

  return profile_info;
}

dt_iop_order_iccprofile_info_t *
dt_ioppr_set_pipe_export_profile_info(struct dt_develop_t *dev,
                                      struct dt_dev_pixelpipe_t *pipe,
                                      const dt_colorspaces_color_profile_type_t type,
                                      const char *filename,
                                      const int intent)
{
  dt_iop_order_iccprofile_info_t *profile_info =
    dt_ioppr_add_profile_info_to_list(dev, type, filename, intent);
  pipe->export_profile_info = profile_info;
  return profile_info;
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_scope_profile_info(struct dt_develop_t *dev,
                                                                const dt_color_encoding_t *rendered)
{
  // the vectorscope and the luminance modes of the clipping indicator need
  // matrices, which a lookup table profile, as a system display profile
  // may be, does not have: its values are shown in linear Rec2020 instead
  dt_iop_order_iccprofile_info_t *profile =
    dt_ioppr_add_profile_info_for_content(dev, rendered->type, rendered->filename,
                                          rendered->profile,
                                          DT_INTENT_RELATIVE_COLORIMETRIC);
  if(profile
     && dt_is_valid_colormatrix(profile->matrix_in[0][0])
     && dt_is_valid_colormatrix(profile->matrix_out[0][0]))
    return profile;
  return dt_ioppr_add_profile_info_to_list(dev, DT_COLORSPACE_LIN_REC2020, "",
                                           DT_INTENT_RELATIVE_COLORIMETRIC);
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_pipe_work_profile_info(const struct dt_dev_pixelpipe_t *pipe)
{
  return pipe->work_profile_info;
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_pipe_input_profile_info(const struct dt_dev_pixelpipe_t *pipe)
{
  return pipe->input_profile_info;
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_pipe_output_profile_info(const struct dt_dev_pixelpipe_t *pipe)
{
  return pipe->output_profile_info;
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_gui_profile_info(struct dt_develop_t *dev)
{
  dt_display_output_t output;
  dt_colorspaces_get_display_output(DT_COLORSPACE_DISPLAY, &output);
  const dt_color_encoding_t *device = &output.device;
  dt_iop_order_iccprofile_info_t *info =
    dt_ioppr_add_profile_info_for_content(dev, device->type, device->filename, device->profile,
                                          device->intent);
  // module GUIs compute with matrices: a profile without them is shown as
  // sRGB, as master's output profile info stood in for it
  if(!info
     || !dt_is_valid_colormatrix(info->matrix_in[0][0])
     || !dt_is_valid_colormatrix(info->matrix_out[0][0]))
    info = dt_ioppr_add_profile_info_to_list(dev, DT_COLORSPACE_SRGB, "", device->intent);
  return info;
}

dt_iop_order_iccprofile_info_t *dt_ioppr_get_pipe_current_profile_info(const dt_iop_module_t *module,
                                                                       const struct dt_dev_pixelpipe_t *pipe)
{
  dt_iop_order_iccprofile_info_t *restrict color_profile;

  const int colorin_order = dt_ioppr_get_iop_order(module->dev->iop_order_list, "colorin", 0);
  const int colorout_order = dt_ioppr_get_iop_order(module->dev->iop_order_list, "colorout", 0);

  if(module->iop_order < colorin_order)
    color_profile = dt_ioppr_get_pipe_input_profile_info(pipe);
  else if(module->iop_order < colorout_order)
    color_profile = dt_ioppr_get_pipe_work_profile_info(pipe);
  else
    color_profile = dt_ioppr_get_pipe_output_profile_info(pipe);

  if(color_profile
      && color_profile->type == DT_COLORSPACE_FILE
      && (!dt_is_valid_colormatrix(color_profile->matrix_in[0][0])
          || !dt_is_valid_colormatrix(color_profile->matrix_out[0][0])))
    dt_print_pipe(DT_DEBUG_PIPE, "current pipe profile", pipe, module, NULL, NULL,
     "no matrix in '%s'", color_profile->filename);

  return color_profile;
}

// returns a pointer to the filename of the work profile instead of the actual string data
// pointer must not be stored
void dt_ioppr_get_work_profile_type(struct dt_develop_t *dev,
                                    dt_colorspaces_color_profile_type_t *profile_type,
                                    const char **profile_filename)
{
  *profile_type = DT_COLORSPACE_NONE;
  *profile_filename = NULL;

  // use introspection to get the params values
  dt_iop_module_so_t *colorin_so = NULL;
  dt_iop_module_t *colorin = NULL;
  for(const GList *modules = darktable.iop; modules; modules = g_list_next(modules))
  {
    dt_iop_module_so_t *module_so = modules->data;
    if(dt_iop_module_so_is(module_so, "colorin"))
    {
      colorin_so = module_so;
      break;
    }
  }
  if(colorin_so && colorin_so->get_p)
  {
    for(const GList *modules = dev->iop; modules; modules = g_list_next(modules))
    {
      dt_iop_module_t *module = modules->data;
      if(dt_iop_module_is(module, "colorin"))
      {
        colorin = module;
        break;
      }
    }
  }
  if(colorin)
  {
    dt_colorspaces_color_profile_type_t *_type = colorin_so->get_p(colorin->params, "type_work");
    char *_filename = colorin_so->get_p(colorin->params, "filename_work");
    if(_type && _filename)
    {
      // stored params need not terminate the file name, and callers read it as
      // a C string. Terminate it rather than returning NULL:
      // dt_ioppr_get_profile_info_from_list() hands the name to strcmp()
      // without a NULL check
      const size_t size = colorin_so->get_f("filename_work")->header.size;
      if(!memchr(_filename, '\0', size)) _filename[size - 1] = '\0';
      *profile_type = *_type;
      *profile_filename = _filename;
    }
    else
      dt_print(DT_DEBUG_ALWAYS,
               "[dt_ioppr_get_work_profile_type] can't get colorin parameters");
  }
  else
    dt_print(DT_DEBUG_ALWAYS,
             "[dt_ioppr_get_work_profile_type] can't find colorin iop");
}

void dt_ioppr_get_export_profile_type(struct dt_develop_t *dev,
                                      dt_colorspaces_color_profile_type_t *profile_type,
                                      const char **profile_filename)
{
  *profile_type = DT_COLORSPACE_NONE;
  *profile_filename = NULL;

  // use introspection to get the params values
  dt_iop_module_so_t *colorout_so = NULL;
  dt_iop_module_t *colorout = NULL;

  for(const GList *modules = g_list_last(darktable.iop);
      modules;
      modules = g_list_previous(modules))
  {
    dt_iop_module_so_t *module_so = modules->data;
    if(dt_iop_module_so_is(module_so, "colorout"))
    {
      colorout_so = module_so;
      break;
    }
  }
  if(colorout_so && colorout_so->get_p)
  {
    for(const GList *modules = g_list_last(dev->iop); modules; modules = g_list_previous(modules))
    {
      dt_iop_module_t *module = modules->data;
      if(dt_iop_module_is(module, "colorout"))
      {
        colorout = module;
        break;
      }
    }
  }
  if(colorout)
  {
    dt_colorspaces_color_profile_type_t *_type = colorout_so->get_p(colorout->params, "type");
    char *_filename = colorout_so->get_p(colorout->params, "filename");
    if(_type && _filename)
    {
      // stored params need not terminate the file name; see
      // dt_ioppr_get_work_profile_type()
      const size_t size = colorout_so->get_f("filename")->header.size;
      if(!memchr(_filename, '\0', size)) _filename[size - 1] = '\0';
      *profile_type = *_type;
      *profile_filename = _filename;
    }
    else
      dt_print(DT_DEBUG_ALWAYS,
               "[dt_ioppr_get_export_profile_type] can't get colorout parameters");
  }
  else
    dt_print(DT_DEBUG_ALWAYS,
             "[dt_ioppr_get_export_profile_type] can't find colorout iop");
}

gchar *dt_ioppr_get_location_tooltip(const char *subdir, const char *for_name)
{
  char datadir[PATH_MAX] = { 0 };
  char confdir[PATH_MAX] = { 0 };
  dt_loc_get_datadir(datadir, sizeof(datadir));
  dt_loc_get_user_config_dir(confdir, sizeof(confdir));

  char *system_profile_dir = g_build_filename(datadir, "color", subdir, NULL);
  char *user_profile_dir = g_build_filename(confdir, "color", subdir, NULL);
  char *tooltip = g_markup_printf_escaped
    (_("darktable loads %s from\n<b>%s</b>\n"
       "or, if this directory does not exist, from\n<b>%s</b>"),
     for_name, user_profile_dir, system_profile_dir);
  g_free(system_profile_dir);
  g_free(user_profile_dir);
  return tooltip;
}

__DT_CLONE_TARGETS__
void dt_ioppr_transform_image_colorspace(struct dt_iop_module_t *self,
                                         const float *const image_in,
                                         float *const image_out,
                                         const int width,
                                         const int height,
                                         const dt_iop_colorspace_type_t cst_from,
                                         const dt_iop_colorspace_type_t cst_to,
                                         dt_iop_colorspace_type_t *converted_cst,
                                         const dt_iop_order_iccprofile_info_t *const profile_info)
{
  const gboolean inplace = image_in == image_out;

  if(cst_from == cst_to)
  {
    *converted_cst = cst_to;
    const size_t ch = cst_to == IOP_CS_RAW ? 1 : 4;
    if(!inplace)
      dt_iop_image_copy(image_out, image_in, ch * width * height);
    return;
  }

  const gboolean anyraw = cst_to == IOP_CS_RAW || cst_from == IOP_CS_RAW;
  if(profile_info == NULL
    || profile_info->type == DT_COLORSPACE_NONE
    || anyraw)
  {
    *converted_cst = cst_from;
    if(!inplace && !anyraw)
      dt_iop_image_copy_by_size(image_out, image_in, width, height, 4);

    if(!inplace || anyraw)
      dt_print(DT_DEBUG_PIPE,
        "[dt_ioppr_transform_image_colorspace] in `%s%s', profile `%s',"
        " can't %s from %s to %s",
        self->op, dt_iop_get_instance_id(self),
        profile_info
          ? dt_colorspaces_get_name(profile_info->type, profile_info->filename)
          : "unknown",
        inplace ? "convert inplace" : "write converted data",
        dt_iop_colorspace_to_name(cst_from),
        dt_iop_colorspace_to_name(cst_to));
    return;
  }

  dt_times_t start_time = { 0 };
  dt_get_perf_times(&start_time);

  const gboolean no_lcms = dt_halide_matrix_profile(profile_info);
  if(no_lcms)
  {
    const gboolean to_lab = cst_to == IOP_CS_LAB;
    const gboolean ok = dt_halide_lab_pair(cst_from, cst_to)
      && _transform_matrix(image_in, image_out, width, height,
                           to_lab ? profile_info : NULL, to_lab ? NULL : profile_info);
    *converted_cst = ok ? cst_to : cst_from;
  }
  else
    _transform_lcms2(self, image_in, image_out, width, height,
                     cst_from, cst_to, converted_cst, profile_info);

  dt_print(DT_DEBUG_PERF,
             "[dt_ioppr_transform_image_colorspace%s] %s-->%s took %.3f secs (%.3f CPU) [%s%s]",
             no_lcms ? "" : "_lcms2",
             dt_iop_colorspace_to_name(cst_from), dt_iop_colorspace_to_name(cst_to),
             dt_get_lap_time(&start_time.clock),
             dt_get_lap_utime(&start_time.user),
             self->op, dt_iop_get_instance_id(self));

  if(*converted_cst == cst_from)
  {
    dt_print(DT_DEBUG_ALWAYS,
        "[dt_ioppr_transform_image_colorspace%s] in `%s%s', profile `%s',"
        " can't %s from %s to %s",
        no_lcms ? "" : "_lcms2",
        self->op, dt_iop_get_instance_id(self),
        dt_colorspaces_get_name(profile_info->type, profile_info->filename),
        inplace ? "convert inplace" : "write converted data",
        dt_iop_colorspace_to_name(cst_from),
        dt_iop_colorspace_to_name(cst_to));

  }
}


// the rule of dt_color_encoding_same_content(). an info without a
// profile, such as a camera matrix, is named by type and file name only
static inline gboolean _same_content(const dt_iop_order_iccprofile_info_t *const a,
                                     const dt_iop_order_iccprofile_info_t *const b)
{
  if(a->profile || b->profile)
    return a->profile == b->profile
      && dt_colorspaces_hdr_transfer(a->type) == dt_colorspaces_hdr_transfer(b->type);
  return a->type == b->type
    && !strcmp(a->filename, b->filename);
}

__DT_CLONE_TARGETS__
void dt_ioppr_transform_image_colorspace_rgb
  (const float *const image_in,
   float *const image_out,
   const int width,
   const int height,
   const dt_iop_order_iccprofile_info_t *const profile_info_from,
   const dt_iop_order_iccprofile_info_t *const profile_info_to,
   const char *message)
{
  if(!profile_info_from
      || !profile_info_to
      || profile_info_from->type == DT_COLORSPACE_NONE
      || profile_info_to->type == DT_COLORSPACE_NONE)
  {
    if(image_in != image_out)
      dt_iop_image_copy_by_size(image_out, image_in, width, height, 4);
    return;
  }

  if(_same_content(profile_info_from, profile_info_to))
  {
    if(image_in != image_out)
      dt_iop_image_copy_by_size(image_out, image_in, width, height, 4);
    return;
  }

  dt_times_t start_time = { 0 };
  dt_get_perf_times(&start_time);

  const gboolean no_lcms = dt_halide_matrix_profile(profile_info_from)
                        && dt_halide_matrix_profile(profile_info_to);
  if(no_lcms)
  {
    if(!_transform_matrix(image_in, image_out, width, height, profile_info_from, profile_info_to))
      dt_print(DT_DEBUG_ALWAYS, "[dt_ioppr_transform_image_colorspace_rgb] conversion failed");
  }
  else
    _transform_lcms2_rgb(image_in, image_out, width, height, profile_info_from, profile_info_to);

  dt_print(DT_DEBUG_PIPE,
    "dt_ioppr_transform_image_colorspace_rgb%s `%s' -> `%s' [%s]",
             no_lcms ? "" : "_lcms2",
             dt_colorspaces_get_name(profile_info_from->type, profile_info_from->filename),
             dt_colorspaces_get_name(profile_info_to->type, profile_info_to->filename),
             message ? message : "");

  dt_print(DT_DEBUG_PERF,
             "[dt_ioppr_transform_image_colorspace_rgb%s] `%s' -> `%s' took %.3f secs (%.3f CPU) [%s]",
             no_lcms ? "" : "_lcms2",
             dt_colorspaces_get_name(profile_info_from->type, profile_info_from->filename),
             dt_colorspaces_get_name(profile_info_to->type, profile_info_to->filename),
             dt_get_lap_time(&start_time.clock),
             dt_get_lap_utime(&start_time.user),
             message ? message : "");
}

static void _device_and_output(struct dt_develop_t *dev,
                               const struct dt_dev_pixelpipe_t *pipe,
                               float *const rgb,
                               const int width,
                               const int height,
                               const gboolean to_output)
{
  const dt_color_encoding_t *device = &pipe->output.device;
  const dt_color_encoding_t *image = &pipe->output_encoding;
  if(device->type == DT_COLORSPACE_NONE || image->type == DT_COLORSPACE_NONE
     || dt_color_encoding_same_content(device, image))
    return;

  const dt_iop_order_iccprofile_info_t *dev_info =
    dt_ioppr_add_profile_info_for_content(dev, device->type, device->filename,
                                          device->profile, image->intent);
  const dt_iop_order_iccprofile_info_t *out_info =
    dt_ioppr_add_profile_info_for_content(dev, image->type, image->filename,
                                          image->profile, image->intent);
  if(dev_info && out_info)
    dt_ioppr_transform_image_colorspace_rgb(rgb, rgb, width, height,
                                            to_output ? dev_info : out_info,
                                            to_output ? out_info : dev_info,
                                            "device values");
}

void dt_ioppr_device_to_output(struct dt_develop_t *dev,
                               const struct dt_dev_pixelpipe_t *pipe,
                               float *const rgb,
                               const int width,
                               const int height)
{
  _device_and_output(dev, pipe, rgb, width, height, TRUE);
}

void dt_ioppr_output_to_device(struct dt_develop_t *dev,
                               const struct dt_dev_pixelpipe_t *pipe,
                               float *const rgb,
                               const int width,
                               const int height)
{
  _device_and_output(dev, pipe, rgb, width, height, FALSE);
}


#undef DT_IOP_ORDER_PROFILE
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
