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
#include "common/imagebuf.h"
#include "develop/borders_helper.h"

// this will be called from inside an OpenMP parallel section, so no
// need to parallelize further
static inline void set_pixels(float *buf,
                              const dt_aligned_pixel_t color,
                              const int border_width)
{
  for(int i = 0; i < border_width; i++)
  {
    copy_pixel_nontemporal(buf + 4*i,  color);
  }
}

// this will be called from inside an OpenMP parallel section, so no
// need to parallelize further
static inline void copy_pixels(float *out,
                               const float *const in,
                               const int border_width)
{
  for(int i = 0; i < border_width; i++)
  {
    copy_pixel_nontemporal(out + 4*i, in + 4*i);
  }
}

void dt_iop_copy_image_with_border(float *out,
                                   const float *const in,
                                   const int stride,
                                   const dt_iop_border_positions_t *binfo)
{
  const int image_width = binfo->image_right - binfo->image_left;
  DT_OMP_FOR()
  for(size_t row = 0; row < binfo->height; row++)
  {
    float *outrow = out + 4 * row * binfo->width;
    if(row < binfo->border_top || row >= binfo->border_bot)
    {
      // top/bottom border outside the frameline: entirely the border color
      set_pixels(outrow, binfo->bcolor, binfo->width);
    }
    else if(row < binfo->fl_top || row >= binfo->fl_bot)
    {
      // top/bottom frameline
      set_pixels(outrow, binfo->bcolor, binfo->border_left);
      set_pixels(outrow + 4*binfo->border_left, binfo->flcolor,
                 binfo->border_right - binfo->border_left);
      set_pixels(outrow + 4*binfo->border_right, binfo->bcolor,
                 binfo->width - binfo->border_right);
    }
    else if(row < binfo->image_top || row >= binfo->image_bot)
    {
      // top/bottom border inside the frameline
      set_pixels(outrow, binfo->bcolor, binfo->border_left);
      set_pixels(outrow + 4*binfo->border_left, binfo->flcolor,
                 binfo->fl_left - binfo->border_left);
      set_pixels(outrow + 4*binfo->fl_left, binfo->bcolor,
                 binfo->fl_right - binfo->fl_left);
      set_pixels(outrow + 4*binfo->fl_right, binfo->flcolor,
                 binfo->border_right - binfo->fl_right);
      set_pixels(outrow + 4*binfo->border_right, binfo->bcolor,
                 binfo->width - binfo->border_right);
    }
    else
    {
      // image area: set left border (w/optional frame line), copy
      // image row, set right border (w/optional frame line) set outer
      // border
      set_pixels(outrow, binfo->bcolor, binfo->border_left);
      if(binfo->image_left > binfo->border_left)
      {
        // we have a frameline, so set it and the inner border
        set_pixels(outrow + 4*binfo->border_left, binfo->flcolor,
                   binfo->fl_left - binfo->border_left);
        set_pixels(outrow + 4*binfo->fl_left, binfo->bcolor,
                   binfo->image_left - binfo->fl_left);
      }
      // copy image row
      copy_pixels(outrow + 4*binfo->image_left,
                  in + 4 * ((row - binfo->image_top + binfo->src_y) * stride + binfo->src_x),
                  image_width);
      // set right border
      set_pixels(outrow + 4*binfo->image_right, binfo->bcolor,
                 binfo->fl_right - binfo->image_right);
      if(binfo->width > binfo->fl_right)
      {
        // we have a frameline, so set it and the outer border
        set_pixels(outrow + 4*binfo->fl_right, binfo->flcolor,
                   binfo->border_right - binfo->fl_right);
        set_pixels(outrow + 4*binfo->border_right, binfo->bcolor,
                   binfo->width - binfo->border_right);
      }
    }
  }
  // ensure that all streaming writes complete before we attempt to
  // read from the output buffer
  dt_omploop_sfence();
}

dt_iop_border_positions_t dt_iop_border_layout(const dt_dev_pixelpipe_iop_t *piece,
                                               const dt_iop_roi_t *out,
                                               const float pos_h, const float pos_v,
                                               const float *color, const float *frame_color,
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
  const int x = left - out->x;
  const int y = top - out->y;
  const int w = out->width;
  const int h = out->height;

  // upstream operations need two samples on each axis even for a window entirely in the border
  const int min_w = MIN(iw, 2);
  const int min_h = MIN(ih, 2);
  const int sx = CLAMP(-x, 0, iw - min_w);
  const int sy = CLAMP(-y, 0, ih - min_h);
  dt_iop_border_positions_t b = {
    .input = { sx, sy, MAX(min_w, MIN(iw, w - x) - sx),
               MAX(min_h, MIN(ih, h - y) - sy), scale },
    .src_x = CLAMP(-x, 0, iw - 1) - sx,
    .src_y = CLAMP(-y, 0, ih - 1) - sy,
    .width = w, .height = h,
    .image_left = CLAMP(x, 0, w),
    .image_top = CLAMP(y, 0, h),
    .image_right = CLAMP(x + iw, 0, w),
    .image_bot = CLAMP(y + ih, 0, h),
    .bcolor = { color[0], color[1], color[2], 1.f },
    .flcolor = { frame_color[0], frame_color[1], frame_color[2], 1.f }
  };

  const int margin_x = MIN(left, bw - left);
  const int margin_y = MIN(top, bh - top);
  const int margin = MIN(margin_x, margin_y);
  b.frame_size = roundf(margin * frame_size);
  const int gap = b.frame_size ? roundf((margin - b.frame_size) * frame_offset) : 0;
  const int outer = gap + b.frame_size;

  // clip each edge independently so the frame line can cross a tile with no image pixels
  b.fl_left = CLAMP(x - gap, 0, w);
  b.fl_top = CLAMP(y - gap, 0, h);
  b.fl_right = CLAMP(x + iw + gap, 0, w);
  b.fl_bot = CLAMP(y + ih + gap, 0, h);
  b.border_left = CLAMP(x - outer, 0, w);
  b.border_top = CLAMP(y - outer, 0, h);
  // keep a fully offset frame flush with the canvas despite rounding of the two margins
  b.border_right = b.frame_size && frame_offset == 1.f && margin_x - margin < 2 ? w : CLAMP(x + iw + outer, 0, w);
  b.border_bot = b.frame_size && frame_offset == 1.f && margin_y - margin < 2 ? h : CLAMP(y + ih + outer, 0, h);
  return b;
}

void dt_iop_border_transform(const dt_iop_border_positions_t *binfo, const gboolean back,
                             float *const restrict points, const size_t count)
{
  const int dx = back ? -binfo->image_left : binfo->image_left;
  const int dy = back ? -binfo->image_top : binfo->image_top;
  DT_OMP_FOR(if(count > 100))
  for(size_t i = 0; i < count * 2; i += 2)
  {
    points[i] += dx;
    points[i + 1] += dy;
  }
}

void dt_iop_copy_mask_with_border(float *const out, const float *const in,
                                  const int stride, const dt_iop_border_positions_t *binfo)
{
  dt_iop_image_fill(out, 0.f, binfo->width, binfo->height, 1);
  const int width = binfo->image_right - binfo->image_left;
  DT_OMP_FOR()
  for(int y = binfo->image_top; y < binfo->image_bot; y++)
  {
    float *const dst = out + (size_t)y * binfo->width + binfo->image_left;
    const float *const src = in + (size_t)(y - binfo->image_top + binfo->src_y) * stride + binfo->src_x;
    memcpy(dst, src, sizeof(float) * width);
  }
}

#ifdef HAVE_OPENCL
int dt_iop_copy_image_with_border_cl(const int devid, const int kernel, cl_mem in, cl_mem out,
                                     const dt_iop_border_positions_t *b)
{
  cl_int err = dt_opencl_enqueue_kernel_2d_args(devid, kernel, b->width, b->height,
    CLARG(out), CLARGINT(0), CLARGINT(0), CLARG(b->width), CLARG(b->height), CLARG(b->bcolor));
  if(err != CL_SUCCESS) return err;
  if(b->frame_size)
  {
    err = dt_opencl_enqueue_kernel_2d_args(devid, kernel, b->width, b->height,
      CLARG(out), CLARG(b->border_left), CLARG(b->border_top),
      CLARGINT(b->border_right - b->border_left), CLARGINT(b->border_bot - b->border_top), CLARG(b->flcolor));
    if(err != CL_SUCCESS) return err;
    err = dt_opencl_enqueue_kernel_2d_args(devid, kernel, b->width, b->height,
      CLARG(out), CLARG(b->fl_left), CLARG(b->fl_top),
      CLARGINT(b->fl_right - b->fl_left), CLARGINT(b->fl_bot - b->fl_top), CLARG(b->bcolor));
    if(err != CL_SUCCESS) return err;
  }
  const size_t region[2] = { b->image_right - b->image_left, b->image_bot - b->image_top };
  if(!region[0] || !region[1]) return CL_SUCCESS;
  const size_t src[2] = { b->src_x, b->src_y };
  const size_t dst[2] = { b->image_left, b->image_top };
  return dt_opencl_enqueue_copy_image(devid, in, out, src, dst, region);
}
#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

