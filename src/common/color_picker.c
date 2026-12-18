/*
    This file is part of darktable,
    Copyright (C) 2016-2025 darktable developers.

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

#include "common/color_picker.h"
#include "common/darktable.h"
#include "common/colorspaces_inline_conversions.h"
#include "common/iop_profile.h"
#include "develop/format.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "halide/trc.h"

void dt_color_picker_backtransform_box(dt_develop_t *dev,
                                       const int num,
                                       const float *in,
                                       float *out)
{
  const float wd  = MAX(1, dev->preview_pipe->iwidth);
  const float ht  = MAX(1, dev->preview_pipe->iheight);
  const float wdp = MAX(1, dev->preview_pipe->processed_width);
  const float htp = MAX(1, dev->preview_pipe->processed_height);

  const int out_num = num == 2 ? 4 : 1;

  for(int i = 0; i < out_num; i++)
  {
    out[i * 2    ] = wdp * in[(i % 3 > 0) * 2];
    out[i * 2 + 1] = htp * in[(i % 2) * 2 + 1];
  }
  dt_dev_distort_backtransform(dev, out, out_num);
  for(int i = 0; i < out_num; i++)
  {
    out[i * 2    ] = CLIP(out[i * 2    ] / wd);
    out[i * 2 + 1] = CLIP(out[i * 2 + 1] / ht);
  }
}

static void _sort_coordinates(float *fbox)
{
  float tmp;
  #define SWAP(a, b) { tmp = (a); (a) = (b); (b) = tmp; }
  if(fbox[0] > fbox[2]) SWAP(fbox[0], fbox[2]);
  if(fbox[1] > fbox[3]) SWAP(fbox[1], fbox[3]);
  if(fbox[4] > fbox[6]) SWAP(fbox[4], fbox[6]);
  if(fbox[5] > fbox[7]) SWAP(fbox[5], fbox[7]);
  if(fbox[0] > fbox[4]) SWAP(fbox[0], fbox[4]);
  if(fbox[1] > fbox[5]) SWAP(fbox[1], fbox[5]);
  if(fbox[2] > fbox[6]) SWAP(fbox[2], fbox[6]);
  if(fbox[3] > fbox[7]) SWAP(fbox[3], fbox[7]);
  if(fbox[2] > fbox[4]) SWAP(fbox[2], fbox[4]);
  if(fbox[3] > fbox[5]) SWAP(fbox[3], fbox[5]);
  #undef SWAP
}

// Use by darkroom visualizing
void dt_color_picker_transform_box(dt_develop_t *dev,
                                   const int num,
                                   const float *in,
                                   float *out,
                                   const gboolean scale)
{
  const float wd = dev->preview_pipe->iwidth;
  const float ht = dev->preview_pipe->iheight;
  const float wdp = scale ? dev->preview_pipe->processed_width : 1.0f;
  const float htp = scale ? dev->preview_pipe->processed_height : 1.0f;

  const gboolean box = num == 2;
  if(wd < 1.0f || ht < 1.0f)
  {
    for(int i = 0; i < num; i++)
      out[i] = in[i];
    return;
  }

  dt_pickerbox_t fbox;
  for(int i = 0; i < 8; i += 2)
  {
    fbox[i    ] = wd * in[i    ];
    fbox[i + 1] = ht * in[i + 1];
  }

  dt_dev_distort_transform(dev, fbox, box ? 4 : 1);

  if(box) // sort the 4 point coordinates
  {
    _sort_coordinates(fbox);
    out[0] = 0.5f * (fbox[0] + fbox[2]) / wdp;
    out[1] = 0.5f * (fbox[1] + fbox[3]) / htp;
    out[2] = 0.5f * (fbox[4] + fbox[6]) / wdp;
    out[3] = 0.5f * (fbox[5] + fbox[7]) / htp;
  }
  else
  {
    out[0] = fbox[0] / wdp;
    out[1] = fbox[1] / htp;
  }
}

// calculate box in current module's coordinates for the color picker
gboolean dt_color_picker_box(const dt_dev_pixelpipe_iop_t *piece,
                             const dt_iop_roi_t *roi,
                             const dt_picker_selection_t *const sample,
                             dt_pixelpipe_picker_source_t picker_source,
                             int *box)
{
  if(picker_source == PIXELPIPE_PICKER_OUTPUT
     && !sample->pick_output)
    return TRUE;

  const float wd = piece->pipe->iwidth;
  const float ht = piece->pipe->iheight;

  const int width = roi->width;
  const int height = roi->height;
  const gboolean isbox = sample->size == DT_LIB_COLORPICKER_SIZE_BOX;

  /* get absolute pixel coordinates in final preview image.
     we transform back all 4 corner locations to current module coordinates,
     sort the coordinates, and use average of 2 highest and 2 lowest for the
     resulting rectangle.
  */
  dt_pickerbox_t fbox;
  for(int i = 0; i < 8; i += 2)
  {
    fbox[i    ] = wd * sample->coordinates[isbox ? i : 0];
    fbox[i + 1] = ht * sample->coordinates[isbox ? i + 1 : 1];
  }

  const gboolean expanded = piece->module->flags() & IOP_FLAGS_EXPAND_ROI_IN;
  const gboolean input = picker_source == PIXELPIPE_PICKER_INPUT;
  dt_dev_pixelpipe_transform(piece->pipe, FALSE,
                             piece->iop_order - (expanded && input ? 1 : 0),
                             input ? DT_DEV_TRANSFORM_DIR_BACK_INCL : DT_DEV_TRANSFORM_DIR_BACK_EXCL,
                             fbox, 4);

  _sort_coordinates(fbox);
  box[0] = 0.5f * (fbox[0] + fbox[2]) - roi->x;
  box[1] = 0.5f * (fbox[1] + fbox[3]) - roi->y;
  box[2] = 0.5f * (fbox[4] + fbox[6]) - roi->x;
  box[3] = 0.5f * (fbox[5] + fbox[7]) - roi->y;

  // make sure we sample at least one point
  box[2] = MAX(box[2], box[0] + 1);
  box[3] = MAX(box[3], box[1] + 1);

  // FIXME: on invalid box, caller should set sample to something like
  // NaN to flag it as invalid
  if(box[0] >= width || box[1] >= height || box[2] < 0 || box[3] < 0)
    return TRUE;

  // clamp bounding box to roi
  box[0] = CLAMP(box[0], 0, width - 1);
  box[1] = CLAMP(box[1], 0, height - 1);
  box[2] = CLAMP(box[2], 1, width);
  box[3] = CLAMP(box[3], 1, height);

  // return an error condition if area has not at least 1 pixel width and height
  return (box[2] - box[0] < 1) || (box[3] - box[1] < 1);
}

// a row contributes its sum, extrema and sample count for each channel.
// the host adds row sums in double so a large selection retains small values
typedef struct dt_picker_row_t
{
  dt_aligned_pixel_t sum, low, high, count;
} dt_picker_row_t;

static const dt_colormatrix_t _identity = { { 1.f }, { 0.f, 1.f }, { 0.f, 0.f, 1.f } };

static int _measure(const dt_halide_call_t *call, const dt_iop_roi_t *area,
                    const dt_iop_buffer_dsc_t *dsc, const dt_iop_colorspace_type_t cst,
                    const dt_iop_order_iccprofile_info_t *profile)
{
  const dt_halide_backend_t *const backend = call->backend;
  halide_buffer_t *const rows = call->output;
#define WINDOW call->input, area->x, area->width
  if(dsc->channels == 1)
  {
    uint32_t pattern[3] = { 0 };
    if(dsc->filters == 9) dt_halide_pack_xtrans(pattern, dsc->xtrans);
    return backend->picker_mosaic(WINDOW, dsc->filters, DT_HALIDE_RGB(pattern), rows);
  }
  if(cst == IOP_CS_LCH) return backend->picker_lch(WINDOW, rows);
  if(cst == IOP_CS_HSL) return backend->picker_hsl(WINDOW, rows);
  if(cst != IOP_CS_JZCZHZ) return backend->picker_values(WINDOW, rows);

  // without a profile the samples are treated as XYZ D50
  const float (*matrix)[4] = profile ? profile->matrix_in_transposed : _identity;
  if(!profile || !profile->nonlinearlut)
    return backend->picker_jz(WINDOW, DT_HALIDE_MATRIX(matrix), rows);
  GSList *local = NULL;
  const dt_halide_trc_t trc = dt_halide_profile_trc(call->profile_tables ? call->profile_tables : &local,
                                                    profile, TRUE);
  const int err = backend->picker_jz_trc(WINDOW, DT_HALIDE_MATRIX(matrix),
                                         DT_HALIDE_TRC(trc, profile->unbounded_coeffs_in), rows);
  dt_halide_clear_tables(&local);
  return err;
#undef WINDOW
}

static int _icc_pick(halide_buffer_t *image, const dt_iop_roi_t *area,
                     const dt_iop_order_iccprofile_info_t *profile, halide_buffer_t *rows)
{
  const int err = halide_copy_to_host(NULL, image);
  if(err) return err;

  const cmsHPROFILE src = dt_colorspaces_get_profile(profile->type, profile->filename,
                                                      DT_PROFILE_DIRECTION_IN)->profile;
  const cmsHPROFILE lab = dt_colorspaces_get_profile(DT_COLORSPACE_LAB, "", DT_PROFILE_DIRECTION_ANY)->profile;
  const cmsHTRANSFORM transform = cmsCreateTransform(src, TYPE_RGBA_FLT, lab, TYPE_LabA_FLT, profile->intent, 0);
  if(!transform) return halide_error_code_generic_error;
  cmsDoTransform(transform, image->host, image->host, area->width * area->height);
  cmsDeleteTransform(transform);
  return dt_halide_backend(NULL)->picker_jz_lab(image, area->x, area->width, rows);
}

int dt_color_picker_collect(dt_halide_call_t call,
                            const dt_iop_buffer_dsc_t *dsc, const int *box, const gboolean denoise,
                            lib_colorpicker_stats pick, const dt_iop_colorspace_type_t cst,
                            const dt_iop_order_iccprofile_info_t *profile)
{
  const dt_halide_backend_t *const backend = call.backend;
  halide_buffer_t *const input = call.input;
  const dt_iop_roi_t area = { .x = input->dim[0].min + box[0], .y = input->dim[1].min + box[1],
                              .width = box[2] - box[0], .height = box[3] - box[1] };
  dt_picker_row_t *const stats = dt_alloc_aligned(sizeof(*stats) * area.height);
  if(!stats) return halide_error_code_out_of_memory;
  halide_dimension_t shape[] = { { 0, 4, 1, 0 }, { 0, 4, 4, 0 }, { area.y, area.height, 16, 0 } };
  halide_buffer_t rows = { .host = (uint8_t *)stats, .type = { .code = halide_type_float, .bits = 32 },
                           .dimensions = 3, .dim = shape };

  const gboolean blur = denoise && dsc->channels == 4;
  const gboolean icc = cst == IOP_CS_JZCZHZ && profile && !dt_is_valid_colormatrix(profile->matrix_in[0][0]);
  dt_halide_buffer_t *window = NULL;
  int err = 0;
  if(blur || icc)
  {
    // only LittleCMS needs the selected pixels on the host
    window = dt_halide_alloc(icc ? dt_halide_backend(NULL) : backend, &area);
    if(!window) err = halide_error_code_out_of_memory;
    else if(blur) err = backend->picker_blur(input, &window->buffer);
    else err = backend->copy_window(input, 0, 0, &window->buffer);
  }
  if(!err)
  {
    if(window) call.input = &window->buffer;
    call.output = &rows;
    err = icc ? _icc_pick(call.input, &area, profile, &rows) : _measure(&call, &area, dsc, cst, profile);
  }
  err = dt_halide_readback(err, &rows);
  dt_halide_free(window);
  if(!err)
    for(int c = 0; c < 4; c++)
    {
      double sum = 0.0, count = 0.0;
      float low = FLT_MAX, high = -FLT_MAX;
      for(int y = 0; y < area.height; y++)
      {
        sum += stats[y].sum[c];
        low = MIN(low, stats[y].low[c]);
        high = MAX(high, stats[y].high[c]);
        count += stats[y].count[c];
      }
      pick[DT_PICK_MEAN][c] = count ? sum / count : 0.f;
      pick[DT_PICK_MIN][c] = low;
      pick[DT_PICK_MAX][c] = high;
    }
  dt_free_align(stats);
  return err;
}

gboolean dt_color_picker_values(const dt_iop_buffer_dsc_t *dsc, const float *pixels, const dt_iop_roi_t *roi,
                                const int *box, const gboolean denoise, lib_colorpicker_stats pick)
{
  dt_halide_buffer_t image;
  dt_halide_bind(&image, roi, (void *)pixels);
  return !dt_color_picker_collect((dt_halide_call_t){ dt_halide_backend(NULL), &image.buffer }, dsc, box, denoise, pick,
                                   IOP_CS_NONE, NULL);
}

// reduce each representation after converting the pixels. the two-pixel
// border supplies the B-spline taps when denoising an area or point
gboolean dt_color_picker_rgb_stats(const dt_iop_buffer_dsc_t *dsc,
                                   const float *const input,
                                   const dt_iop_roi_t *roi_in,
                                   const int *const box,
                                   const gboolean denoise,
                                   dt_picker_result_t *sample,
                                   const dt_iop_order_iccprofile_info_t *const display_profile,
                                   const dt_iop_order_iccprofile_info_t *const scope_profile)
{
  const int reach = denoise ? 2 : 0;
  const int x0 = MAX(box[0] - reach, 0), y0 = MAX(box[1] - reach, 0);
  const int x1 = MIN(box[2] + reach, roi_in->width), y1 = MIN(box[3] + reach, roi_in->height);
  const dt_iop_roi_t roi = { .width = x1 - x0, .height = y1 - y0, .scale = roi_in->scale };
  const int crop[4] = { box[0] - x0, box[1] - y0, box[2] - x0, box[3] - y0 };
  const size_t npixels = (size_t)roi.width * roi.height;

  float *const pixels = dt_alloc_align_float(4 * npixels);
  float *const lab = dt_alloc_align_float(4 * npixels);
  if(!pixels || !lab)
  {
    dt_free_align(pixels);
    dt_free_align(lab);
    return FALSE;
  }
  for(int y = 0; y < roi.height; y++)
    memcpy(pixels + (size_t)4 * y * roi.width,
           input + (size_t)4 * ((size_t)(y0 + y) * roi_in->width + x0),
           sizeof(float) * 4 * roi.width);
  if(!dt_color_picker_values(dsc, pixels, &roi, crop, denoise, sample->display)) goto error;
  if(display_profile && scope_profile)
  {
    // the scope profile may not hold the colors being measured
    const dt_halide_backend_t *const cpu = dt_halide_backend(NULL);
    dt_halide_buffer_t rgb, converted;
    dt_halide_bind(&rgb, &roi, pixels);
    dt_halide_bind(&converted, &roi, lab);
    const dt_halide_call_t call = { cpu, &rgb.buffer, &converted.buffer };
    if(dt_halide_lab(&call, display_profile, TRUE)
       || !dt_color_picker_values(dsc, lab, &roi, crop, denoise, sample->lab)) goto error;

    if(display_profile == scope_profile)
      memcpy(sample->scope, sample->display, sizeof(sample->scope));
    else
    {
      dt_ioppr_transform_image_colorspace_rgb(pixels, pixels, roi.width, roi.height,
                                              display_profile, scope_profile, "picker scope");
      if(!dt_color_picker_values(dsc, pixels, &roi, crop, denoise, sample->scope)) goto error;
    }
    sample->scope_profile = scope_profile;
    const int hdr = dt_colorspaces_hdr_transfer(scope_profile->type);
    int err;
    if(hdr || !dt_halide_has_trc(scope_profile->lut_in))
      err = cpu->hdr_to_hdr(&rgb.buffer, DT_HALIDE_MATRIX(_identity), hdr, DT_HDR_NONE, &converted.buffer);
    else
    {
      GSList *local = NULL;
      const dt_halide_trc_t trc = dt_halide_profile_trc(&local, scope_profile, TRUE);
      err = cpu->trc_to_hdr(&rgb.buffer, DT_HALIDE_MATRIX(_identity),
                            DT_HALIDE_TRC(trc, scope_profile->unbounded_coeffs_in), DT_HDR_NONE, &converted.buffer);
      dt_halide_clear_tables(&local);
    }
    if(err || !dt_color_picker_values(dsc, lab, &roi, crop, denoise, sample->light)) goto error;
  }
  dt_free_align(pixels);
  dt_free_align(lab);
  return TRUE;

error:
  dt_free_align(lab);
  dt_free_align(pixels);
  return FALSE;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
