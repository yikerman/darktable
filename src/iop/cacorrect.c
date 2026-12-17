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

#include "bauhaus/bauhaus.h"
#include "common/darktable.h"
#include "common/imagebuf.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/imageop_math.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/filters.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <stdlib.h>

// this is the version of the modules parameters,
// and includes version information about compile-time dt
DT_MODULE_INTROSPECTION(2, dt_iop_cacorrect_params_t)

//#pragma GCC diagnostic ignored "-Wshadow"

typedef enum dt_iop_cacorrect_multi_t
{
  CACORRETC_MULTI_1 = 1,     // $DESCRIPTION: "once"
  CACORRETC_MULTI_2 = 2,     // $DESCRIPTION: "twice"
  CACORRETC_MULTI_3 = 3,     // $DESCRIPTION: "three times"
  CACORRETC_MULTI_4 = 4,     // $DESCRIPTION: "four times"
  CACORRETC_MULTI_5 = 5,     // $DESCRIPTION: "five times"
} dt_iop_cacorrect_multi_t;

typedef struct dt_iop_cacorrect_params_t
{
  gboolean avoidshift;      // $DEFAULT: 0 $DESCRIPTION: "avoid colorshift"
  dt_iop_cacorrect_multi_t iterations; // $DEFAULT: CACORRETC_MULTI_2 $DESCRIPTION: "iterations"
} dt_iop_cacorrect_params_t;

typedef struct dt_iop_cacorrect_gui_data_t
{
  GtkWidget *avoidshift;
  GtkWidget *iterations;
} dt_iop_cacorrect_gui_data_t;

// this returns a translatable name
const char *name()
{
  // make sure you put all your translatable strings into _() !
  return _("raw chromatic aberrations");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("correct chromatic aberrations for Bayer sensors"),
                                      _("corrective"),
                                      _("linear, raw, scene-referred"),
                                      _("linear, raw"),
                                      _("linear, raw, scene-referred"));
}


int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_ONE_INSTANCE;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RAW;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_cacorrect_params_v2_t
  {
    gboolean avoidshift;
    dt_iop_cacorrect_multi_t iterations;
  } dt_iop_cacorrect_params_v2_t;

  if(old_version == 1)
  {
    dt_iop_cacorrect_params_v2_t *n = malloc(sizeof(dt_iop_cacorrect_params_v2_t));
    n->avoidshift = FALSE;
    n->iterations = 1;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_cacorrect_params_v2_t);
    *new_version = 2;
    return 0;
  }
  return 1;
}

/*==================================================================================
 * begin raw therapee code, hg initial checkout of march 09, 2016 branch master.
 * avoid colorshift code has been added later
 *==================================================================================*/

////////////////////////////////////////////////////////////////
//
//  Chromatic Aberration correction on raw bayer cfa data
//
//		copyright (c) 2008-2010  Emil Martinec <ejmartin@uchicago.edu>
//  copyright (c) for improvements (speedups, iterated correction and avoid colour shift) 2018 Ingo Weyrich <heckflosse67@gmx.de>
//
//  code dated: September 8, 2018
//
//	CA_correct_RT.cc is free software: you can redistribute it and/or modify
//	it under the terms of the GNU General Public License as published by
//	the Free Software Foundation, either version 3 of the License, or
//	(at your option) any later version.
//
//	This program is distributed in the hope that it will be useful,
//	but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
//	GNU General Public License for more details.
//
//	You should have received a copy of the GNU General Public License
//      along with this program.  If not, see <https://www.gnu.org/licenses/>.
//
////////////////////////////////////////////////////////////////
//%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%
static gboolean _LinEqSolve(ssize_t nDim, double *pfMatr, double *pfVect, double *pfSolution)
{
  //==============================================================================
  // return 1 if system not solving, 0 if system solved
  // nDim - system dimension
  // pfMatr - matrix with coefficients
  // pfVect - vector with free members
  // pfSolution - vector with system solution
  // pfMatr becomes triangular after function call
  // pfVect changes after function call
  //
  // Developer: Henry Guennadi Levkin
  //
  //==============================================================================

  double fMaxElem;
  double fAcc;

  ssize_t i, j, k, m;

  for(k = 0; k < (nDim - 1); k++)
  { // base row of matrix
    // search of line with max element
    fMaxElem = fabs(pfMatr[k * nDim + k]);
    m = k;

    for(i = k + 1; i < nDim; i++)
    {
      if(fMaxElem < fabs(pfMatr[i * nDim + k]))
      {
        fMaxElem = pfMatr[i * nDim + k];
        m = i;
      }
    }

    // permutation of base line (index k) and max element line(index m)
    if(m != k)
    {
      for(i = k; i < nDim; i++)
      {
        fAcc = pfMatr[k * nDim + i];
        pfMatr[k * nDim + i] = pfMatr[m * nDim + i];
        pfMatr[m * nDim + i] = fAcc;
      }

      fAcc = pfVect[k];
      pfVect[k] = pfVect[m];
      pfVect[m] = fAcc;
    }

    if(pfMatr[k * nDim + k] == 0.)
    {
      // linear system has no solution
      return FALSE; // needs improvement !!!
    }

    // triangulation of matrix with coefficients
    for(j = (k + 1); j < nDim; j++)
    { // current row of matrix
      fAcc = -pfMatr[j * nDim + k] / pfMatr[k * nDim + k];

      for(i = k; i < nDim; i++)
      {
        pfMatr[j * nDim + i] = pfMatr[j * nDim + i] + fAcc * pfMatr[k * nDim + i];
      }

      pfVect[j] = pfVect[j] + fAcc * pfVect[k]; // free member recalculation
    }
  }

  for(k = (nDim - 1); k >= 0; k--)
  {
    pfSolution[k] = pfVect[k];

    for(i = (k + 1); i < nDim; i++)
    {
      pfSolution[k] -= (pfMatr[k * nDim + i] * pfSolution[i]);
    }

    pfSolution[k] = pfSolution[k] / pfMatr[k * nDim + k];
  }

  return TRUE;
}
// end of linear equation solver
//%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%

enum { BLOCK_SIZE = 112 };

typedef struct dt_ca_fit_t
{
  int order;
  float sum[4], squares[4], count[4];
} dt_ca_fit_t;

static gboolean _fit_shifts(dt_ca_fit_t *fit, const dt_iop_roi_t *sensor, const dt_iop_roi_t *grid,
                            const float (*stats)[4][3], float (*shifts)[4])
{
  const int width = grid->width, height = grid->height;
  // the four estimates are vertical and horizontal shifts for red, then blue
  for(int y = 0; y < height; y++)
    for(int x = 0; x < width; x++)
    {
      const int b = y * width + x;
      const gboolean measured = y * BLOCK_SIZE < sensor->height + 8 && x * BLOCK_SIZE < sensor->width + 8;
      for(int k = 0; k < 4; k++)
      {
        const float *const q = stats[b][k];
        const float s = q[2] > 1e-10f ? q[1] / q[2] : 17.f;
        if(fabsf(s) < 2.f)
        {
          fit->sum[k] += s;
          fit->squares[k] += s * s;
          fit->count[k]++;
        }
        shifts[b][k] = measured ? s : 0.f;
      }
    }

  // the variance estimate includes the preceding iterations
  float variance[4];
  for(int k = 0; k < 4; k++)
  {
    if(!fit->count[k])
    {
      dt_print(DT_DEBUG_PIPE, "[cacorrect] blockdenom vanishes");
      return FALSE;
    }
    variance[k] = fit->squares[k] / fit->count[k] - sqrf(fit->sum[k] / fit->count[k]);
  }

  double normal[2][256] = { 0 }, rhs[4][16] = { 0 };
  int accepted[2] = { 0 };
  const int order = fit->order, n = order * order;
  for(int y = 0; y < height; y++)
    for(int x = 0; x < width; x++)
    {
      // the original fit uses the last quadratic's weight for both colors
      const float *const q = stats[y * width + x][3];
      const float weight = q[2] > 1e-10f ? q[2] / (1e-5f + q[0]) : 0.f;
      double basis[16];
      double v = 1.;
      for(int i = 0; i < order; i++, v *= y+1)
      {
        double h = 1.;
        for(int j = 0; j < order; j++, h *= x+1)
          basis[i * order + j] = v * h;
      }
      for(int color = 0; color < 2; color++)
      {
        const int k = 2 * color;
        float median[2];
        for(int dir = 0; dir < 2; dir++)
        {
          float p[9] __attribute__((aligned(16)));
          int index = 0;
          for(int dy = -1; dy <= 1; dy++)
            for(int dx = -1; dx <= 1; dx++)
            {
              const int u = x+dx < 0 || x+dx >= width ? x-dx : x+dx;
              const int w = y+dy < 0 || y+dy >= height ? y-dy : y+dy;
              p[index++] = shifts[w * width + u][k+dir];
            }
          median[dir] = median9f(p);
        }
        if(sqrf(median[0]) > 4.f * variance[k] || sqrf(median[1]) > 4.f * variance[k+1])
          continue;
        accepted[color]++;
        for(int i = 0; i < n; i++)
        {
          for(int j = 0; j < n; j++)
            normal[color][n*i+j] += basis[i] * basis[j] * weight;
          rhs[k][i] += basis[i] * weight * median[0];
          rhs[k+1][i] += basis[i] * weight * median[1];
        }
      }
    }

  const int count = MIN(accepted[0], accepted[1]);
  if(count < 10)
  {
    dt_print(DT_DEBUG_PIPE, "[cacorrect] restrict fit to linear, numblox = %d ", count);
    return FALSE;
  }
  // the first sparse pass solves the prefix of the assembled matrix.
  // subsequent passes assemble the lower-order system directly
  if(count < 32) fit->order = 2;
  const int size = fit->order * fit->order;
  double coeffs[4][16];
  for(int k = 0; k < 4; k++)
  {
    double matrix[256];
    memcpy(matrix, normal[k/2], sizeof(matrix));
    if(!_LinEqSolve(size, matrix, rhs[k], coeffs[k]))
    {
      dt_print(DT_DEBUG_PIPE, "[cacorrect] can't solve linear equations for color %d direction %d", k/2, k%2);
      return FALSE;
    }
  }

  for(int y = 0; y < height; y++)
    for(int x = 0; x < width; x++)
      for(int k = 0; k < 4; k++)
      {
        float shift = 0.f, v = 1.f;
        for(int i = 0; i < fit->order; i++, v *= y+1)
        {
          float h = v;
          for(int j = 0; j < fit->order; j++, h *= x+1)
            shift += h * coeffs[k][fit->order*i+j];
        }
        shifts[y * width + x][k] = CLAMPF(shift, -3.99f, 3.99f);
      }
  return TRUE;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_iop_cacorrect_params_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  const halide_dimension_t *const dim = call->input->dim;
  const int width = dim[0].extent, height = dim[1].extent;
  // fitting always uses the complete sensor. The last block includes a partial border
  const dt_iop_roi_t grid = { 0, 0, (width+16)/BLOCK_SIZE + 1, (height+16)/BLOCK_SIZE + 1, 1.f };
  const size_t blocks = (size_t)grid.width * grid.height;
  if(dt_pipe_is_fast(piece->pipe) || grid.width < 2 || grid.height < 2 || blocks < 10)
    return backend->copy_window(call->input, 0, 0, call->output);

  const dt_iop_roi_t sensor = { 0, 0, width, height, 1.f };
  const dt_iop_roi_t padded = { -4, -4, width+8, height+8, 1.f };
  const gboolean avoidshift = d->avoidshift && !dt_pipe_is_preview(piece->pipe);
  const uint32_t filters = piece->dsc_in.filters;
  const float scale = dt_iop_get_processed_maximum(piece);
  dt_halide_buffer_t *const residual = dt_halide_alloc_channels(backend, &padded, 1);
  dt_halide_buffer_t *raw[2] = { NULL };
  float (*stats)[4][3] = dt_alloc_aligned(blocks * sizeof(*stats));
  float (*shifts)[4] = dt_alloc_aligned(blocks * sizeof(*shifts));
  dt_halide_buffer_t statistics, field;
  dt_halide_bind_channels(&statistics, &grid, stats, 12);
  dt_halide_bind(&field, &grid, shifts);
  int err = halide_error_code_out_of_memory;
  if(!residual || !stats || !shifts) goto cleanup;

  dt_ca_fit_t fit = { .order = 4 };
  halide_buffer_t *current = call->input;
  for(int pass = 0; pass < (int)d->iterations; pass++)
  {
    err = backend->cacorrect_analyze(current, filters, 1.f/scale, &residual->buffer, &statistics.buffer);
    if(!err) err = halide_copy_to_host(NULL, &statistics.buffer);
    if(err) goto cleanup;
    if(!_fit_shifts(&fit, &sensor, &grid, stats, shifts))
    {
      err = backend->copy_window(current, 0, 0, call->output);
      goto cleanup;
    }

    halide_buffer_t *destination = call->output;
    if(avoidshift || pass + 1 < (int)d->iterations)
    {
      const int next = pass % 2;
      if(!raw[next]) raw[next] = dt_halide_alloc_channels(backend, &sensor, 1);
      if(!raw[next])
      {
        err = halide_error_code_out_of_memory;
        goto cleanup;
      }
      destination = &raw[next]->buffer;
    }
    field.buffer.flags = halide_buffer_flag_host_dirty;
    err = backend->cacorrect_apply(current, &residual->buffer, &field.buffer, filters, scale, destination);
    if(err) goto cleanup;
    current = destination;
  }

  if(avoidshift)
  {
    const dt_halide_gaussian_t blur = dt_halide_gaussian(30.f, DT_IOP_GAUSSIAN_ZERO);
    err = backend->cacorrect_avoidshift(call->input, current, filters, DT_HALIDE_GAUSSIAN(blur), call->output);
  }

cleanup:
  halide_device_free(NULL, &statistics.buffer);
  halide_device_free(NULL, &field.buffer);
  dt_free_align(stats);
  dt_free_align(shifts);
  dt_halide_free(residual);
  dt_halide_free(raw[0]);
  dt_halide_free(raw[1]);
  return err;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  // fit on the entire native sensor, even when export rounding drops its last row
  *roi_in = piece->buf_in;
}

void reload_defaults(dt_iop_module_t *self)
{
  // can't be switched on for non bayer RGB images:
  if(!dt_image_is_bayerRGB(&self->dev->image_storage))
  {
    self->hide_enable_button = TRUE;
    self->default_enabled = FALSE;
  }
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  if(!dt_image_is_bayerRGB(&pipe->image)) piece->enabled = FALSE;
  piece->region = DT_DEV_REGION_WINDOW;
  *(dt_iop_cacorrect_params_t *)piece->data = *(const dt_iop_cacorrect_params_t *)params;
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_cacorrect_gui_data_t *g = self->gui_data;
  dt_iop_cacorrect_params_t *p = self->params;

  const gboolean supported = dt_image_is_bayerRGB(&self->dev->image_storage);
  self->hide_enable_button = !supported;
  if(!supported) self->default_enabled = FALSE;

  gtk_stack_set_visible_child_name(GTK_STACK(self->widget), supported ? "bayer" : "other");
  dt_bauhaus_toggle_set(g->avoidshift, p->avoidshift);

  gtk_widget_set_visible(g->avoidshift, supported);
  gtk_widget_set_visible(g->iterations, supported);
  dt_bauhaus_combobox_set_from_value(g->iterations, p->iterations);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_cacorrect_gui_data_t *g = IOP_GUI_ALLOC(cacorrect);

  g->iterations = dt_bauhaus_combobox_from_params(self, "iterations");
  gtk_widget_set_tooltip_text(g->iterations, _("iteration runs, default is twice"));

  g->avoidshift = dt_bauhaus_toggle_from_params(self, "avoidshift");
  gtk_widget_set_tooltip_text(g->avoidshift, _("activate colorshift correction for blue & red channels"));

  // start building top level widget
  GtkWidget *box_raw = self->widget;
  self->widget = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(self->widget), FALSE);
  gtk_stack_add_named(GTK_STACK(self->widget), box_raw, "bayer");

  GtkWidget *label_other = dt_ui_label_new(_("automatic chromatic aberration correction\nonly for Bayer raw files with 3 color channels"));
  gtk_stack_add_named(GTK_STACK(self->widget), label_other, "other");
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
