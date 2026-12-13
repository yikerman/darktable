/*
    This file is part of darktable,
    Copyright (C) 2022-2026 darktable developers.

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

/* The refavg values are calculated in raw-RGB-cube3 space
   We calculate all color channels in the 3x3 photosite area, this can be understaood as a "superpixel",
   the "asking" location is in the centre.
   As this works for bayer and xtrans sensors we don't have a fixed ratio but calculate the average
   for every color channel first.
   refavg for one of red, green or blue is defined as means of both other color channels (opposing).

   The basic idea / observation for the _process_opposed algorithm is, the refavg is a good estimate
   for any clipped color channel in the vast majority of images, working mostly fine both for small specular
   highlighted spots and large areas.

   The correction via some sort of global chrominance further helps to correct color casts.
   The chrominace data are taken from the areas morphologically very close to clipped data.
   Failures of the algorithm (color casts) are in most cases related to
    a) very large differences between optimal white balance coefficients vs what we have as D65 in the darktable pipeline
    b) complicated lightings so the gradients are not well related
    c) a wrong whitepoint setting in the rawprepare module.
    d) the maths might not be best

   Again the algorithm has been developed in collaboration by @garagecoder and @Iain from gmic team and @jenshannoschwalm from dt.
*/

static inline float _calc_linear_refavg(const float *in, const int color)
{
  const dt_aligned_pixel_t ins = { cbrtf(fmaxf(0.0f, in[0])), cbrtf(fmaxf(0.0f, in[1])), cbrtf(fmaxf(0.0f, in[2])), 0.0f };
  const dt_aligned_pixel_t opp = { 0.5f*(ins[1]+ins[2]), 0.5f*(ins[0]+ins[2]), 0.5f*(ins[0]+ins[1]), 0.0f};

  return fcube(opp[color]);
}

static inline size_t _raw_to_cmap(const size_t width, const size_t height, const size_t row, const size_t col)
{
  return CLAMP(row / 3, 0, height - 1) * width + CLAMP(col / 3, 0, width - 1);
}

static inline char _mask_dilated(const char *in, const size_t w1)
{
  if(in[0])
    return 1;

  if(in[-w1-1] | in[-w1] | in[-w1+1] | in[-1] | in[1] | in[w1-1] | in[w1] | in[w1+1])
    return 1;

  const size_t w2 = 2*w1;
  const size_t w3 = 3*w1;
  return (in[-w3-2] | in[-w3-1] | in[-w3]   | in[-w3+1] | in[-w3+2] |
          in[-w2-3] | in[-w2-2] | in[-w2-1] | in[-w2]   | in[-w2+1] | in[-w2+2] | in[-w2+3] |
          in[-w1-3] | in[-w1-2] | in[-w1+2] | in[-w1+3] |
          in[-3]    | in[-2]    | in[2]     | in[3]     |
          in[w1-3]  | in[w1-2]  | in[w1+2]  | in[w1+3]  |
          in[w2-3]  | in[w2-2]  | in[w2-1]  | in[w2]    | in[w2+1]  | in[w2+2]  | in[w2+3] |
          in[w3-2]  | in[w3-1]  | in[w3]    | in[w3+1]  | in[w3+2]) ? 1 : 0;
}


typedef struct dt_opposed_input_t
{
  dt_aligned_pixel_t clips, correction;
  int mw, mh;
} dt_opposed_input_t;

static dt_opposed_input_t _opposed_input(const dt_dev_pixelpipe_iop_t *piece,
                                          const dt_iop_roi_t *roi, const float clip)
{
  const dt_iop_buffer_dsc_t *const dsc = &piece->pipe->dsc;
  const dt_dev_wb_t *const wb = &piece->pipe->wb;
  dt_opposed_input_t input = { .mw = MAX(1, roi->width / 3), .mh = MAX(1, roi->height / 3) };
  for_three_channels(c)
    input.clips[c] = clip * (dsc->temperature.enabled ? dsc->temperature.coeffs[c] : 1.f);
  dt_dev_wb_get_rgb_correction(wb, dt_dev_wb_late_correction(wb, dsc), input.correction);
  return input;
}

static dt_hash_t _opposed_hash(const dt_dev_pixelpipe_iop_t *piece)
{
  return dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_in, TRUE);
}

static gboolean _opposed_ready(const dt_dev_pixelpipe_iop_t *piece)
{
  return piece->analysis_hash != DT_INVALID_HASH && piece->analysis_hash == _opposed_hash(piece);
}

static void _opposed_result(dt_dev_pixelpipe_iop_t *piece, const gboolean clipped,
                            const double sums[3], const int counts[3])
{
  dt_iop_highlights_data_t *const data = piece->data;
  const int minimum = piece->filters ? 100 : 30;
  for_three_channels(c)
    data->chroma[c] = counts[c] > minimum ? (float)(sums[c] / counts[c]) : 0.f;
  data->clipped = clipped;
  piece->analysis_hash = _opposed_hash(piece);
  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE, "opposed chroma", piece->pipe, piece->module,
                piece->pipe->devid, NULL, NULL, "%12.7f (%d)%12.7f (%d)%12.7f (%d) clipped=%s",
                data->chroma[0], counts[0], data->chroma[1], counts[1], data->chroma[2], counts[2],
                STR_YESNO(clipped));
}

// a cell spans three photosites in each direction. The final cell also
// owns the remainder, as in _raw_to_cmap. One writer per cell avoids
// overlapping rows in the linear RAW mask
static gboolean _opposed_mask(const dt_dev_pixelpipe_iop_t *piece,
                              const dt_opposed_input_t *op, const float *input,
                              const dt_iop_roi_t *roi, char *mask)
{
  const int mw = op->mw, mh = op->mh;
  const size_t msize = (size_t)mw * mh;
  const uint32_t filters = piece->filters;
  gboolean clipped = FALSE;
  DT_OMP_FOR(reduction(| : clipped))
  for(int my = 0; my < mh; my++)
    for(int mx = 0; mx < mw; mx++)
    {
      const int bottom = my == mh - 1 ? roi->height : 3 * (my + 1);
      const int right = mx == mw - 1 ? roi->width : 3 * (mx + 1);
      char cell[3] = { 0 };
      if(filters)
      {
        for(int y = 3 * my; y < bottom; y++)
          for(int x = 3 * mx; x < right; x++)
          {
            const int c = fcol(y, x, filters, piece->xtrans);
            cell[c] |= input[(size_t)y * roi->width + x] >= op->clips[c];
          }
      }
      else
      {
        for(int y = 3 * my; y < bottom; y++)
          for(int x = 3 * mx; x < right; x++)
          {
            const float *const rgb = input + 4 * ((size_t)y * roi->width + x);
            for_three_channels(c) cell[c] |= rgb[c] >= op->clips[c];
          }
      }
      for_three_channels(c) mask[c * msize + my * mw + mx] = cell[c];
      clipped |= cell[0] | cell[1] | cell[2];
    }
  return clipped;
}

static void _opposed_chroma(dt_dev_pixelpipe_iop_t *piece, const dt_opposed_input_t *op,
                             const float *input, const dt_iop_roi_t *roi, const char *mask)
{
  const int width = roi->width, height = roi->height;
  const int mw = op->mw, mh = op->mh;
  const size_t msize = (size_t)mw * mh;
  const uint32_t filters = piece->filters;
  double sums[3] = { 0 };
  int counts[3] = { 0 };

  // only unclipped samples near a clipped photosite contribute
  if(filters)
  {
    DT_OMP_FOR(reduction(+ : sums, counts) collapse(2))
    for(int y = 0; y < height; y++)
      for(int x = 0; x < width; x++)
      {
        const int c = fcol(y, x, filters, piece->xtrans);
        const float value = input[(size_t)y * width + x];
        if(value < op->clips[c] && value > .2f * op->clips[c]
           && mask[c * msize + _raw_to_cmap(mw, mh, y, x)])
        {
          sums[c] += value - _calc_refavg(input, piece->xtrans, filters, y, x, roi, op->correction, TRUE);
          counts[c]++;
        }
      }
  }
  else
  {
    DT_OMP_FOR(reduction(+ : sums, counts))
    for(int y = 3; y < height - 3; y++)
      for(int x = 3; x < width - 3; x++)
      {
        const float *const rgb = input + 4 * ((size_t)y * width + x);
        for_three_channels(c)
        {
          if(rgb[c] > .2f * op->clips[c] && rgb[c] < op->clips[c]
             && mask[c * msize + _raw_to_cmap(mw, mh, y, x)])
          {
            sums[c] += rgb[c] - _calc_linear_refavg(rgb, c);
            counts[c]++;
          }
        }
      }
  }
  _opposed_result(piece, TRUE, sums, counts);
}

static void _opposed_analyze(dt_dev_pixelpipe_iop_t *piece, const dt_opposed_input_t *op,
                             const float *input, const dt_iop_roi_t *roi)
{
  if(_opposed_ready(piece)) return;
  const int mw = op->mw, mh = op->mh;
  const size_t msize = (size_t)mw * mh;
  char *const mask = dt_alloc_aligned(3 * msize);
  if(!mask)
  {
    piece->process_failed = TRUE;
    return;
  }
  if(_opposed_mask(piece, op, input, roi, mask))
  {
    char *const dilated = dt_alloc_aligned(3 * msize);
    if(dilated)
    {
      DT_OMP_FOR()
      for(int y = 0; y < mh; y++)
        for(int x = 0; x < mw; x++)
        {
          const gboolean interior = x >= 3 && y >= 3 && x < mw - 3 && y < mh - 3;
          for_three_channels(c)
          {
            const size_t index = c * msize + y * mw + x;
            dilated[index] = interior ? _mask_dilated(mask + index, mw) : mask[index];
          }
        }
      _opposed_chroma(piece, op, input, roi, dilated);
      dt_free_align(dilated);
    }
    else
      piece->process_failed = TRUE;
  }
  else
    _opposed_result(piece, FALSE, (double[3]){ 0 }, (int[3]){ 0 });
  dt_free_align(mask);
}

static void _process_linear_opposed(dt_dev_pixelpipe_iop_t *piece,
                                    const float *input, float *output,
                                    const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                                    const float clip)
{
  const dt_opposed_input_t op = _opposed_input(piece, roi_in, clip);
  _opposed_analyze(piece, &op, input, roi_in);
  if(piece->process_failed) return;

  const dt_iop_highlights_data_t *const data = piece->data;
  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, roi_out);
  DT_OMP_FOR()
  for(int y = 0; y < window.height; y++)
    for(int x = 0; x < window.width; x++)
    {
      const size_t src = 4 * ((size_t)(y + window.y) * roi_in->width + x + window.x);
      const size_t dst = 4 * ((size_t)y * window.width + x);
      for_three_channels(c)
      {
        const float value = fmaxf(0.f, input[src+c]);
        output[dst+c] = value >= op.clips[c]
          ? fmaxf(value, _calc_linear_refavg(input + src, c) + data->chroma[c]) : value;
      }
      output[dst + 3] = input[src + 3];
    }
}

static float *_process_opposed(dt_dev_pixelpipe_iop_t *piece, const float *input, float *output,
                               const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                               const gboolean keep, const float clip)
{
  const dt_opposed_input_t op = _opposed_input(piece, roi_in, clip);
  _opposed_analyze(piece, &op, input, roi_in);
  if(piece->process_failed) return NULL;

  const dt_iop_highlights_data_t *const data = piece->data;
  if(!data->clipped && !keep)
  {
    dt_iop_copy_image_roi(output, input, 1, roi_in, roi_out);
    return NULL;
  }

  // segmentation consumes the reconstructed sensor image before cropping
  float *const result = keep ? dt_alloc_align_float((size_t)roi_in->width * roi_in->height) : output;
  if(!result)
  {
    piece->process_failed = TRUE;
    return NULL;
  }
  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, keep ? roi_in : roi_out);
  const uint32_t filters = piece->filters;
  DT_OMP_FOR()
  for(int y = 0; y < window.height; y++)
    for(int x = 0; x < window.width; x++)
    {
      const int row = y + window.y, col = x + window.x;
      const size_t dst = (size_t)y * window.width + x;
      float value = 0.f;
      if(row >= 0 && col >= 0 && row < roi_in->height && col < roi_in->width)
      {
        const int c = fcol(row, col, filters, piece->xtrans);
        value = input[(size_t)row * roi_in->width + col];
        if(value >= op.clips[c])
        {
          const float ref = _calc_refavg(input, piece->xtrans, filters, row, col, roi_in, op.correction, TRUE);
          value = MAX(value, ref + data->chroma[c]);
        }
      }
      result[dst] = value;
    }
  if(keep) dt_iop_copy_image_roi(output, result, 1, roi_in, roi_out);
  return keep ? result : NULL;
}

#ifdef HAVE_OPENCL
static cl_int _opposed_analyze_cl(dt_dev_pixelpipe_iop_t *piece, const dt_opposed_input_t *op,
                                  cl_mem dev_in, cl_mem dev_xtrans, const dt_iop_roi_t *roi)
{
  if(_opposed_ready(piece)) return CL_SUCCESS;
  const dt_iop_highlights_global_data_t *const gd = piece->module->global_data;
  const int devid = piece->pipe->devid;
  const int mw = op->mw, mh = op->mh, msize = mw * mh;
  const uint32_t filters = piece->filters;

  // at most 50x50 samples per group, so the counts in a float8 are exact
  dt_opencl_local_buffer_t layout = {
    .xfactor = 1, .yfactor = 1, .cellsize = 8 * sizeof(float), .sizex = 16, .sizey = 16
  };
  cl_int err = dt_opencl_local_buffer_opt(devid, gd->kernel_highlights_chroma, &layout);
  if(err != CL_SUCCESS) return err;
  const size_t local[2] = { layout.sizex, layout.sizey };
  const size_t sizes[2] = { ROUNDUP(mw, layout.sizex), ROUNDUP(mh, layout.sizey) };
  const size_t groups = (sizes[0] / local[0]) * (sizes[1] / local[1]);
  const size_t bytes = groups * layout.cellsize;

  err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
  cl_mem mask = dt_opencl_alloc_device_buffer(devid, (size_t)3 * msize);
  cl_mem partials = dt_opencl_alloc_device_buffer(devid, bytes);
  float *host = NULL;
  if(!mask || !partials) goto finish;

  err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_highlights_initmask, mw, mh,
    CLARG(dev_in), CLARG(mask), CLARG(msize), CLARG(mw), CLARG(mh), CLARG(roi->width), CLARG(roi->height),
    CLARG(filters), CLARG(dev_xtrans), CLARG(op->clips));
  if(err != CL_SUCCESS) goto finish;
  err = dt_opencl_enqueue_kernel_2d_local_args(devid, gd->kernel_highlights_chroma, sizes, local,
    CLARG(dev_in), CLARG(mask), CLARG(partials), CLARG(msize), CLARG(mw), CLARG(mh),
    CLARG(roi->width), CLARG(roi->height), CLARG(filters), CLARG(dev_xtrans),
    CLARG(op->clips), CLARG(op->correction), CLLOCAL(local[0] * local[1] * layout.cellsize));
  if(err != CL_SUCCESS) goto finish;

  err = DT_OPENCL_SYSMEM_ALLOCATION;
  host = dt_alloc_aligned(bytes);
  if(!host) goto finish;
  err = dt_opencl_read_buffer_from_device(devid, host, partials, 0, bytes, TRUE);
  if(err != CL_SUCCESS) goto finish;

  int counts[3] = { 0 };
  double sums[3] = { 0 };
  gboolean clipped = FALSE;
  for(size_t k = 0; k < groups; k++)
  {
    const float *const group = host + 8 * k;
    clipped |= group[3] > 0.f;
    for_three_channels(c)
    {
      sums[c] += group[c];
      counts[c] += (int)group[c + 4];
    }
  }
  _opposed_result(piece, clipped, sums, counts);

finish:
  dt_opencl_release_mem_object(mask);
  dt_opencl_release_mem_object(partials);
  dt_free_align(host);
  return err;
}

static cl_int _process_opposed_cl(dt_dev_pixelpipe_iop_t *piece, cl_mem dev_in, cl_mem dev_out,
                                 const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                                 const float clip)
{
  const dt_iop_highlights_global_data_t *const gd = piece->module->global_data;
  const dt_iop_highlights_data_t *const data = piece->data;
  const int devid = piece->pipe->devid;
  const uint32_t filters = piece->filters;
  const dt_opposed_input_t op = _opposed_input(piece, roi_in, clip);
  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, roi_out);
  cl_mem dev_xtrans = NULL;
  if(filters == 9u)
  {
    dev_xtrans = dt_opencl_copy_host_to_device_constant(devid, sizeof(piece->xtrans), piece->xtrans);
    if(!dev_xtrans) return CL_MEM_OBJECT_ALLOCATION_FAILURE;
  }
  cl_int err = _opposed_analyze_cl(piece, &op, dev_in, dev_xtrans, roi_in);
  if(err != CL_SUCCESS) goto finish;

  if(!filters)
    err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_highlights_opposed_linear, window.width, window.height,
      CLARG(dev_in), CLARG(dev_out), CLARG(window.width), CLARG(window.height), CLARG(window.x), CLARG(window.y),
      CLARG(op.clips), CLARG(data->chroma));
  else if(data->clipped)
    err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_highlights_opposed, window.width, window.height,
      CLARG(dev_in), CLARG(dev_out), CLARG(window.width), CLARG(window.height),
      CLARG(roi_in->width), CLARG(roi_in->height), CLARG(window.x), CLARG(window.y),
      CLARG(filters), CLARG(dev_xtrans), CLARG(op.clips), CLARG(data->chroma), CLARG(op.correction));
  else
  {
    const size_t origin[2] = { window.x, window.y };
    const size_t region[2] = { window.width, window.height };
    err = dt_opencl_enqueue_copy_image(devid, dev_in, dev_out, origin, CLIMG_ORIGIN, region);
  }
finish:
  dt_opencl_release_mem_object(dev_xtrans);
  return err;
}
#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
