/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "halide/kernels.h"
#include <cairo.h>

static inline int dt_halide_cairo_over(const dt_halide_call_t *call, cairo_surface_t *surface,
                                       const float opacity)
{
  cairo_surface_flush(surface);
  const halide_dimension_t *const out = call->output->dim;
  halide_dimension_t shape[] = {
    { out[0].min, out[0].extent, 1, 0 },
    { out[1].min, out[1].extent, cairo_image_surface_get_stride(surface) / 4, 0 }
  };
  halide_buffer_t layer = {
    .host = cairo_image_surface_get_data(surface), .type = { .code = halide_type_uint, .bits = 32 },
    .dimensions = 2, .dim = shape, .flags = halide_buffer_flag_host_dirty
  };
  const int err = call->backend->cairo_over(call->input, &layer, opacity, call->output);
  halide_device_free(NULL, &layer);
  return err;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
