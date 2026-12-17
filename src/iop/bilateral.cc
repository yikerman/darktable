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

#define __STDC_FORMAT_MACROS

#include "bauhaus/bauhaus.h"
#include "common/imagebuf.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"
#include <math.h>
#include <stdlib.h>
#include "iop/permutohedral_filter.h"
#include <gtk/gtk.h>

G_BEGIN_DECLS

#include "develop/tiling.h"

/**
 * implementation of the 5d-color bilateral filter using andrew adams
 * et al.'s permutohedral lattice, which they kindly provided online
 * as c++ code, under new bsd license.
 */

#define MAX_DIRECT_STAMP_RADIUS 6

DT_MODULE_INTROSPECTION(1, dt_iop_bilateral_params_t)

typedef struct dt_iop_bilateral_params_t
{
  // standard deviations of the gauss to use for blurring in the dimensions x,y,r,g,b (or L*,a*,b*)
  float radius;           // $MIN: 1.0 $MAX: 50.0 $DEFAULT: 15.0
  float reserved;         // $DEFAULT: 15.0
  float red, green, blue; // $MIN: 0.0001 $MAX: 1.0 $DEFAULT: 0.005
} dt_iop_bilateral_params_t;

typedef struct dt_iop_bilateral_gui_data_t
{
  GtkWidget *radius, *red, *green, *blue;
} dt_iop_bilateral_gui_data_t;

typedef struct dt_iop_bilateral_data_t
{
  dt_iop_bilateral_params_t params;
  int radius;
} dt_iop_bilateral_data_t;

const char *name()
{
  return _("surface blur");
}

const char *aliases()
{
  return _("denoise (bilateral filter)");
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_SUPPORTS_BLENDING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description
    (self,
     _("apply edge-aware surface blur\n"
       "to denoise or smoothen textures"),
     _("corrective and creative"),
     _("linear, RGB, scene-referred"),
     _("linear, RGB"),
     _("linear, RGB, scene-referred"));
}

static float _sigma(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  const auto *d = (const dt_iop_bilateral_data_t *)piece->data;
  return d->params.radius * scale / piece->iscale;
}

static int _radius(const dt_dev_pixelpipe_iop_t *piece, const float sigma)
{
  const dt_iop_roi_t &domain = piece->plan.domain;
  const int support = (int)(3.f * sigma + 1.f);
  const int radius = MIN(support, MIN(domain.width, domain.height) - 2 * support);
  if(sigma < .1f || radius < 1 || (radius <= MAX_DIRECT_STAMP_RADIUS && dt_pipe_is_thumb(piece->pipe)))
    return 0;
  return radius;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  const float sigma = _sigma(piece, roi_out->scale);
  const int radius = _radius(piece, sigma);
  const int halo = radius <= MAX_DIRECT_STAMP_RADIUS ? radius : dt::lattice_support(sigma);
  *roi_in = dt_iop_window_input(piece, roi_out, halo);
}

static void _resolve(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  auto *d = (dt_iop_bilateral_data_t *)piece->data;
  const auto &in = piece->processed_roi_in;
  if((size_t)in.width * in.height > INT_MAX)
  {
    dt_iop_set_module_trouble_message(piece->module, _("image too large"),
                                      _("this module is unable to process\n"
                                        "images with more than 2 gigapixels.\n"
                                        "processing has been skipped."),
                                      "image too large, processing skipped");
    d->radius = 0;
    piece->process_halide = nullptr;
    return;
  }
  dt_iop_clear_module_trouble_message(piece->module);
  d->radius = _radius(piece, _sigma(piece, in.scale));
  // keep sparse kernels with their host dictionary. The six vertex indices
  // per pixel and twelve neighbors per vertex would cost more than the image
  piece->process_halide = d->radius <= MAX_DIRECT_STAMP_RADIUS ? piece->module->process_halide : nullptr;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const auto *d = (const dt_iop_bilateral_data_t *)piece->data;
  if(!d->radius) return call->backend->copy_window(call->input, 0, 0, call->output);

  const auto &p = d->params;
  return call->backend->bilateral_direct(call->input, d->radius, _sigma(piece, piece->processed_roi_in.scale),
                                         p.red, p.green, p.blue, call->output);
}

static size_t _grid_points(const dt_iop_bilateral_params_t &p, const dt_iop_roi_t *roi, const float sigma)
{
  const double size = (double)roi->height * roi->width / sigma / sigma / p.red / p.green / p.blue;
  return size >= (double)SIZE_MAX ? SIZE_MAX : (size_t)size;
}

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
             const void *const ivoid, void *const ovoid,
             const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  if(piece->process_halide)
  {
    dt_iop_process_halide_cpu(self, piece, ivoid, ovoid, roi_in, roi_out);
    return;
  }

  const auto *d = (const dt_iop_bilateral_data_t *)piece->data;
  if(!d->radius)
  {
    dt_iop_copy_image_roi((float *)ovoid, (const float *)ivoid, 4, roi_in, roi_out);
    return;
  }

  dt_halide_buffer_t input, output;
  dt_halide_bind(&input, roi_in, (void *)ivoid);
  dt_halide_bind(&output, roi_out, ovoid);
  const auto *cpu = dt_halide_backend(nullptr);
  const auto &p = d->params;
  const float sigma = _sigma(piece, roi_in->scale);
  const size_t pixels = (size_t)roi_in->width * roi_in->height;
  const size_t grid = _grid_points(p, roi_in, sigma);
  try
  {
    dt::Lattice<5> lattice(roi_in);
    piece->process_failed =
      cpu->permutohedral_project(&input.buffer, 1.f / sigma, 1.f / p.red, 1.f / p.green, 1.f / p.blue,
                                 lattice.vertices, lattice.weights)
      || lattice.filter(&input.buffer, cpu->permutohedral_splat, cpu->permutohedral_blur,
                        PermutohedralLattice<5, 4>::estimatedHashEntries(grid, pixels))
      || cpu->permutohedral_slice(lattice.values, lattice.vertices, lattice.weights, &output.buffer);
  }
  catch(const std::bad_alloc &)
  {
    piece->process_failed = TRUE;
  }
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1,
                   dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  auto *d = (dt_iop_bilateral_data_t *)piece->data;
  d->params = *(const dt_iop_bilateral_params_t *)p1;
  piece->region = DT_DEV_REGION_WINDOW;
  piece->resolve = _resolve;
  piece->resolved = &d->radius;
  piece->resolved_size = sizeof(d->radius);
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = calloc(1, sizeof(dt_iop_bilateral_data_t));
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  const auto *d = (const dt_iop_bilateral_data_t *)piece->data;
  if(d->radius <= MAX_DIRECT_STAMP_RADIUS) return;

  const size_t pixels = (size_t)roi_in->width * roi_in->height;
  const size_t grid = _grid_points(d->params, roi_in, _sigma(piece, roi_in->scale));
  const size_t bytes = PermutohedralLattice<5, 4>::estimatedBytes(grid, pixels);
  // six weights and six vertex indices per pixel, in addition to the sparse table
  tiling->factor += 3.f + bytes / (16.f * pixels);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_bilateral_gui_data_t *g = IOP_GUI_ALLOC(bilateral);

  g->radius = dt_bauhaus_slider_from_params(self, N_("radius"));
  gtk_widget_set_tooltip_text(g->radius, _("spatial extent of the gaussian"));
  dt_bauhaus_slider_set_soft_range(g->radius, 1.0, 30.0);

  g->red = dt_bauhaus_slider_from_params(self, N_("red"));
  gtk_widget_set_tooltip_text(g->red, _("how much to blur red"));
  dt_bauhaus_slider_set_soft_max(g->red, 0.1);
  dt_bauhaus_slider_set_digits(g->red, 4);

  g->green = dt_bauhaus_slider_from_params(self, N_("green"));
  gtk_widget_set_tooltip_text(g->green, _("how much to blur green"));
  dt_bauhaus_slider_set_soft_max(g->green, 0.1);
  dt_bauhaus_slider_set_digits(g->green, 4);

  g->blue = dt_bauhaus_slider_from_params(self, N_("blue"));
  gtk_widget_set_tooltip_text(g->blue, _("how much to blur blue"));
  dt_bauhaus_slider_set_soft_max(g->blue, 0.1);
  dt_bauhaus_slider_set_digits(g->blue, 4);
}

G_END_DECLS

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
