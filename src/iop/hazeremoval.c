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

/*
    This module implements automatic single-image haze removal as
    described by K. He et al. in

    * Kaiming He, Jian Sun, and Xiaoou Tang, "Single Image Haze
      Removal Using Dark Channel Prior," IEEE Transactions on Pattern
      Analysis and Machine Intelligence, vol. 33, no. 12,
      pp. 2341-2353, Dec. 2011. DOI: 10.1109/TPAMI.2010.168

    * K. He, J. Sun, and X. Tang, "Guided Image Filtering," Lecture
      Notes in Computer Science, pp. 1-14, 2010. DOI:
      10.1007/978-3-642-15549-9_1
*/


#include "bauhaus/bauhaus.h"
#include "common/box_filters.h"
#include "common/darktable.h"
#include "common/guided_filter.h"
#include "common/imagebuf.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "gui/gtk.h"
#include "gui/accelerators.h"
#include "develop/tiling.h"
#include "iop/iop_api.h"

#ifdef HAVE_OPENCL
#include "common/opencl.h"
#endif

#include <float.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

//----------------------------------------------------------------------
// implement the module api
//----------------------------------------------------------------------

DT_MODULE_INTROSPECTION(3, dt_iop_hazeremoval_params_t)

typedef dt_aligned_pixel_t rgb_pixel;

typedef struct dt_iop_hazeremoval_params_t
{
  float strength; // $MIN: -1.0 $MAX: 1.0 $DEFAULT: 0.2
  float distance; // $MIN:  0.0 $MAX: 1.0 $DEFAULT: 0.2
  gboolean compatibility_mode; // $DEFAULT: FALSE
  gboolean adaptive; // $DEFAULT: TRUE
} dt_iop_hazeremoval_params_t;

typedef struct dt_iop_hazeremoval_data_t
{
  dt_iop_hazeremoval_params_t params;
  rgb_pixel A0;
  float distance_max;
} dt_iop_hazeremoval_data_t;

typedef struct dt_iop_hazeremoval_gui_data_t
{
  GtkWidget *strength;
  GtkWidget *distance;
} dt_iop_hazeremoval_gui_data_t;

typedef struct dt_iop_hazeremoval_global_data_t
{
  int kernel_hazeremoval_transision_map;
  int kernel_hazeremoval_box_min_x;
  int kernel_hazeremoval_box_min_y;
  int kernel_hazeremoval_box_max_x;
  int kernel_hazeremoval_box_max_y;
  int kernel_hazeremoval_dehaze;
  int kernel_hazeremoval_dark_channel;
  int kernel_hazeremoval_histogram;
  int kernel_hazeremoval_ambient_sums;
} dt_iop_hazeremoval_global_data_t;


const char *name()
{
  return _("haze removal");
}


const char *aliases()
{
  return _("dehaze|defog|smoke|smog");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("remove fog and atmospheric hazing from images"),
                                      _("corrective"),
                                      _("linear, RGB, scene-referred"),
                                      _("frequential, RGB"),
                                      _("linear, RGB, scene-referred"));
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING;
}


int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}


dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}


void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  piece->region = DT_DEV_REGION_WHOLE;
  piece->data = dt_calloc1_align_type(dt_iop_hazeremoval_data_t);
}


void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  dt_free_align(piece->data);
  piece->data = NULL;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_hazeremoval_data_t *const d = piece->data;
  d->params = *(const dt_iop_hazeremoval_params_t *)params;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  if(old_version == 1)
  {
    typedef struct dt_iop_hazeremoval_params_v1_t
    {
      float strength;
      float distance;
    } dt_iop_hazeremoval_params_v1_t;
    const dt_iop_hazeremoval_params_v1_t *o = old_params;

    dt_iop_hazeremoval_params_t *n = malloc(sizeof(dt_iop_hazeremoval_params_t));
    memcpy(n, o, sizeof(dt_iop_hazeremoval_params_v1_t));

    n->compatibility_mode = TRUE;
    n->adaptive = FALSE;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_hazeremoval_params_t);
    *new_version = 3;
    return 0;
  }

  if(old_version == 2)
  {
    typedef struct dt_iop_hazeremoval_params_v2_t
    {
      float strength;
      float distance;
      gboolean compatibility_mode;
    } dt_iop_hazeremoval_params_v2_t;
    const dt_iop_hazeremoval_params_v2_t *o = old_params;

    dt_iop_hazeremoval_params_t *n = malloc(sizeof(dt_iop_hazeremoval_params_t));
    memcpy(n, o, sizeof(dt_iop_hazeremoval_params_v2_t));

    n->adaptive = FALSE;
    *new_params = n;
    *new_params_size = sizeof(dt_iop_hazeremoval_params_t);
    *new_version = 3;
    return 0;
  }

  return 1;
}

void init_global(dt_iop_module_so_t *self)
{
  dt_iop_hazeremoval_global_data_t *gd = malloc(sizeof(*gd));
  const int program = 27; // hazeremoval.cl, from programs.conf
  gd->kernel_hazeremoval_transision_map =
    dt_opencl_create_kernel(program, "hazeremoval_transision_map");
  gd->kernel_hazeremoval_box_min_x =
    dt_opencl_create_kernel(program, "hazeremoval_box_min_x");
  gd->kernel_hazeremoval_box_min_y =
    dt_opencl_create_kernel(program, "hazeremoval_box_min_y");
  gd->kernel_hazeremoval_box_max_x =
    dt_opencl_create_kernel(program, "hazeremoval_box_max_x");
  gd->kernel_hazeremoval_box_max_y =
    dt_opencl_create_kernel(program, "hazeremoval_box_max_y");
  gd->kernel_hazeremoval_dehaze =
    dt_opencl_create_kernel(program, "hazeremoval_dehaze");
  gd->kernel_hazeremoval_dark_channel =
    dt_opencl_create_kernel(program, "hazeremoval_dark_channel");
  gd->kernel_hazeremoval_histogram =
    dt_opencl_create_kernel(program, "hazeremoval_histogram");
  gd->kernel_hazeremoval_ambient_sums =
    dt_opencl_create_kernel(program, "hazeremoval_ambient_sums");
  self->data = gd;
}


void cleanup_global(dt_iop_module_so_t *self)
{
  dt_iop_hazeremoval_global_data_t *gd = self->data;
  dt_opencl_free_kernel(gd->kernel_hazeremoval_transision_map);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_box_min_x);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_box_min_y);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_box_max_x);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_box_max_y);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_dehaze);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_dark_channel);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_histogram);
  dt_opencl_free_kernel(gd->kernel_hazeremoval_ambient_sums);
  free(self->data);
  self->data = NULL;
}


void gui_changed(dt_iop_module_t *self,
                 GtkWidget *w,
                 void *previous)
{
  dt_iop_hazeremoval_params_t *p = self->params;
  if(w)
  {
    p->compatibility_mode = FALSE;
    p->adaptive = TRUE;
  }
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_hazeremoval_gui_data_t *g = IOP_GUI_ALLOC(hazeremoval);

  g->strength = dt_bauhaus_slider_from_params(self, N_("strength"));
  gtk_widget_set_tooltip_text(g->strength, _("amount of haze reduction"));

  g->distance = dt_bauhaus_slider_from_params(self, N_("distance"));
  dt_bauhaus_slider_set_digits(g->distance, 3);
  gtk_widget_set_tooltip_text(g->distance,
                              _("limit haze removal up to a specific spatial depth"));
}


//----------------------------------------------------------------------
// module local functions and structures required by process function
//----------------------------------------------------------------------

typedef struct tile
{
  int left, right, lower, upper;
} tile;


typedef struct rgb_image
{
  float *data;
  int width, height, stride;
} rgb_image;


typedef struct const_rgb_image
{
  const float *data;
  int width, height, stride;
} const_rgb_image;

// swap the two floats that the pointers point to
static inline void _pointer_swap_f(float *a, float *b)
{
  float t = *a;
  *a = *b;
  *b = t;
}

// calculate the dark channel (minimal color component over a box of
// size (2*w+1) x (2*w+1) )
static void _dark_channel(const const_rgb_image img1,
                          const gray_image img2,
                          const int w)
{
  const size_t size = (size_t)img1.height * img1.width;
  const float *const restrict in_data = img1.data;
  float *const restrict out_data = img2.data;
  DT_OMP_FOR_SIMD(aligned(in_data, out_data: 64))
  for(size_t i = 0; i < size; i++)
  {
    const float *pixel = in_data + 4*i;
    float m = MIN(MIN(pixel[0], pixel[1]),pixel[2]);
    out_data[i] = m;
  }
  dt_box_min(img2.data, img2.height, img2.width, 1, w);
}


// calculate the transition map
static void _transition_map(const const_rgb_image img1,
                            const gray_image img2,
                            const int w,
                            const float *const A0,
                            const float strength)
{
  const size_t size = (size_t)img1.height * img1.width;
  const float *const restrict in_data = img1.data;
  float *const restrict out_data = img2.data;
  const dt_aligned_pixel_t A0_inv = { 1.0f / A0[0], 1.0f / A0[1], 1.0f / A0[2], 1.0f };
  DT_OMP_FOR_SIMD(aligned(in_data, out_data: 64))

  for(size_t i = 0; i < size; i++)
  {
    const float *pixel = in_data + 4*i;
    const float m = MIN(MIN(pixel[0] * A0_inv[0], pixel[1] * A0_inv[1]),
                        pixel[2] * A0_inv[2]);
    out_data[i] = 1.f - m * strength;
  }
  dt_box_max(img2.data, img2.height, img2.width, 1, w);
}


// partition the array [first, last) using the pivot value val, i.e.,
// reorder the elements in the range [first, last) in such a way that
// all elements that are less than the pivot precede the elements
// which are larger or equal the pivot
static float *_partition(float *first,
                         float *last,
                         const float val,
                         const gboolean compatibility_mode)
{
  if(compatibility_mode)
  {
    for(; first != last; ++first)
    {
      if(!((*first) < val)) break;
    }
    if(first == last) return first;
    for(float *i = first + 1; i != last; ++i)
    {
      if((*i) < val)
      {
        _pointer_swap_f(i, first);
        ++first;
      }
    }
    return first;
  }
  // last holds the pivot: the scan from the end starts below it, so it
  // is never swapped away before the caller moves it into place
  while(TRUE)
  {
    // scan from start until we find an element which needs to be swapped to the second half
    do
    {
      first++;
    } while(first < last && *first < val);
    // scan from end until we find an element which needs to be swapped to the first half
    do
    {
      last--;
    } while(first < last && *last > val);
    // if we didn't find anything to swap, return that position as the partitioning location
    if(first >= last)
      return first;
    // swap the out-of-place elements
    _pointer_swap_f(first, last);
  }
}

// quick select algorithm, arranges the range [first, last) such that
// the element pointed to by nth is the same as the element that would
// be in that position if the entire range [first, last) had been
// sorted, additionally, none of the elements in the range [nth, last)
// is less than any of the elements in the range [first, nth)
static void _quick_select(float *first,
                          float *nth,
                          float *last,
                          const gboolean compatibility_mode)
{
  if(first == last) return;
  for(;last > first+1;)
  {
    // select pivot by median of three heuristic for better performance
    float *p1 = first;
    // three distinct positions: with p3 at nth, nth == first left a value
    // larger than the pivot at first, where the partition never looks
    float *p3 = first + (last - first) / 2;
    float *pivot = last - 1; // put median in last to avoid additional swap

    if(!(*p1 < *pivot))
      _pointer_swap_f(p1, pivot);
    if(!(*p1 < *p3))
      _pointer_swap_f(p1, p3);
    if(!(*pivot < *p3))
      _pointer_swap_f(pivot, p3);

    float *new_pivot = _partition(first, last - 1, last[-1], compatibility_mode);
    if(compatibility_mode)
      pivot = p3; // old code simply assumed pivot would end up in middle
    else
      pivot = new_pivot;

    _pointer_swap_f(last - 1, pivot); // move pivot to its final place
    if(nth == pivot)
      break;
    else if(nth < pivot)
      last = pivot;
    else
      first = pivot + 1;
  }
}

// calculate diffusive ambient light and the maximal depth in the image
// depth is estimated by the local amount of haze and given in units of the
// characteristic haze depth, i.e., the distance over which object light is
// reduced by the factor exp(-1)
static float _ambient_light(const const_rgb_image img, const int w1, rgb_pixel *pA0,
                            const gboolean compatibility_mode, gray_image dark_ch,
                            gray_image bright_hazy)
{
  const float dark_channel_quantil = 0.95f; // quantil for determining the most hazy pixels
  const float bright_quantil = 0.95f; // quantil for determining the
                                      // brightest pixels among the
                                      // most hazy pixels
  const int width = img.width;
  const int height = img.height;
  const size_t size = (size_t)width * height;
  // calculate dark channel, which is an estimate for local amount of haze
  _dark_channel(img, dark_ch, w1);
  // determine the brightest pixels among the most hazy pixels
  // first determine the most hazy pixels
  copy_gray_image(dark_ch, bright_hazy);
  float *const restrict hazy_data = bright_hazy.data;
  size_t p = (size_t)(size * dark_channel_quantil);
  _quick_select(hazy_data, hazy_data + p, hazy_data + size, compatibility_mode);
  const float crit_haze_level = hazy_data[p];
  const float *const restrict img_data = img.data;
  const float *const restrict dark_data = dark_ch.data;
  size_t N_most_hazy_start = size/2;
  size_t N_most_hazy_end = size/2;
  DT_OMP_PRAGMA(parallel num_threads(2) default(firstprivate) \
                shared(N_most_hazy_start, N_most_hazy_end))
  DT_OMP_PRAGMA(sections)
  {
  for(size_t i = 0; i < size/2; i++)
    if(dark_data[i] >= crit_haze_level)
    {
      const float *pixel_in = img_data + 4*i;
      // The next line prevents full parallelization via OpenMP.  But we can use
      // two threads by growing outward from the center
      hazy_data[--N_most_hazy_start] = pixel_in[0] + pixel_in[1] + pixel_in[2];
    }
  DT_OMP_PRAGMA(section)
  for(size_t i = size/2; i < size; i++)
    if(dark_data[i] >= crit_haze_level)
    {
      const float *pixel_in = img_data + 4*i;
      // next line prevents full parallelization via OpenMP
      hazy_data[N_most_hazy_end++] = pixel_in[0] + pixel_in[1] + pixel_in[2];
    }
  }
  if(compatibility_mode)
  {
    // for backwards compatibility with the original broken
    // quick_select, we need to put all of the items in hazy_data in
    // the order in which they appear in the original image.  Our
    // first loop above put them in reverse order, so un-reverse.
    const size_t start = N_most_hazy_start;
    const size_t end = size/2;
    const size_t midpoint = start + (end-start)/2;
    for(size_t i = start; i < midpoint; i++)
    {
      const float tmp = hazy_data[i];
      hazy_data[i] = hazy_data[(end-1) - (i-start)];
      hazy_data[(end-1) - (i-start)] = tmp;
    }
  }
  size_t N_most_hazy = N_most_hazy_end - N_most_hazy_start;
  p = (size_t)(N_most_hazy * bright_quantil) + N_most_hazy_start;
  _quick_select(hazy_data + N_most_hazy_start,
                hazy_data + p,
                hazy_data + N_most_hazy_end,
                compatibility_mode);
  const float crit_brightness = hazy_data[p];
  // average over the brightest pixels among the most hazy pixels to
  // estimate the diffusive ambient light
  // accumulated in double: the reduction adds the threads' partial sums
  // in the order they finish, and in float that order changed the
  // ambient light, and so the output, from run to run
  double A0[4] = { 0.0, 0.0, 0.0, 0.0 };
  size_t N_bright_hazy = 0;
  const float *const restrict data = dark_ch.data;
  const float *const restrict in_data = img.data;
  DT_OMP_FOR(reduction(+ : A0[0:4]) reduction(+ : N_bright_hazy))
  for(size_t i = 0; i < size; i++)
  {
    const float *pixel_in = in_data + 4*i;
    if((data[i] >= crit_haze_level)
       && (pixel_in[0] + pixel_in[1] + pixel_in[2] >= crit_brightness))
    {
      for_each_channel(c,aligned(pixel_in))
        A0[c] += pixel_in[c];
      N_bright_hazy++;
    }
  }
  if(N_bright_hazy > 0)
  {
    for_each_channel(c)
      A0[c] /= N_bright_hazy;
  }
  (*pA0)[0] = A0[0];
  (*pA0)[1] = A0[1];
  (*pA0)[2] = A0[2];
  // for almost haze free images it may happen that crit_haze_level=0, this means
  // there is a very large image depth, in this case a large number is returned, that
  // is small enough to avoid overflow in later processing
  // the critical haze level is at dark_channel_quantil (not 100%) to be insensitive
  // to extreme outliners, compensate for that by some factor slightly larger than
  // unity when calculating the maximal image depth
  return crit_haze_level > 0
    ? -1.125f * logf(crit_haze_level)
    : logf(FLT_MAX) / 2; // return the maximal depth
}

// only the dark channel radius and the choice of quantile algorithm
// affect the estimate. A strength or distance edit can reuse it
static dt_hash_t _analysis_key(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi,
                                int *w1, int *w2)
{
  const dt_iop_hazeremoval_data_t *const d = piece->data;
  const float scale = d->params.adaptive ? CLIP(roi->scale / piece->iscale) : 1.f;
  *w1 = 2 + (int)ceilf(4.f * scale);
  *w2 = 3 + (int)ceilf(6.f * scale);
  dt_hash_t hash = dt_dev_pixelpipe_piece_hash(piece, roi, FALSE);
  hash = dt_hash(hash, w1, sizeof(*w1));
  return dt_hash(hash, &d->params.compatibility_mode, sizeof(d->params.compatibility_mode));
}

static float _min_transmission(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *in,
                               const dt_iop_roi_t *out, const int devid)
{
  const dt_iop_hazeremoval_data_t *const d = piece->data;
  const float t_min = CLAMP(expf(-d->params.distance * d->distance_max), 1.f / 1024.f, 1.f);
  dt_print_pipe(DT_DEBUG_PIPE | DT_DEBUG_VERBOSE,
                "ambient data", piece->pipe, piece->module, devid, in, out,
                "tmin=%.4f distance_max=%.4f A0=%.4f %.4f %.4f",
                t_min, d->distance_max, d->A0[0], d->A0[1], d->A0[2]);
  if(dt_pipe_is_preview(piece->pipe) && d->distance_max <= 0.f)
    dt_control_log(_("haze removal could not calculate ambient light due to image content"));
  return t_min;
}

void process(dt_iop_module_t *self,
             dt_dev_pixelpipe_iop_t *piece,
             const void *const ivoid,
             void *const ovoid,
             const dt_iop_roi_t *const roi_in,
             const dt_iop_roi_t *const roi_out)
{
  if(!dt_iop_have_required_input_format(4 /*we need full-color pixels*/,
                                        self, piece->colors,
                                         ivoid, ovoid, roi_in, roi_out))
    return;
  dt_iop_hazeremoval_data_t *const d = piece->data;
  const int width = roi_in->width;
  const int height = roi_in->height;
  const const_rgb_image img_in = { ivoid, width, height, 4 };
  // the quantile scratch is dead before the transition maps are written
  gray_image trans_map = { .width = width, .height = height };
  gray_image trans_map_filtered = { .width = width, .height = height };
  if(!dt_iop_alloc_image_buffers(self, roi_in, roi_out,
                                 1 | DT_IMGSZ_INPUT, &trans_map.data,
                                 1 | DT_IMGSZ_INPUT, &trans_map_filtered.data, 0, NULL))
  {
    piece->process_failed = TRUE;
    return;
  }

  int w1, w2;
  const dt_hash_t key = _analysis_key(piece, roi_in, &w1, &w2);
  if(piece->pipe->nocache || key == DT_INVALID_HASH || key != piece->analysis_hash)
  {
    d->distance_max = _ambient_light(img_in, w1, &d->A0, d->params.compatibility_mode,
                                     trans_map, trans_map_filtered);
    piece->analysis_hash = key;
  }

  // calculate the transition map
  _transition_map(img_in, trans_map, w1, d->A0, d->params.strength);

  // refine the transition map
  dt_box_min(trans_map.data, trans_map.height, trans_map.width, 1, w1);
  // apply guided filter with no clipping
  guided_filter(img_in.data, trans_map.data, trans_map_filtered.data,
                width, height, 4, w2, sqrtf(0.025f), 1.f, -FLT_MAX, FLT_MAX);

  const float t_min = _min_transmission(piece, roi_in, roi_out, DT_DEVICE_CPU);
  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, roi_out);
  DT_OMP_FOR()
  for(int y = 0; y < window.height; y++)
  {
    const size_t offset = (size_t)(window.y + y) * width + window.x;
    const float *const restrict in = (const float *)ivoid + 4 * offset;
    const float *const restrict map = trans_map_filtered.data + offset;
    float *const restrict out = (float *)ovoid + 4 * (size_t)y * window.width;
    for(int x = 0; x < window.width; x++)
    {
      const float t = MAX(map[x], t_min);
      dt_aligned_pixel_t res;
      for_three_channels(c)
        res[c] = (in[4*x + c] - d->A0[c]) / t + d->A0[c];
      res[3] = in[4*x + 3];
      copy_pixel_nontemporal(out + 4*x, res);
    }
  }
  dt_omploop_sfence();

  free_gray_image(&trans_map);
  free_gray_image(&trans_map_filtered);
}

#ifdef HAVE_OPENCL

// calculate diffusive ambient light and the maximal depth in the image
// depth is estimated by the local amount of haze and given in units of the
// characteristic haze depth, i.e., the distance over which object light is
// reduced by the factor exp(-1)
// the compatibility mode keeps the original quick select, which does not
// always pick the true quantile, so it runs on the host
static cl_int _ambient_light_host_cl(const int devid, cl_mem img, const int w1,
                                     dt_iop_hazeremoval_data_t *d)
{
  const int width = dt_opencl_get_image_width(img);
  const int height = dt_opencl_get_image_height(img);
  const dt_iop_roi_t roi = { .width = width, .height = height, .scale = 1.f };
  gray_image dark = { .width = width, .height = height };
  gray_image bright = { .width = width, .height = height };
  float *in;
  if(!dt_iop_alloc_image_buffers(NULL, &roi, &roi, 4, &in, 1, &dark.data, 1, &bright.data, 0, NULL))
    return DT_OPENCL_SYSMEM_ALLOCATION;

  const cl_int err = dt_opencl_copy_image_to_host(devid, in, img, width, height, 4 * sizeof(float));
  if(err == CL_SUCCESS)
  {
    const const_rgb_image img_in = { in, width, height, 4 };
    d->distance_max = _ambient_light(img_in, w1, &d->A0, d->params.compatibility_mode, dark, bright);
  }
  free_gray_image(&dark);
  free_gray_image(&bright);
  dt_free_align(in);
  return err;
}

static int _box_min_cl(dt_iop_module_t *self,
                       int devid,
                       cl_mem in,
                       cl_mem out,
                       const int w)
{
  dt_iop_hazeremoval_global_data_t *gd = self->global_data;
  const int width = dt_opencl_get_image_width(in);
  const int height = dt_opencl_get_image_height(in);
  cl_int err = CL_MEM_OBJECT_ALLOCATION_FAILURE;

  cl_mem temp = dt_opencl_alloc_device(devid, width, height, sizeof(float));
  if(temp == NULL) goto error;

  err = dt_opencl_enqueue_kernel_1d_args(devid, gd->kernel_hazeremoval_box_min_x, height,
              CLARG(width), CLARG(height), CLARG(in), CLARG(temp), CLARG(w));
  if(err != CL_SUCCESS) goto error;

  err = dt_opencl_enqueue_kernel_1d_args(devid, gd->kernel_hazeremoval_box_min_y, width,
              CLARG(width), CLARG(height), CLARG(temp), CLARG(out), CLARG(w));

error:
  dt_opencl_release_mem_object(temp);
  return err;
}

static int _box_max_cl(dt_iop_module_t *self,
                       int devid,
                       cl_mem in,
                       cl_mem out,
                       const int w)
{
  dt_iop_hazeremoval_global_data_t *gd = self->global_data;
  const int width = dt_opencl_get_image_width(in);
  const int height = dt_opencl_get_image_height(in);
  cl_int err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
  cl_mem temp = dt_opencl_alloc_device(devid, width, height, (int)sizeof(float));
  if(temp == NULL) goto error;

  err = dt_opencl_enqueue_kernel_1d_args(devid, gd->kernel_hazeremoval_box_max_x, height,
            CLARG(width), CLARG(height), CLARG(in), CLARG(temp), CLARG(w));
  if(err != CL_SUCCESS) goto error;

  err = dt_opencl_enqueue_kernel_1d_args(devid, gd->kernel_hazeremoval_box_max_y, width,
            CLARG(width), CLARG(height), CLARG(temp), CLARG(out), CLARG(w));
error:
  dt_opencl_release_mem_object(temp);
  return err;
}


static float _key_to_float(const uint32_t key)
{
  const uint32_t u = (key & 0x80000000u) ? (key & 0x7fffffffu) : ~key;
  float v;
  memcpy(&v, &u, sizeof(v));
  return v;
}

// work groups of up to 16x16 covering the image, for the kernels that
// reduce in local memory; the local size is a power of two
static cl_int _reduce_layout_cl(const int devid,
                                const int kernel,
                                const int width,
                                const int height,
                                size_t sizes[2],
                                size_t local[2])
{
  dt_opencl_local_buffer_t locopt
    = (dt_opencl_local_buffer_t){ .xoffset = 0, .xfactor = 1, .yoffset = 0, .yfactor = 1,
                                  .cellsize = 4 * sizeof(float), .overhead = 0,
                                  .sizex = 1 << 4, .sizey = 1 << 4 };
  const cl_int err = dt_opencl_local_buffer_opt(devid, kernel, &locopt);
  if(err != CL_SUCCESS) return err;

  local[0] = locopt.sizex;
  local[1] = locopt.sizey;
  sizes[0] = ROUNDUP(width, locopt.sizex);
  sizes[1] = ROUNDUP(height, locopt.sizey);
  return CL_SUCCESS;
}

// the quantile of the dark channel, or with brightness set of the summed
// colors of the pixels whose dark channel is at least crit: the value at
// (size_t)(count * quantile) of them sorted, found by four 8-bit radix
// passes of hazeremoval_histogram. count gets the number of values
static cl_int _quantile_cl(const dt_iop_hazeremoval_global_data_t *gd,
                           const int devid,
                           cl_mem dark,
                           cl_mem img,
                           const int width,
                           const int height,
                           const int brightness,
                           const float crit,
                           const float quantile,
                           cl_mem dev_hist,
                           float *value,
                           size_t *count)
{
  size_t sizes[2], local[2];
  cl_int err = _reduce_layout_cl(devid, gd->kernel_hazeremoval_histogram, width, height, sizes, local);
  if(err != CL_SUCCESS) return err;

  const uint32_t zero[256] = { 0 };
  uint32_t hist[256];
  uint32_t prefix = 0, prefix_mask = 0;
  size_t k = 0;

  for(int shift = 24; shift >= 0; shift -= 8)
  {
    err = dt_opencl_write_buffer_to_device(devid, (void *)zero, dev_hist, 0, sizeof(zero), FALSE);
    if(err != CL_SUCCESS) return err;
    err = dt_opencl_enqueue_kernel_2d_local_args(devid, gd->kernel_hazeremoval_histogram, sizes, local,
            CLARG(width), CLARG(height), CLARG(dark), CLARG(img), CLARG(brightness), CLARG(crit),
            CLARG(prefix), CLARG(prefix_mask), CLARG(shift), CLARG(dev_hist));
    if(err != CL_SUCCESS) return err;
    err = dt_opencl_read_buffer_from_device(devid, hist, dev_hist, 0, sizeof(hist), TRUE);
    if(err != CL_SUCCESS) return err;

    if(shift == 24)
    {
      size_t total = 0;
      for(int b = 0; b < 256; b++) total += hist[b];
      *count = total;
      k = (size_t)(total * quantile);
      if(k >= total) return DT_OPENCL_PROCESS_CL;
    }

    int bin = 0;
    while(bin < 255 && k >= hist[bin])
    {
      k -= hist[bin];
      bin++;
    }
    prefix |= (uint32_t)bin << shift;
    prefix_mask |= 0xffu << shift;
  }
  *value = _key_to_float(prefix);
  return CL_SUCCESS;
}

// calculate diffusive ambient light and the maximal depth in the image, as
// _ambient_light() does, on the device: the quantiles come from histograms
// and the averages from per work-group sums, so only those are read back
static cl_int _ambient_light_cl(dt_iop_module_t *self, const int devid, cl_mem img,
                                const int w1, dt_iop_hazeremoval_data_t *d)
{
  if(d->params.compatibility_mode)
    return _ambient_light_host_cl(devid, img, w1, d);

  const dt_iop_hazeremoval_global_data_t *gd = self->global_data;
  const int width = dt_opencl_get_image_width(img);
  const int height = dt_opencl_get_image_height(img);
  const float dark_channel_quantil = 0.95f;
  const float bright_quantil = 0.95f;

  size_t sizes[2], local[2];
  float *accu = NULL;
  cl_mem dark = NULL, dev_hist = NULL, dev_accu = NULL;
  cl_int err = _reduce_layout_cl(devid, gd->kernel_hazeremoval_ambient_sums, width, height, sizes, local);
  if(err != CL_SUCCESS) goto error;
  const size_t groups = (sizes[0] / local[0]) * (sizes[1] / local[1]);

  err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
  dark = dt_opencl_alloc_device(devid, width, height, sizeof(float));
  dev_hist = dt_opencl_alloc_device_buffer(devid, 256 * sizeof(uint32_t));
  dev_accu = dt_opencl_alloc_device_buffer(devid, 4 * sizeof(float) * groups);
  if(!dark || !dev_hist || !dev_accu) goto error;

  err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_hazeremoval_dark_channel, width, height,
          CLARG(width), CLARG(height), CLARG(img), CLARG(dark));
  if(err != CL_SUCCESS) goto error;
  err = _box_min_cl(self, devid, dark, dark, w1);
  if(err != CL_SUCCESS) goto error;

  // the most hazy pixels, then the brightest among them
  float crit_haze_level = 0.0f, crit_brightness = 0.0f;
  size_t n_all = 0, n_most_hazy = 0;
  err = _quantile_cl(gd, devid, dark, img, width, height, 0, 0.0f, dark_channel_quantil,
                     dev_hist, &crit_haze_level, &n_all);
  if(err != CL_SUCCESS) goto error;
  err = _quantile_cl(gd, devid, dark, img, width, height, 1, crit_haze_level, bright_quantil,
                     dev_hist, &crit_brightness, &n_most_hazy);
  if(err != CL_SUCCESS) goto error;

  err = dt_opencl_enqueue_kernel_2d_local_args(devid, gd->kernel_hazeremoval_ambient_sums, sizes, local,
          CLARG(width), CLARG(height), CLARG(dark), CLARG(img),
          CLARG(crit_haze_level), CLARG(crit_brightness), CLARG(dev_accu),
          CLLOCAL(4 * sizeof(float) * local[0] * local[1]));
  if(err != CL_SUCCESS) goto error;

  err = DT_OPENCL_SYSMEM_ALLOCATION;
  accu = dt_alloc_align_float(4 * groups);
  if(!accu) goto error;
  err = dt_opencl_read_buffer_from_device(devid, accu, dev_accu, 0, 4 * sizeof(float) * groups, TRUE);
  if(err != CL_SUCCESS) goto error;

  double A0[4] = { 0.0, 0.0, 0.0, 0.0 };
  for(size_t g = 0; g < groups; g++)
    for(int c = 0; c < 4; c++) A0[c] += accu[4 * g + c];
  if(A0[3] > 0.0)
    for(int c = 0; c < 3; c++) A0[c] /= A0[3];
  for_three_channels(c) d->A0[c] = A0[c];
  d->distance_max = crit_haze_level > 0
    ? -1.125f * logf(crit_haze_level)
    : logf(FLT_MAX) / 2;

error:
  dt_free_align(accu);
  dt_opencl_release_mem_object(dark);
  dt_opencl_release_mem_object(dev_hist);
  dt_opencl_release_mem_object(dev_accu);
  if(err == DT_OPENCL_PROCESS_CL)
    return _ambient_light_host_cl(devid, img, w1, d);
  return err;
}

static int _transition_map_cl(dt_iop_module_t *self,
                              int devid,
                              cl_mem img1,
                              cl_mem img2,
                              const int w1,
                              const float strength,
                              const float *const A0)
{
  dt_iop_hazeremoval_global_data_t *gd = self->global_data;
  const int width = dt_opencl_get_image_width(img1);
  const int height = dt_opencl_get_image_height(img1);

  cl_int err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_hazeremoval_transision_map, width, height,
                                                CLARG(width), CLARG(height),
                                                CLARG(img1), CLARG(img2), CLARG(strength),
                                                CLARG(A0[0]), CLARG(A0[1]), CLARG(A0[2]));
  if(err != CL_SUCCESS)
    return err;

  return _box_max_cl(self, devid, img2, img2, w1);
}


void tiling_callback(dt_iop_module_t *self,
                     dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in,
                     const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  tiling->factor = 2.5f;  // in + out + two single-channel temp buffers
  tiling->factor_cl = 5.0f;
  tiling->maxbuf = 1.0f;
  tiling->maxbuf_cl = 1.0f;
  tiling->overhead = 0;
  tiling->overlap = 0;
  tiling->align = 1;
}

int process_cl(dt_iop_module_t *self,
               dt_dev_pixelpipe_iop_t *piece,
               cl_mem img_in,
               cl_mem img_out,
               const dt_iop_roi_t *const roi_in,
               const dt_iop_roi_t *const roi_out)
{
  dt_iop_hazeremoval_data_t *const d = piece->data;
  const int devid = piece->pipe->devid;
  const int width = roi_in->width;
  const int height = roi_in->height;
  int w1, w2;
  const dt_hash_t key = _analysis_key(piece, roi_in, &w1, &w2);
  if(piece->pipe->nocache || key == DT_INVALID_HASH || key != piece->analysis_hash)
  {
    const cl_int result = _ambient_light_cl(self, devid, img_in, w1, d);
    if(result != CL_SUCCESS) return result;
    piece->analysis_hash = key;
  }

  cl_mem trans_map = NULL;
  cl_mem trans_map_filtered = NULL;
  cl_int err = CL_MEM_OBJECT_ALLOCATION_FAILURE;

  // calculate the transition map
  trans_map = dt_opencl_alloc_device(devid, width, height, (int)sizeof(float));
  if(trans_map == NULL) goto error;

  err = _transition_map_cl(self, devid, img_in, trans_map, w1, d->params.strength, d->A0);
  if(err != CL_SUCCESS) goto error;

  // refine the transition map
  err = _box_min_cl(self, devid, trans_map, trans_map, w1);
  if(err != CL_SUCCESS) goto error;

  trans_map_filtered = dt_opencl_alloc_device(devid, width, height, (int)sizeof(float));
  if(trans_map_filtered == NULL)
  {
    err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
    goto error;
  }

  // apply guided filter with no clipping
  err = guided_filter_cl(devid, img_in, trans_map, trans_map_filtered,
                         width, height, 4, w2, sqrtf(0.025f), 1.f, -CL_FLT_MAX, CL_FLT_MAX);
  if(err != CL_SUCCESS) goto error;

  const float t_min = _min_transmission(piece, roi_in, roi_out, devid);
  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, roi_out);
  const int origin[2] = { window.x, window.y };
  const dt_iop_hazeremoval_global_data_t *const gd = self->global_data;
  err = dt_opencl_enqueue_kernel_2d_args(devid, gd->kernel_hazeremoval_dehaze, window.width, window.height,
                                        CLARG(window.width), CLARG(window.height), CLARG(origin),
                                        CLARG(img_in), CLARG(trans_map_filtered), CLARG(img_out),
                                        CLARG(t_min), CLARG(d->A0));

error:
  dt_opencl_release_mem_object(trans_map);
  dt_opencl_release_mem_object(trans_map_filtered);
  return err;
}
#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
