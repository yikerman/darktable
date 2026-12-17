/*
    This file is part of darktable,
    Copyright (C) 2010-2026 darktable developers.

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

static int _match_greens(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                         const dt_iop_roi_t *roi, dt_halide_buffer_t **result)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  const uint32_t filters = piece->dsc_in.filters;
  const dt_halide_backend_t *const backend = call->backend;
  const int x = roi->x, y = roi->y;
  halide_buffer_t *raw = call->input;
  int err = 0;
  if(d->green_eq & DT_IOP_GREEN_EQ_FULL)
  {
    const int first = !(FC(y, x, filters) & 1);
    *result = dt_halide_alloc_channels(backend, roi, 1);
    if(!*result) return halide_error_code_out_of_memory;
    raw = &(*result)->buffer;
    err = backend->demosaic_green_full(call->input, first, 0, 0.f, raw);
  }
  if(!err && (d->green_eq & DT_IOP_GREEN_EQ_LOCAL))
  {
    // the local correction changes the first green site in column order
    const int col = FC(y, x, filters) != GREEN && FC(y+1, x, filters) != GREEN;
    const int row = FC(y, x+col, filters) != GREEN;
    const float tolerance = .0001f * piece->pipe->image.exif_iso;
    dt_halide_buffer_t *const local = dt_halide_alloc_channels(backend, roi, 1);
    if(!local) return halide_error_code_out_of_memory;
    err = backend->demosaic_green_local(raw, col, row, tolerance, &local->buffer);
    dt_halide_free(*result);
    *result = local;
  }
  return err;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

