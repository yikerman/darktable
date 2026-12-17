/*
    This file is part of darktable,
    Copyright (C) 2014-2026 darktable developers.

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
#include "common/interpolation.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>

DT_MODULE_INTROSPECTION(1, dt_iop_scalepixels_params_t)

typedef struct dt_iop_scalepixels_params_t
{
  // Aspect ratio of the pixels, usually 1 but some cameras need scaling
  // <1 means the image needs to be stretched vertically, (0.5 means 2x)
  // >1 means the image needs to be stretched horizontally (2 mean 2x)
  float pixel_aspect_ratio; // $MIN: 0.5f $MAX: 2.0f $DEFAULT: 1.0f $DESCRIPTION: "pixel aspect ratio"
} dt_iop_scalepixels_params_t;

typedef struct dt_iop_scalepixels_gui_data_t
{
} dt_iop_scalepixels_gui_data_t;

const char *name()
{
  return C_("modulename", "scale pixels");
}

int flags()
{
  return IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_TILING_FULL_ROI | IOP_FLAGS_ONE_INSTANCE
    | IOP_FLAGS_UNSAFE_COPY;
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int operation_tags()
{
  return IOP_TAG_DISTORT;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self,
                                _("module for setting pixel aspect ratio\n\n"
                                "useful for certain sensor types\n"
                                "and anamorphic desqueeze"),
                                _("corrective"),
                                _("linear, RGB, scene-referred"),
                                _("linear, RGB"),
                                _("linear, RGB, scene-referred"));
}

static void _transform(const dt_dev_pixelpipe_iop_t *const piece, float *p)
{
  const dt_iop_scalepixels_params_t *d = piece->data;

  if(d->pixel_aspect_ratio < 1.0f)
  {
    p[1] /= d->pixel_aspect_ratio;
  }
  else
  {
    p[0] *= d->pixel_aspect_ratio;
  }
}

static void _backtransform(const dt_dev_pixelpipe_iop_t *const piece, float *p)
{
  const dt_iop_scalepixels_params_t *d = piece->data;

  if(d->pixel_aspect_ratio < 1.0f)
  {
    p[1] *= d->pixel_aspect_ratio;
  }
  else
  {
    p[0] /= d->pixel_aspect_ratio;
  }
}

gboolean distort_transform(dt_iop_module_t *self,
                           dt_dev_pixelpipe_iop_t *piece,
                           float *points,
                           size_t points_count)
{
  for(size_t i = 0; i < points_count * 2; i += 2)
    _transform(piece, points + i);

  return TRUE;
}

gboolean distort_backtransform(dt_iop_module_t *self,
                               dt_dev_pixelpipe_iop_t *piece,
                               float *points,
                               size_t points_count)
{
  for(size_t i = 0; i < points_count * 2; i += 2)
    _backtransform(piece, points + i);

  return TRUE;
}

void distort_mask(dt_iop_module_t *self,
                  dt_dev_pixelpipe_iop_t *piece,
                  const float *const in,
                  float *const out,
                  const dt_iop_roi_t *const roi_in,
                  const dt_iop_roi_t *const roi_out)
{
  dt_iop_process_halide_mask(piece, in, out, roi_in, roi_out);
}

void modify_roi_out(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, dt_iop_roi_t *roi_out,
                    const dt_iop_roi_t *const roi_in)
{
  *roi_out = *roi_in;

  float xy[2] = { roi_out->x, roi_out->y };
  float wh[2] = { roi_out->width, roi_out->height };

  _transform(piece, xy);
  _transform(piece, wh);

  roi_out->x = (int)floorf(xy[0]);
  roi_out->y = (int)floorf(xy[1]);
  roi_out->width = (int)ceilf(wh[0]);
  roi_out->height = (int)ceilf(wh[1]);

  // sanity check.
  if(roi_out->x < 0) roi_out->x = 0;
  if(roi_out->y < 0) roi_out->y = 0;
  if(roi_out->width < 1) roi_out->width = 1;
  if(roi_out->height < 1) roi_out->height = 1;
}

// stretch the other axis upstream. Rounding the extent per tile or viewport
// would change both the upstream scale and the sampling positions
static dt_iop_roi_t _sampling_grid(const dt_dev_pixelpipe_iop_t *piece, float scale[2])
{
  const dt_iop_roi_t *const out = &piece->plan.domain;
  float hw[2] = { out->height, out->width };
  _transform(piece, hw);
  const int width = hw[1], height = hw[0];
  scale[0] = (float)width / out->width;
  scale[1] = (float)height / out->height;
  return (dt_iop_roi_t){ out->x * scale[0], out->y * scale[1], width, height,
                         out->scale * MAX(scale[0], scale[1]) };
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *const roi_out,
                   dt_iop_roi_t *roi_in)
{
  float scale[2];
  const dt_iop_roi_t grid = _sampling_grid(piece, scale);
  const dt_iop_roi_t window = dt_iop_roi_relative(&piece->plan.domain, roi_out);
  const int radius = piece->pipe->scale_filter->width;
  const int x = MAX(0, (int)floorf(window.x * scale[0]) - radius);
  const int y = MAX(0, (int)floorf(window.y * scale[1]) - radius);
  const int right = MIN(grid.width, (int)ceilf((window.x + window.width) * scale[0]) + radius);
  const int bottom = MIN(grid.height, (int)ceilf((window.y + window.height) * scale[1]) + radius);
  *roi_in = (dt_iop_roi_t){ grid.x + x, grid.y + y, right - x, bottom - y, grid.scale };
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  float scale[2];
  const dt_iop_roi_t grid = _sampling_grid(piece, scale);
  const dt_iop_roi_t *const out = &piece->plan.domain;
  const float inverse[3][3] = { { scale[0], 0.f, grid.x },
                                { 0.f, scale[1], grid.y },
                                { 0.f, 0.f, 1.f } };
  const dt_interpolation_t *const filter = piece->pipe->scale_filter;
  return dt_interpolation_projective_halide(filter, call, inverse, -out->x, -out->y, 1.f);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_scalepixels_params_t *p = params;
  dt_iop_scalepixels_params_t *d = piece->data;
  *d = *p;
  piece->region = DT_DEV_REGION_WINDOW;
  piece->resolved = &piece->plan.domain;
  piece->resolved_size = sizeof(piece->plan.domain);

  if(dt_isnan(p->pixel_aspect_ratio) || p->pixel_aspect_ratio <= 0.0f || p->pixel_aspect_ratio == 1.0f)
    piece->enabled = FALSE;
}

void gui_init(dt_iop_module_t *self)
{
  GtkWidget *w = dt_bauhaus_slider_from_params(self, "pixel_aspect_ratio");
  gtk_widget_set_tooltip_text(w, _("adjust pixel aspect ratio"));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
