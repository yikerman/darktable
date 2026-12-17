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

#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <cmocka.h>

#define dt_ioppr_set_pipe_input_profile_info test_set_input_profile_info
#define dt_image_cache_get test_image_cache_get
#define dt_image_cache_read_release test_image_cache_read_release
#include "iop/colorin.c"
#undef dt_image_cache_read_release
#undef dt_image_cache_get
#undef dt_ioppr_set_pipe_input_profile_info

// committing input metadata normally accesses the image cache; these fixtures
// exercise color processing without creating catalog images
dt_iop_order_iccprofile_info_t *test_set_input_profile_info
  (dt_develop_t *dev, dt_dev_pixelpipe_t *pipe,
   const dt_colorspaces_color_profile_type_t type, const char *filename,
   const int intent, const dt_colormatrix_t matrix)
{
  return dt_ioppr_add_profile_info_to_list(dev, type, filename, intent);
}

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static dt_colorspaces_t registry;
static dt_develop_t dev;
static dt_iop_module_t module = { .op = "colorin", .dev = &dev, .output_colorspace = output_colorspace };
static const dt_halide_backend_t *backend;

dt_image_t *test_image_cache_get(const dt_imgid_t imgid, const char mode)
{
  assert_int_equal(imgid, dev.image_storage.id);
  assert_int_equal(mode, 'r');
  return &dev.image_storage;
}

void test_image_cache_read_release(const dt_image_t *img)
{
  assert_ptr_equal(img, &dev.image_storage);
}

static const dt_aligned_pixel_t pixels[] = {
  { 0.0f, 0.0f, 0.0f, 0.0f }, { 0.18f, 0.18f, 0.18f, 0.25f },
  { 0.7f, 0.3f, 0.9f, 0.5f }, { 2.5f, 1.2f, 0.1f, 1.0f },
  { -0.1f, 0.5f, 0.2f, 0.75f }, { 0.1f, 0.0f, 0.9f, 0.125f }
};
static const dt_iop_roi_t roi = { .width = 3, .height = 2, .scale = 1.0f };

static void register_profile(const dt_colorspaces_color_profile_type_t type, cmsHPROFILE profile)
{
  assert_non_null(profile);
  dt_colorspaces_color_profile_t *p = calloc(1, sizeof(*p));
  p->type = type;
  p->profile = profile;
  p->work_pos = 0;
  registry.profiles = g_list_append(registry.profiles, p);
}

static cmsHPROFILE rgb_profile(const gboolean rec2020, const double gamma)
{
  const cmsCIExyY white = { 0.3127, 0.3290, 1.0 };
  const cmsCIExyYTRIPLE wide = {
    { 0.708, 0.292, 1.0 }, { 0.170, 0.797, 1.0 }, { 0.131, 0.046, 1.0 }
  };
  const cmsCIExyYTRIPLE narrow = {
    { 0.640, 0.330, 1.0 }, { 0.300, 0.600, 1.0 }, { 0.150, 0.060, 1.0 }
  };
  cmsToneCurve *curve = cmsBuildGamma(NULL, gamma);
  cmsToneCurve *curves[3] = { curve, curve, curve };
  cmsHPROFILE profile = cmsCreateRGBProfile(&white, rec2020 ? &wide : &narrow, curves);
  cmsFreeToneCurve(curve);
  return profile;
}

static int sample_clut(const float in[], float out[], void *transform)
{
  float xyz[3];
  cmsDoTransform(transform, in, xyz, 1);
  for(int c = 0; c < 3; c++) out[c] = xyz[c] * 0.5f;
  return 1;
}

static cmsHPROFILE clut_profile(void)
{
  cmsHPROFILE rgb = cmsCreate_sRGBProfile();
  cmsHPROFILE xyz = cmsCreateXYZProfile();
  cmsHTRANSFORM transform = cmsCreateTransform(rgb, TYPE_RGB_FLT, xyz, TYPE_XYZ_FLT,
                                               INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOOPTIMIZE);
  assert_non_null(transform);
  cmsPipeline *pipeline = cmsPipelineAlloc(NULL, 3, 3);
  cmsStage *clut = cmsStageAllocCLutFloat(NULL, 17, 3, 3, NULL);
  assert_true(cmsStageSampleCLutFloat(clut, sample_clut, transform, 0));
  assert_true(cmsPipelineInsertStage(pipeline, cmsAT_END, clut));
  cmsHPROFILE profile = cmsCreateProfilePlaceholder(NULL);
  cmsSetProfileVersion(profile, 4.3);
  cmsSetDeviceClass(profile, cmsSigInputClass);
  cmsSetColorSpace(profile, cmsSigRgbData);
  cmsSetPCS(profile, cmsSigXYZData);
  assert_true(cmsWriteTag(profile, cmsSigMediaWhitePointTag, cmsD50_XYZ()));
  assert_true(cmsWriteTag(profile, cmsSigAToB0Tag, pipeline));
  assert_true(cmsWriteTag(profile, cmsSigAToB1Tag, pipeline));
  assert_true(cmsWriteTag(profile, cmsSigAToB2Tag, pipeline));
  cmsPipelineFree(pipeline);
  cmsDeleteTransform(transform);
  cmsCloseProfile(rgb);
  cmsCloseProfile(xyz);
  return profile;
}

static int group_setup(void **state)
{
  darktable.color_profiles = &registry;
  register_profile(DT_COLORSPACE_LIN_REC2020, rgb_profile(TRUE, 1.0));
  register_profile(DT_COLORSPACE_LIN_REC709, rgb_profile(FALSE, 1.0));
  register_profile(DT_COLORSPACE_SRGB, cmsCreate_sRGBProfile());
  register_profile(DT_COLORSPACE_ADOBERGB, rgb_profile(TRUE, 2.2));
  register_profile(DT_COLORSPACE_PQ_REC2020, rgb_profile(TRUE, 1.0));
  register_profile(DT_COLORSPACE_HLG_REC2020, rgb_profile(TRUE, 1.0));
  register_profile(DT_COLORSPACE_LAB, cmsCreateLab4Profile(NULL));
  register_profile(DT_COLORSPACE_XYZ, cmsCreateXYZProfile());
  register_profile(DT_COLORSPACE_FILE, clut_profile());
  dt_colorspaces_color_profile_t *clut = g_list_last(registry.profiles)->data;
  g_strlcpy(clut->filename, "/colorin-tests/colorin-test.icc", sizeof(clut->filename));
  return 0;
}

static void free_profiles(void)
{
  for(GList *l = dev.allprofile_info; l; l = l->next)
  {
    dt_ioppr_cleanup_profile_info(l->data);
    dt_free_align(l->data);
  }
  g_clear_pointer(&dev.allprofile_info, g_list_free);
}

static int group_cleanup(void **state)
{
  dt_halide_cleanup();
  free_profiles();
  for(GList *l = registry.profiles; l; l = l->next)
  {
    dt_colorspaces_color_profile_t *p = l->data;
    cmsCloseProfile(p->profile);
    free(p);
  }
  g_clear_pointer(&registry.profiles, g_list_free);
  darktable.color_profiles = NULL;
  return 0;
}

static dt_iop_colorin_params_t params(void)
{
  return (dt_iop_colorin_params_t) {
    .type = DT_COLORSPACE_LIN_REC709, .type_work = DT_COLORSPACE_LIN_REC2020,
    .intent = DT_INTENT_RELATIVE_COLORIMETRIC, .output_rgb = TRUE
  };
}

static void _plan_format(dt_dev_pixelpipe_iop_t *piece)
{
  piece->dsc_in = piece->pipe->image.buf_dsc;
  piece->resolve(piece, &piece->dsc_in);
  piece->plan.format = piece->dsc_in;
  output_format(&module, piece->pipe, piece, &piece->plan.format);
}

static void init_piece(dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece,
                        dt_iop_colorin_params_t *p)
{
  memset(pipe, 0, sizeof(*pipe));
  pipe->type = DT_DEV_PIXELPIPE_EXPORT;
  pipe->devid = DT_DEVICE_CPU;
  pipe->image.flags = DT_IMAGE_RAW;
  pipe->image.buf_dsc = (dt_iop_buffer_dsc_t){ .channels = 4, .datatype = TYPE_FLOAT, .cst = IOP_CS_RGB };
  dt_dev_wb_set_neutral(&pipe->wb);
  for_four_channels(c)
    pipe->image.buf_dsc.processed_maximum[c] = 1.0f;
  *piece = (dt_dev_pixelpipe_iop_t) { .pipe = pipe, .module = &module, .colors = 4 };
  init_pipe(&module, pipe, piece);
  commit_params(&module, (dt_iop_params_t *)p, pipe, piece);
  _plan_format(piece);
}

static void assert_pixels(const float *actual, const float *expected, const float tolerance)
{
  for(size_t k = 0; k < G_N_ELEMENTS(pixels); k++)
    for_each_channel(c)
      if(!isfinite(actual[4*k+c])
         || fabsf(actual[4*k+c] - expected[4*k+c]) > tolerance * MAX(1.0f, fabsf(expected[4*k+c])))
        fail_msg("pixel %zu channel %zu: %.8f != %.8f", k, c, actual[4*k+c], expected[4*k+c]);
}

static void test_migration(void **state)
{
  // versions 1–3 used names; versions 4–5 used 100-byte file names
  struct { char name[100]; int intent, normalize, blue; } named = { .name = "sRGB" };
  struct { int type; char file[100]; int intent, normalize, blue, work; char workfile[100]; }
    short_names = { .type = DT_COLORSPACE_SRGB, .work = DT_COLORSPACE_LIN_REC2020 };
  dt_iop_colorin_params_t current = params();
  for(int version = 1; version <= 7; version++)
  {
    const void *old = version <= 3 ? (void *)&named : version <= 5 ? (void *)&short_names : (void *)&current;
    void *converted = NULL;
    int32_t size = 0;
    int next = 0;
    assert_int_equal(legacy_params(NULL, old, version, &converted, &size, &next), 0);
    if(next == 7)
    {
      void *v7 = converted;
      assert_int_equal(legacy_params(NULL, v7, 7, &converted, &size, &next), 0);
      free(v7);
    }
    assert_int_equal(next, 8);
    assert_int_equal(size, sizeof(current));
    assert_false(((dt_iop_colorin_params_t *)converted)->output_rgb);
    if(version >= 6)
      assert_memory_equal(converted, &current, offsetof(dt_iop_colorin_params_t, output_rgb));
    free(converted);
  }
}

static void compare_legacy(dt_iop_colorin_params_t *p)
{
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
  init_piece(&pipe, &piece, p);
  dt_aligned_pixel_t direct[6], lab[6], expected[6];
  process(&module, &piece, pixels, direct, &roi, &roi);
  assert_int_equal(output_colorspace(&module, &pipe, &piece), IOP_CS_RGB);
  p->output_rgb = FALSE;
  commit_params(&module, (dt_iop_params_t *)p, &pipe, &piece);
  _plan_format(&piece);
  assert_int_equal(output_colorspace(&module, &pipe, &piece), IOP_CS_LAB);
  process(&module, &piece, pixels, lab, &roi, &roi);
  const dt_iop_colorin_data_t *d = piece.data;
  const dt_iop_order_iccprofile_info_t *work = pipe.work_profile_info;
  for(int k = 0; k < 6; k++)
  {
    dt_aligned_pixel_t xyz, linear;
    dt_Lab_to_XYZ(lab[k], xyz);
    dt_apply_transposed_color_matrix(xyz, work->matrix_out_transposed, linear);
    linear[3] = pixels[k][3];
    dt_ioppr_encode_rgb(linear, expected[k], work);
  }
  assert_pixels((float *)direct, (float *)expected, 8e-4f);
  for(int k = 0; k < 6; k++) assert_float_equal(direct[k][3], pixels[k][3], 0.0f);
  assert_non_null(d);
  cleanup_pipe(&module, &pipe, &piece);
  p->output_rgb = TRUE;
}

static void test_matrix_and_clipping(void **state)
{
  dt_iop_colorin_params_t p = params();
  const dt_colorspaces_color_profile_type_t input[] = {
    DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020
  };
  const dt_colorspaces_color_profile_type_t work[] = {
    DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020
  };
  for(size_t i = 0; i < G_N_ELEMENTS(input); i++)
    for(size_t j = 0; j < G_N_ELEMENTS(work); j++)
      for(int clipping = DT_NORMALIZE_OFF; clipping <= DT_NORMALIZE_LINEAR_REC2020_RGB; clipping++)
      {
        p.type = input[i];
        p.type_work = work[j];
        p.normalize = clipping;
        compare_legacy(&p);
      }
}

static void test_lcms_fallback(void **state)
{
  dt_iop_colorin_params_t p = params();
  p.type = DT_COLORSPACE_XYZ;
  compare_legacy(&p);
  p.normalize = DT_NORMALIZE_SRGB;
  compare_legacy(&p);
  p.type = DT_COLORSPACE_FILE;
  g_strlcpy(p.filename, "colorin-test.icc", sizeof(p.filename));
  const dt_colorspaces_color_profile_t *profile =
    dt_colorspaces_get_profile(p.type, p.filename, DT_PROFILE_DIRECTION_IN);
  assert_non_null(profile);
  assert_true(cmsIsCLUT(profile->profile, INTENT_RELATIVE_COLORIMETRIC, LCMS_USED_AS_INPUT));
  for(int clip = 0; clip <= DT_NORMALIZE_LINEAR_REC2020_RGB; clip++)
  {
    p.normalize = clip;
    dt_dev_pixelpipe_t pipe;
    dt_dev_pixelpipe_iop_t piece;
    init_piece(&pipe, &piece, &p);
    const dt_iop_colorin_data_t *d = piece.data;
    assert_ptr_equal(d->input, profile->profile);
    assert_null(piece.process_halide);
    assert_non_null(d->xform_cam_out);

    dt_iop_colorin_params_t matrix = params();
    matrix.type = DT_COLORSPACE_SRGB;
    commit_params(&module, (dt_iop_params_t *)&matrix, &pipe, &piece);
    assert_non_null(piece.process_halide);
    assert_null(d->xform_cam_out);
    commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
    assert_null(piece.process_halide);
    assert_non_null(d->xform_cam_out);
    cleanup_pipe(&module, &pipe, &piece);
    compare_legacy(&p);
  }
}

static void _halide_pixels(dt_dev_pixelpipe_iop_t *piece, const void *input, void *output)
{
  const dt_iop_roi_t window = { 11, 17, 3, 2, 1.f };
  assert_non_null(piece->process_halide);
  dt_halide_buffer_t src, dst;
  dt_halide_bind(&src, &window, (void *)input);
  dt_halide_bind(&dst, &window, output);
  src.buffer.flags = halide_buffer_flag_host_dirty;
  const dt_halide_call_t call = { backend, &src.buffer, &dst.buffer };
  assert_int_equal(piece->process_halide(piece, &call), 0);
  assert_int_equal(halide_copy_to_host(NULL, &dst.buffer), 0);
  halide_device_free(NULL, &src.buffer);
  halide_device_free(NULL, &dst.buffer);
}

static void test_lab_input(void **state)
{
  dt_iop_colorin_params_t p = params();
  p.type = DT_COLORSPACE_LAB;
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
  init_piece(&pipe, &piece, &p);
  assert_true(piece.enabled);
  dt_aligned_pixel_t lab[6], actual[6];
  for(int k = 0; k < 6; k++)
  {
    dt_XYZ_to_Lab(pixels[k], lab[k]);
    lab[k][3] = pixels[k][3];
  }
  const dt_colorspaces_color_profile_type_t work[] = {
    DT_COLORSPACE_LIN_REC2020, DT_COLORSPACE_SRGB, DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_HLG_REC2020
  };
  for(size_t i = 0; i < G_N_ELEMENTS(work); i++)
  {
    p.type_work = work[i];
    commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
    _plan_format(&piece);
    _halide_pixels(&piece, lab, actual);
    dt_aligned_pixel_t expected[6];
    for(int k = 0; k < 6; k++)
    {
      dt_aligned_pixel_t xyz, linear;
      dt_Lab_to_XYZ(lab[k], xyz);
      dt_apply_transposed_color_matrix(xyz, pipe.work_profile_info->matrix_out_transposed, linear);
      linear[3] = lab[k][3];
      dt_ioppr_encode_rgb(linear, expected[k], pipe.work_profile_info);
    }
    assert_pixels((float *)actual, (float *)expected, 8e-4f);
  }
  p.output_rgb = FALSE;
  commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
  _plan_format(&piece);
  assert_false(piece.enabled);
  process(&module, &piece, lab, actual, &roi, &roi);
  assert_memory_equal(lab, actual, sizeof(lab));
  cleanup_pipe(&module, &pipe, &piece);
}

static void test_white_balance_and_blue_mapping(void **state)
{
  dt_iop_colorin_params_t p = params();
  p.type_work = p.type;
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
  init_piece(&pipe, &piece, &p);
  pipe.image.buf_dsc.temperature.enabled = TRUE;
  pipe.wb.late_correction = TRUE;
  pipe.wb.coeffs[0] = 2.0f;
  pipe.wb.coeffs[1] = 0.5f;
  pipe.wb.D65coeffs[0] = 2.4f;
  pipe.wb.D65coeffs[1] = 0.4f;
  _plan_format(&piece);
  const float maximum[] = { 1.2f, 0.8f, 1.f, 1.f };
  assert_memory_equal(piece.plan.format.processed_maximum, maximum, sizeof(maximum));
  assert_float_equal(piece.plan.format.temperature.coeffs[0], 2.4f, 0.f);
  assert_float_equal(piece.plan.format.temperature.coeffs[1], 0.4f, 0.f);
  dt_aligned_pixel_t actual[6], expected[6];
  process(&module, &piece, pixels, actual, &roi, &roi);
  for(int k = 0; k < 6; k++)
  {
    copy_pixel(expected[k], pixels[k]);
    expected[k][0] *= 1.2f;
    expected[k][1] *= 0.8f;
  }
  assert_pixels((float *)actual, (float *)expected, 2e-5f);
  dt_dev_pixelpipe_t other_pipe;
  dt_dev_pixelpipe_iop_t other_piece;
  init_piece(&other_pipe, &other_piece, &p);
  process(&module, &other_piece, pixels, actual, &roi, &roi);
  assert_pixels((float *)actual, (float *)pixels, 2e-5f);
  process(&module, &piece, pixels, actual, &roi, &roi);
  assert_pixels((float *)actual, (float *)expected, 2e-5f);
  assert_memory_equal(piece.plan.format.processed_maximum, maximum, sizeof(maximum));
  assert_memory_equal(&pipe.image.buf_dsc, &piece.dsc_in, sizeof(pipe.image.buf_dsc));
  cleanup_pipe(&module, &other_pipe, &other_piece);
  p.blue_mapping = TRUE;
  commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
  _plan_format(&piece);
  process(&module, &piece, pixels, actual, &roi, &roi);
  for(int k = 0; k < 6; k++) _apply_blue_mapping(expected[k], expected[k]);
  assert_pixels((float *)actual, (float *)expected, 2e-5f);
  pipe.wb.late_correction = FALSE;
  cleanup_pipe(&module, &pipe, &piece);
}

static void test_dng_look(void **state)
{
  dt_iop_colorin_params_t p = params();
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
  init_piece(&pipe, &piece, &p);
  memcpy(pipe.image.dng_forward_matrix, srgb_to_xyz_d65, sizeof(srgb_to_xyz_d65));
  memcpy(pipe.image.d65_color_matrix, xyz_to_srgb_d65, sizeof(xyz_to_srgb_d65));
  float hsm[] = { 0.0f, 1.0f, 1.0f, 30.0f, 0.8f, 0.9f };
  dev.image_storage.profile_hsm_data = hsm;
  dev.image_storage.profile_hsm_data_size = sizeof(hsm);
  dev.image_storage.profile_hsm_hue_div = dev.image_storage.profile_hsm_val_div = 1;
  dev.image_storage.profile_hsm_sat_div = 2;
  for(int encoding = 0; encoding <= 1; encoding++)
  {
    dt_aligned_pixel_t rgb[6], lab[6], expected[6];
    dev.image_storage.profile_hsm_encoding = encoding;
    p.type = encoding ? DT_COLORSPACE_FORWARD_MATRIX : DT_COLORSPACE_DNG_LOOK;
    p.type_work = encoding ? DT_COLORSPACE_SRGB : DT_COLORSPACE_LIN_REC2020;
    for(int mode = 0; mode < 2; mode++)
    {
      p.output_rgb = mode;
      commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
      const dt_iop_colorin_data_t *const d = piece.data;
      assert_non_null(d->hsm);
      _plan_format(&piece);
      _halide_pixels(&piece, pixels, mode ? rgb : lab);
    }
    const dt_iop_order_iccprofile_info_t *const work = pipe.work_profile_info;
    for(int k = 0; k < 6; k++)
    {
      dt_aligned_pixel_t xyz, linear;
      dt_Lab_to_XYZ(lab[k], xyz);
      dt_apply_transposed_color_matrix(xyz, work->matrix_out_transposed, linear);
      linear[3] = pixels[k][3];
      dt_ioppr_encode_rgb(linear, expected[k], work);
    }
    assert_pixels((float *)rgb, (float *)expected, 8e-4f);
  }
  dev.image_storage.profile_hsm_data = NULL;
  cleanup_pipe(&module, &pipe, &piece);
}

static void test_dng_interpolation(void **state)
{
  dt_iop_colorin_params_t p = params();
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
  init_piece(&pipe, &piece, &p);
  float hsm[2][2][2][3] = {
    { { { 0, 1, 1 }, { 0, .5f, 1 } }, { { 120, 1, 1 }, { 120, .5f, 1 } } },
    { { { 0, 1, 1 }, { 0, .5f, .2f } }, { { 120, 1, 1 }, { 120, .5f, .2f } } }
  };
  dev.image_storage.profile_hsm_data = &hsm[0][0][0][0];
  dev.image_storage.profile_hsm_data_size = sizeof(hsm);
  dev.image_storage.profile_hsm_hue_div = dev.image_storage.profile_hsm_sat_div = 2;
  dev.image_storage.profile_hsm_val_div = 2;
  dev.image_storage.profile_hsm_encoding = 0;
  pipe.image.buf_dsc.processed_maximum[0] = 2.f;
  memcpy(pipe.image.dng_forward_matrix, srgb_to_xyz_d65, sizeof(srgb_to_xyz_d65));
  p.type = DT_COLORSPACE_FORWARD_MATRIX;
  commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
  dev.image_storage.profile_hsm_data = NULL;
  _plan_format(&piece);

  // isolate the map in ProPhoto. At (330 degrees, .5, .5) the wrapped cell adds 20 degrees
  // and scales saturation by .75 and value by .8
  const dt_colormatrix_t identity = { { 1 }, { 0, 1 }, { 0, 0, 1 } };
  dt_iop_colorin_data_t *const d = piece.data;
  dt_colormatrix_copy(d->matrix, identity);
  dt_colormatrix_copy(d->from_prophoto, identity);
  const dt_aligned_pixel_t input[6] = { { 1.f, .5f, .75f, .25f } };
  const dt_aligned_pixel_t expected[6] = { { .8f, .5f, .55f, .25f } };
  dt_aligned_pixel_t actual[6];
  _halide_pixels(&piece, input, actual);
  assert_pixels((float *)actual, (const float *)expected, 2e-5f);
  cleanup_pipe(&module, &pipe, &piece);
}

static void test_halide_profiles(void **state)
{
  const struct
  {
    dt_colorspaces_color_profile_type_t source, work;
    dt_iop_color_normalize_t clip;
  } profiles[] = {
    { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020, DT_NORMALIZE_LINEAR_REC709_RGB },
    { DT_COLORSPACE_SRGB, DT_COLORSPACE_LIN_REC2020, DT_NORMALIZE_LINEAR_REC709_RGB },
    { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_SRGB, DT_NORMALIZE_LINEAR_REC709_RGB },
    { DT_COLORSPACE_SRGB, DT_COLORSPACE_ADOBERGB, DT_NORMALIZE_LINEAR_REC709_RGB },
    { DT_COLORSPACE_SRGB, DT_COLORSPACE_HLG_REC2020, DT_NORMALIZE_LINEAR_REC709_RGB },
    { DT_COLORSPACE_HLG_REC2020, DT_COLORSPACE_PQ_REC2020, DT_NORMALIZE_LINEAR_REC2020_RGB },
    { DT_COLORSPACE_PQ_REC2020, DT_COLORSPACE_SRGB, DT_NORMALIZE_LINEAR_REC2020_RGB }
  };
  dt_iop_colorin_params_t p = params();
  dt_dev_pixelpipe_t pipe;
  dt_dev_pixelpipe_iop_t piece;
  init_piece(&pipe, &piece, &p);
  pipe.image.buf_dsc.temperature.enabled = TRUE;
  pipe.wb.late_correction = TRUE;
  pipe.wb.D65coeffs[0] = 1.2;
  pipe.wb.D65coeffs[1] = .8;

  for(size_t i = 0; i < G_N_ELEMENTS(profiles); i++)
  {
    p.type = profiles[i].source;
    p.type_work = profiles[i].work;
    cmsHPROFILE profile = dt_colorspaces_get_profile(p.type, "", DT_PROFILE_DIRECTION_IN)->profile;
    const int hdr = dt_colorspaces_hdr_transfer(p.type);
    // linearizing an HDR profile serializes its primaries to ICC precision
    if(hdr) profile = dt_colorspaces_linearize_profile(profile);
    dt_iop_order_iccprofile_info_t *const source = dt_ioppr_new_profile_info(p.type, "", profile, p.intent);
    const dt_colorspaces_color_profile_type_t gamut_type =
      profiles[i].clip == DT_NORMALIZE_LINEAR_REC709_RGB ? DT_COLORSPACE_LIN_REC709 : DT_COLORSPACE_LIN_REC2020;
    const dt_iop_order_iccprofile_info_t *const gamut =
      dt_ioppr_add_profile_info_to_list(&dev, gamut_type, "", p.intent);
    for(int rgb = 0; rgb <= 1; rgb++)
      for(int clip = 0; clip <= 1; clip++)
        for(int blue = 0; blue <= 1; blue++)
        {
          p.output_rgb = rgb;
          p.normalize = clip ? profiles[i].clip : DT_NORMALIZE_OFF;
          p.blue_mapping = blue;
          commit_params(&module, (dt_iop_params_t *)&p, &pipe, &piece);
          _plan_format(&piece);
          dt_aligned_pixel_t actual[6], expected[6];
          _halide_pixels(&piece, pixels, actual);

          for(int k = 0; k < 6; k++)
          {
            dt_aligned_pixel_t cam, xyz, linear;
            copy_pixel(cam, pixels[k]);
            if(rgb || !blue)
            {
              cam[0] *= 1.2f;
              cam[1] *= .8f;
            }
            dt_ioppr_decode_rgb(cam, cam, source);
            if(blue) _apply_blue_mapping(cam, cam);
            dt_apply_transposed_color_matrix(cam, source->matrix_in_transposed, xyz);
            if(clip)
            {
              dt_apply_transposed_color_matrix(xyz, gamut->matrix_out_transposed, linear);
              dt_vector_clip(linear);
              dt_apply_transposed_color_matrix(linear, gamut->matrix_in_transposed, xyz);
            }
            if(rgb)
            {
              dt_apply_transposed_color_matrix(xyz, pipe.work_profile_info->matrix_out_transposed, linear);
              linear[3] = pixels[k][3];
              dt_ioppr_encode_rgb(linear, expected[k], pipe.work_profile_info);
            }
            else
              dt_XYZ_to_Lab(xyz, expected[k]);
            assert_float_equal(actual[k][3], expected[k][3], 0.f);
          }
          assert_pixels((float *)actual, (float *)expected, 8e-4f);
        }
    dt_ioppr_free_profile_info(source);
    if(hdr) cmsCloseProfile(profile);
  }
  cleanup_pipe(&module, &pipe, &piece);
}

int main(int argc, char *argv[])
{
  darktable.num_openmp_threads = 2;
  backend = dt_halide_backend(argc > 1 ? argv[1] : "cpu");
  if(!backend) return 1;
  if(dt_halide_on_device(backend))
  {
    dt_halide_buffer_t *const probe = dt_halide_alloc(backend, &roi);
    if(!probe) return 77;
    dt_halide_free(probe);
  }
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(test_migration),
    cmocka_unit_test(test_matrix_and_clipping),
    cmocka_unit_test(test_halide_profiles),
    cmocka_unit_test(test_lcms_fallback),
    cmocka_unit_test(test_lab_input),
    cmocka_unit_test(test_white_balance_and_blue_mapping),
    cmocka_unit_test(test_dng_look),
    cmocka_unit_test(test_dng_interpolation)
  };
  return cmocka_run_group_tests(tests, group_setup, group_cleanup);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
