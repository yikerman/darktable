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

#define SWAP(a, b)                                                                                           \
  {                                                                                                          \
    const float tmp = (b);                                                                                   \
    (b) = (a);                                                                                               \
    (a) = tmp;                                                                                               \
  }

#define SWAPmed(I, J)                                                                                        \
  if(med[I] > med[J]) SWAP(med[I], med[J])

static void color_smoothing(float *out,
                            const int width,
                            const int height,
                            const int num_passes)
{
  const int width4 = 4 * width;
  for(int pass = 0; pass < num_passes; pass++)
  {
    for(int c = 0; c < 3; c += 2)
    {
      {
        float *outp = out;
        for(int j = 0; j < height; j++)
          for(int i = 0; i < width; i++, outp += 4) outp[3] = outp[c];
      }
      DT_OMP_FOR()
      for(int j = 1; j < height - 1; j++)
      {
        float *outp = out + (size_t)4 * j * width + 4;
        for(int i = 1; i < width - 1; i++, outp += 4)
        {
          float med[9] = {  outp[-width4 - 4 + 3] - outp[-width4 - 4 + 1],
                            outp[-width4 + 0 + 3] - outp[-width4 + 0 + 1],
                            outp[-width4 + 4 + 3] - outp[-width4 + 4 + 1],
                            outp[-4 + 3]          - outp[-4 + 1],
                            outp[+0 + 3]          - outp[+0 + 1],
                            outp[+4 + 3]          - outp[+4 + 1],
                            outp[+width4 - 4 + 3] - outp[+width4 - 4 + 1],
                            outp[+width4 + 0 + 3] - outp[+width4 + 0 + 1],
                            outp[+width4 + 4 + 3] - outp[+width4 + 4 + 1] };
          /* optimal 9-element median search */
          SWAPmed(1, 2);
          SWAPmed(4, 5);
          SWAPmed(7, 8);
          SWAPmed(0, 1);
          SWAPmed(3, 4);
          SWAPmed(6, 7);
          SWAPmed(1, 2);
          SWAPmed(4, 5);
          SWAPmed(7, 8);
          SWAPmed(0, 3);
          SWAPmed(5, 8);
          SWAPmed(4, 7);
          SWAPmed(3, 6);
          SWAPmed(1, 4);
          SWAPmed(2, 5);
          SWAPmed(4, 7);
          SWAPmed(4, 2);
          SWAPmed(6, 4);
          SWAPmed(4, 2);
          outp[c] = fmaxf(0.0f, med[4] + outp[1]);
        }
      }
    }
  }
}
#undef SWAP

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

DT_OMP_DECLARE_SIMD(aligned(in, out : 64))
static void demosaic_box3(float *const restrict out,
                          const float *const restrict in,
                          const int width,
                          const int height,
                          const uint32_t filters,
                          const uint8_t(*const xtrans)[6])
{
  DT_OMP_FOR()
  for(int row = 0; row < height; row++)
  {
    for(int col = 0; col < width; col++)
    {
      dt_aligned_pixel_t sum = { 0.0f, 0.0f, 0.0f, 0.0f };
      dt_aligned_pixel_t cnt = { 0.0f, 0.0f, 0.0f, 0.0f };
      for(int y = row-1; y < row+2; y++)
      {
        for(int x = col-1; x < col+2; x++)
        {
          if(x >= 0 && y >= 0 && x < width && y < height)
          {
            const int color = (filters == 9u) ? FCNxtrans(y, x, xtrans) : FC(y, x, filters);
            sum[color] += MAX(0.0f, in[(size_t)width*y +x]);
            cnt[color] += 1.0f;
          }
        }
      }
      for_each_channel(c)
        out[((size_t)row * width + col)*4 + c] = sum[c] / MAX(1.0f, cnt[c]);
    }
  }
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

