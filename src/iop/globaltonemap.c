/*
    This file is part of darktable,
    Copyright (C) 2012-2026 darktable developers.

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
#include "common/bilateralcl.h"
#include "common/math.h"
#include "common/opencl.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "iop/iop_api.h"

#include <stdlib.h>
#include <string.h>
#include <gtk/gtk.h>
#include <inttypes.h>

#define REDUCESIZE 64

DT_MODULE_INTROSPECTION(3, dt_iop_global_tonemap_params_t)

typedef enum _iop_operator_t
{
  OPERATOR_REINHARD, // $DESCRIPTION: "reinhard"
  OPERATOR_FILMIC,   // $DESCRIPTION: "filmic"
  OPERATOR_DRAGO     // $DESCRIPTION: "drago"
} _iop_operator_t;

typedef struct dt_iop_global_tonemap_params_t
{
  _iop_operator_t operator; // $DEFAULT: OPERATOR_DRAGO
  struct
  {
    float bias;      // $MIN: 0.5 $MAX: 1 $DEFAULT: 0.85 $DESCRIPTION: "bias"
    float max_light; // cd/m2 $MIN: 1 $MAX: 500 $DEFAULT: 100.0 $DESCRIPTION: "target"
  } drago;
  float detail; // $MIN: -1.0 $MAX: 1.0 $DEFAULT: 0.0
} dt_iop_global_tonemap_params_t;

typedef struct dt_iop_global_tonemap_data_t
{
  _iop_operator_t operator;
  struct
  {
    float bias;
    float max_light; // cd/m2
  } drago;
  float detail;
  float lwmax;
} dt_iop_global_tonemap_data_t;

typedef struct dt_iop_global_tonemap_gui_data_t
{
  GtkWidget *operator;
  struct
  {
    GtkWidget *bias;
    GtkWidget *max_light;
  } drago;
  GtkWidget *detail;
} dt_iop_global_tonemap_gui_data_t;

typedef struct dt_iop_global_tonemap_global_data_t
{
  int kernel_pixelmax_first;
  int kernel_pixelmax_second;
  int kernel_global_tonemap_reinhard;
  int kernel_global_tonemap_drago;
  int kernel_global_tonemap_filmic;
} dt_iop_global_tonemap_global_data_t;


const char *name()
{
  return _("global tonemap");
}

const char *deprecated_msg()
{
  return _("this module is deprecated. please use the filmic rgb module instead.");
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_DEPRECATED;
}

int default_group()
{
  return IOP_GROUP_TONE | IOP_GROUP_GRADING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_LAB;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_global_tonemap_params_v3_t
  {
    _iop_operator_t operator; // $DEFAULT: OPERATOR_DRAGO
    struct
    {
      float bias;
      float max_light;
    } drago;
    float detail;
  } dt_iop_global_tonemap_params_v3_t;

  if(old_version < 3)
  {
    typedef struct dt_iop_global_tonemap_params_v1_t
    {
      _iop_operator_t operator; // $DEFAULT: OPERATOR_DRAGO
      struct
      {
        float bias;
        float max_light;
      } drago;
    } dt_iop_global_tonemap_params_v1_t;

    const dt_iop_global_tonemap_params_v1_t *o = old_params;
    dt_iop_global_tonemap_params_v3_t *n =
      malloc(sizeof(dt_iop_global_tonemap_params_v3_t));

    // only appended detail, 0 is no-op
    memcpy(n, o, sizeof(dt_iop_global_tonemap_params_v1_t));
    n->detail = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_global_tonemap_params_v3_t);
    *new_version = 3;
    return 0;
  }
  return 1;
}

static void _drago_parameters(const dt_iop_global_tonemap_data_t *d, dt_aligned_pixel_t p)
{
  const float eps = 0.0001f;
  p[0] = eps;
  p[1] = d->drago.max_light * 0.01 / log10f(d->lwmax + 1.f);
  p[2] = logf(fmaxf(eps, d->drago.bias)) / logf(0.5f);
  p[3] = d->lwmax;
}

static void _drago_peak(dt_dev_pixelpipe_iop_t *piece, const float *const restrict in,
                        const dt_iop_roi_t *roi_in)
{
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(piece, roi_in, FALSE);
  if(!piece->pipe->nocache && piece->analysis_hash == key && key != DT_INVALID_HASH) return;

  dt_iop_global_tonemap_data_t *const d = piece->data;
  const size_t count = (size_t)roi_in->width * roi_in->height;
  float peak = 0.f;
  DT_OMP_FOR(reduction(max : peak))
  for(size_t k = 0; k < count; k++)
    peak = fmaxf(peak, in[4*k]);

  d->lwmax = fmaxf(0.0001f, peak * 0.01f);
  piece->analysis_hash = key;
}

void process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, const void *const ivoid,
             void *const ovoid, const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  dt_iop_global_tonemap_data_t *data = piece->data;
  const float scale = fmaxf(piece->iscale / roi_in->scale, 1.f);
  const float sigma_r = 8.0f; // does not depend on scale
  const float iw = piece->buf_in.width / scale;
  const float ih = piece->buf_in.height / scale;
  const float sigma_s = fminf(iw, ih) * 0.03f;
  dt_bilateral_t *b = NULL;
  if(data->detail != 0.0f)
  {
    b = dt_bilateral_init(roi_in->width, roi_in->height, sigma_s, sigma_r);
    if(!b)
    {
      dt_print(DT_DEBUG_ALWAYS, "[globaltonemap] error: memory allocation failed for bilateral filter, the module does nothing");
      dt_control_log(_("error: bilateral filter failed to allocate memory, check your RAM usage!"));
      // Copy the input buffer to the output buffer, making the processing no-op
      // Another possible option is to not copy the buffer so that the garbage
      // output will be more likely to draw the user's attention to the warning
      // that the operation cannot be performed
      dt_iop_copy_image_roi(ovoid, ivoid, piece->colors, roi_in, roi_out);
      return;
    }
    // get detail from unchanged input buffer
    dt_bilateral_splat(b, (float *)ivoid);
  }

  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, roi_out);
  dt_aligned_pixel_t p = { 0 };
  if(data->operator == OPERATOR_DRAGO)
  {
    _drago_peak(piece, ivoid, roi_in);
    _drago_parameters(data, p);
  }

  DT_OMP_FOR()
  for(int y = 0; y < window.height; y++)
  {
    const float *const restrict in = (const float *)ivoid
      + 4 * ((size_t)(y + window.y) * roi_in->width + window.x);
    float *const restrict out = (float *)ovoid + 4 * (size_t)y * window.width;
    switch(data->operator)
    {
      case OPERATOR_REINHARD:
        for(int x = 0; x < window.width; x++)
        {
          const float l = in[4*x] / 100.0;
          copy_pixel(out + 4*x, in + 4*x);
          out[4*x] = 100.0 * (l / (1.0f + l));
        }
        break;
      case OPERATOR_DRAGO:
        for(int x = 0; x < window.width; x++)
        {
          const float lw = in[4*x] * 0.01f;
          copy_pixel(out + 4*x, in + 4*x);
          out[4*x] = 100.f * (p[1] * logf(fmaxf(p[0], lw + 1.f))
                              / logf(fmaxf(p[0], 2.f + powf(lw / p[3], p[2]) * 8.f)));
        }
        break;
      case OPERATOR_FILMIC:
        for(int x = 0; x < window.width; x++)
        {
          const float l = fmaxf(0.f, in[4*x] / 100.0 - 0.004f);
          copy_pixel(out + 4*x, in + 4*x);
          out[4*x] = 100.0 * ((l * (6.2 * l + .5)) / (l * (6.2 * l + 1.7) + .06));
        }
        break;
    }
  }

  if(data->detail != 0.0f)
  {
    dt_bilateral_blur(b);
    // and apply it to output buffer after logscale
    dt_bilateral_slice_to_output_roi(b, ivoid, ovoid, data->detail, &window);
    dt_bilateral_free(b);
  }
}

#ifdef HAVE_OPENCL
static int _drago_peak_cl(dt_dev_pixelpipe_iop_t *piece, cl_mem dev_in,
                          const dt_iop_roi_t *roi_in)
{
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(piece, roi_in, FALSE);
  if(!piece->pipe->nocache && piece->analysis_hash == key && key != DT_INVALID_HASH) return CL_SUCCESS;

  dt_iop_global_tonemap_data_t *const d = piece->data;
  const dt_iop_global_tonemap_global_data_t *const gd = piece->module->global_data;
  const int devid = piece->pipe->devid;
  const int width = roi_in->width;
  const int height = roi_in->height;
  cl_int err;
  cl_mem dev_m = NULL;
  cl_mem dev_r = NULL;
  float maximum[REDUCESIZE] DT_ALIGNED_ARRAY;

  dt_opencl_local_buffer_t flocopt = { .xfactor = 1, .yfactor = 1, .cellsize = sizeof(float),
                                       .sizex = 1 << 4, .sizey = 1 << 4 };

  err = dt_opencl_local_buffer_opt(devid, gd->kernel_pixelmax_first, &flocopt);
  if(err != CL_SUCCESS) goto finally;

  const size_t bwidth = ROUNDUP(width, flocopt.sizex);
  const size_t bheight = ROUNDUP(height, flocopt.sizey);

  const int bufsize = (bwidth / flocopt.sizex) * (bheight / flocopt.sizey);

  dt_opencl_local_buffer_t slocopt = { .xfactor = 1, .yfactor = 1, .cellsize = sizeof(float),
                                       .sizex = 1 << 16, .sizey = 1 };

  err = dt_opencl_local_buffer_opt(devid, gd->kernel_pixelmax_second, &slocopt);
  if(err != CL_SUCCESS) goto finally;

  const int reducesize = MIN(REDUCESIZE, ROUNDUP(bufsize, slocopt.sizex) / slocopt.sizex);

  size_t sizes[2];
  size_t local[2];

  dev_m = dt_opencl_alloc_device_buffer(devid, sizeof(float) * bufsize);
  if(!dev_m) return CL_MEM_OBJECT_ALLOCATION_FAILURE;

  dev_r = dt_opencl_alloc_device_buffer(devid, sizeof(float) * reducesize);
  if(!dev_r)
  {
    dt_opencl_release_mem_object(dev_m);
    return CL_MEM_OBJECT_ALLOCATION_FAILURE;
  }

  sizes[0] = bwidth;
  sizes[1] = bheight;
  local[0] = flocopt.sizex;
  local[1] = flocopt.sizey;
  err = dt_opencl_enqueue_kernel_2d_local_args(devid, gd->kernel_pixelmax_first, sizes, local,
    CLARG(dev_in), CLARG(width), CLARG(height),
    CLARG(dev_m), CLLOCAL(sizeof(float) * flocopt.sizex * flocopt.sizey));
  if(err != CL_SUCCESS) goto finally;

  sizes[0] = (size_t)reducesize * slocopt.sizex;
  sizes[1] = 1;
  local[0] = slocopt.sizex;
  local[1] = 1;
  err = dt_opencl_enqueue_kernel_2d_local_args(devid, gd->kernel_pixelmax_second, sizes, local,
    CLARG(dev_m), CLARG(dev_r), CLARG(bufsize),
    CLLOCAL(sizeof(float) * slocopt.sizex));
  if(err != CL_SUCCESS) goto finally;

  err = dt_opencl_read_buffer_from_device(devid, maximum, dev_r, 0,
                                          sizeof(float) * reducesize, TRUE);
  if(err != CL_SUCCESS) goto finally;

  float peak = 0.f;
  for(int k = 0; k < reducesize; k++)
    peak = fmaxf(peak, maximum[k]);
  d->lwmax = fmaxf(0.0001f, peak * 0.01f);
  piece->analysis_hash = key;

finally:
  dt_opencl_release_mem_object(dev_m);
  dt_opencl_release_mem_object(dev_r);
  return err;
}

int process_cl(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece, cl_mem dev_in, cl_mem dev_out,
               const dt_iop_roi_t *const roi_in, const dt_iop_roi_t *const roi_out)
{
  dt_iop_global_tonemap_data_t *d = piece->data;
  dt_iop_global_tonemap_global_data_t *gd = self->global_data;
  dt_bilateral_cl_t *b = NULL;

  cl_int err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
  const int devid = piece->pipe->devid;
  int gtkernel = -1;

  const int width = roi_out->width;
  const int height = roi_out->height;
  dt_aligned_pixel_t parameters = { 0.0f };

  switch(d->operator)
  {
    case OPERATOR_REINHARD:
      gtkernel = gd->kernel_global_tonemap_reinhard;
      break;
    case OPERATOR_DRAGO:
      gtkernel = gd->kernel_global_tonemap_drago;
      break;
    case OPERATOR_FILMIC:
      gtkernel = gd->kernel_global_tonemap_filmic;
      break;
  }

  if(d->operator == OPERATOR_DRAGO)
  {
    err = _drago_peak_cl(piece, dev_in, roi_in);
    if(err != CL_SUCCESS) return err;
    _drago_parameters(d, parameters);
  }

  const dt_iop_roi_t window = dt_iop_roi_relative(roi_in, roi_out);
  const int origin[2] = { window.x, window.y };
  const float scale = piece->iscale / roi_in->scale;
  const float sigma_r = 8.0f; // does not depend on scale
  const float iw = piece->buf_in.width / scale;
  const float ih = piece->buf_in.height / scale;
  const float sigma_s = fminf(iw, ih) * 0.03f;

  if(d->detail != 0.0f)
  {
    err = DT_OPENCL_DEFAULT_ERROR;
    b = dt_bilateral_init_cl(devid, roi_in->width, roi_in->height, sigma_s, sigma_r);
    if(!b) goto finally;
    // get detail from unchanged input buffer
    err = dt_bilateral_splat_cl(b, dev_in);
    if(err != CL_SUCCESS) goto finally;
  }

  err = dt_opencl_enqueue_kernel_2d_args(devid, gtkernel, width, height,
    CLARG(dev_in), CLARG(dev_out), CLARG(width), CLARG(height), CLARG(origin), CLARG(parameters));
  if(err != CL_SUCCESS) goto finally;

  if(d->detail != 0.0f)
  {
    err = dt_bilateral_blur_cl(b);
    if(err != CL_SUCCESS) goto finally;
    // and apply it to output buffer after logscale
    err = dt_bilateral_slice_to_output_cl(b, dev_in, dev_out, d->detail, &window);
  }

finally:
  if(b) dt_bilateral_free_cl(b);
  return err;
}
#endif


void tiling_callback(dt_iop_module_t *self, struct dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  dt_iop_global_tonemap_data_t *d = piece->data;

  const float scale = piece->iscale / roi_in->scale;
  const float iw = piece->buf_in.width / scale;
  const float ih = piece->buf_in.height / scale;
  const float sigma_s = fminf(iw, ih) * 0.03f;
  const float sigma_r = 8.0f;
  const int detail = (d->detail != 0.0f);

  const int width = roi_in->width;
  const int height = roi_in->height;
  const int channels = piece->colors;

  const size_t basebuffer = sizeof(float) * channels * width * height;

  tiling->factor = 2.0f + (detail ? (float)dt_bilateral_memory_use2(width, height, sigma_s, sigma_r) / basebuffer : 0.0f);
  tiling->maxbuf
      = (detail ? MAX(1.0f, (float)dt_bilateral_singlebuffer_size2(width, height, sigma_s, sigma_r) / basebuffer) : 1.0f);
  tiling->overhead = 0;
  tiling->overlap = (detail ? ceilf(4 * sigma_s) : 0);
  tiling->align = 1;
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_global_tonemap_params_t *p = (dt_iop_global_tonemap_params_t *)p1;
  dt_iop_global_tonemap_data_t *d = piece->data;

  d->operator= p->operator;
  d->drago.bias = p->drago.bias;
  d->drago.max_light = p->drago.max_light;
  d->detail = p->detail;

  // both the peak and the bilateral grid depend on pixels outside the window
  piece->region = d->operator == OPERATOR_DRAGO || d->detail != 0.f
    ? DT_DEV_REGION_WHOLE : DT_DEV_REGION_POINTWISE;

#ifdef HAVE_OPENCL
  if(d->detail != 0.0f)
    piece->process_cl_ready = (piece->process_cl_ready && !dt_opencl_avoid_atomics(pipe->devid));
#endif
}

void init_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = calloc(1, sizeof(dt_iop_global_tonemap_data_t));
}

void cleanup_pipe(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  free(piece->data);
  piece->data = NULL;
}

void init_global(dt_iop_module_so_t *self)
{
  const int program = 8; // extended.cl from programs.conf
  dt_iop_global_tonemap_global_data_t *gd = malloc(sizeof(dt_iop_global_tonemap_global_data_t));
  self->data = gd;
  gd->kernel_pixelmax_first = dt_opencl_create_kernel(program, "pixelmax_first");
  gd->kernel_pixelmax_second = dt_opencl_create_kernel(program, "pixelmax_second");
  gd->kernel_global_tonemap_reinhard = dt_opencl_create_kernel(program, "global_tonemap_reinhard");
  gd->kernel_global_tonemap_drago = dt_opencl_create_kernel(program, "global_tonemap_drago");
  gd->kernel_global_tonemap_filmic = dt_opencl_create_kernel(program, "global_tonemap_filmic");
}


void cleanup_global(dt_iop_module_so_t *self)
{
  dt_iop_global_tonemap_global_data_t *gd = self->data;
  dt_opencl_free_kernel(gd->kernel_pixelmax_first);
  dt_opencl_free_kernel(gd->kernel_pixelmax_second);
  dt_opencl_free_kernel(gd->kernel_global_tonemap_reinhard);
  dt_opencl_free_kernel(gd->kernel_global_tonemap_drago);
  dt_opencl_free_kernel(gd->kernel_global_tonemap_filmic);
  free(self->data);
  self->data = NULL;
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_global_tonemap_gui_data_t *g = self->gui_data;
  dt_iop_global_tonemap_params_t *p = self->params;

  if(!w || w == g->operator)
  {
    gtk_widget_set_visible(g->drago.bias, p->operator == OPERATOR_DRAGO);
    gtk_widget_set_visible(g->drago.max_light, p->operator == OPERATOR_DRAGO);
  }
}

void gui_update(dt_iop_module_t *self)
{
  gui_changed(self, NULL, NULL);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_global_tonemap_gui_data_t *g = IOP_GUI_ALLOC(global_tonemap);

  g->operator = dt_bauhaus_combobox_from_params(self, N_("operator"));
  gtk_widget_set_tooltip_text(g->operator, _("the global tonemap operator"));

  g->drago.bias = dt_bauhaus_slider_from_params(self, "drago.bias");
  gtk_widget_set_tooltip_text(g->drago.bias, _("the bias for tonemapper controls the linearity, "
                                               "the higher the more details in blacks"));

  g->drago.max_light = dt_bauhaus_slider_from_params(self, "drago.max_light");
  gtk_widget_set_tooltip_text(g->drago.max_light, _("the target light for tonemapper specified as cd/m2"));

  g->detail = dt_bauhaus_slider_from_params(self, N_("detail"));
  dt_bauhaus_slider_set_digits(g->detail, 3);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
