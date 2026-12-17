/*
    This file is part of darktable,
    Copyright (C) 2015-2025 darktable developers.

    (based on code by johannes hanika)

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
#include "common/dng_opcode.h"
#include "common/image_cache.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "gui/presets.h"
#include "imageio/imageio_rawspeed.h" // for dt_rawspeed_crop_dcraw_filters
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <stdint.h>
#include <stdlib.h>

DT_MODULE_INTROSPECTION(2, dt_iop_rawprepare_params_t)

typedef enum dt_iop_rawprepare_flat_field_t
{
  FLAT_FIELD_OFF = 0,     // $DESCRIPTION: "disabled"
  FLAT_FIELD_EMBEDDED = 1 // $DESCRIPTION: "embedded GainMap"
} dt_iop_rawprepare_flat_field_t;

typedef struct dt_iop_rawprepare_params_t
{
  int32_t left; // $MIN: 0 $MAX: UINT16_MAX $DESCRIPTION: "crop left"
  int32_t top; // $MIN: 0 $MAX: UINT16_MAX $DESCRIPTION: "crop top"
  int32_t right; // $MIN: 0 $MAX: UINT16_MAX $DESCRIPTION: "crop right"
  int32_t bottom; // $MIN: 0 $MAX: UINT16_MAX $DESCRIPTION: "crop bottom"
  uint16_t raw_black_level_separate[4]; // $MIN: 0 $MAX: UINT16_MAX $DESCRIPTION: "black level"
  uint16_t raw_white_point; // $MIN: 0 $MAX: UINT16_MAX $DESCRIPTION: "white point"
  dt_iop_rawprepare_flat_field_t flat_field; // $DEFAULT: FLAT_FIELD_OFF $DESCRIPTION: "flat field correction"
} dt_iop_rawprepare_params_t;

typedef struct dt_iop_rawprepare_gui_data_t
{
  GtkWidget *black_level_separate[4];
  GtkWidget *white_point;
  GtkWidget *left, *top, *right, *bottom;
  GtkWidget *flat_field;
  gboolean white_trouble;
} dt_iop_rawprepare_gui_data_t;

typedef struct dt_iop_rawprepare_data_t
{
  int32_t left, top, right, bottom;
  float sub[4];
  float div[4];

  // cached for dt_iop_buffer_dsc_t::rawprepare
  struct
  {
    uint16_t raw_black_level;
    uint16_t raw_white_point;
  } rawprepare;

  dt_dng_gain_t gain[4];
  dt_hash_t gain_hash[4];
} dt_iop_rawprepare_data_t;

const char *name()
{
  return C_("modulename", "raw black/white point");
}

int operation_tags()
{
  return IOP_TAG_DISTORT;
}

int flags()
{
  return IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_TILING_FULL_ROI | IOP_FLAGS_ONE_INSTANCE
    | IOP_FLAGS_UNSAFE_COPY | IOP_FLAGS_WRITE_DETAILS;
}

int default_group()
{
  return IOP_GROUP_BASIC | IOP_GROUP_TECHNICAL;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return (pipe && !dt_image_is_raw(&pipe->image)) ? IOP_CS_RGB : IOP_CS_RAW;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_rawprepare_params_v2_t
  {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
    uint16_t raw_black_level_separate[4];
    uint16_t raw_white_point;
    dt_iop_rawprepare_flat_field_t flat_field;
  } dt_iop_rawprepare_params_v2_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_rawprepare_params_v1_t
    {
      int32_t left;
      int32_t top;
      int32_t right;
      int32_t bottom;
      uint16_t raw_black_level_separate[4];
      uint16_t raw_white_point;
    } dt_iop_rawprepare_params_v1_t;

    const dt_iop_rawprepare_params_v1_t *o = (dt_iop_rawprepare_params_v1_t *)old_params;
    dt_iop_rawprepare_params_v2_t *n = malloc(sizeof(dt_iop_rawprepare_params_v2_t));
    memcpy(n, o, sizeof *o);
    n->flat_field = FLAT_FIELD_OFF;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_rawprepare_params_v2_t);
    *new_version = 2;
    return 0;
  }

  return 1;
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("sets technical specificities of the raw sensor\n\n"
                                        "touch with great care!"),
                                      _("mandatory"),
                                      _("linear, raw, scene-referred"),
                                      _("linear, raw"),
                                      _("linear, raw, scene-referred"));
}

void init_presets(dt_iop_module_so_t *self)
{
  dt_database_start_transaction(darktable.db);

  dt_gui_presets_add_generic(_("passthrough"), self->op, self->version(),
                             &(dt_iop_rawprepare_params_t){.left = 0,
                                                           .top = 0,
                                                           .right = 0,
                                                           .bottom = 0,
                                                           .raw_black_level_separate[0] = 0,
                                                           .raw_black_level_separate[1] = 0,
                                                           .raw_black_level_separate[2] = 0,
                                                           .raw_black_level_separate[3] = 0,
                                                           .raw_white_point = UINT16_MAX },
                             sizeof(dt_iop_rawprepare_params_t), TRUE, DEVELOP_BLEND_CS_NONE);

  dt_database_release_transaction(darktable.db);
}

static int _compute_proper_crop(const dt_dev_pixelpipe_iop_t *piece,
                                const dt_iop_roi_t *const roi_in,
                                const int value)
{
  const float scale = roi_in->scale / piece->iscale;
  return (int)roundf((float)value * scale);
}

gboolean distort_transform(dt_iop_module_t *self,
                           dt_dev_pixelpipe_iop_t *piece,
                           float *const restrict points,
                           size_t points_count)
{
  dt_iop_rawprepare_data_t *d = piece->data;

  // nothing to be done if parameters are set to neutral values (no top/left crop)
  if(d->left == 0 && d->top == 0) return TRUE;

  const float scale = piece->buf_in.scale / piece->iscale;

  const float x = (float)d->left * scale;
  const float y = (float)d->top * scale;

  DT_OMP_FOR_SIMD(aligned(points:64) if(points_count > 100))
  for(size_t i = 0; i < points_count * 2; i += 2)
  {
    points[i] -= x;
    points[i + 1] -= y;
  }

  return TRUE;
}

gboolean distort_backtransform(dt_iop_module_t *self,
                               dt_dev_pixelpipe_iop_t *piece,
                               float *const restrict points,
                               size_t points_count)
{
  dt_iop_rawprepare_data_t *d = piece->data;

  // nothing to be done if parameters are set to neutral values (no top/left crop)
  if(d->left == 0 && d->top == 0) return TRUE;

  const float scale = piece->buf_in.scale / piece->iscale;

  const float x = (float)d->left * scale;
  const float y = (float)d->top * scale;

  DT_OMP_FOR_SIMD(aligned(points:64) if(points_count > 100))
  for(size_t i = 0; i < points_count * 2; i += 2)
  {
    points[i] += x;
    points[i + 1] += y;
  }

  return TRUE;
}

// we're not scaling here (bayer input), so just crop borders
void modify_roi_out(dt_iop_module_t *self,
                    dt_dev_pixelpipe_iop_t *piece,
                    dt_iop_roi_t *roi_out,
                    const dt_iop_roi_t *const roi_in)
{
  *roi_out = *roi_in;
  dt_iop_rawprepare_data_t *d = piece->data;

  roi_out->x = roi_out->y = 0;

  const int32_t x = d->left + d->right;
  const int32_t y = d->top + d->bottom;

  const float scale = roi_in->scale / piece->iscale;
  roi_out->width -= (int)roundf((float)x * scale);
  roi_out->height -= (int)roundf((float)y * scale);
}

void modify_roi_in(dt_iop_module_t *self,
                   dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *const roi_out,
                   dt_iop_roi_t *roi_in)
{
  *roi_in = *roi_out;
  dt_iop_rawprepare_data_t *d = piece->data;

  const int32_t x = d->left + d->right;
  const int32_t y = d->top + d->bottom;

  const float scale = roi_in->scale / piece->iscale;
  roi_in->width += (int)roundf((float)x * scale);
  roi_in->height += (int)roundf((float)y * scale);
}

void output_format(dt_iop_module_t *self,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece,
                   dt_iop_buffer_dsc_t *dsc)
{
  default_output_format(self, pipe, piece, dsc);

  const dt_iop_rawprepare_data_t *const d = piece->data;
  dsc->rawprepare.raw_black_level = d->rawprepare.raw_black_level;
  dsc->rawprepare.raw_white_point = d->rawprepare.raw_white_point;
  for_four_channels(k) dsc->processed_maximum[k] = 1.f;

  const dt_iop_buffer_dsc_t *const input = &piece->dsc_in;
  if(!input->filters) return;
  const uint32_t x = _compute_proper_crop(piece, &piece->processed_roi_in, d->left);
  const uint32_t y = _compute_proper_crop(piece, &piece->processed_roi_in, d->top);
  dsc->filters = dt_rawspeed_crop_dcraw_filters(input->filters, x, y);
  if(input->filters == 9u)
    for(int j = 0; j < 6; j++)
      for(int i = 0; i < 6; i++)
        dsc->xtrans[j][i] = input->xtrans[(j + y) % 6][(i + x) % 6];
}

static int _gain_map(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                     const int dx, const int dy)
{
  const dt_iop_rawprepare_data_t *const d = piece->data;
  const dt_dng_gain_map_t *const g = d->gain[0].map;
  halide_buffer_t *maps[4];
  for(int i = 0; i < 4; i++)
    maps[i] = &d->gain[g->row_pitch == 1 ? 0 : i].samples->buffer;
  return call->backend->rawprepare_gain(
    call->input, maps[0], maps[1], maps[2], maps[3],
    dx, dy, d->left, d->top, piece->buf_in.width, piece->buf_in.height, g->map_origin_h, g->map_origin_v,
    1.0 / g->map_spacing_h, 1.0 / g->map_spacing_v, call->output);
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_rawprepare_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  const halide_dimension_t *const dim = call->output->dim;
  const dt_iop_roi_t roi = { dim[0].min, dim[1].min, dim[0].extent, dim[1].extent,
                             piece->processed_roi_out.scale };
  const int dx = _compute_proper_crop(piece, &roi, d->left);
  const int dy = _compute_proper_crop(piece, &roi, d->top);
  const gboolean mosaic = piece->dsc_in.filters && piece->dsc_in.channels == 1;
  const dt_dng_gain_map_t *const map = d->gain[0].map;
  const gboolean correct = map && (mosaic ? map->planes == 1 : map->planes == 3);
  dt_halide_buffer_t *const scratch = correct ? dt_halide_alloc_channels(backend, &roi, dim[2].extent) : NULL;
  if(correct && !scratch) return halide_error_code_out_of_memory;

  const __typeof__(backend->rawprepare_u16) normalize = piece->dsc_in.datatype == TYPE_UINT16
    ? backend->rawprepare_u16 : piece->dsc_in.channels == 1 ? backend->rawprepare_float
                                                           : backend->rawprepare_linear;
  int err = normalize(call->input, dx, dy, d->left, d->top,
                      d->sub[0], d->sub[1], d->sub[2], d->sub[3],
                      d->div[0], d->div[1], d->div[2], d->div[3],
                      correct ? &scratch->buffer : call->output);
  if(!err && correct)
  {
    const dt_halide_call_t gain = { backend, &scratch->buffer, call->output };
    err = mosaic ? _gain_map(piece, &gain, dx, dy)
                 : dt_dng_gain_map_apply_halide(&d->gain[0], &piece->pipe->image, &gain,
                                                 (roi.x + dx) / roi.scale, (roi.y + dy) / roi.scale,
                                                 1.f / roi.scale);
  }
  dt_halide_free(scratch);
  if(!err && piece == piece->pipe->detail_source)
  {
    const dt_halide_call_t detail = { backend, call->output, NULL };
    err = dt_dev_write_scharr_mask_halide(piece, &detail, &roi, FALSE);
  }
  return err;
}

static int _image_is_normalized(const dt_image_t *const image)
{
  // if raw with floating-point data, if not 1 or legacy magic whitelevel, then it needs normalization
  if((image->flags & DT_IMAGE_HDR) == DT_IMAGE_HDR)
  {
    // dng spec is somewhat ambiguous here.
    return image->raw_white_point == 1 || image->raw_white_point == 0x3F800000U;
  }

  // else, assume normalized
  return image->buf_dsc.channels == 1 && image->buf_dsc.datatype == TYPE_FLOAT;
}

// check if image contains GainMaps of the exact type that we can apply here
// we may reject some GainMaps that are valid according to Adobe DNG spec but we do not support
static gboolean _gain_map_covers_image(const dt_dng_gain_map_t *g,
                                       const dt_image_t *image,
                                       const uint32_t pitch)
{
  // the GainMap applies to all planes of a single-plane CFA image,
  // covers the entire image with the given pitch and is not a 1x1 no-op
  // FIXME checks for width / height might be wrong
  return g != NULL
    && g->plane == 0
    && g->planes == 1
    && g->map_planes == 1
    && g->row_pitch == pitch
    && g->col_pitch == pitch
    && g->map_points_v >= 2
    && g->map_points_h >= 2
    && g->top < pitch
    && g->left < pitch
    && g->bottom == image->height
    && g->right == image->width;
}

static gboolean _check_gain_maps(const dt_image_t *image, GList *maps, dt_dng_gain_map_t **gainmaps)
{
  const guint n_maps = g_list_length(maps);

  if(n_maps == 0)
    return FALSE;

  if(n_maps == 1)
  {
    // one map for every photosite is used for all four Bayer filters
    dt_dng_gain_map_t *g = g_list_nth_data(maps, 0);
    if(!_gain_map_covers_image(g, image, 1))
    {
      dt_print(DT_DEBUG_IMAGEIO, "[rawprepare] unsupported layout of the DNG GainMap, not applied");
      return FALSE;
    }
    for(int i = 0; i < 4; i++) gainmaps[i] = g;
  }
  else if(n_maps == 4)
  {
    for(int i = 0; i < 4; i++)
    {
      dt_dng_gain_map_t *g = g_list_nth_data(maps, i);
      if(!_gain_map_covers_image(g, image, 2))
      {
        dt_print(DT_DEBUG_IMAGEIO, "[rawprepare] unsupported layout of the DNG GainMaps, not applied");
        return FALSE;
      }

      const uint32_t filter = ((g->top & 1) << 1) + (g->left & 1);
      gainmaps[filter] = g;
    }
  }
  else
  {
    dt_print(DT_DEBUG_IMAGEIO, "[rawprepare] %u DNG GainMaps are not supported, not applied", n_maps);
    return FALSE;
  }

  // check that there is a GainMap for each filter of the Bayer pattern
  if(gainmaps[0] == NULL || gainmaps[1] == NULL || gainmaps[2] == NULL || gainmaps[3] == NULL)
  {
    dt_print(DT_DEBUG_IMAGEIO, "[rawprepare] DNG GainMaps do not cover all Bayer filters, not applied");
    return FALSE;
  }

  // check that each GainMap has the same shape
  for(int i = 1; i < 4; i++)
  {
    if(gainmaps[i]->map_points_h != gainmaps[0]->map_points_h
       || gainmaps[i]->map_points_v != gainmaps[0]->map_points_v
       || gainmaps[i]->map_spacing_h != gainmaps[0]->map_spacing_h
       || gainmaps[i]->map_spacing_v != gainmaps[0]->map_spacing_v
       || gainmaps[i]->map_origin_h != gainmaps[0]->map_origin_h
       || gainmaps[i]->map_origin_v != gainmaps[0]->map_origin_v)
    {
      dt_print(DT_DEBUG_IMAGEIO, "[rawprepare] DNG GainMaps differ in shape, not applied");
      return FALSE;
    }
  }

  return TRUE;
}

static gboolean _mosaic_gains(const dt_image_t *image, dt_dng_gain_t *gain)
{
  const dt_image_t *const cached = image ? dt_image_cache_get(image->id, 'r') : NULL;
  dt_dng_gain_map_t *maps[4] = { 0 };
  const gboolean valid = cached && _check_gain_maps(image, cached->dng_gain_maps, maps);
  if(gain)
    for(int i = 0; i < 4; i++)
      dt_dng_bind_gain(&gain[i], valid && (!i || maps[i] != maps[0]) ? maps[i] : NULL);
  dt_image_cache_read_release(cached);
  return valid;
}

static void _release_device(dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_rawprepare_data_t *const d = piece->data;
  for(int i = 0; i < 4; i++) dt_halide_release_device(d->gain[i].samples);
}

void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *params,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_rawprepare_params_t *const p = (dt_iop_rawprepare_params_t *)params;
  dt_iop_rawprepare_data_t *d = piece->data;

  piece->detail_roi = dt_image_is_raw(&pipe->image) || dt_image_is_mono_sraw(&pipe->image)
    ? NULL : &piece->processed_roi_out;
  d->left = p->left;
  d->top = p->top;
  d->right = p->right;
  d->bottom = p->bottom;

  dt_iop_rawprepare_gui_data_t *g = self->gui_data;

  uint16_t max_black = 0;
  for(int i = 0; i < 4; i++)
    max_black = MAX(max_black, p->raw_black_level_separate[i]);

  // a white point at or below the black level would make div <= 0 and the
  // image render black or inverted; fall back to the full range instead
  const gboolean white_invalid = p->raw_white_point <= max_black;
  const uint16_t raw_white_point = white_invalid ? UINT16_MAX : p->raw_white_point;

  const float normalizer = pipe->image.buf_dsc.filters || (pipe->image.flags & DT_IMAGE_HDR)
    ? 1.f : 1.f / (float)UINT16_MAX;
  for(int i = 0; i < 4; i++)
  {
    d->sub[i] = p->raw_black_level_separate[i] * normalizer;
    d->div[i] = raw_white_point * normalizer - d->sub[i];
  }

  uint32_t black = 2; // for rounding
  for(uint8_t i = 0; i < 4; i++)
  {
    black += p->raw_black_level_separate[i];
  }
  d->rawprepare.raw_black_level = (uint16_t)(black / 4);
  d->rawprepare.raw_white_point = raw_white_point;

  if(self->dev->gui_attached && g && !white_invalid)
  {
    dt_iop_gui_enter_critical_section(self);
    const gboolean had_trouble = g->white_trouble;
    g->white_trouble = FALSE;
    dt_iop_gui_leave_critical_section(self);
    if(had_trouble)
      dt_iop_clear_module_trouble_message(self);
  }

  if(!(dt_image_is_rawprepare_supported(&piece->pipe->image))
     || _image_is_normalized(&piece->pipe->image))
    piece->enabled = FALSE;

  // linear DNGs never reach demosaic, so apply OpcodeList3 here
  const gboolean embedded = piece->enabled && p->flat_field == FLAT_FIELD_EMBEDDED;
  if(embedded && !pipe->image.buf_dsc.filters && piece->colors == 4)
  {
    dt_dng_bind_gain_opcode3(&d->gain[0], &pipe->image);
    for(int i = 1; i < 4; i++) dt_dng_bind_gain(&d->gain[i], NULL);
  }
  else
    _mosaic_gains(embedded ? &pipe->image : NULL, d->gain);
  for(int i = 0; i < 4; i++)
    d->gain_hash[i] = d->gain[i].map ? d->gain[i].map->hash : 0;

  if(white_invalid && piece->enabled)
  {
    dt_iop_set_module_trouble_message
      (self,
       _("invalid white point"),
       _("the white point is not above the black level.\n"
         "the maximum value is used instead, set a correct white point."),
       "white point not above black level, using maximum");
    if(self->dev->gui_attached && g)
    {
      dt_iop_gui_enter_critical_section(self);
      g->white_trouble = TRUE;
      dt_iop_gui_leave_critical_section(self);
    }
  }
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_rawprepare_data_t *const d = calloc(1, sizeof(*d));
  piece->data = d;
  piece->resolved = d->gain_hash;
  piece->resolved_size = sizeof(d->gain_hash);
  piece->release_device = _release_device;
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_rawprepare_data_t *const d = piece->data;
  for(int i = 0; i < 4; i++) dt_dng_bind_gain(&d->gain[i], NULL);
  free(d);
  piece->data = NULL;
}

void reload_defaults(dt_iop_module_t *self)
{
  dt_iop_rawprepare_params_t *d = self->default_params;
  const dt_image_t *const image = &(self->dev->image_storage);

  // if there are embedded GainMaps, they should be applied by default to avoid uneven color cast
  const gboolean has_gainmaps = _mosaic_gains(image, NULL);

  *d = (dt_iop_rawprepare_params_t){.left = image->crop_x,
                                    .top = image->crop_y,
                                    .right = image->crop_right,
                                    .bottom = image->crop_bottom,
                                    .raw_black_level_separate[0] = image->raw_black_level_separate[0],
                                    .raw_black_level_separate[1] = image->raw_black_level_separate[1],
                                    .raw_black_level_separate[2] = image->raw_black_level_separate[2],
                                    .raw_black_level_separate[3] = image->raw_black_level_separate[3],
                                    .raw_white_point = image->raw_white_point,
                                    .flat_field = has_gainmaps ? FLAT_FIELD_EMBEDDED : FLAT_FIELD_OFF };

  self->hide_enable_button = TRUE;
  self->default_enabled = dt_image_is_rawprepare_supported(image) && !_image_is_normalized(image);

  if(self->widget)
    gtk_stack_set_visible_child_name(GTK_STACK(self->widget), self->default_enabled ? "raw" : "non_raw");
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_rawprepare_gui_data_t *g = self->gui_data;
  dt_iop_rawprepare_params_t *p = self->params;

  const gboolean is_monochrome =
    (self->dev->image_storage.flags & (DT_IMAGE_MONOCHROME | DT_IMAGE_MONOCHROME_BAYER)) != 0;

  if(is_monochrome)
  {
    // we might have to deal with old edits, so get average first
    int av = 2; // for rounding
    for(int i = 0; i < 4; i++)
      av += p->raw_black_level_separate[i];

    for(int i = 0; i < 4; i++)
      dt_bauhaus_slider_set(g->black_level_separate[i], av / 4);
  }

  const gboolean is_sraw = (self->dev->image_storage.flags & DT_IMAGE_S_RAW) != 0;

  // monochromes also have the sRaw flag set
  if(is_sraw && !is_monochrome)
  {
    // we might have to deal with old edits, so copy
    for(int i = 0; i < 4; i++)
      if(p->raw_black_level_separate[i] == 0)
        dt_bauhaus_slider_set(g->black_level_separate[i], p->raw_black_level_separate[0]);
  }

  // don't show upper three black levels for monochromes, nor last one for sRaws
  for(int i = 1; i < 3; i++)
    gtk_widget_set_visible(g->black_level_separate[i], !is_monochrome);

  gtk_widget_set_visible(g->black_level_separate[3], !(is_monochrome || is_sraw));

  gtk_widget_set_visible(g->flat_field, _mosaic_gains(&self->dev->image_storage, NULL));
  dt_bauhaus_combobox_set(g->flat_field, p->flat_field);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_rawprepare_gui_data_t *g = self->gui_data;
  dt_iop_rawprepare_params_t *p = self->params;

  const gboolean is_monochrome =
    (self->dev->image_storage.flags & (DT_IMAGE_MONOCHROME | DT_IMAGE_MONOCHROME_BAYER)) != 0;

  if(is_monochrome)
  {
    if(w == g->black_level_separate[0])
    {
      const int val = p->raw_black_level_separate[0];
      for(int i = 1; i < 4; i++)
        dt_bauhaus_slider_set(g->black_level_separate[i], val);
    }
  }

  const gboolean is_sraw = (self->dev->image_storage.flags & DT_IMAGE_S_RAW) != 0;

  // monochromes also have the sRaw flag set
  if(is_sraw && !is_monochrome)
  {
    if(w == g->black_level_separate[0] || w == g->black_level_separate[1] || w == g->black_level_separate[2])
    {
      const float sum = (float)p->raw_black_level_separate[0] + (float)p->raw_black_level_separate[1]
                        + (float)p->raw_black_level_separate[2];
      dt_bauhaus_slider_set(g->black_level_separate[3], (uint16_t)roundf(sum / 3.0f));
    }
  }
}

const gchar *black_label[]
  =  { N_("black level 0"),
       N_("black level 1"),
       N_("black level 2"),
       N_("black level 3") };

void gui_init(dt_iop_module_t *self)
{
  dt_iop_rawprepare_gui_data_t *g = IOP_GUI_ALLOC(rawprepare);

  GtkWidget *box_raw = self->widget = dt_gui_vbox();;

  for(int i = 0; i < 4; i++)
  {
    gchar *par = g_strdup_printf("raw_black_level_separate[%i]", i);

    g->black_level_separate[i] = dt_bauhaus_slider_from_params(self, par);
    dt_bauhaus_widget_set_label(g->black_level_separate[i], NULL, black_label[i]);
    gtk_widget_set_tooltip_text(g->black_level_separate[i], _(black_label[i]));
    dt_bauhaus_slider_set_soft_max(g->black_level_separate[i], 16384);

    g_free(par);
  }

  g->white_point = dt_bauhaus_slider_from_params(self, "raw_white_point");
  gtk_widget_set_tooltip_text(g->white_point, _("white point"));
  dt_bauhaus_slider_set_soft_max(g->white_point, 16384);

  g->flat_field = dt_bauhaus_combobox_from_params(self, "flat_field");
  gtk_widget_set_tooltip_text
    (g->flat_field,
     _("raw flat field correction to compensate for lens shading"));

  if(dt_conf_get_bool("plugins/darkroom/rawprepare/allow_editing_crop"))
  {
    dt_gui_box_add(self->widget, dt_ui_section_label_new(C_("section", "crop")));

    g->left = dt_bauhaus_slider_from_params(self, "left");
    gtk_widget_set_tooltip_text(g->left, _("crop left border"));
    dt_bauhaus_slider_set_soft_max(g->left, 256);

    g->top = dt_bauhaus_slider_from_params(self, "top");
    gtk_widget_set_tooltip_text(g->top, _("crop top border"));
    dt_bauhaus_slider_set_soft_max(g->top, 256);

    g->right = dt_bauhaus_slider_from_params(self, "right");
    gtk_widget_set_tooltip_text(g->right, _("crop right border"));
    dt_bauhaus_slider_set_soft_max(g->right, 256);

    g->bottom = dt_bauhaus_slider_from_params(self, "bottom");
    gtk_widget_set_tooltip_text(g->bottom, _("crop bottom border"));
    dt_bauhaus_slider_set_soft_max(g->bottom, 256);
  }

  // start building top level widget
  self->widget = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(self->widget), FALSE);

  GtkWidget *label_non_raw =
    dt_ui_label_new(_("raw black/white point correction\nonly works for the sensors that need it."));

  gtk_stack_add_named(GTK_STACK(self->widget), label_non_raw, "non_raw");
  gtk_stack_add_named(GTK_STACK(self->widget), box_raw, "raw");
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
