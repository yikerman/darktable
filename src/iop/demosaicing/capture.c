/*
    This file is part of darktable,
    Copyright (C) 2025-2026 darktable developers.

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

static float _capture_noise(const dt_image_t *img)
{
  // estimate sensor noise from ISO and raw bit depth
  float threshold = .4f;
  if(img->raw_white_point > 4096) threshold -= .08f;
  if(img->raw_white_point > 14000) threshold -= .02f;
  const float iso = (600 - CLAMP(img->exif_iso, 100, 1000)) / 100.f;
  return threshold - .0125f * iso;
}

static int _capture_radius(const dt_dev_pixelpipe_iop_t *piece,
                           const dt_halide_backend_t *backend,
                           halide_buffer_t *raw,
                           const dt_iop_roi_t *grid,
                           halide_buffer_t *radius)
{
  const dt_image_t *const img = &piece->pipe->image;
  const dt_iop_demosaic_data_t *const d = piece->data;
  const dt_iop_buffer_dsc_t *const dsc = &piece->dsc_in;
  // use the central 60% of the sensor and preserve the CFA phase
  const int w = img->p_width, h = img->p_height;
  const int dx = grid->x < w / 5 ? (int)(.2f * (w - grid->x)) / 6 * 6 : 0;
  const int dy = grid->y < h / 5 ? (int)(.2f * (h - grid->y)) / 6 * 6 : 0;
  const int width = MIN(grid->width - dx, .8f * w - grid->x - dx);
  const int height = MIN(grid->height - dy, .8f * h - grid->y - dy);
  if(w < 1000 || h < 1000 || (float)width / w < .2f || (float)height / h < .2f)
  {
    *(float *)radius->host = .5f;
    return 0;
  }

  dt_aligned_pixel_t wb;
  for_three_channels(c)
    wb[c] = dsc->temperature.enabled ? 1.f / MAX(1.f, dsc->temperature.coeffs[c]) : 1.f;
  const uint32_t *const xt = d->run.xtrans;
  return backend->capture_radius(raw, dsc->filters, xt[0], xt[1], xt[2], wb[0], wb[1], wb[2],
                                 grid->x + dx, grid->y + dy, width, height, d->run.sgx, d->run.sgy, radius);
}

static int _record_capture(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  dt_dev_pixelpipe_record_result(piece, &d->capture_result, sizeof(d->capture_result));
  return 0;
}

static int _capture_band(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                         const dt_iop_roi_t *grid, halide_buffer_t *cfa, halide_buffer_t *radius)
{
  const dt_iop_demosaic_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  const dt_iop_buffer_dsc_t *const dsc = &piece->dsc_in;
  const dt_image_t *const img = &piece->pipe->image;
  dt_aligned_pixel_t white;
  for_three_channels(c)
    white[c] = dsc->filters && dsc->temperature.enabled ? .9f * dsc->temperature.coeffs[c] : .9f;
  const uint32_t *const xt = d->run.xtrans;
  const float offset = -2.5f + 100.f * (.6f * sqrf(d->run.capture.threshold));
  const float cutoff = expf((offset - logf(99.f)) / 200.f) - 1.f;
  const float boost = (1.f + 8.f * sqrf(d->cs_center)) * d->cs_boost;
  dt_halide_buffer_t *const luminance = dt_halide_alloc_channels(backend, grid, 1);
  dt_halide_buffer_t *const mask = dt_halide_alloc_channels(backend, grid, 1);
  dt_halide_buffer_t *const index = dt_halide_alloc_channels(backend, grid, 1);
  dt_halide_buffer_t *ratio = NULL, *estimate[2] = { NULL };
  int err = halide_error_code_out_of_memory;
  if(!luminance || !mask || !index) goto cleanup;
#define PREPARE(value) call->input, cfa, dsc->filters, xt[0], xt[1], xt[2], \
  white[0], white[1], white[2], offset, cutoff > 0.f ? sqrf(cutoff) : -1.f, \
  img->p_width / 2, img->p_height / 2, value, boost, d->cs_center, \
  &luminance->buffer, &mask->buffer, &index->buffer
  err = radius->device ? backend->capture_prepare_auto(PREPARE(radius))
                       : backend->capture_prepare(PREPARE(*(const float *)radius->host));
#undef PREPARE
  if(err) goto cleanup;

  const gboolean sigma = piece->plan.display == DT_DEMOSAIC_DISPLAY_RADIUS;
  const float display = sigma ? 1.f / 255.f : piece->plan.display == DT_DEMOSAIC_DISPLAY_CAPTURE ? 1.f : 0.f;
  halide_buffer_t *current = &luminance->buffer;
  if(!display)
  {
    ratio = dt_halide_alloc_channels(backend, grid, 1);
    estimate[0] = dt_halide_alloc_channels(backend, grid, 1);
    estimate[1] = dt_halide_alloc_channels(backend, grid, 1);
    if(!ratio || !estimate[0] || !estimate[1])
    {
      err = halide_error_code_out_of_memory;
      goto cleanup;
    }
    for(int iter = 0; iter < d->cs_iter; ++iter)
    {
      if(dt_dev_piece_shutdown(piece, d->cs_iter - iter > 5))
      {
        err = halide_error_code_generic_error;
        goto cleanup;
      }
      halide_buffer_t *const next = &estimate[iter % 2]->buffer;
      err = backend->capture_step(current, &luminance->buffer, &mask->buffer, &index->buffer, TRUE, &ratio->buffer);
      if(err) goto cleanup;
      err = backend->capture_step(&ratio->buffer, current, &mask->buffer, &index->buffer, FALSE, next);
      if(err) goto cleanup;
      current = next;
    }
  }
  err = backend->capture_result(call->input, &luminance->buffer, current,
                                sigma ? &index->buffer : &mask->buffer, display, call->output);
cleanup:
  dt_halide_free(luminance);
  dt_halide_free(mask);
  dt_halide_free(index);
  dt_halide_free(ratio);
  dt_halide_free(estimate[0]);
  dt_halide_free(estimate[1]);
  return err;
}

static int _capture_sharpen(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                            halide_buffer_t *raw, const dt_iop_roi_t *grid)
{
  dt_iop_demosaic_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  dt_capture_settings_t capture = d->run.capture;
  dt_halide_buffer_t radius;
  dt_halide_bind_array(&radius, &capture.radius, halide_type_float, 0, NULL);
  // fit the original sensor once. Reconstruction and clipping use the corrected greens
  int err = d->run.automatic ? _capture_radius(piece, backend, raw, grid, &radius.buffer) : 0;

  // each iteration has two four-pixel blurs. The mask reaches six pixels
  // and the PSF tapers over the outer eight samples. Keep reconstruction
  // aligned to the same sensor blocks across bands
  const int block = 128, max_rows = 2048;
  const int halo = dt_round_size(8 * (1 + d->cs_iter), block);
  const int bands = (grid->height + max_rows - 1) / max_rows;
  const int rows = dt_round_size((grid->height + bands - 1) / bands, block);
  halide_buffer_t *const output = call->output;
  if(!err && dt_halide_on_device(backend) && !output->device)
    err = halide_device_malloc(NULL, output, backend->device());

  for(int y = 0; !err && y < grid->height; y += rows)
  {
    if(dt_dev_piece_shutdown(piece, TRUE))
    {
      err = halide_error_code_generic_error;
      break;
    }
    dt_iop_roi_t strip = *grid;
    strip.y += y;
    strip.height = MIN(rows, grid->height - y);
    dt_iop_roi_t work = strip;
    work.y = MAX(grid->y, strip.y - halo);
    work.height = MIN(grid->y + grid->height, strip.y + strip.height + halo) - work.y;
    dt_halide_buffer_t *const rgb = dt_halide_alloc(backend, &work);
    if(!rgb)
    {
      err = halide_error_code_out_of_memory;
      break;
    }
    const dt_halide_call_t reconstruct = { backend, call->input, &rgb->buffer };
    err = _reconstruct(piece, &reconstruct);
    if(!err)
    {
      dt_halide_buffer_t view;
      float *const host = (float *)output->host;
      dt_halide_bind(&view, &strip, host ? host + (size_t)y * output->dim[1].stride : NULL);
      if(output->device) err = halide_device_crop(NULL, output, &view.buffer);
      const dt_halide_call_t sharpen = { backend, &rgb->buffer, &view.buffer };
      if(!err) err = _capture_band(piece, &sharpen, &work, call->input, &radius.buffer);
      if(view.buffer.device)
      {
        // the crop borrows storage but has its own dirty flags
        output->flags = view.buffer.flags;
        const int release = halide_device_release_crop(NULL, &view.buffer);
        if(!err) err = release;
      }
    }
    dt_halide_free(rgb);
  }
  if(!err && piece->plan.readout)
  {
    err = halide_copy_to_host(NULL, &radius.buffer);
    if(!err) d->capture_result = capture;
  }
  halide_device_free(NULL, &radius.buffer);
  return err;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
