/* --------------------------------------------------------------------------
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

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
* ------------------------------------------------------------------------*/

#include "common/interpolation.h"
#include "common/darktable.h"
#include "control/conf.h"
#include "halide/kernels.h"

static const dt_interpolation_t dt_interpolator[] = {
  { DT_INTERPOLATION_BILINEAR, "bilinear", 1 },
  { DT_INTERPOLATION_BICUBIC, "bicubic", 2 },
  { DT_INTERPOLATION_LANCZOS2, "lanczos2", 2 },
  { DT_INTERPOLATION_LANCZOS3, "lanczos3", 3 }
};

const dt_interpolation_t *dt_interpolation_new(enum dt_interpolation_type type)
{
  if(type == DT_INTERPOLATION_USERPREF || type == DT_INTERPOLATION_USERPREF_WARP)
  {
    const gboolean warp = type == DT_INTERPOLATION_USERPREF_WARP;
    g_autofree char *name = dt_conf_get_string(warp ? "plugins/lighttable/export/pixel_interpolator_warp"
                                                    : "plugins/lighttable/export/pixel_interpolator");
    for(size_t i = 0; i < G_N_ELEMENTS(dt_interpolator); i++)
      if(!g_strcmp0(name, dt_interpolator[i].name)) return &dt_interpolator[i];
    type = warp ? DT_INTERPOLATION_DEFAULT_WARP : DT_INTERPOLATION_DEFAULT;
  }
  return &dt_interpolator[(unsigned)type < DT_INTERPOLATION_LAST ? type : DT_INTERPOLATION_DEFAULT];
}

int dt_interpolation_projective_halide(const dt_interpolation_t *filter, const dt_halide_call_t *call,
                                       const float inverse[3][3], float cx, float cy, float scale)
{
  const gboolean lanczos = filter->id == DT_INTERPOLATION_LANCZOS2 || filter->id == DT_INTERPOLATION_LANCZOS3;
  return call->backend->projective(call->input, DT_HALIDE_MATRIX(inverse), cx, cy, scale,
                                    filter->width, lanczos, call->output);
}

static int _resample(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                     const dt_iop_roi_t *input_grid, const dt_iop_roi_t *output_grid,
                     const gboolean gamma)
{
  const float scale = output_grid->scale;
  if(scale == 1.f)
    return (call->input->type.bits == 16 ? call->backend->copy_window_u16 : call->backend->copy_window)
      (call->input, input_grid->x - output_grid->x, input_grid->y - output_grid->y, call->output);

  const gboolean lanczos = itor->id == DT_INTERPOLATION_LANCZOS2 || itor->id == DT_INTERPOLATION_LANCZOS3;
  const int pitch = ceilf(2.f * itor->width / MIN(scale, 1.f));
  return (gamma ? call->backend->resample_gamma : call->backend->resample)
    (call->input, input_grid->x, input_grid->y, output_grid->x, output_grid->y,
     scale, itor->width, lanczos, pitch, call->output);
}

int dt_interpolation_resample_halide(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                                     const dt_iop_roi_t *input_grid, const dt_iop_roi_t *output_grid)
{
  return _resample(itor, call, input_grid, output_grid, FALSE);
}

int dt_interpolation_resample_source(const dt_interpolation_t *itor, const dt_halide_call_t *call,
                                     const float scale, const gboolean gamma)
{
  const dt_iop_roi_t grid = { .scale = scale };
  return _resample(itor, call, &grid, &grid, gamma);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
