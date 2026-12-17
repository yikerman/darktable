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
#include "common/colorspaces.h"
#include "common/points.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <inttypes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/**
 * color transfer somewhat based on the glorious paper `color transfer between images'
 * by erik reinhard, michael ashikhmin, bruce gooch, and peter shirley, 2001.
 * chosen because it officially cites the playboy.
 *
 * only saved APPLY settings have a pixel effect, the acquisition controls are gone
 */

DT_MODULE_INTROSPECTION(1, dt_iop_colortransfer_params_t)

#define HISTN (1 << 11)
#define MAXN 5

typedef float float2[2];

typedef enum dt_iop_colortransfer_flag_t
{
  ACQUIRE = 0,
  ACQUIRE2 = 1,
  ACQUIRE3 = 2,
  ACQUIRED = 3,
  APPLY = 4,
  NEUTRAL = 5
} dt_iop_colortransfer_flag_t;

typedef struct dt_iop_colortransfer_params_t
{
  dt_iop_colortransfer_flag_t flag; // $DEFAULT: NEUTRAL
  // hist matching table
  float hist[HISTN];
  // n-means (max 5?) with mean/variance
  float2 mean[MAXN];
  float2 var[MAXN];
  // number of gaussians used.
  int n; // $DEFAULT: 3
} dt_iop_colortransfer_params_t;

typedef struct dt_iop_colortransfer_gui_data_t
{
  int flowback_set;
  dt_iop_colortransfer_params_t flowback;
  GtkWidget *apply_button;
  GtkWidget *acquire_button;
  GtkSpinButton *spinbutton;
  GtkWidget *area;
  cmsHTRANSFORM xform;
} dt_iop_colortransfer_gui_data_t;

const char *name()
{
  return _("color transfer");
}

int default_group()
{
  return IOP_GROUP_COLOR | IOP_GROUP_EFFECTS;
}

int flags()
{
  return IOP_FLAGS_DEPRECATED | IOP_FLAGS_ONE_INSTANCE;
}

const char *deprecated_msg()
{
  return _("this module is deprecated. better use color mapping module instead.");
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

// both legacy fits read triples across the packed RGBA input, including the fourth channel
static void _match_histogram(const float *const input, const size_t pixels,
                             const float *const target, float *const histogram)
{
  int counts[HISTN] = { 0 };
  for(size_t i = 0; i < pixels; i++)
  {
    const int bin = CLAMP(HISTN * input[3*i] / 100.0, 0, HISTN - 1);
    counts[bin]++;
  }

  const float scale = HISTN / (float)pixels;
  int cumulative = 0;
  for(int i = 0; i < HISTN; i++)
  {
    cumulative += counts[i];
    histogram[i] = target[MIN((int)(cumulative * scale), HISTN - 1)];
  }
}

static int _nearest_cluster(const float2 ab, const float2 *const mean, const int n)
{
  float best = FLT_MAX;
  int cluster = 0;
  for(int k = 0; k < n; k++)
  {
    const float a = ab[0] - mean[k][0], b = ab[1] - mean[k][1];
    const float distance = a * a + b * b;
    if(distance < best)
    {
      best = distance;
      cluster = k;
    }
  }
  return cluster;
}

static void _fit_clusters(const float *const input, const int width, const int height,
                          const dt_iop_colortransfer_params_t *const d, float *const clusters)
{
  // replay the same sample sequence for each window and device retry
  dt_points_t points;
  dt_points_init(&points, 1);
  float2 mean[MAXN], variance[MAXN] = { 0 };
  for(int k = 0; k < d->n; k++)
    for(int c = 0; c < 2; c++)
      mean[k][c] = 20.f - 40.f * dt_points_get_for(&points, 0);

  const size_t samples = (size_t)width * height / 5;
  for(int pass = 0; pass < 10; pass++)
  {
    int count[MAXN] = { 0 };
    float2 sum[MAXN] = { 0 }, square[MAXN] = { 0 };
    const float *first[MAXN] = { NULL };
    gboolean varying[MAXN][2] = { 0 };
    for(size_t s = 0; s < samples; s++)
    {
      const int y = dt_points_get_for(&points, 0) * height;
      const int x = dt_points_get_for(&points, 0) * width;
      const float *const ab = input + 3 * ((size_t)y * width + x) + 1;
      const int k = _nearest_cluster(ab, mean, d->n);
      if(!count[k]) first[k] = ab;
      count[k] += d->n;
      for(int c = 0; c < 2; c++)
      {
        // repeated sums can give a constant channel a small positive variance
        varying[k][c] |= first[k][c] != ab[c];
        // keep the legacy accumulation order, which affects later cluster assignments
        for(int repeat = 0; repeat < d->n; repeat++)
        {
          sum[k][c] += ab[c];
          square[k][c] += ab[c] * ab[c];
        }
      }
    }
    for(int k = 0; k < d->n; k++)
      if(count[k])
        for(int c = 0; c < 2; c++)
        {
          mean[k][c] = varying[k][c] ? sum[k][c] / count[k] : first[k][c];
          variance[k][c] = varying[k][c] ? square[k][c] / count[k] - mean[k][c] * mean[k][c] : 0.f;
        }
  }
  dt_points_cleanup(&points);

  for(int k = 0; k < d->n; k++)
  {
    const int target = _nearest_cluster(mean[k], d->mean, d->n);
    float *const cluster = clusters + 6 * k;
    for(int c = 0; c < 2; c++)
    {
      cluster[c] = mean[k][c];
      cluster[2 + c] = variance[k][c] > 0.f ? d->var[target][c] / sqrtf(variance[k][c]) : 0.f;
      cluster[4 + c] = d->mean[target][c];
    }
  }
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_colortransfer_params_t *const d = piece->data;
  if(d->flag != APPLY) return call->backend->copy_window(call->input, 0, 0, call->output);

  halide_buffer_t view = *call->input;
  const int width = view.dim[0].extent, height = view.dim[1].extent;
  const size_t pixels = (size_t)width * height;
  float *host = NULL;
  if(!view.host || (view.flags & halide_buffer_flag_device_dirty))
  {
    host = dt_alloc_align_float(4 * pixels);
    if(!host) return halide_error_code_out_of_memory;
    view.host = (uint8_t *)host;
    view.flags = halide_buffer_flag_device_dirty;
    const int err = halide_copy_to_host(NULL, &view);
    if(err)
    {
      dt_free_align(host);
      return err;
    }
  }

  float histogram[HISTN], clusters[6 * MAXN] = { 0 };
  _match_histogram((const float *)view.host, pixels, d->hist, histogram);
  _fit_clusters((const float *)view.host, width, height, d, clusters);
  dt_free_align(host);

  dt_halide_buffer_t *const table = dt_halide_coefficients(call, histogram, HISTN);
  dt_halide_buffer_t *const map = dt_halide_coefficients(call, clusters, 6 * MAXN);
  const int err = call->backend->colortransfer(call->input, &table->buffer, &map->buffer,
                                               d->n, call->output);
  dt_halide_free(map);
  dt_halide_free(table);
  return err;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_colortransfer_params_t *const d = piece->data;
  *d = *(const dt_iop_colortransfer_params_t *)p1;
  d->n = CLAMP(d->n, 0, MAXN);
  piece->region = d->flag == APPLY ? DT_DEV_REGION_WHOLE : DT_DEV_REGION_POINTWISE;
}

void gui_update(dt_iop_module_t *self)
{
}

void gui_init(dt_iop_module_t *self)
{
  IOP_GUI_ALLOC(colortransfer);

  self->widget = dt_ui_label_new(_("this module will be removed in the future\nand is only here so you can "
                                   "switch it off\nand move to the new color mapping module."));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

