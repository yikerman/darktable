/*
    This file is part of darktable,
    Copyright (C) 2017-2023 darktable developers.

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

#include "common/dttypes.h"
#include "develop/imageop.h"

typedef struct dt_iop_border_positions_t
{
  dt_aligned_pixel_t bcolor;
  dt_aligned_pixel_t flcolor;
  int border_top;		// 0..bt is rows of top border outside the frameline
  int fl_top;			//bt..ft is the top frameline
  int image_top;		//ft..it is the top border inside the frameline
  int border_left;		// 0..bl is columns of left border outside the frameline
  int fl_left;			//bl..fl is the left frameline
  int image_left;		//fl..il is the left border inside the frameline
  int image_right;		//il..ir is the actual image area
  int fl_right;			//ir..fr is the right border inside the frameline
  int border_right;		//fr..br is the right frameeline
  int width;			//br..width is the right border outside the frameline
  int image_bot;		//it..ib is the actual image area
  int fl_bot;			//ib..fb is the bottom border inside the frameline
  int border_bot;		//fb..bt is the frameline
  int height;			//bt..height is the bottom border outside the frameline
  dt_iop_roi_t input;
  int src_x, src_y; // first visible pixel within input
  int frame_size;
} dt_iop_border_positions_t;

dt_iop_border_positions_t dt_iop_border_layout(const dt_dev_pixelpipe_iop_t *piece,
                                               const dt_iop_roi_t *out,
                                               float pos_h, float pos_v,
                                               const float *color, const float *frame_color,
                                               float frame_size, float frame_offset);

void dt_iop_border_transform(const dt_iop_border_positions_t *binfo, gboolean back,
                             float *points, size_t count);

void dt_iop_copy_mask_with_border(float *out, const float *in,
                                  int stride, const dt_iop_border_positions_t *binfo);

void dt_iop_copy_image_with_border(float *out,
                                   const float *const in,
                                   const int stride,
                                   const dt_iop_border_positions_t *binfo);

#ifdef HAVE_OPENCL
int dt_iop_copy_image_with_border_cl(int devid, int kernel, cl_mem in, cl_mem out,
                                     const dt_iop_border_positions_t *binfo);
#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
