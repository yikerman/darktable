/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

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

#include "common/darktable.h"
#include "common/nlmeans_core.h"
#include "halide/kernels.h"

static int _scatter(const dt_nlmeans_param_t *params, const int i, const int j)
{
  return params->scale * ((i * i * i + 7.0 * i * sqrt(abs(j))) * params->scattering / 6.0 + i);
}

int nlmeans_border(const dt_nlmeans_param_t *params)
{
  // the shift increases along both axes and decimation keeps the corner
  const int r = params->search_radius;
  return _scatter(params, r, r) + params->patch_radius;
}

int dt_nlmeans_halide(const dt_halide_call_t *call, const dt_nlmeans_param_t *params)
{
  const int r = params->search_radius;
  const int count = (2 * r + 1) * (2 * r + 1);
  float *const offsets = dt_alloc_align_float(2 * count);
  if(!offsets) return halide_error_code_out_of_memory;
  int n = 0;
  for(int y = -r; y <= r; y++)
    for(int x = -r; x <= r; x++)
    {
      if(params->decimate && ((x + y) & 1)) continue;
      offsets[n++] = _scatter(params, x, y);
      offsets[n++] = _scatter(params, y, x);
    }

  dt_halide_buffer_t *const shifts = dt_halide_coefficients(call, offsets, n);
  const int err = call->backend->nlmeans(call->input, &shifts->buffer, params->patch_radius,
                                         params->norm[0], params->norm[1], params->luma, params->chroma,
                                         params->sharpness, params->center_weight, call->output);
  dt_halide_free(shifts);
  dt_free_align(offsets);
  return err;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
