/*
   This file is part of darktable,
   Copyright (C) 2021-2026 darktable developers.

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
#include "common/bspline.h"
#include "common/darktable.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/gtk.h"
#include "gui/presets.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

DT_MODULE_INTROSPECTION(2, dt_iop_diffuse_params_t)

#define MAX_NUM_SCALES 10
typedef struct dt_iop_diffuse_params_t
{
  // global parameters
  int iterations;           // $MIN: 0    $MAX: 500  $DEFAULT: 1  $DESCRIPTION: "iterations"
  float sharpness;          // $MIN: -1.  $MAX: 1.   $DEFAULT: 0. $DESCRIPTION: "sharpness"
  int radius;               // $MIN: 0    $MAX: 2048 $DEFAULT: 8  $DESCRIPTION: "radius span"
  float regularization;     // $MIN: 0.   $MAX: 4.   $DEFAULT: 0. $DESCRIPTION: "edge sensitivity"
  float variance_threshold; // $MIN: -2.  $MAX: 2.   $DEFAULT: 0. $DESCRIPTION: "edge threshold"

  float anisotropy_first;   // $MIN: -10. $MAX: 10.  $DEFAULT: 0. $DESCRIPTION: "1st order anisotropy"
  float anisotropy_second;  // $MIN: -10. $MAX: 10.  $DEFAULT: 0. $DESCRIPTION: "2nd order anisotropy"
  float anisotropy_third;   // $MIN: -10. $MAX: 10.  $DEFAULT: 0. $DESCRIPTION: "3rd order anisotropy"
  float anisotropy_fourth;  // $MIN: -10. $MAX: 10.  $DEFAULT: 0. $DESCRIPTION: "4th order anisotropy"

  float threshold;          // $MIN: 0.   $MAX: 8.   $DEFAULT: 0. $DESCRIPTION: "luminance masking threshold"

  float first;              // $MIN: -1.  $MAX: 1.   $DEFAULT: 0. $DESCRIPTION: "1st order speed"
  float second;             // $MIN: -1.  $MAX: 1.   $DEFAULT: 0. $DESCRIPTION: "2nd order speed"
  float third;              // $MIN: -1.  $MAX: 1.   $DEFAULT: 0. $DESCRIPTION: "3rd order speed"
  float fourth;             // $MIN: -1.  $MAX: 1.   $DEFAULT: 0. $DESCRIPTION: "4th order speed"

  // v2
  int radius_center;        // $MIN: 0    $MAX: 1024 $DEFAULT: 0  $DESCRIPTION: "central radius"

  // new versions add params mandatorily at the end, so we can memcpy old parameters at the beginning

} dt_iop_diffuse_params_t;


typedef struct dt_iop_diffuse_gui_data_t
{
  GtkWidget *iterations, *fourth, *third, *second, *radius, *radius_center, *sharpness, *threshold, *regularization, *first,
      *anisotropy_first, *anisotropy_second, *anisotropy_third, *anisotropy_fourth, *regularization_first, *variance_threshold;
} dt_iop_diffuse_gui_data_t;

const char *name()
{
  return _("diffuse or sharpen");
}

const char *aliases()
{
  return _("diffusion|deconvolution|blur|sharpening|bloom|clarity|dehaze|denoise|inpaint|watercolor");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description
    (self,
     _("simulate directional diffusion of light with heat transfer model\n"
       "to apply an iterative edge-oriented blur, inpaint damaged parts\n"
       "of the image, or to remove blur with blind deconvolution"),
     _("corrective and creative"),
     _("linear, RGB, scene-referred"),
     _("linear, RGB"),
     _("linear, RGB, scene-referred"));
}

int default_group()
{
  return IOP_GROUP_EFFECTS;
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_diffuse_params_v2_t
  {
    // global parameters
    int iterations;
    float sharpness;
    int radius;
    float regularization;
    float variance_threshold;

    float anisotropy_first;
    float anisotropy_second;
    float anisotropy_third;
    float anisotropy_fourth;

    float threshold;

    float first;
    float second;
    float third;
    float fourth;

    // v2
    int radius_center;
  } dt_iop_diffuse_params_v2_t;

  if(old_version == 1)
  {
    typedef struct dt_iop_diffuse_params_v1_t
    {
      // global parameters
      int iterations;
      float sharpness;
      int radius;
      float regularization;
      float variance_threshold;

      float anisotropy_first;
      float anisotropy_second;
      float anisotropy_third;
      float anisotropy_fourth;

      float threshold;

      float first;
      float second;
      float third;
      float fourth;
    } dt_iop_diffuse_params_v1_t;

    const dt_iop_diffuse_params_v1_t *o = (dt_iop_diffuse_params_v1_t *)old_params;
    dt_iop_diffuse_params_v2_t *n = malloc(sizeof(dt_iop_diffuse_params_v2_t));

    // copy common parameters
    memcpy(n, o, sizeof(dt_iop_diffuse_params_v1_t));

    // init only new parameters
    n->radius_center = 0;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_diffuse_params_v2_t);
    *new_version = 2;
    return 0;
  }
  return 1;
}

void init_presets(dt_iop_module_so_t *self)
{
  // deblurring presets

  dt_gui_presets_add_generic(_("lens deblur | soft"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 8,
                                 .radius_center = 0,
                                 .radius = 8,

                                 .first = -0.25f,
                                 .second = +0.125f,
                                 .third = -0.50f,
                                 .fourth = +0.25f,

                                 .anisotropy_first = +1.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = +1.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 3.f,
                                 .variance_threshold = +1.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("lens deblur | medium"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 16,
                                 .radius_center = 0,
                                 .radius = 10,

                                 .first = -0.25f,
                                 .second = +0.125f,
                                 .third = -0.50f,
                                 .fourth = +0.25f,

                                 .anisotropy_first = +1.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = +1.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 3.f,
                                 .variance_threshold = +1.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("lens deblur | hard"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 24,
                                 .radius_center = 0,
                                 .radius = 12,

                                 .first = -0.25f,
                                 .second = +0.125f,
                                 .third = -0.50f,
                                 .fourth = +0.25f,

                                 .anisotropy_first = +1.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = +1.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 3.f,
                                 .variance_threshold = +1.f,

                                 .threshold = 0.0f
                               },

                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("dehaze | default"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 10,
                                 .radius_center = 0,
                                 .radius = 512,

                                 .first = -0.20f,
                                 .second = +0.10f,
                                 .third = -0.20f,
                                 .fourth = +0.10f,

                                 .anisotropy_first = 2.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = 2.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 2.5f,
                                 .variance_threshold = 0.25f,

                                 .threshold = 0.0f
                               },

                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("dehaze | extra contrast"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 10,
                                 .radius_center = 0,
                                 .radius = 512,

                                 .first = -0.20f,
                                 .second = +0.10f,
                                 .third = -0.20f,
                                 .fourth = +0.10f,

                                 .anisotropy_first = 2.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = 2.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.007f,
                                 .regularization = 1.0f,
                                 .variance_threshold = 0.25f,

                                 .threshold = 0.0f
                               },

                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("denoise | fine"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 32,
                                 .radius_center = 2,
                                 .radius = 1,

                                 .first = 0.06f,
                                 .second = 0.0f,
                                 .third = 0.06f,
                                 .fourth = 0.0f,

                                 .anisotropy_first = +2.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = +2.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 4.f,
                                 .variance_threshold = -0.25f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("denoise | medium"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 32,
                                 .radius_center = 4,
                                 .radius = 3,

                                 .first = 0.05f,
                                 .second = 0.0f,
                                 .third = 0.05f,
                                 .fourth = 0.0f,

                                 .anisotropy_first = +2.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = +2.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 4.f,
                                 .variance_threshold = -0.25f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("denoise | coarse"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 32,
                                 .radius_center = 8,
                                 .radius = 6,

                                 .first = 0.04f,
                                 .second = 0.0f,
                                 .third = 0.04f,
                                 .fourth = 0.0f,

                                 .anisotropy_first = +2.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = +2.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 4.f,
                                 .variance_threshold = -0.25f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("surface blur"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 2,
                                 .radius_center = 0,
                                 .radius = 32,

                                 .first = 1.0f,
                                 .second = 1.0f,
                                 .third = 1.0f,
                                 .fourth = 1.0f,

                                 .anisotropy_first = +4.f,
                                 .anisotropy_second = +4.f,
                                 .anisotropy_third = +4.f,
                                 .anisotropy_fourth = +4.f,

                                 .sharpness = 0.0f,
                                 .regularization = 4.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("artistic effects | bloom"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 1,
                                 .radius_center = 0,
                                 .radius = 32,

                                 .first = 0.5f,
                                 .second = 0.5f,
                                 .third = 0.5f,
                                 .fourth = 0.5f,

                                 .anisotropy_first = 0.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third =  0.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 0.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("sharpen demosaicing | no AA filter"), self->op,
                             self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 1,
                                 .radius_center = 0,
                                 .radius = 4,

                                 .first = -0.25f,
                                 .second = -0.25f,
                                 .third = -0.25f,
                                 .fourth = -0.25f,

                                 .anisotropy_first = 1.f,
                                 .anisotropy_second = 1.f,
                                 .anisotropy_third =  1.f,
                                 .anisotropy_fourth = 1.f,

                                 .sharpness = 0.0f,
                                 .regularization = 1.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("sharpen demosaicing | AA filter"), self->op,
                             self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 1,
                                 .radius_center = 0,
                                 .radius = 8,

                                 .first = -0.25f,
                                 .second = -0.25f,
                                 .third = -0.25f,
                                 .fourth = -0.25f,

                                 .anisotropy_first = 1.f,
                                 .anisotropy_second = 1.f,
                                 .anisotropy_third =  1.f,
                                 .anisotropy_fourth = 1.f,

                                 .sharpness = 0.0f,
                                 .regularization = 1.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },

                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("artistic effects | simulate watercolor"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 4,
                                 .radius_center = 0,
                                 .radius = 64,

                                 .first = 0.f,
                                 .second = 0.f,
                                 .third = 0.5f,
                                 .fourth = 0.5f,

                                 .anisotropy_first = 0.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third =  4.f,
                                 .anisotropy_fourth = 4.f,

                                 .sharpness = 0.0f,
                                 .regularization = 2.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("artistic effects | simulate line drawing"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 50,
                                 .radius_center = 0,
                                 .radius = 64,

                                 .first = -1.f,
                                 .second = -1.f,
                                 .third = -1.f,
                                 .fourth = -1.f,

                                 .anisotropy_first = -5.f,
                                 .anisotropy_second = -5.f,
                                 .anisotropy_third =  -5.f,
                                 .anisotropy_fourth = -5.f,

                                 .sharpness = 0.0f,
                                 .regularization = 4.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  // local contrast

  dt_gui_presets_add_generic(_("local contrast | normal"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 10,
                                 .radius_center = 512,
                                 .radius = 384,

                                 .first = -0.50f,
                                 .second = 0.f,
                                 .third = 0.f,
                                 .fourth = -0.50f,

                                 .anisotropy_first = -2.5f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = 0.f,
                                 .anisotropy_fourth = -2.5f,

                                 .sharpness = 0.0f,
                                 .regularization = 1.f,
                                 .variance_threshold = 1.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("local contrast | fine"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 5,
                                 .radius_center = 0,
                                 .radius = 170,

                                 .first = -0.15f,
                                 .second = 0.05f,
                                 .third = 0.05f,
                                 .fourth = -0.15f,

                                 .anisotropy_first = 10.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = 0.f,
                                 .anisotropy_fourth = 10.f,

                                 .sharpness = 0.0f,
                                 .regularization = 2.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 0.0f
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("inpaint highlights"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 32,
                                 .radius_center = 0,
                                 .radius = 4,

                                 .first = +0.0f,
                                 .second = +0.0f,
                                 .third = +0.0f,
                                 .fourth = +0.5f,

                                 .anisotropy_first = +0.f,
                                 .anisotropy_second = +0.f,
                                 .anisotropy_third = +0.f,
                                 .anisotropy_fourth = +2.f,

                                 .sharpness = 0.0f,
                                 .regularization = 0.f,
                                 .variance_threshold = 0.f,

                                 .threshold = 1.41f,
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  // fast presets for slow hardware

  dt_gui_presets_add_generic(_("sharpness | fast"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 1,
                                 .radius_center = 0,
                                 .radius = 128,

                                 .first = 0.f,
                                 .second = 0.f,
                                 .third = -0.50f,
                                 .fourth = 0.f,

                                 .anisotropy_first = 0.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = 5.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 0.25f,
                                 .variance_threshold = 0.25f,

                                 .threshold = 0.0f,
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  // two more sharpness (standard & strong)

  dt_gui_presets_add_generic(_("sharpness | normal"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 3,
                                 .radius_center = 0,
                                 .radius = 3,

                                 .first = 0.0065f,
                                 .second = -0.25f,
                                 .third = -0.25f,
                                 .fourth = -0.2774f,

                                 .anisotropy_first = 1.f,
                                 .anisotropy_second = 1.f,
                                 .anisotropy_third = 1.f,
                                 .anisotropy_fourth = 1.f,

                                 .sharpness = 0.0f,
                                 .regularization = 2.94f,
                                 .threshold = 0.0f,

                                 .variance_threshold = 0.0f,
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("sharpness | strong"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 6,
                                 .radius_center = 0,
                                 .radius = 3,

                                 .first = 0.0065f,
                                 .second = -0.25f,
                                 .third = -0.25f,
                                 .fourth = -0.2774f,

                                 .anisotropy_first = 1.f,
                                 .anisotropy_second = 1.f,
                                 .anisotropy_third = 1.f,
                                 .anisotropy_fourth = 1.f,

                                 .sharpness = 0.0f,
                                 .regularization = 2.15f,
                                 .variance_threshold = 0.22f,

                                 .threshold = 0.0f,
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);

  dt_gui_presets_add_generic(_("local contrast | fast"), self->op, self->version(),
                             &(dt_iop_diffuse_params_t)
                               { .iterations = 1,
                                 .radius_center = 512,
                                 .radius = 512,

                                 .first = 0.f,
                                 .second = 0.f,
                                 .third = -0.50f,
                                 .fourth = 0.f,

                                 .anisotropy_first = 0.f,
                                 .anisotropy_second = 0.f,
                                 .anisotropy_third = 5.f,
                                 .anisotropy_fourth = 0.f,

                                 .sharpness = 0.0f,
                                 .regularization = 0.01f,
                                 .variance_threshold = 0.05f,

                                 .threshold = 0.0f,
                               },
                             sizeof(dt_iop_diffuse_params_t), TRUE,
                             DEVELOP_BLEND_CS_RGB_SCENE);
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *params, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_diffuse_params_t *const p = (const dt_iop_diffuse_params_t *)params;
  *(dt_iop_diffuse_params_t *)piece->data = *p;
  piece->region = DT_DEV_REGION_FILTER;
  // inpainting seeds depend on the complete grid even for an interior window
  piece->resolved = &piece->plan.domain;
  piece->resolved_size = p->threshold > 0.f ? sizeof(piece->plan.domain) : 0;
}

static int _scales(const dt_dev_pixelpipe_iop_t *piece, const float zoom)
{
  const dt_iop_diffuse_params_t *const p = piece->data;
  const float radius = (p->radius + p->radius_center) * 2.f / zoom;
  const int steps = num_steps_to_reach_equivalent_sigma(B_SPLINE_SIGMA, radius);
  const int scales = MIN(steps, MAX_NUM_SCALES);
  const dt_dev_pixelpipe_t *const pipe = piece->pipe;
  if(scales > 1 && p->threshold == 0.f && dt_pipe_is_canvas(pipe)
     && !dt_pipe_is_image(pipe) && !pipe->view.late_scaling)
  {
    // at zero weight the coarsest blur and residual reconstruct their input.
    // On the canvas omit one outer scale below a Gaussian weight of 0.0001
    const float outer = equivalent_sigma_at_step(B_SPLINE_SIGMA, scales - 1) * zoom;
    if(outer - p->radius_center > sqrtf(-logf(1e-4f)) * p->radius)
      return scales - 1;
  }
  return scales;
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  const dt_iop_diffuse_params_t *const p = piece->data;
  const int scales = _scales(piece, fmaxf(piece->iscale / roi_out->scale, 1.f));
  // each scale needs two steps for the spline and one more for diffusion
  const int radius = 3 * ((1 << scales) - 1) * MAX(p->iterations, 1);
  *roi_in = dt_iop_window_input(piece, roi_out, dt_pipe_is_fast(piece->pipe) ? 0 : radius);
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  if(!dt_pipe_is_fast(piece->pipe))
  {
    // a padded tile needs both low-frequency planes even when the full frame can reuse its output
    tiling->factor = 4.f + _scales(piece, fmaxf(piece->iscale / roi_in->scale, 1.f));
  }
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  const dt_halide_backend_t *const backend = call->backend;
  if(dt_pipe_is_fast(piece->pipe))
    return backend->copy_window(call->input, 0, 0, call->output);

  const dt_iop_diffuse_params_t *const p = piece->data;
  const halide_dimension_t *const in = call->input->dim;
  const dt_iop_roi_t roi = { in[0].min, in[1].min, in[0].extent, in[1].extent, piece->processed_roi_in.scale };
  const float zoom = fmaxf(piece->iscale / roi.scale, 1.f);
  const int scales = _scales(piece, zoom);
  const int iterations = MAX(p->iterations, 1);
  const float regularization = powf(10.f, p->regularization) - 1.f;
  const float variance = powf(10.f, p->variance_threshold);
  float norm[MAX_NUM_SCALES], penalty[MAX_NUM_SCALES];
  for(int s = 0; s < scales; ++s)
  {
    const float radius = equivalent_sigma_at_step(B_SPLINE_SIGMA, s);
    norm[s] = expf(-sqf(radius * zoom - p->radius_center) / sqf(p->radius));
    penalty[s] = regularization * sqf(radius) / 9.f;
  }

  // each iteration ends in low[1]. The destination can hold it throughout
  // both traversals when it covers the input grid
  const halide_dimension_t *const out = call->output->dim;
  const gboolean window = in[0].extent != out[0].extent || in[1].extent != out[1].extent;
  const int count = 1 + window + scales;
  dt_halide_buffer_t *scratch[2 + MAX_NUM_SCALES] = { NULL };
  dt_halide_buffer_t **const high = scratch + 1 + window;
  int err = halide_error_code_out_of_memory;
  for(int i = 0; i < count; ++i)
  {
    scratch[i] = dt_halide_alloc(backend, &roi);
    if(!scratch[i]) goto cleanup;
  }

  halide_buffer_t *const low[] = { &scratch[0]->buffer, window ? &scratch[1]->buffer : call->output };
  halide_buffer_t *current = call->input;
  if(p->threshold > 0.f)
  {
    const dt_iop_roi_t *const domain = &piece->plan.domain;
    current = low[1];
    err = backend->diffuse_inpaint(call->input, domain->x, domain->y, domain->width, p->threshold, current);
    if(err) goto cleanup;
  }

  for(int it = 0; it < iterations; ++it)
  {
    if(dt_dev_piece_shutdown(piece, iterations - it > 5))
    {
      err = halide_error_code_generic_error;
      goto cleanup;
    }

    for(int s = 0; s < scales; ++s)
    {
      halide_buffer_t *const next = low[s % 2];
      err = backend->diffuse_decompose(current, 1 << s, next, &high[s]->buffer);
      if(err) goto cleanup;
      current = next;
    }
    for(int s = scales - 1; s >= 0; --s)
    {
      halide_buffer_t *const next = s == 0 && it == iterations - 1
        ? call->output : low[(s + 1) % 2];
      const float kappa = .25f * norm[s];
      err = backend->diffuse_pde(call->input, current, &high[s]->buffer, 1 << s,
                                 p->threshold, penalty[s], variance, p->anisotropy_first,
                                 p->anisotropy_second, p->anisotropy_third, p->anisotropy_fourth,
                                 p->first * kappa, p->second * kappa, p->third * kappa, p->fourth * kappa,
                                 p->sharpness * norm[s] + 1.f, next);
      if(err) goto cleanup;
      current = next;
    }
  }

cleanup:
  for(int i = 0; i < count; ++i) dt_halide_free(scratch[i]);
  return err;
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_diffuse_gui_data_t *g = IOP_GUI_ALLOC(diffuse);

  self->widget = dt_gui_vbox(dt_ui_section_label_new(C_("section", "properties")));

  g->iterations = dt_bauhaus_slider_from_params(self, "iterations");
  dt_bauhaus_slider_set_soft_range(g->iterations, 1., 128);
  gtk_widget_set_tooltip_text
    (g->iterations,
     _("more iterations make the effect stronger but the module slower.\n"
       "this is analogous to giving more time to the diffusion reaction.\n"
       "if you plan on sharpening or inpainting, \n"
       "more iterations help reconstruction."));

  g->radius_center = dt_bauhaus_slider_from_params(self, "radius_center");
  dt_bauhaus_slider_set_soft_range(g->radius_center, 0., 512.);
  dt_bauhaus_slider_set_format(g->radius_center, _(" px"));
  gtk_widget_set_tooltip_text(
      g->radius_center, _("main scale of the diffusion.\n"
                          "zero makes diffusion act on the finest details more heavily.\n"
                          "non-zero defines the size of the details to diffuse heavily.\n"
                          "for deblurring and denoising, set to zero.\n"
                          "increase to act on local contrast instead."));

  g->radius = dt_bauhaus_slider_from_params(self, "radius");
  dt_bauhaus_slider_set_soft_range(g->radius, 1., 512.);
  dt_bauhaus_slider_set_format(g->radius, _(" px"));
  gtk_widget_set_tooltip_text(
      g->radius, _("width of the diffusion around the central radius.\n"
                   "high values diffuse on a large band of radii.\n"
                   "low values diffuse closer to the central radius.\n"
                   "if you plan on deblurring, \n"
                   "the radius should be around the width of your lens blur."));

  dt_gui_box_add(self->widget, dt_ui_section_label_new(C_("section", "speed (sharpen ↔ diffuse)")));

  g->first = dt_bauhaus_slider_from_params(self, "first");
  dt_bauhaus_slider_set_digits(g->first, 4);
  dt_bauhaus_slider_set_format(g->first, "%");
  gtk_widget_set_tooltip_text
    (g->first, _("diffusion speed of low-frequency wavelet layers\n"
                 "in the direction of 1st order anisotropy (set below).\n\n"
                 "negative values sharpen, \n"
                 "positive values diffuse and blur, \n"
                 "zero does nothing."));

  g->second = dt_bauhaus_slider_from_params(self, "second");
  dt_bauhaus_slider_set_digits(g->second, 4);
  dt_bauhaus_slider_set_format(g->second, "%");
  gtk_widget_set_tooltip_text
    (g->second, _("diffusion speed of low-frequency wavelet layers\n"
                  "in the direction of 2nd order anisotropy (set below).\n\n"
                  "negative values sharpen, \n"
                  "positive values diffuse and blur, \n"
                  "zero does nothing."));

  g->third = dt_bauhaus_slider_from_params(self, "third");
  dt_bauhaus_slider_set_digits(g->third, 4);
  dt_bauhaus_slider_set_format(g->third, "%");
  gtk_widget_set_tooltip_text
    (g->third, _("diffusion speed of high-frequency wavelet layers\n"
                 "in the direction of 3rd order anisotropy (set below).\n\n"
                 "negative values sharpen, \n"
                 "positive values diffuse and blur, \n"
                 "zero does nothing."));

  g->fourth = dt_bauhaus_slider_from_params(self, "fourth");
  dt_bauhaus_slider_set_digits(g->fourth, 4);
  dt_bauhaus_slider_set_format(g->fourth, "%");
  gtk_widget_set_tooltip_text
    (g->fourth, _("diffusion speed of high-frequency wavelet layers\n"
                  "in the direction of 4th order anisotropy (set below).\n\n"
                  "negative values sharpen, \n"
                  "positive values diffuse and blur, \n"
                  "zero does nothing."));

  dt_gui_box_add(self->widget, dt_ui_section_label_new(C_("section", "direction")));

  g->anisotropy_first = dt_bauhaus_slider_from_params(self, "anisotropy_first");
  dt_bauhaus_slider_set_digits(g->anisotropy_first, 4);
  dt_bauhaus_slider_set_format(g->anisotropy_first, "%");
  gtk_widget_set_tooltip_text
    (g->anisotropy_first, _("direction of 1st order speed (set above).\n\n"
                            "negative values follow gradients more closely, \n"
                            "positive values rather avoid edges (isophotes), \n"
                            "zero affects both equally (isotropic)."));

  g->anisotropy_second = dt_bauhaus_slider_from_params(self, "anisotropy_second");
  dt_bauhaus_slider_set_digits(g->anisotropy_second, 4);
  dt_bauhaus_slider_set_format(g->anisotropy_second, "%");
  gtk_widget_set_tooltip_text
    (g->anisotropy_second,_("direction of 2nd order speed (set above).\n\n"
                            "negative values follow gradients more closely, \n"
                            "positive values rather avoid edges (isophotes), \n"
                            "zero affects both equally (isotropic)."));

  g->anisotropy_third = dt_bauhaus_slider_from_params(self, "anisotropy_third");
  dt_bauhaus_slider_set_digits(g->anisotropy_third, 4);
  dt_bauhaus_slider_set_format(g->anisotropy_third, "%");
  gtk_widget_set_tooltip_text
    (g->anisotropy_third,_("direction of 3rd order speed (set above).\n\n"
                           "negative values follow gradients more closely, \n"
                           "positive values rather avoid edges (isophotes), \n"
                           "zero affects both equally (isotropic)."));

  g->anisotropy_fourth = dt_bauhaus_slider_from_params(self, "anisotropy_fourth");
  dt_bauhaus_slider_set_digits(g->anisotropy_fourth, 4);
  dt_bauhaus_slider_set_format(g->anisotropy_fourth, "%");
  gtk_widget_set_tooltip_text
    (g->anisotropy_fourth,_("direction of 4th order speed (set above).\n\n"
                            "negative values follow gradients more closely, \n"
                            "positive values rather avoid edges (isophotes), \n"
                            "zero affects both equally (isotropic)."));

  dt_gui_box_add(self->widget, dt_ui_section_label_new(C_("section", "edge management")));

  g->sharpness = dt_bauhaus_slider_from_params(self, "sharpness");
  dt_bauhaus_slider_set_digits(g->sharpness, 3);
  dt_bauhaus_slider_set_soft_range(g->sharpness, -0.25, 0.25);
  dt_bauhaus_slider_set_format(g->sharpness, "%");
  gtk_widget_set_tooltip_text
    (g->sharpness,
     _("increase or decrease the sharpness of the highest frequencies.\n"
       "can be used to keep details after blooming,\n"
       "for standalone sharpening set speed to negative values."));

  g->regularization = dt_bauhaus_slider_from_params(self, "regularization");
  gtk_widget_set_tooltip_text
    (g->regularization,
     _("define the sensitivity of the variance penalty for edges.\n"
       "increase to exclude more edges from diffusion,\n"
       "if fringes or halos appear."));

  g->variance_threshold = dt_bauhaus_slider_from_params(self, "variance_threshold");
  gtk_widget_set_tooltip_text
    (g->variance_threshold,
     _("define the variance threshold between edge amplification and penalty.\n"
       "decrease if you want pixels on smooth surfaces get a boost,\n"
       "increase if you see noise appear on smooth surfaces or\n"
       "if dark areas seem oversharpened compared to bright areas."));

  dt_gui_box_add(self->widget, dt_ui_section_label_new(C_("section", "diffusion spatiality")));

  g->threshold = dt_bauhaus_slider_from_params(self, "threshold");
  dt_bauhaus_slider_set_format(g->threshold, "%");
  gtk_widget_set_tooltip_text
    (g->threshold,
     _("luminance threshold for the mask.\n"
       "0 disables the luminance masking and applies the module on the whole image.\n"
       "any higher value excludes pixels with luminance lower than the threshold.\n"
       "this can be used to inpaint highlights."));
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
