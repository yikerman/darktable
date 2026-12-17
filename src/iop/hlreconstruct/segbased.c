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

/*
Segmentation based highlight reconstruction Version 2

** Overview **

V2 of the segmentation based highlight reconstruction algorithm works for bayer and xtrans sensors.
It has been developed in collaboration by Iain and garagecoder from the gmic team and Hanno Schwalm from dt.

The original idea was presented by Iain in pixls.us in: https://discuss.pixls.us/t/highlight-recovery-teaser/17670
and has been extensively discussed over the last year, a number of different approaches have been evaluated.

** Main ideas **

The algorithm follows these basic ideas:
1. We approximate each of the red, green and blue color channels from sensor data in a 3x3 photosite region.
2. We analyse all data on the channels independently.
3. We want to keep details as much as possible
4. In all 3 color planes we look for isolated areas being clipped (segments).
   These segments also include the unclipped photosites at the borders, we also use these locations for estimating the global chrominance.
   Inside these segments we look for a candidate to represent the value we take for restoration.
   Choosing the candidate is done at all non-clipped locations of a segment, the best candidate is selected via a weighting
   function - the weight is derived from
   - the local standard deviation in a 5x5 area and
   - the median value of unclipped positions in a 3x3 area.
   The best candidate points to the location in the color plane holding the reference value.
   If there is no good candidate we use an averaging approximation over the whole segment with correction of chrominance.
5. A core principle is to inpaint pseudo-chromacity, calculated by subtracting opponent channel means rather than luminance.
6. Cube root is used instead of logarithm for better stability, which suffices for an estimate.

The chosen segmentation algorithm works like this:
1. Do the segmentation for every color plane.
2. To combine small segments for a shared candidate we use a morphological closing operation, the radius of that UI op
   can be chosen interactively between 0 and 8.
3. The segmentation algorithm uses a modified floodfill, it also takes care of the surrounding rectangle of every segment
   and marks the segment borders.
4. After segmentation we check every segment for
   - the segment's best candidate via the weighting function
   - the candidates location
*/

/* Rebuild algorithm
  In areas with all planes clipped we try to reconstruct (hopefully a good guess) data based on the border gradients and the
  segment's size - here we use a distance transformation.
  What do we need to do so?
  1. We need a "luminance" plane, we use Y0 for this.
  2. We have an additional mask holding information about all-channels-clipped
  3. Based on the Y0 data and all-clipped info we prepare a gradient plane.
  4. We also do a segmentation for the all-clipped data.

  After this preparation steps we reconstruct data for every segment.
  1. Calculate average gradients in an iterative loop for every distance value.
     The new gradients calculation uses the distance and averaged gradients of the last iterative step.
     By doing so we avoid direction problems.
  2. Do a box-blur to suppress ridges, the radius depends on segment size.
  3. Possibly add some noise.
  4. Do a sigmoid correction suppressing artefacts at the borders
     and write back data from this segment to the gradients plane.

  The UI offers
  1. A drop down menu defining the recovery mode
  2. strength slider - this also has a mask button
  3. noise slider
*/

#define HL_BORDER 8

static int _segment_slots(const dt_dev_pixelpipe_t *pipe)
{
  const int limit = (pipe->iwidth * pipe->iheight) * sqrf(pipe->iscale) / 4000;
  return CLAMP(limit, 256, DT_SEG_ID_MASK - 2);
}

static inline float _local_std_deviation(const float *p, const int w)
{
  const int w2 = 2*w;
  const float av =
      (p[-w2-1] + p[-w2] + p[-w2+1] +
       p[-w-2]  + p[-w-1]  + p[-w]  + p[-w+1]  + p[-w+2] +
       p[-2]    + p[-1]    + p[0]   + p[1]     + p[2] +
       p[w-2]   + p[w-1]   + p[w]   + p[w+1]   + p[w+2] +
       p[w2-1]  + p[w2]  + p[w2+1]) / 21.0f;
  return sqrtf(
      (sqrf(p[-w2-1]-av) + sqrf(p[-w2]-av)  + sqrf(p[-w2+1]-av) +
       sqrf(p[-w-2]-av)  + sqrf(p[-w-1]-av) + sqrf(p[-w]-av)  + sqrf(p[-w+1]-av)  + sqrf(p[-w+2]-av) +
       sqrf(p[-2]-av)    + sqrf(p[-1]-av)   + sqrf(p[0]-av)   + sqrf(p[1]-av)     + sqrf(p[2]-av) +
       sqrf(p[w-2]-av)   + sqrf(p[w-1]-av)  + sqrf(p[w]-av)   + sqrf(p[w+1]-av)   + sqrf(p[w+2]-av) +
       sqrf(p[w2-1]-av)  + sqrf(p[w2]-av)   + sqrf(p[w2+1]-av)) / 21.0f);
}

static float _calc_weight(const float *s, const size_t loc, const int w, const float clipval)
{
  const float smoothness = fmaxf(0.0f, 1.0f - 10.0f * sqrtf(_local_std_deviation(&s[loc], w)));
  float val = 0.0f;
  for(int y = -1; y < 2; y++)
  {
    for(int x = -1; x < 2; x++)
      val += s[loc + y*w + x];
  }
  val = val / (9.0f * clipval);
  /** val is now the normalized medium at the tested position.
      The weight for being the best candidate is much better if close
      to clip level and certainly zero if above clip.
      Why do we test smoothness at all?
      At the borders of unclipped to clipped transitions we often have noisy signals
      and we want the image section with a smooth hue gradient.
      This is also very important to stabilize the segments candidate vs clip threshold.
  */
  const float sval = val < 1.0f ? sqrf(val) : 0.0f;
  return sval * smoothness;
}

static void _calc_plane_candidates(const float *planes,
                                   const size_t stride,
                                   const int channel,
                                   dt_iop_segmentation_t *seg,
                                   const float clipval,
                                   const float badlevel)
{
  const float *const plane = planes + channel * stride;
  DT_OMP_PRAGMA(parallel for num_threads(darktable.num_openmp_threads) default(firstprivate) schedule(dynamic))
  for(uint32_t id = 2; id < seg->nr; id++)
  {
    seg->val1[id] = 0.0f;
    seg->val2[id] = 0.0f;
    // avoid very small segments
    if((seg->ymax[id] - seg->ymin[id] > 2) && (seg->xmax[id] - seg->xmin[id] > 2))
    {
      size_t testref = 0;
      float testweight = 0.0f;
      // make sure we don't calc a candidate from duplicated border data
      for(int row = MAX(seg->border+2, seg->ymin[id]-2); row < MIN(seg->height - seg->border-2, seg->ymax[id]+3); row++)
      {
        for(int col = MAX(seg->border+2, seg->xmin[id]-2); col < MIN(seg->width - seg->border-2, seg->xmax[id]+3); col++)
        {
          const size_t pos = row * seg->width + col;
          const uint32_t sid = _get_segment_id(seg, pos);
          if((sid == id) && (plane[pos] < clipval))
          {
            const float wht = _calc_weight(plane, pos, seg->width, clipval) * ((seg->data[pos] & DT_SEG_ID_MASK) ? 1.0f : 0.75f);
            if(wht > testweight)
            {
              testweight = wht;
              testref = pos;
            }
          }
        }
      }
      if(testref && (testweight > 1.0f - badlevel)) // We have found a reference location
      {
        float sum  = 0.0f;
        float pix = 0.0f;
        const float weights[5][5] = {
          { 1.0f,  4.0f,  6.0f,  4.0f, 1.0f },
          { 4.0f, 16.0f, 24.0f, 16.0f, 4.0f },
          { 6.0f, 24.0f, 36.0f, 24.0f, 6.0f },
          { 4.0f, 16.0f, 24.0f, 16.0f, 4.0f },
          { 1.0f,  4.0f,  6.0f,  4.0f, 1.0f }};
        for(int y = -2; y < 3; y++)
        {
          for(int x = -2; x < 3; x++)
          {
            const size_t pos = testref + y*seg->width + x;
            const gboolean unclipped = plane[pos] < clipval;
            sum += unclipped ? plane[pos] * weights[y+2][x+2] : 0.0f;
            pix += unclipped ? weights[y+2][x+2] : 0.0f;
          }
        }
        const float av = sum / fmaxf(1.0f, pix);
        if(av > 0.125f * clipval)
        {
          seg->val1[id] = fminf(clipval, av);
          seg->val2[id] = .5f * (planes[((channel + 1) % 3) * stride + testref]
                                + planes[((channel + 2) % 3) * stride + testref]);
          seg->data[testref] |= DT_SEG_ID_CANDIDATE;
        }
      }
    }
  }
}

static float _segment_maxdistance(float *distance,
                                  dt_iop_segmentation_t *seg,
                                  const uint32_t id)
{
  const int xmin = MAX(seg->xmin[id]-2, seg->border);
  const int xmax = MIN(seg->xmax[id]+3, seg->width - seg->border);
  const int ymin = MAX(seg->ymin[id]-2, seg->border);
  const int ymax = MIN(seg->ymax[id]+3, seg->height - seg->border);
  float max_distance = 0.0f;

  DT_OMP_FOR(reduction(max : max_distance) collapse(2))
  for(int row = ymin; row < ymax; row++)
  {
    for(int col = xmin; col < xmax; col++)
    {
      const size_t v = (size_t)row * seg->width + col;
      if(id == seg->data[v])
        max_distance = fmaxf(max_distance, distance[v]);
    }
  }
  return max_distance;
}

static float _segment_attenuation(dt_iop_segmentation_t *seg, const uint32_t id, const int mode)
{
  const float attenuate[NUM_RECOVERY_MODES] = { 0.0f, 1.7f, 1.0f, 1.7f, 1.0f, 1.0f, 1.0f};
  if(mode < DT_RECOVERY_MODE_ADAPT)
    return attenuate[mode];
  else
  {
    const float maxdist = fmaxf(1.0f, seg->val1[id]);
    return fminf(1.7f, 0.9f + (3.0f / maxdist));
  }
}

static float _segment_correction(dt_iop_segmentation_t *seg,
                                 const uint32_t id,
                                 const int mode,
                                 const int recovery_close)
{
  const float correction = _segment_attenuation(seg, id, mode);
  return correction - 0.1f * (float)recovery_close;
}

static void _calc_distance_ring(const int xmin,
                                const int xmax,
                                const int ymin,
                                const int ymax,
                                float *gradient,
                                float *distance,
                                const float attenuate,
                                const float dist,
                                dt_iop_segmentation_t *seg,
                                const uint32_t id)
{
  DT_OMP_FOR(collapse(2))
  for(int row = ymin; row < ymax; row++)
  {
    for(int col = xmin; col < xmax; col++)
    {
      const size_t v = (size_t)row * seg->width + col;
      const float dv = distance[v];
      if((dv >= dist) && (dv < dist + 1.5f) && (id == seg->data[v]))
      {
        float grd = 0.0f;
        float cnt = 0.0f;
        for(int y = -2; y < 3; y++)
        {
          for(int x = -2; x < 3; x++)
          {
            size_t p = (size_t)v + x + (seg->width * y);
            const float dd = distance[p];
            if((dd >= dist - 1.5f) && (dd < dist))
            {
              cnt += 1.0f;
              grd += gradient[p];
            }
          }
        }
        if(cnt > 0.0f)
          gradient[v] = fminf(1.5f, (grd / cnt) * (1.0f + 1.0f / powf(distance[v], attenuate)));
      }
    }
  }
}

static int _segment_gradients(const dt_halide_backend_t *backend,
                              float *distance,
                              float *gradient,
                              float *tmp,
                              const int mode,
                              dt_iop_segmentation_t *seg,
                              const uint32_t id,
                              const int recovery_close)
{
  const int xmin = MAX(seg->xmin[id]-1, seg->border);
  const int xmax = MIN(seg->xmax[id]+2, seg->width - seg->border);
  const int ymin = MAX(seg->ymin[id]-1, seg->border);
  const int ymax = MIN(seg->ymax[id]+2, seg->height - seg->border);
  const float attenuate = _segment_attenuation(seg, id, mode);
  const float strength = _segment_correction(seg, id, mode, recovery_close);

  float maxdist = 1.5f;
  while(maxdist < seg->val1[id])
  {
    _calc_distance_ring(xmin, xmax, ymin, ymax, gradient, distance, attenuate, maxdist, seg, id);
    maxdist += 1.5f;
  }

  const int radius = maxdist > 4.0f ? MIN((int)maxdist, 15) : 0;
  const dt_iop_roi_t rect = { .width = xmax - xmin, .height = ymax - ymin };
  const size_t start = (size_t)ymin * seg->width + xmin;
  dt_halide_buffer_t window, labels, smoothed;
  dt_halide_bind_channels(&window, &rect, gradient + start, 1);
  dt_halide_bind_channels(&labels, &rect, seg->data + start, 1);
  dt_halide_bind_channels(&smoothed, &rect, tmp, 1);
  window.shape[1].stride = labels.shape[1].stride = seg->width;
  labels.buffer.type.code = halide_type_uint;
  const int err = backend->highlights_smooth(&window.buffer, &labels.buffer, id, radius, strength,
                                              &smoothed.buffer);
  return err ? err : backend->copy_window(&smoothed.buffer, 0, 0, &window.buffer);
}

static void _add_poisson_noise(float *lum,
                               dt_iop_segmentation_t *seg,
                               const uint32_t id,
                               const float noise_level)
{
  const int xmin = MAX(seg->xmin[id], seg->border);
  const int xmax = MIN(seg->xmax[id]+1, seg->width - seg->border);
  const int ymin = MAX(seg->ymin[id], seg->border);
  const int ymax = MIN(seg->ymax[id]+1, seg->height - seg->border);
  uint32_t DT_ALIGNED_ARRAY state[4] = { splitmix32(ymin), splitmix32(xmin), splitmix32(1337), splitmix32(666) };
  xoshiro128plus(state);
  xoshiro128plus(state);
  xoshiro128plus(state);
  xoshiro128plus(state);
  for(int row = ymin; row < ymax; row++)
  {
    for(int col = xmin; col < xmax; col++)
    {
      const size_t v = (size_t)row * seg->width + col;
      if(seg->data[v] == id)
      {
        const float pnoise = poisson_noise(lum[v] * noise_level, noise_level, col & 1, state);
        lum[v] += pnoise;
      }
    }
  }
}

static int _process_segmentation(const dt_dev_pixelpipe_iop_t *piece,
                                 const dt_halide_call_t *call,
                                 halide_buffer_t *opposed)
{
  const dt_iop_highlights_data_t *const data = piece->data;
  const dt_iop_highlights_params_t *const d = &data->params;
  const dt_highlights_input_t *const p = &data->input;
  const dt_halide_backend_t *const backend = call->backend;
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  const float *const wb = piece->dsc_in.temperature.coeffs;
  dt_aligned_pixel_t clips, roots;
  for_three_channels(c)
  {
    clips[c] = fmaxf(.1f, p->clip) * wb[c];
    roots[c] = cbrtf(clips[c] * p->correction[c]);
  }

  const int closing[NUM_RECOVERY_MODES] = { 0, 0, 0, 2, 2, 0, 2 };
  const int recovery_close = closing[d->recovery];
  const int slots = _segment_slots(pipe);
  const int width = call->input->dim[0].extent, height = call->input->dim[1].extent;
  const dt_iop_roi_t grid = { .x = -HL_BORDER, .y = -HL_BORDER,
                             .width = dt_round_size(width / 3, 2) + 2 * HL_BORDER,
                             .height = dt_round_size(height / 3, 2) + 2 * HL_BORDER };
  const size_t stride = dt_round_size((size_t)grid.width * grid.height, 64);
  int err = halide_error_code_out_of_memory;
  float *const work = dt_calloc_align_float(5 * stride);
  uint32_t *ids = NULL;
  int *bounds = NULL;
  float *values = NULL;
  if(!work) goto finish;

  dt_halide_buffer_t planes, summary;
  int32_t counts[2];
  dt_halide_bind_channels(&planes, &grid, work, 1);
  planes.shape[2] = (halide_dimension_t){ 0, 3, stride, 0 };
  dt_halide_bind_channels(&summary, &(dt_iop_roi_t){ .width = 1, .height = 1 }, counts, 2);
  summary.buffer.type.code = halide_type_int;
  err = backend->highlights_planes(opposed, SENSOR_ARGS(p), RGB_ARGS(p->correction), RGB_ARGS(roots),
                                    &planes.buffer, &summary.buffer);
  if(err) goto finish;
  if(counts[0] < 20 && piece->plan.display == DT_HIGHLIGHTS_MASK_OFF)
  {
    err = backend->copy_window(opposed, 0, 0, call->output);
    goto finish;
  }

  // the host flood fill and the image kernels share planar labels and a pair
  // of candidate values per component. The fourth plane covers all colors
  ids = dt_alloc_align_type(uint32_t, 4 * stride);
  bounds = dt_alloc_align_int(4 * 4 * slots);
  values = dt_calloc_align_float(4 * 2 * slots);
  if(!ids || !bounds || !values)
  {
    err = halide_error_code_out_of_memory;
    goto finish;
  }
  dt_halide_buffer_t labels, candidates;
  dt_halide_bind_channels(&labels, &grid, ids, 1);
  labels.shape[2] = (halide_dimension_t){ 0, 4, stride, 0 };
  labels.buffer.type.code = halide_type_uint;
  dt_halide_bind_channels(&candidates, &(dt_iop_roi_t){ .width = slots, .height = 2 }, values, 1);
  candidates.shape[2] = (halide_dimension_t){ 0, 4, 2 * slots, 0 };
  err = backend->highlights_combine(&planes.buffer, RGB_ARGS(roots), d->combine, recovery_close,
                                    &labels.buffer);
  if(err) goto finish;

  dt_iop_segmentation_t segments[4];
  for(int k = 0; k < 4; k++)
  {
    int *const box = bounds + 4 * k * slots;
    float *const pair = values + 2 * k * slots;
    segments[k] = (dt_iop_segmentation_t){
      .data = ids + k * stride, .nr = 2, .slots = slots, .border = HL_BORDER + 1,
      .width = grid.width, .height = grid.height, .val1 = pair, .val2 = pair + slots,
      .xmin = box, .xmax = box + slots, .ymin = box + 2 * slots, .ymax = box + 3 * slots
    };
  }
  DT_OMP_FOR_CAP_THREADS(3, shared(segments))
  for(int k = 0; k < 3; k++)
    _segmentize_plane(&segments[k]);
  for(int k = 0; k < 3; k++)
    _calc_plane_candidates(work, stride, k, &segments[k], roots[k], d->candidating);

  const gboolean display = piece->plan.display != DT_HIGHLIGHTS_MASK_OFF && dt_pipe_is_full(pipe);
  const gboolean recover = d->recovery != DT_RECOVERY_MODE_OFF && d->strength > 0.f && counts[1];
  dt_halide_buffer_t luminance, distance, gradient, initial;
  dt_halide_bind_channels(&luminance, &grid, work + 3 * stride, 1);
  dt_halide_bind_channels(&distance, &grid, work + 4 * stride, 1);
  // gradient recovery reuses the three color planes in reverse order
  dt_halide_bind_channels(&initial, &grid, work + 2 * stride, 1);
  dt_halide_bind_channels(&gradient, &grid, work + stride, 1);
  if(recover || display)
  {
    err = backend->highlights_luminance(call->input, SENSOR_ARGS(p), RGB_ARGS(clips), RGB_ARGS(p->correction),
                                        &labels.buffer, &candidates.buffer, &planes.buffer, RGB_ARGS(wb),
                                        DT_DISTANCE_TRANSFORM_MAX, &luminance.buffer, &distance.buffer);
    if(err) goto finish;
  }

  float strength = 0.f;
  dt_iop_segmentation_t *const all = &segments[3];
  if(recover && dt_image_distance_transform(NULL, work + 4 * stride, grid.width, grid.height,
                                            1.f, DT_DISTANCE_TRANSFORM_NONE) > 3.f)
  {
    _segmentize_plane(all);
    planes.shape[2].extent = 2;
    err = backend->highlights_initial(&luminance.buffer, &distance.buffer, &planes.buffer, &initial.buffer);
    if(err) goto finish;
    for(uint32_t id = 2; id < all->nr; id++)
    {
      all->val1[id] = _segment_maxdistance(work + 4 * stride, all, id);
      if(all->val1[id] > 2.f)
      {
        err = _segment_gradients(backend, work + 4 * stride, work + 2 * stride, work,
                                 d->recovery, all, id, recovery_close);
        if(err) goto finish;
      }
    }
    err = backend->highlights_blur(&initial.buffer, &gradient.buffer);
    if(err) goto finish;
    if(d->noise_level > 0.f)
      for(uint32_t id = 2; id < all->nr; id++)
        if(all->val1[id] > 3.f)
          _add_poisson_noise(work + stride, all, id, d->noise_level);
    strength = d->strength;
  }

  if(display)
    err = backend->highlights_display(call->input, SENSOR_ARGS(p), &labels.buffer, &candidates.buffer,
                                      &luminance.buffer, &gradient.buffer, piece->plan.display, strength, call->output);
  else
    err = backend->highlights_render(call->input, SENSOR_ARGS(p), RGB_ARGS(clips), RGB_ARGS(p->correction),
                                     &labels.buffer, &candidates.buffer, opposed, &distance.buffer,
                                     &gradient.buffer, strength, 2.f + recovery_close, call->output);

  dt_print(DT_DEBUG_PIPE, "[segmentation report %-12s] %5.1fMpix, segments: %3i red, %3i green, %3i blue, %3i all, %4i allowed",
           dt_dev_pixelpipe_type_to_str(pipe->type), (float)(width * height) / 1.0e6f,
           segments[0].nr-2, segments[1].nr-2, segments[2].nr-2, all->nr-2, slots-2);

finish:
  dt_free_align(values);
  dt_free_align(bounds);
  dt_free_align(ids);
  dt_free_align(work);
  return err;
}
