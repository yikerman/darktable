/*
    This file is part of darktable,
    Copyright (C) 2010-2025 darktable developers.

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

/*
   Dual demosaicing has been implemented by Ingo Weyrich <heckflosse67@gmx.de> for
   rawtherapee under GNU General Public License Version 3
   and has been modified to work for darktable by Hanno Schwalm (hanno@schwalm-bremen.de).
*/

static int _dual_demosaic(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                           halide_buffer_t *raw, const dt_iop_roi_t *grid, const gboolean show_mask)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  const float threshold = .005f * powf(d->dual_thrs, 1.1f);
  const uint32_t *const xt = d->run.xtrans;
  dt_halide_buffer_t *const edges = dt_halide_alloc_channels(backend, grid, 1);
  dt_halide_buffer_t *const mask = dt_halide_alloc_channels(backend, grid, 1);
  int err = halide_error_code_out_of_memory;
  if(edges && mask)
  {
    const dt_halide_call_t gradient = { backend, call->input, &edges->buffer };
    err = dt_masks_calc_scharr_mask(&piece->plan.format, &gradient, TRUE);
    if(!err) err = backend->detail_mask(&edges->buffer, threshold, TRUE, &mask->buffer);
  }
  dt_halide_free(edges);

  dt_halide_buffer_t *low = NULL;
  if(!err && !show_mask)
  {
    low = dt_halide_alloc(backend, grid);
    dt_halide_buffer_t *const tmp = dt_halide_alloc(backend, grid);
    if(!low || !tmp) err = halide_error_code_out_of_memory;
    if(!err) err = backend->demosaic_linear(raw, piece->dsc_in.filters, xt[0], xt[1], xt[2], &low->buffer);
    if(!err) err = backend->demosaic_smooth(&low->buffer, &tmp->buffer);
    if(!err) err = backend->demosaic_smooth(&tmp->buffer, &low->buffer);
    dt_halide_free(tmp);
  }

  if(!err)
    err = backend->demosaic_mix(call->input, low ? &low->buffer : call->input, &mask->buffer,
                                show_mask, call->output);
  dt_halide_free(low);
  dt_halide_free(mask);
  return err;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
