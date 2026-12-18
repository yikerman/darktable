/*
    This file is part of darktable,
    Copyright (C) 2013-2026 darktable developers.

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

#include "bauhaus/bauhaus.h"
#include "common/bilateral.h"
#include "common/colorspaces.h"
#include "common/points.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/preview_data.h"
#include "dtgtk/drawingarea.h"
#include "dtgtk/resetlabel.h"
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
 * workflow:
 * - open the target image, press acquire button
 * - right click store as preset
 * - open image you want to transfer the color to
 * - right click and apply the preset
 */

DT_MODULE_INTROSPECTION(1, dt_iop_colormapping_params_t)

#define HISTN (1 << 11)
#define MAXN 5

typedef float float2[2];

typedef enum dt_iop_colormapping_flags_t
{
  NEUTRAL = 0,
  HAS_SOURCE = 1 << 0,
  HAS_TARGET = 1 << 1,
  HAS_SOURCE_TARGET = HAS_SOURCE | HAS_TARGET
} dt_iop_colormapping_flags_t;

typedef struct dt_iop_colormapping_request_t
{
  dt_iop_colormapping_flags_t side;
  float2 seeds[MAXN];
} dt_iop_colormapping_request_t;

typedef struct dt_iop_colormapping_flowback_t
{
  float hist[HISTN];
  // n-means (max 5?) with mean/variance
  float2 mean[MAXN];
  float2 var[MAXN];
  float weight[MAXN];
  // number of gaussians used.
  int n; // $MIN: 1 $MAX: 5 $DEFAULT: 1 $DESCRIPTION: "number of clusters"
} dt_iop_colormapping_flowback_t;

typedef struct dt_iop_colormapping_params_t
{
  dt_iop_colormapping_flags_t flag; // $DEFAULT: NEUTRAL
  // number of gaussians used.
  int n; // $MIN: 1 $MAX: 5 $DEFAULT: 3 $DESCRIPTION: "number of clusters"

  // relative importance of color dominance vs. color proximity
  float dominance; // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 100.0 $DESCRIPTION: "color dominance"

  // level of histogram equalization
  float equalization; // $MIN: 0.0 $MAX: 100.0 $DEFAULT: 50.0 $DESCRIPTION: "histogram equalization"

  // hist matching table for source image
  float source_ihist[HISTN];
  // n-means (max 5) with mean/variance for source image
  float2 source_mean[MAXN];
  float2 source_var[MAXN];
  float source_weight[MAXN];

  // hist matching table for destination image
  int target_hist[HISTN];
  // n-means (max 5) with mean/variance for source image
  float2 target_mean[MAXN];
  float2 target_var[MAXN];
  float target_weight[MAXN];
} dt_iop_colormapping_params_t;

typedef struct dt_iop_colormapping_data_t
{
  gboolean apply, smooth;
  int n;
  float equalization;
  float histogram[HISTN];
  float clusters[6 * MAXN];
  dt_halide_buffer_t *histogram_lut, *cluster_lut;
} dt_iop_colormapping_data_t;

typedef struct dt_iop_colormapping_gui_data_t
{
  int flowback_set;
  dt_iop_colormapping_flowback_t flowback;
  GtkWidget *acquire_source_button;
  GtkWidget *acquire_target_button;
  GtkWidget *source_area;
  GtkWidget *target_area;
  GtkWidget *clusters;
  GtkWidget *dominance;
  GtkWidget *equalization;
  cmsHTRANSFORM xform;
} dt_iop_colormapping_gui_data_t;

const char *name()
{
  return _("color mapping");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("transfer a color palette and tonal repartition\n"
                                        "from one image to another"),
                                      _("creative"),
                                      _("linear or non-linear, Lab, display-referred"),
                                      _("non-linear, Lab"),
                                      _("non-linear, Lab, display-referred"));
}

int default_group()
{
  return IOP_GROUP_EFFECT | IOP_GROUP_EFFECTS;
}

int flags()
{
  return IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_SUPPORTS_BLENDING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

static void capture_histogram(const float *col, const int width, const int height, int *hist)
{
  // build separate histogram
  memset(hist, 0, sizeof(int) * HISTN);
  for(int k = 0; k < height; k++)
    for(int i = 0; i < width; i++)
    {
      const int bin = CLAMP(HISTN * col[4 * (k * width + i) + 0] / 100.0, 0, HISTN - 1);
      hist[bin]++;
    }

  // accumulated start distribution of G1 G2
  for(int k = 1; k < HISTN; k++) hist[k] += hist[k - 1];
  for(int k = 0; k < HISTN; k++)
    hist[k] = (int)CLAMP(hist[k] * (HISTN / (float)hist[HISTN - 1]), 0, HISTN - 1);
  // for(int i=0;i<100;i++) printf("#[%d] %d \n", (int)CLAMP(HISTN*i/100.0, 0, HISTN-1),
  // hist[(int)CLAMP(HISTN*i/100.0, 0, HISTN-1)]);
}

static void invert_histogram(const int *hist, float *inv_hist)
{
// invert non-normalised accumulated hist
  int last = 31;
  for(int i = 0; i <= last; i++) inv_hist[i] = 100.0f * i / (float)HISTN;
  for(int i = last + 1; i < HISTN; i++)
    for(int k = last; k < HISTN; k++)
      if(hist[k] >= i)
      {
        last = k;
        inv_hist[i] = 100.0f * k / (float)HISTN;
        break;
      }

  // printf("inv histogram debug:\n");
  // for(int i=0;i<100;i++) printf("%d => %f\n", i, inv_hist[hist[(int)CLAMP(HISTN*i/100.0, 0, HISTN-1)]]);
  // for(int i=0;i<100;i++) printf("[%d] %f => %f\n", (int)CLAMP(HISTN*i/100.0, 0, HISTN-1),
  // hist[(int)CLAMP(HISTN*i/100.0, 0, HISTN-1)]/(float)HISTN, inv_hist[(int)CLAMP(HISTN*i/100.0, 0,
  // HISTN-1)]);
}

static void _map_clusters(const dt_iop_colormapping_params_t *const p, dt_iop_colormapping_data_t *const d)
{
  const float dominance = p->dominance / 100.f;
  for(int k = 0; k < d->n; k++)
  {
    int source = 0;
    float minimum = FLT_MAX;
    for(int j = 0; j < d->n; j++)
    {
      const float a = p->source_mean[j][0] - p->target_mean[k][0];
      const float b = p->source_mean[j][1] - p->target_mean[k][1];
      const float w = p->source_weight[j] - p->target_weight[k];
      const float distance = (a * a + b * b) * (1.f - dominance) + (10000.f * w * w) * dominance;
      if(distance < minimum)
      {
        minimum = distance;
        source = j;
      }
    }

    float *const cluster = d->clusters + 6 * k;
    for(int c = 0; c < 2; c++)
    {
      cluster[c] = p->target_mean[k][c];
      cluster[2 + c] = p->target_var[k][c] > 0.f
        ? p->source_var[source][c] / p->target_var[k][c] : 0.f;
      cluster[4 + c] = p->source_mean[source][c];
    }
  }
}

static int get_cluster(const float *col, const int n, float2 *mean)
{
  float mdist = FLT_MAX;
  int cluster = 0;
  for(int k = 0; k < n; k++)
  {
    const float dist = (col[1] - mean[k][0]) * (col[1] - mean[k][0])
                       + (col[2] - mean[k][1]) * (col[2] - mean[k][1]);
    if(dist < mdist)
    {
      mdist = dist;
      cluster = k;
    }
  }
  return cluster;
}

static void kmeans(const float *col, const int width, const int height, const int n, const float2 *seeds,
                   float2 *mean_out, float2 *var_out, float *weight_out)
{
  const int nit = 40;                       // max number of iterations

  float2 mean[MAXN], var[MAXN];
  int cnt[MAXN];
  int count;

  float a_min = FLT_MAX, b_min = FLT_MAX, a_max = -FLT_MAX, b_max = -FLT_MAX;

  const size_t npixels = (size_t)height * width;
  // find the extremes of a/b color channels
  DT_OMP_FOR(reduction(min: a_min, b_min) reduction(max: a_max, b_max))
  for(size_t k = 0; k < npixels; k++)
  {
    const float a = col[4 * k + 1];
    const float b = col[4 * k + 2];
    a_min = fminf(a, a_min);
    a_max = fmaxf(a, a_max);
    b_min = fminf(b, b_min);
    b_max = fmaxf(b, b_max);
  }

  // init n clusters for a, b channels at random
  for(int k = 0; k < n; k++)
  {
    mean_out[k][0] = 0.9f * (a_min + (a_max - a_min) * seeds[k][0]);
    mean_out[k][1] = 0.9f * (b_min + (b_max - b_min) * seeds[k][1]);
    var_out[k][0] = var_out[k][1] = weight_out[k] = 0.0f;
    mean[k][0] = mean[k][1] = var[k][0] = var[k][1] = 0.0f;
  }
  for(int it = 0; it < nit; it++)
  {
    size_t cnt_size;
    int *cnt_perthread = dt_calloc_perthread(n,sizeof(int),&cnt_size);
    size_t var_size;
    float2 *var_perthread = dt_calloc_perthread(n,sizeof(float2),&var_size);
    size_t mean_size;
    float2 *mean_perthread = dt_calloc_perthread(n,sizeof(float2),&mean_size);
    DT_OMP_FOR()
    for(size_t k = 0; k < npixels; k++)
    {
      const unsigned int threadnum = dt_get_thread_num();
      float2 *t_var = dt_get_bythread(var_perthread,var_size,threadnum);
      float2 *t_mean = dt_get_bythread(mean_perthread,mean_size,threadnum);
      int *t_cnt = dt_get_bythread(cnt_perthread,cnt_size,threadnum);
      dt_aligned_pixel_t Lab;
      copy_pixel(Lab, col + 4*k);
      const int c = get_cluster(Lab, n, mean_out);
      t_cnt[c]++;
      // update mean, var
      t_var[c][0] += Lab[1] * Lab[1];
      t_var[c][1] += Lab[2] * Lab[2];
      t_mean[c][0] += Lab[1];
      t_mean[c][1] += Lab[2];
    }
    // accumulate the per-thread statistics
    for(size_t clus = 0; clus < n; clus++)
    {
      cnt[clus] = 0;
      mean[clus][0] = mean[clus][1] = 0.0f;
      var[clus][0] = var[clus][1] = 0.0f;
      for(size_t t = 0; t < dt_get_num_threads(); t++)
      {
        const int *t_cnt = dt_get_bythread(cnt_perthread,cnt_size,t);
        cnt[clus] += t_cnt[clus];
        const float2 *t_mean = dt_get_bythread(mean_perthread,mean_size,t);
        mean[clus][0] += t_mean[clus][0];
        mean[clus][1] += t_mean[clus][1];
        const float2 *t_var = dt_get_bythread(var_perthread,var_size,t);
        var[clus][0] += t_var[clus][0];
        var[clus][1] += t_var[clus][1];
      }
    }
    dt_free_align(cnt_perthread);
    dt_free_align(var_perthread);
    dt_free_align(mean_perthread);
    // swap old/new means
    for(int k = 0; k < n; k++)
    {
      if(cnt[k] == 0) continue;
      mean_out[k][0] = mean[k][0] / cnt[k];
      mean_out[k][1] = mean[k][1] / cnt[k];
      var_out[k][0] = var[k][0] / cnt[k] - mean_out[k][0] * mean_out[k][0];
      var_out[k][1] = var[k][1] / cnt[k] - mean_out[k][1] * mean_out[k][1];
      mean[k][0] = mean[k][1] = var[k][0] = var[k][1] = 0.0f;
    }

    // determine weight of clusters
    count = 0;
    for(int k = 0; k < n; k++) count += cnt[k];
    for(int k = 0; k < n; k++) weight_out[k] = (count > 0) ? (float)cnt[k] / count : 0.0f;

    // printf("it %d  %d means:\n", it, n);
    // for(int k=0;k<n;k++) printf("mean %f %f -- var %f %f -- weight %f\n", mean_out[k][0], mean_out[k][1],
    // var_out[k][0], var_out[k][1], weight_out[k]);
  }

  for(int k = 0; k < n; k++)
  {
    // "eliminate" clusters with a variance of zero
    if(var_out[k][0] == 0.0f || var_out[k][1] == 0.0f)
      mean_out[k][0] = mean_out[k][1] = var_out[k][0] = var_out[k][1] = weight_out[k] = 0;

    // we actually want the std deviation.
    var_out[k][0] = sqrtf(var_out[k][0]);
    var_out[k][1] = sqrtf(var_out[k][1]);
  }

  // simple bubblesort of clusters in order of ascending weight: just a convenience for the user to keep
  // cluster display a bit more consistent in GUI
  for(int i = 0; i < n - 1; i++)
  {
    for(int j = 0; j < n - 1 - i; j++)
    {
      if(weight_out[j] > weight_out[j + 1])
      {
        float2 temp_mean = { mean_out[j + 1][0], mean_out[j + 1][1] };
        float2 temp_var = { var_out[j + 1][0], var_out[j + 1][1] };
        float temp_weight = weight_out[j + 1];

        mean_out[j + 1][0] = mean_out[j][0];
        mean_out[j + 1][1] = mean_out[j][1];
        var_out[j + 1][0] = var_out[j][0];
        var_out[j + 1][1] = var_out[j][1];
        weight_out[j + 1] = weight_out[j];

        mean_out[j][0] = temp_mean[0];
        mean_out[j][1] = temp_mean[1];
        var_out[j][0] = temp_var[0];
        var_out[j][1] = temp_var[1];
        weight_out[j] = temp_weight;
      }
    }
  }
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_colormapping_data_t *const d = piece->data;
  if(!d->apply) return call->backend->copy_window(call->input, 0, 0, call->output);

  halide_buffer_t *const histogram = &d->histogram_lut->buffer;
  halide_buffer_t *const clusters = &d->cluster_lut->buffer;
  if(d->smooth)
  {
    const float scale = piece->iscale / piece->processed_roi_in.scale;
    dt_bilateral_t grid;
    dt_bilateral_grid_size(&grid, call->input->dim[0].extent, call->input->dim[1].extent,
                           100.f, 50.f / scale, 8.f);
    return call->backend->colormapping_smooth(call->input, histogram, clusters,
                                             d->n, d->equalization, grid.size_x, grid.size_y,
                                             grid.size_z, grid.sigma_s, grid.sigma_s_inv,
                                             grid.sigma_r_inv, .04f * grid.sigma_r, call->output);
  }
  return call->backend->colormapping(call->input, histogram, clusters,
                                    d->n, d->equalization, call->output);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_colormapping_params_t *const p = p1;
  dt_iop_colormapping_data_t *const d = piece->data;

  *d = (dt_iop_colormapping_data_t){
    .apply = (p->flag & HAS_SOURCE_TARGET) == HAS_SOURCE_TARGET,
    .n = CLAMP(p->n, 0, MAXN),
    .equalization = p->equalization / 100.f
  };
  d->smooth = d->apply && d->equalization > .001f;
  piece->region = d->smooth ? DT_DEV_REGION_WHOLE : DT_DEV_REGION_POINTWISE;
  if(!d->apply) return;

  for(int k = 0; k < HISTN; k++)
    d->histogram[k] = p->source_ihist[CLAMP(p->target_hist[k], 0, HISTN - 1)];
  _map_clusters(p, d);
  d->histogram_lut = dt_iop_bind_table(piece, d->histogram, G_N_ELEMENTS(d->histogram));
  d->cluster_lut = dt_iop_bind_table(piece, d->clusters, G_N_ELEMENTS(d->clusters));
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_colormapping_params_t *p = self->params;
  dt_iop_colormapping_gui_data_t *g = self->gui_data;

  if(w == g->clusters)
  {
    // only reset source/target when changing number of clusters
    memset(p->source_ihist, 0, sizeof(float) * HISTN);
    memset(p->source_mean, 0, sizeof(float) * MAXN * 2);
    memset(p->source_var, 0, sizeof(float) * MAXN * 2);
    memset(p->source_weight, 0, sizeof(float) * MAXN);
    memset(p->target_hist, 0, sizeof(int) * HISTN);
    memset(p->target_mean, 0, sizeof(float) * MAXN * 2);
    memset(p->target_var, 0, sizeof(float) * MAXN * 2);
    memset(p->target_weight, 0, sizeof(float) * MAXN);
    p->flag = NEUTRAL;
    dt_control_queue_redraw_widget(g->source_area);
    dt_control_queue_redraw_widget(g->target_area);
  }
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = malloc(sizeof(dt_iop_colormapping_data_t));
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  free(piece->data);
  piece->data = NULL;
}

void reload_defaults(dt_iop_module_t *self)
{
  dt_iop_colormapping_params_t *d = self->default_params;
  dt_iop_colormapping_gui_data_t *g = self->gui_data;
  if(self->dev->gui_attached && g && g->flowback_set)
  {
    memcpy(d->source_ihist, g->flowback.hist, sizeof(float) * HISTN);
    memcpy(d->source_mean, g->flowback.mean, sizeof(float) * MAXN * 2);
    memcpy(d->source_var, g->flowback.var, sizeof(float) * MAXN * 2);
    memcpy(d->source_weight, g->flowback.weight, sizeof(float) * MAXN);
    d->n = g->flowback.n;
    d->flag = HAS_SOURCE;
  }
}


static gboolean cluster_preview_draw(GtkWidget *widget, cairo_t *crf, dt_iop_module_t *self)
{
  dt_iop_colormapping_params_t *p = self->params;
  dt_iop_colormapping_gui_data_t *g = self->gui_data;

  float2 *mean;
  float2 *var;

  if(widget == g->source_area)
  {
    mean = p->source_mean;
    var = p->source_var;
  }
  else
  {
    mean = p->target_mean;
    var = p->target_var;
  }


  GtkAllocation allocation;
  gtk_widget_get_allocation(widget, &allocation);
  const int inset = 5;
  int width = allocation.width, height = allocation.height;
  cairo_surface_t *cst = dt_cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create(cst);
  cairo_set_source_rgb(cr, .2, .2, .2);
  cairo_paint(cr);

  cairo_translate(cr, inset, inset);
  width -= 2 * inset;
  height -= 2 * inset;


  const float sep = DT_PIXEL_APPLY_DPI(2.0);
  const int n = CLAMP(p->n, 0, MAXN);
  const float qwd = (width - (n - 1) * sep) / (float)n;
  for(int cl = 0; cl < n; cl++)
  {
    // draw cluster
    for(int j = -1; j <= 1; j++)
      for(int i = -1; i <= 1; i++)
      {
        // draw 9x9 grid showing mean and variance of this cluster.
        double rgb[3] = { 0.5, 0.5, 0.5 };
        cmsCIELab Lab;
        Lab.L = 53.390011;
        Lab.a = (mean[cl][0] + i * var[cl][0]);
        Lab.b = (mean[cl][1] + j * var[cl][1]);
        cmsDoTransform(g->xform, &Lab, rgb, 1);
        cairo_set_source_rgb(cr, rgb[0], rgb[1], rgb[2]);
        cairo_rectangle(cr, qwd * (i + 1) / 3.0, height * (j + 1) / 3.0, qwd / 3.0 - DT_PIXEL_APPLY_DPI(.5),
                        height / 3.0 - DT_PIXEL_APPLY_DPI(.5));
        cairo_fill(cr);
      }
    cairo_translate(cr, qwd + sep, 0);
  }

  cairo_destroy(cr);
  cairo_set_source_surface(crf, cst, 0, 0);
  cairo_paint(crf);
  cairo_surface_destroy(cst);
  return TRUE;
}


static GBytes *_measure_clusters(const dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *image,
                                 const dt_iop_params_t *params, const void *request)
{
  const float *const pixels = dt_dev_pixelpipe_host(piece->pipe, image);
  if(!pixels) return NULL;
  const dt_iop_colormapping_request_t *const q = request;
  dt_iop_colormapping_params_t *const p = g_new(dt_iop_colormapping_params_t, 1);
  memcpy(p, params, sizeof(*p));
  const int width = piece->processed_roi_in.width;
  const int height = piece->processed_roi_in.height;
  if(q->side == HAS_SOURCE)
  {
    int hist[HISTN];
    capture_histogram(pixels, width, height, hist);
    invert_histogram(hist, p->source_ihist);
    kmeans(pixels, width, height, p->n, q->seeds, p->source_mean, p->source_var, p->source_weight);
  }
  else
  {
    capture_histogram(pixels, width, height, p->target_hist);
    kmeans(pixels, width, height, p->n, q->seeds, p->target_mean, p->target_var, p->target_weight);
  }
  p->flag = (p->flag & HAS_SOURCE_TARGET) | q->side;
  return g_bytes_new_take(p, sizeof(*p));
}

static void _apply_clusters(dt_iop_module_t *self, const void *request, GBytes *result)
{
  const dt_iop_colormapping_request_t *const q = request;
  dt_iop_colormapping_gui_data_t *const g = self->gui_data;
  dt_iop_colormapping_params_t *const p = self->params;
  memcpy(p, g_bytes_get_data(result, NULL), sizeof(*p));
  if(q->side == HAS_SOURCE)
  {
    memcpy(g->flowback.hist, p->source_ihist, sizeof(float) * HISTN);
    memcpy(g->flowback.mean, p->source_mean, sizeof(float) * MAXN * 2);
    memcpy(g->flowback.var, p->source_var, sizeof(float) * MAXN * 2);
    memcpy(g->flowback.weight, p->source_weight, sizeof(float) * MAXN);
    g->flowback.n = p->n;
    g->flowback_set = 1;
    FILE *f = g_fopen("/tmp/dt_colormapping_loaded", "wb");
    if(f)
    {
      if(fwrite(&g->flowback, sizeof(g->flowback), 1, f) < 1)
        dt_print(DT_DEBUG_ALWAYS,
                 "[colormapping] could not write flowback file /tmp/dt_colormapping_loaded");
      fclose(f);
    }
  }
  dt_dev_add_history_item(self->dev, self, TRUE);
  gtk_widget_queue_draw(q->side == HAS_SOURCE ? g->source_area : g->target_area);
}

static void _acquire(GtkButton *button, dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  const dt_iop_colormapping_gui_data_t *const g = self->gui_data;
  const dt_iop_colormapping_params_t *const p = self->params;
  if(p->n < 1 || p->n > MAXN) return;

  dt_iop_request_focus(self);
  if(!self->enabled) dt_dev_add_history_item(self->dev, self, TRUE);
  // a retry of the same click must start with the same cluster centers
  dt_iop_colormapping_request_t q = {
    .side = GTK_WIDGET(button) == g->acquire_source_button ? HAS_SOURCE : HAS_TARGET
  };
  for(int k = 0; k < p->n; k++)
    for(int c = 0; c < 2; c++) q.seeds[k][c] = dt_points_get();
  dt_preview_request_measurement(self, FALSE, &q, sizeof(q), _measure_clusters, _apply_clusters);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_colormapping_gui_data_t *g = IOP_GUI_ALLOC(colormapping);

  g->flowback_set = 0;
  cmsHPROFILE hsRGB = dt_colorspaces_get_profile(DT_COLORSPACE_SRGB, "", DT_PROFILE_DIRECTION_IN)->profile;
  cmsHPROFILE hLab = dt_colorspaces_get_profile(DT_COLORSPACE_LAB, "", DT_PROFILE_DIRECTION_ANY)->profile;
  g->xform = cmsCreateTransform(hLab, TYPE_Lab_DBL, hsRGB, TYPE_RGB_DBL, INTENT_PERCEPTUAL, 0);

  g->source_area = dtgtk_drawing_area_new_with_aspect_ratio(1.0 / 3.0);
  g_signal_connect(G_OBJECT(g->source_area), "draw", G_CALLBACK(cluster_preview_draw), self);

  g->target_area = dtgtk_drawing_area_new_with_aspect_ratio(1.0 / 3.0);
  g_signal_connect(G_OBJECT(g->target_area), "draw", G_CALLBACK(cluster_preview_draw), self);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);

  g->acquire_source_button = dt_iop_button_new(self, N_("acquire as source"),
                                               G_CALLBACK(_acquire), FALSE, 0, 0,
                                               NULL, 0, box);
  gtk_label_set_ellipsize(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->acquire_source_button))), PANGO_ELLIPSIZE_START);
  gtk_widget_set_tooltip_text(g->acquire_source_button, _("analyze this image as a source image"));

  g->acquire_target_button = dt_iop_button_new(self, N_("acquire as target"),
                                               G_CALLBACK(_acquire), FALSE, 0, 0,
                                               NULL, 0, box);
  gtk_label_set_ellipsize(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->acquire_target_button))), PANGO_ELLIPSIZE_START);
  gtk_widget_set_tooltip_text(g->acquire_target_button, _("analyze this image as a target image"));

  self->widget = dt_gui_vbox(dt_ui_label_new(_("source clusters:")), g->source_area,
                             dt_ui_label_new(_("target clusters:")), g->target_area, box);

  g->clusters = dt_bauhaus_slider_from_params(self, "n");
  gtk_widget_set_tooltip_text(g->clusters, _("number of clusters to find in image. value change resets all clusters"));

  g->dominance = dt_bauhaus_slider_from_params(self, "dominance");
  gtk_widget_set_tooltip_text(g->dominance, _("how clusters are mapped. low values: based on color "
                                              "proximity, high values: based on color dominance"));
  dt_bauhaus_slider_set_format(g->dominance, "%");

  g->equalization = dt_bauhaus_slider_from_params(self, "equalization");
  gtk_widget_set_tooltip_text(g->equalization, _("level of histogram equalization"));
  dt_bauhaus_slider_set_format(g->equalization, "%");

  FILE *f = g_fopen("/tmp/dt_colormapping_loaded", "rb");
  if(f)
  {
    if(fread(&g->flowback, sizeof(g->flowback), 1, f) > 0) g->flowback_set = 1;
    fclose(f);
  }
}

void gui_cleanup(dt_iop_module_t *self)
{
  dt_iop_colormapping_gui_data_t *g = self->gui_data;

  cmsDeleteTransform(g->xform);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

