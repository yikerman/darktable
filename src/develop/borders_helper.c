/*
    This file is part of darktable,
    Copyright (C) 2017-2026 darktable developers.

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
#include "develop/borders_helper.h"
#include "halide/kernels.h"

dt_iop_border_positions_t dt_iop_border_layout(const dt_dev_pixelpipe_iop_t *piece,
                                               const dt_iop_roi_t *out,
                                               const float pos_h, const float pos_v,
                                               const float frame_size, const float frame_offset)
{
  const float scale = out->scale;
  const int iw = MAX(1, (int)(piece->buf_in.width * scale));
  const int ih = MAX(1, (int)(piece->buf_in.height * scale));
  const int bw = ceilf((piece->buf_out.width - piece->buf_in.width) * scale);
  const int bh = ceilf((piece->buf_out.height - piece->buf_in.height) * scale);

  // round once in canvas coordinates. rounding a translated half pixel moves the image by one
  const int left = roundf(bw * pos_h);
  const int top = roundf(bh * pos_v);

  // upstream operations need two samples on each axis even for a window entirely in the border
  const int x = out->x - left, y = out->y - top;
  const int min_w = MIN(iw, 2), min_h = MIN(ih, 2);
  const int sx = CLAMP(x, 0, iw - min_w), sy = CLAMP(y, 0, ih - min_h);
  const int margin_x = MIN(left, bw - left);
  const int margin_y = MIN(top, bh - top);
  const int margin = MIN(margin_x, margin_y);
  const int size = roundf(margin * frame_size);
  const int gap = size ? roundf((margin - size) * frame_offset) : 0;
  const int outer = gap + size;
  // keep a fully offset frame flush with the canvas despite rounding of the two margins
  const gboolean flush = size && frame_offset == 1.f;
  return (dt_iop_border_positions_t){
    .image = { left, top, iw, ih, scale },
    .input = { sx, sy, MAX(min_w, MIN(iw, x + out->width) - sx),
               MAX(min_h, MIN(ih, y + out->height) - sy), scale },
    .gap = gap, .outer = outer,
    .right = flush && margin_x - margin < 2 ? (int)ceilf(piece->buf_out.width * scale) : left + iw + outer,
    .bottom = flush && margin_y - margin < 2 ? (int)ceilf(piece->buf_out.height * scale) : top + ih + outer
  };
}

void dt_iop_border_transform(const dt_iop_border_positions_t *binfo, const gboolean back,
                             float *const restrict points, const size_t count)
{
  const int dx = back ? -binfo->image.x : binfo->image.x;
  const int dy = back ? -binfo->image.y : binfo->image.y;
  DT_OMP_FOR(if(count > 100))
  for(size_t i = 0; i < count * 2; i += 2)
  {
    points[i] += dx;
    points[i + 1] += dy;
  }
}

int dt_iop_border_process(const dt_halide_call_t *call, const dt_iop_border_positions_t *binfo,
                          const float *color, const float *frame_color)
{
  const dt_iop_roi_t *const image = &binfo->image;
  return call->backend->borders(call->input, image->x, image->y, image->width, image->height,
                                binfo->gap, binfo->outer, binfo->right, binfo->bottom,
                                color[0], color[1], color[2], frame_color[0], frame_color[1],
                                frame_color[2], call->output);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

