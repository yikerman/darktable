/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "halide/kernels.h"
#include <cairo.h>
#include <string.h>

typedef struct dt_halide_cairo_layout_t
{
  float x, y, cx, cy, angle, scale, grid_scale;
} dt_halide_cairo_layout_t;

typedef struct dt_halide_cairo_t
{
  dt_halide_cairo_layout_t layout;
  cairo_surface_t *surface;
  halide_buffer_t layer;
  halide_dimension_t shape[2];
} dt_halide_cairo_t;

static inline void dt_halide_cairo_clear(dt_halide_cairo_t *canvas)
{
  if(canvas->layer.device) halide_device_free(NULL, &canvas->layer);
  if(canvas->surface) cairo_surface_destroy(canvas->surface);
  *canvas = (dt_halide_cairo_t){ 0 };
}

// the piece invalidates the canvas when the bound document changes
static inline gboolean dt_halide_cairo_matches(dt_halide_cairo_t *canvas,
                                                const dt_halide_call_t *call,
                                                const dt_halide_cairo_layout_t layout)
{
  const halide_dimension_t *const out = call->output->dim;
  if(canvas->layer.dim && !memcmp(&canvas->layout, &layout, sizeof(layout))
     && canvas->shape[0].min == out[0].min && canvas->shape[0].extent == out[0].extent
     && canvas->shape[1].min == out[1].min && canvas->shape[1].extent == out[1].extent
     && (!canvas->layer.device || (call->backend->device
                                   && canvas->layer.device_interface == call->backend->device())))
    return TRUE;

  dt_halide_cairo_clear(canvas);
  return FALSE;
}

static inline cairo_status_t dt_halide_cairo_draw(dt_halide_cairo_t *canvas,
                                                   const dt_halide_call_t *call,
                                                   const dt_halide_cairo_layout_t layout,
                                                   cairo_surface_t *marker, const float margin,
                                                   const gboolean scaled)
{
  const halide_dimension_t *const out = call->output->dim;
  cairo_surface_t *const surface =
    cairo_image_surface_create(CAIRO_FORMAT_ARGB32, out[0].extent, out[1].extent);
  cairo_t *const cr = cairo_create(surface);
  cairo_translate(cr, -out[0].min, -out[1].min);
  cairo_translate(cr, layout.x, layout.y);
  cairo_translate(cr, layout.cx, layout.cy);
  cairo_rotate(cr, layout.angle);
  cairo_translate(cr, -layout.cx, -layout.cy);
  if(!scaled) cairo_scale(cr, layout.scale, layout.scale);
  cairo_set_source_surface(cr, marker, -margin, -margin);
  cairo_paint(cr);
  const cairo_status_t status = cairo_status(cr);
  cairo_destroy(cr);
  if(status != CAIRO_STATUS_SUCCESS)
  {
    cairo_surface_destroy(surface);
    return status;
  }

  cairo_surface_flush(surface);
  *canvas = (dt_halide_cairo_t){
    .layout = layout, .surface = surface,
    .shape = { { out[0].min, out[0].extent, 1, 0 },
               { out[1].min, out[1].extent, cairo_image_surface_get_stride(surface) / 4, 0 } },
    .layer = { .host = cairo_image_surface_get_data(surface), .type = { .code = halide_type_uint, .bits = 32 },
               .dimensions = 2, .dim = canvas->shape, .flags = halide_buffer_flag_host_dirty }
  };
  return CAIRO_STATUS_SUCCESS;
}

static inline int dt_halide_cairo_over(const dt_halide_call_t *call, dt_halide_cairo_t *canvas,
                                       const float opacity)
{
  halide_buffer_t *const layer = &canvas->layer;
  const int err = call->backend->cairo_over(call->input, layer, opacity, call->output);
  if(err)
    dt_halide_cairo_clear(canvas);
  else if(layer->device && canvas->surface)
  {
    // a CPU retry can redraw from the bound source without an extra host copy
    layer->host = NULL;
    layer->flags = halide_buffer_flag_device_dirty;
    g_clear_pointer(&canvas->surface, cairo_surface_destroy);
  }
  return err;
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
