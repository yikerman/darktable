/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "develop/pixelpipe_hb.h"
#include "halide/kernels.h"

// after transposing the output coordinates, the source is (x + dx*u, y + dy*v)
typedef struct dt_orientation_t
{
  int x, y, dx, dy;
  gboolean swap;
} dt_orientation_t;

static inline int dt_mirror_axis(const int size, const float scale)
{
  // the nearest whole pixel can be one past the available scaled image
  const int width = dt_dev_scaled_size(size, scale);
  return CLAMP((int)roundf(size * scale - 1.f), width - 1, width);
}

static inline dt_orientation_t dt_orientation(const dt_dev_pixelpipe_iop_t *piece, const float scale,
                                               const dt_image_orientation_t flags, const int left, const int top)
{
  const gboolean mx = flags & ORIENTATION_FLIP_X, my = flags & ORIENTATION_FLIP_Y;
  return (dt_orientation_t){
    mx ? dt_mirror_axis(piece->buf_in.width, scale) - left : left,
    my ? dt_mirror_axis(piece->buf_in.height, scale) - top : top,
    mx ? -1 : 1, my ? -1 : 1, flags & ORIENTATION_SWAP_XY
  };
}

static inline dt_iop_roi_t dt_orientation_input(const dt_dev_pixelpipe_iop_t *piece,
                                                 const dt_iop_roi_t *out, const dt_orientation_t map)
{
  const dt_iop_roi_t grid = dt_dev_piece_input_grid(piece, out->scale);
  const int x = map.x + map.dx * (map.swap ? out->y : out->x);
  const int y = map.y + map.dy * (map.swap ? out->x : out->y);
  const int end_x = x + map.dx * ((map.swap ? out->height : out->width) - 1);
  const int end_y = y + map.dy * ((map.swap ? out->width : out->height) - 1);
  const int left = CLAMP(MIN(x, end_x), 0, grid.width - 1);
  const int top = CLAMP(MIN(y, end_y), 0, grid.height - 1);
  const int right = CLAMP(MAX(x, end_x), 0, grid.width - 1);
  const int bottom = CLAMP(MAX(y, end_y), 0, grid.height - 1);
  return (dt_iop_roi_t){ left, top, right - left + 1, bottom - top + 1, out->scale };
}

static inline int dt_halide_reorient(const dt_halide_call_t *call, const dt_orientation_t map)
{
  const halide_dimension_t *const in = call->input->dim, *const out = call->output->dim;
  const int x = map.x + map.dx * out[map.swap ? 1 : 0].min;
  const int y = map.y + map.dy * out[map.swap ? 0 : 1].min;
  return call->backend->reorient(call->input, map.swap, x - in[0].min, y - in[1].min,
                                  map.dx, map.dy, call->output);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
