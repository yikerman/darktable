/*
    This file is part of darktable,
    Copyright (C) 2019-2026 darktable developers.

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

// Lensfun can return NAN on coordinate transforms, so we need to tell
// the compiler that non-finite numbers are in use in this source file
// even if we have globally enabled the finite-math-only optimization.
// Otherwise, it may optimize away conditionals based on isnan() or
// isfinite().

#include <glib-2.0/glib-object.h>
#ifdef __GNUC__
#pragma GCC optimize ("no-finite-math-only")
#endif

#include "bauhaus/bauhaus.h"
#include "common/interpolation.h"
#include "common/file_location.h"
#include "common/utility.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "gui/gtk.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <ctype.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <lensfun.h>


#define MAXKNOTS 16
#define VIGSPLINES 512

G_BEGIN_DECLS

#if LF_VERSION < ((0 << 24) | (2 << 16) | (9 << 8) | 0)
#define LF_SEARCH_SORT_AND_UNIQUIFY 2
#endif

#if LF_VERSION >= ((0 << 24) | (3 << 16) | (95 << 8) | 0)
#define LF_0395
#error Lensfun 0.3.95 and later development snapshots are not supported.
#endif

DT_MODULE_INTROSPECTION(10, dt_iop_lens_params_t)

typedef enum dt_iop_lens_method_t
{
  DT_IOP_LENS_METHOD_EMBEDDED_METADATA = 0, // $DESCRIPTION: "embedded metadata"
  DT_IOP_LENS_METHOD_LENSFUN = 1, // $DESCRIPTION: "Lensfun database"
  DT_IOP_LENS_METHOD_ONLYVIGNETTE = 2 // $DESCRIPTION: "only manual vignette"
} dt_iop_lens_method_t;

typedef enum dt_iop_lens_modify_flag_t
{
  DT_IOP_LENS_MODIFY_FLAG_TCA = 1,
  DT_IOP_LENS_MODIFY_FLAG_VIGNETTING = 1 << 1,
  DT_IOP_LENS_MODIFY_FLAG_DISTORTION = 1 << 2
} dt_iop_lens_modify_flag_t;

typedef enum dt_iop_lens_modflag_t
{
  DT_IOP_LENS_MODFLAG_NONE = 0, // $DESCRIPTION: "none"
  DT_IOP_LENS_MODFLAG_ALL = DT_IOP_LENS_MODIFY_FLAG_DISTORTION | DT_IOP_LENS_MODIFY_FLAG_TCA | DT_IOP_LENS_MODIFY_FLAG_VIGNETTING, // $DESCRIPTION: "all"
  DT_IOP_LENS_MODFLAG_DIST_TCA = DT_IOP_LENS_MODIFY_FLAG_DISTORTION | DT_IOP_LENS_MODIFY_FLAG_TCA, // $DESCRIPTION: "distortion & TCA"
  DT_IOP_LENS_MODFLAG_DIST_VIGN = DT_IOP_LENS_MODIFY_FLAG_DISTORTION | DT_IOP_LENS_MODIFY_FLAG_VIGNETTING, // $DESCRIPTION: "distortion & vignetting"
  DT_IOP_LENS_MODFLAG_TCA_VIGN = DT_IOP_LENS_MODIFY_FLAG_TCA | DT_IOP_LENS_MODIFY_FLAG_VIGNETTING, // $DESCRIPTION: "TCA & vignetting"
  DT_IOP_LENS_MODFLAG_DIST = DT_IOP_LENS_MODIFY_FLAG_DISTORTION, // $DESCRIPTION: "only distortion"
  DT_IOP_LENS_MODFLAG_TCA = DT_IOP_LENS_MODIFY_FLAG_TCA, // $DESCRIPTION: "only TCA"
  DT_IOP_LENS_MODFLAG_VIGN = DT_IOP_LENS_MODIFY_FLAG_VIGNETTING, // $DESCRIPTION: "only vignetting"
} dt_iop_lens_modflag_t;

typedef enum dt_iop_lens_lenstype_t
{
  DT_IOP_LENS_LENSTYPE_UNKNOWN = 0,
  DT_IOP_LENS_LENSTYPE_RECTILINEAR = 1,           // $DESCRIPTION: "rectilinear"
  DT_IOP_LENS_LENSTYPE_FISHEYE = 2,               // $DESCRIPTION: "fisheye"
  DT_IOP_LENS_LENSTYPE_PANORAMIC = 3,             // $DESCRIPTION: "panoramic"
  DT_IOP_LENS_LENSTYPE_EQUIRECTANGULAR = 4,       // $DESCRIPTION: "equirectangular"
  DT_IOP_LENS_LENSTYPE_FISHEYE_ORTHOGRAPHIC = 5,  // $DESCRIPTION: "orthographic"
  DT_IOP_LENS_LENSTYPE_FISHEYE_STEREOGRAPHIC = 6, // $DESCRIPTION: "stereographic"
  DT_IOP_LENS_LENSTYPE_FISHEYE_EQUISOLID = 7,     // $DESCRIPTION: "equisolid angle"
  DT_IOP_LENS_LENSTYPE_FISHEYE_THOBY = 8,         // $DESCRIPTION: "Thoby fisheye"
} dt_iop_lens_lenstype_t;

typedef enum dt_iop_lens_mode_t
{
  DT_IOP_LENS_MODE_CORRECT = 0, // $DESCRIPTION: "correct"
  DT_IOP_LENS_MODE_DISTORT = 1, // $DESCRIPTION: "distort"
} dt_iop_lens_mode_t;

typedef enum dt_iop_lens_embedded_metadata_version
{
  DT_IOP_LENS_EMBEDDED_METADATA_VERSION_1 = 0,
  DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2 = 1
} dt_iop_lens_embedded_metadata_version;

typedef struct dt_iop_lens_params_t
{
  dt_iop_lens_method_t method; // $DEFAULT: DT_IOP_LENS_METHOD_LENSFUN $DESCRIPTION: "correction method"
  dt_iop_lens_modflag_t modify_flags; // $DEFAULT: DT_IOP_LENS_MODFLAG_ALL $DESCRIPTION: "corrections"

  // NOTE: the options for Lensfun and metadata correction methods should be
  // kept separate since also if similar their value have different effects.
  // additionally this could permit to switch between the methods.
  // the unique parameter in common is modify_flags

  // Lensfun method parameters
  dt_iop_lens_mode_t inverse; // $DEFAULT: DT_IOP_LENS_MODE_CORRECT $DESCRIPTION: "mode"
  float scale; // $MIN: 0.1 $MAX: 2.0 $DEFAULT: 1.0
  float crop;
  float focal;
  float aperture;
  float distance;
  dt_iop_lens_lenstype_t target_geom; // $DEFAULT: DT_IOP_LENS_LENSTYPE_RECTILINEAR $DESCRIPTION: "target geometry"
  char camera[128];
  char lens[128];
  gboolean tca_override; // $DEFAULT: FALSE $DESCRIPTION: "TCA override"
  float tca_r; // $MIN: 0.99 $MAX: 1.01 $DEFAULT: 1.0 $DESCRIPTION: "TCA red"
  float tca_b; // $MIN: 0.99 $MAX: 1.01 $DEFAULT: 1.0 $DESCRIPTION: "TCA blue"

  // embedded metadata method parameters
  float cor_dist_ft;  // $DEFAULT: 1 $MIN: 0 $MAX: 2 $DESCRIPTION: "distortion"
  float cor_vig_ft;   // $DEFAULT: 1 $MIN: 0 $MAX: 2 $DESCRIPTION: "vignetting"
  float cor_ca_r_ft;   // $DEFAULT: 1 $MIN: 0 $MAX: 2 $DESCRIPTION: "TCA red"
  float cor_ca_b_ft;   // $DEFAULT: 1 $MIN: 0 $MAX: 2 $DESCRIPTION: "TCA blue"
  // TODO should be possible to also add TCA fine tune modifications

  // scale_md_v1 is used by embedded metadata algorithm v1. Kept for backward compatibility
  float scale_md_v1;  // $DEFAULT: 1 $MIN: 0.9 $MAX: 1.1 $DESCRIPTION: "scale fine-tune"
  dt_iop_lens_embedded_metadata_version md_version;
  // scale_md is the image scaling. Doesn't affect the spline.
  float scale_md;  // $DEFAULT: 1 $MIN: 0.1 $MAX: 2.0 $DESCRIPTION: "image scale"
  // whether the params have already been computed
  gboolean has_been_set;
  float v_strength; // $DEFAULT: 0.0 $MIN: 0.0 $MAX: 1.0 $DESCRIPTION: "strength"
  float v_radius; // $DEFAULT: 0.5 $MIN: 0.0 $MAX: 1.0 $DESCRIPTION: "radius"
  float v_steepness; // $DEFAULT: 0.5 $MIN: 0.0 $MAX: 1.0 $DESCRIPTION: "steepness"
  float reserved[2];
} dt_iop_lens_params_t;

typedef struct dt_iop_lens_gui_modifier_t
{
  char name[80];
  int pos; // position in combo box
  int modflag;
} dt_iop_lens_gui_modifier_t;

typedef struct dt_iop_lens_gui_data_t
{
  GtkWidget *focal_length;
  GtkWidget *aperture;
  GtkWidget *distance;
  GtkWidget *camera_model;
  GtkWidget *lens_model;
  GtkWidget *methods_selector, *methods;
  GtkWidget *modflags, *target_geom, *reverse, *tca_override, *tca_r, *tca_b, *scale;
  GtkWidget *find_lens_button;
  GtkWidget *find_camera_button;
  GtkWidget *cor_dist_ft, *cor_vig_ft, *cor_ca_r_ft, *cor_ca_b_ft, *scale_md;
  GtkWidget *use_latest_md_algo;
  GtkWidget *v_strength, *v_radius, *v_steepness;
  dt_gui_collapsible_section_t fine_tune, vignette;
  GtkLabel *message;
  GtkBox *hbox1;
  int corrections_done;
  // the shading compensation warning is up, GUI thread only
  gboolean shading_warned;
  gboolean lensfun_trouble;
  const lfCamera *camera;
} dt_iop_lens_gui_data_t;


typedef struct dt_iop_lens_global_data_t
{
  lfDatabase *db;
} dt_iop_lens_global_data_t;

// lensfun values on a grid of every step-th pixel: gwidth x gheight points,
// stride floats to a point. A step of 0 means no grid.
typedef struct dt_iop_lens_grid_t
{
  float *data;
  int step;
  int stride;
  int x0, y0; // origin in grid points
  int gwidth;
  int gheight;
} dt_iop_lens_grid_t;

// the grids of the last run, kept while the pipe area and the committed
// params stay the same. They are not dropped in commit_params(): a history
// change that adds an item recommits every module (synch_all in
// pixelpipe_hb.c), first with its defaults, so the params hash is compared
// at the next run instead.
typedef struct dt_iop_lens_grid_cache_t
{
  dt_hash_t params_hash;
  dt_iop_roi_t roi_in;
  dt_iop_roi_t roi_out;
  float orig_w;
  float orig_h;
  int modflags;
  dt_iop_lens_grid_t coords;
  dt_iop_lens_grid_t vig;
} dt_iop_lens_grid_cache_t;

typedef struct dt_iop_lens_data_t
{
  int method;
  int modify_flags;

  /* Lensfun data */
  lfLens *lens;
  int inverse;
  float scale;
  float crop;
  float focal;
  float aperture;
  float distance;
  lfLensType target_geom;
  gboolean do_nan_checks;
  gboolean tca_override;
  lfLensCalibTCA custom_tca;

  /* embedded metadata data */
  float cor_dist_ft;
  float cor_vig_ft;
  // scale_md_v1 is used by embedded metadata algorithm v1. Kept for
  // backward compatibility
  float scale_md_v1;
  // scale of the image.
  float scale_md;
  dt_iop_lens_embedded_metadata_version md_version;
  int nc;
  float knots_dist[MAXKNOTS];
  float knots_vig[MAXKNOTS];
  float cor_rgb[3][MAXKNOTS];
  float vig[MAXKNOTS];
  float v_strength;
  float vigspline[VIGSPLINES];
  dt_iop_lens_grid_cache_t *grid_cache;
  // the committed params, which the grids are valid for
  dt_hash_t params_hash;
} dt_iop_lens_data_t;


const char *name()
{
  return _("lens correction");
}

const char *aliases()
{
  return _("vignette|chromatic aberrations|distortion");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("correct lenses optical flaws"),
                                      _("corrective"),
                                      _("linear, RGB, scene-referred"),
                                      _("geometric and reconstruction, RGB"),
                                      _("linear, RGB, scene-referred"));
}


int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int operation_tags()
{
  return IOP_TAG_DISTORT;
}

int flags()
{
  return IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_TILING_FULL_ROI
    | IOP_FLAGS_UNSAFE_COPY | IOP_FLAGS_GUIDES_WIDGET;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

static gboolean _have_embedded_metadata(dt_iop_module_t *self)
{
  return self->dev->image_storage.exif_correction_type;
}

static lfLensType _lenstype_to_lensfun_lenstype(const int lt)
{
  switch(lt)
  {
    case DT_IOP_LENS_LENSTYPE_RECTILINEAR:
      return LF_RECTILINEAR;
    case DT_IOP_LENS_LENSTYPE_FISHEYE:
      return LF_FISHEYE;
    case DT_IOP_LENS_LENSTYPE_PANORAMIC:
      return LF_PANORAMIC;
    case DT_IOP_LENS_LENSTYPE_EQUIRECTANGULAR:
      return LF_EQUIRECTANGULAR;
    case DT_IOP_LENS_LENSTYPE_FISHEYE_ORTHOGRAPHIC:
      return LF_FISHEYE_ORTHOGRAPHIC;
    case DT_IOP_LENS_LENSTYPE_FISHEYE_STEREOGRAPHIC:
      return LF_FISHEYE_STEREOGRAPHIC;
    case DT_IOP_LENS_LENSTYPE_FISHEYE_EQUISOLID:
      return LF_FISHEYE_EQUISOLID;
    case DT_IOP_LENS_LENSTYPE_FISHEYE_THOBY:
      return LF_FISHEYE_THOBY;
    default:
      return LF_UNKNOWN;
  }
}

static int _modflags_to_lensfun_mods(int modify_flags)
{
  int mods = LF_MODIFY_GEOMETRY | LF_MODIFY_SCALE;

  mods |= modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION ? LF_MODIFY_DISTORTION : 0;
  mods |= modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING ? LF_MODIFY_VIGNETTING : 0;
  mods |= modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA        ? LF_MODIFY_TCA        : 0;

  return mods;
}

static dt_iop_lens_modflag_t _modflags_from_lensfun_mods(int lf_mods)
{
  int mods = 0;

  mods |= lf_mods & LF_MODIFY_DISTORTION ? DT_IOP_LENS_MODIFY_FLAG_DISTORTION : 0;
  mods |= lf_mods & LF_MODIFY_VIGNETTING ? DT_IOP_LENS_MODIFY_FLAG_VIGNETTING : 0;
  mods |= lf_mods & LF_MODIFY_TCA        ? DT_IOP_LENS_MODIFY_FLAG_TCA        : 0;

  return (dt_iop_lens_modflag_t)mods;
}

// whether Lensfun corrects vignetting on a raw the camera already corrected
static gboolean _shading_overcorrected(dt_iop_module_t *self)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  const dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  dt_iop_gui_enter_critical_section(self);
  const int corrections_done = g->corrections_done;
  dt_iop_gui_leave_critical_section(self);

  // corrections_done holds the flags Lensfun reported for the last params
  // committed to the preview pipe, -1 before the first. the params are checked as well, because
  // gui_changed() asks before the preview has caught up, and in
  // distort mode Lensfun reports vignetting while it darkens the corners
  return self->enabled
    && p->method == DT_IOP_LENS_METHOD_LENSFUN
    && p->inverse == DT_IOP_LENS_MODE_CORRECT
    && (p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING)
    && self->dev->image_storage.exif_shading_compensation
    && corrections_done > 0
    && (corrections_done & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING);
}

static dt_iop_lens_lenstype_t _lenstype_from_lensfun_lenstype(lfLensType lt)
{
  switch(lt)
  {
    case LF_RECTILINEAR:
      return DT_IOP_LENS_LENSTYPE_RECTILINEAR;
    case LF_FISHEYE:
      return DT_IOP_LENS_LENSTYPE_FISHEYE;
    case LF_PANORAMIC:
      return DT_IOP_LENS_LENSTYPE_PANORAMIC;
    case LF_EQUIRECTANGULAR:
      return DT_IOP_LENS_LENSTYPE_EQUIRECTANGULAR;
    case LF_FISHEYE_ORTHOGRAPHIC:
      return DT_IOP_LENS_LENSTYPE_FISHEYE_ORTHOGRAPHIC;
    case LF_FISHEYE_STEREOGRAPHIC:
      return DT_IOP_LENS_LENSTYPE_FISHEYE_STEREOGRAPHIC;
    case LF_FISHEYE_EQUISOLID:
      return DT_IOP_LENS_LENSTYPE_FISHEYE_EQUISOLID;
    case LF_FISHEYE_THOBY:
      return DT_IOP_LENS_LENSTYPE_FISHEYE_THOBY;
    default:
      return DT_IOP_LENS_LENSTYPE_UNKNOWN;
  }
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct _iop_lens_params_v10_t
  {
    dt_iop_lens_method_t method;
    dt_iop_lens_modflag_t modify_flags;

    // NOTE: the options for Lensfun and metadata correction methods should be
    // kept separate since also if similar their value have different effects.
    // additionally this could permit to switch between the methods.
    // the unique parameter in common is modify_flags

    // Lensfun method parameters
    dt_iop_lens_mode_t inverse;
    float scale;
    float crop;
    float focal;
    float aperture;
    float distance;
    dt_iop_lens_lenstype_t target_geom;
    char camera[128];
    char lens[128];
    gboolean tca_override;
    float tca_r;
    float tca_b;

    // embedded metadata method parameters
    float cor_dist_ft;
    float cor_vig_ft;
    float cor_ca_r_ft;
    float cor_ca_b_ft;

    float scale_md_v1;
    dt_iop_lens_embedded_metadata_version md_version;

    float scale_md;

    gboolean has_been_set;
    float v_strength;
    float v_radius;
    float v_steepness;
    float reserved[2];
  } dt_iop_lens_params_v10_t;

 if(old_version == 2)
  {
    // legacy params of version 2; version 1 comes from ancient times
    // and seems to be forgotten by now.
    typedef struct
    {
      int modify_flags;
      int inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      lfLensType target_geom;
      char camera[52];
      char lens[52];
      int tca_override;
      float tca_r, tca_b;
    } dt_iop_lens_params_v2_t;

    const dt_iop_lens_params_v2_t *o = (dt_iop_lens_params_v2_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    n->modify_flags = _modflags_from_lensfun_mods(o->modify_flags);
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = _lenstype_from_lensfun_lenstype(o->target_geom);
    n->tca_override = o->tca_override;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));

    // old versions had R and B swapped
    n->tca_r = o->tca_b;
    n->tca_b = o->tca_r;

    // new in v6
    n->method = DT_IOP_LENS_METHOD_LENSFUN;
    n->cor_dist_ft = 1.f;
    n->cor_vig_ft = 1.f;

    // new in v7
    n->scale_md_v1 = 1.0f;

    // new in v8
    n->cor_ca_r_ft = 1.f;
    n->cor_ca_b_ft = 1.f;
    n->scale_md = 1.0f;
    // use new metadata version v2
    n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // new in v9
    n->has_been_set = TRUE;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return 0;
  }

  if(old_version == 3)
  {
    typedef struct
    {
      int modify_flags;
      int inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      lfLensType target_geom;
      char camera[128];
      char lens[128];
      int tca_override;
      float tca_r, tca_b;
    } dt_iop_lens_params_v3_t;

    const dt_iop_lens_params_v3_t *o = (dt_iop_lens_params_v3_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    n->modify_flags = _modflags_from_lensfun_mods(o->modify_flags);
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = _lenstype_from_lensfun_lenstype(o->target_geom);
    n->tca_override = o->tca_override;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));
    n->tca_r = o->tca_r;
    n->tca_b = o->tca_b;

    // new in v6
    n->method = DT_IOP_LENS_METHOD_LENSFUN;
    n->cor_dist_ft = 1.f;
    n->cor_vig_ft = 1.f;

    // new in v7
    n->scale_md_v1 = 1.0f;

    // new in v8
    n->cor_ca_r_ft = 1.f;
    n->cor_ca_b_ft = 1.f;
    n->scale_md = 1.0f;
    // use new metadata version v2
    n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // new in v9
    n->has_been_set = TRUE;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return 0;
  }

  if(old_version == 4)
  {
    typedef struct
    {
      int modify_flags;
      int inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      lfLensType target_geom;
      char camera[128];
      char lens[128];
      int tca_override;
      float tca_r, tca_b;
      int modified;
    } dt_iop_lens_params_v4_t;

    const dt_iop_lens_params_v4_t *o = (dt_iop_lens_params_v4_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    n->modify_flags = _modflags_from_lensfun_mods(o->modify_flags);
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = _lenstype_from_lensfun_lenstype(o->target_geom);
    n->tca_override = o->tca_override;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));
    n->tca_r = o->tca_r;
    n->tca_b = o->tca_b;

    // new in v6
    n->method = DT_IOP_LENS_METHOD_LENSFUN;
    n->cor_dist_ft = 1.f;
    n->cor_vig_ft = 1.f;

    // new in v7
    n->scale_md_v1 = 1.0f;

    // new in v8
    n->cor_ca_r_ft = 1.f;
    n->cor_ca_b_ft = 1.f;
    n->scale_md = 1.0f;
    // use new metadata version v2
    n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // new in v9
    n->has_been_set = o->modified;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return o->modified == 0 ? -1 : 0;
  }

  if(old_version == 5)
  {
    typedef struct
    {
      int modify_flags;
      int inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      lfLensType target_geom;
      char camera[128];
      char lens[128];
      int tca_override;
      float tca_r, tca_b;
      int modified;
    } dt_iop_lens_params_v5_t;

    const dt_iop_lens_params_v5_t *o = (dt_iop_lens_params_v5_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    // The unique method in previous versions was Lensfun
    n->modify_flags = _modflags_from_lensfun_mods(o->modify_flags);
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = _lenstype_from_lensfun_lenstype(o->target_geom);
    n->tca_override = o->tca_override;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));
    n->tca_r = o->tca_r;
    n->tca_b = o->tca_b;

    // new in v6
    n->method = DT_IOP_LENS_METHOD_LENSFUN;
    n->cor_dist_ft = 1.f;
    n->cor_vig_ft = 1.f;

    // new in v7
    n->scale_md_v1 = 1.0f;

    // new in v8
    n->cor_ca_r_ft = 1.f;
    n->cor_ca_b_ft = 1.f;
    n->scale_md = 1.0f;
    // use new metadata version v2
    n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // new in v9
    n->has_been_set = o->modified;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return o->modified == 0 ? -1 : 0;
  }

  if(old_version == 6)
  {
    typedef struct
    {
      dt_iop_lens_method_t method;
      int modify_flags;
      int inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      int target_geom;
      char camera[128];
      char lens[128];
      gboolean tca_override;
      float tca_r;
      float tca_b;
      float cor_dist_ft;
      float cor_vig_ft;
      int modified;
    } dt_iop_lens_params_v6_t;


    const dt_iop_lens_params_v6_t *o = (dt_iop_lens_params_v6_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    n->method = o->method;
    n->modify_flags = (dt_iop_lens_modflag_t)o->modify_flags;
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = (dt_iop_lens_lenstype_t)o->target_geom;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));
    n->tca_override = o->tca_override;
    n->tca_r = o->tca_r;
    n->tca_b = o->tca_b;
    n->cor_dist_ft = o->cor_dist_ft;
    n->cor_vig_ft = o->cor_vig_ft;

    // new in v7
    n->scale_md_v1 = 1.0f;

    // new in v8
    n->cor_ca_r_ft = 1.f;
    n->cor_ca_b_ft = 1.f;
    n->scale_md = 1.0f;
    // if current method is metadata then use old metadata version v1 for
    // backward compatibility
    if (o->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
      n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_1;
    else
      n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // new in v9
    n->has_been_set = o->modified;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return o->modified == 0 ? -1 : 0;
  }

  if(old_version == 7)
  {
    typedef struct
    {
      dt_iop_lens_method_t method;
      int modify_flags;
      int inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      int target_geom;
      char camera[128];
      char lens[128];
      gboolean tca_override;
      float tca_r;
      float tca_b;
      float cor_dist_ft;
      float cor_vig_ft;
      float cor_scale;
    } dt_iop_lens_params_v7_t;


    const dt_iop_lens_params_v7_t *o = (dt_iop_lens_params_v7_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    n->method = o->method;
    n->modify_flags = (dt_iop_lens_modflag_t)o->modify_flags;
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = (dt_iop_lens_lenstype_t)o->target_geom;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));
    n->tca_override = o->tca_override;
    n->tca_r = o->tca_r;
    n->tca_b = o->tca_b;
    n->cor_dist_ft = o->cor_dist_ft;
    n->cor_vig_ft = o->cor_vig_ft;
    n->scale_md_v1 = o->cor_scale;

    // new in v8
    n->cor_ca_r_ft = 1.f;
    n->cor_ca_b_ft = 1.f;
    n->scale_md = 1.0f;
    // if current method is metadata then use old metadata version v1 for
    // backward compatibility
    if (o->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
      n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_1;
    else
      n->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // new in v9
    n->has_been_set = FALSE;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return 0;
  }
  if(old_version == 8)
  {
    typedef struct
    {
      dt_iop_lens_method_t method;
      dt_iop_lens_modflag_t modify_flags;
      dt_iop_lens_mode_t inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      dt_iop_lens_lenstype_t target_geom;
      char camera[128];
      char lens[128];
      gboolean tca_override;
      float tca_r;
      float tca_b;

      float cor_dist_ft;
      float cor_vig_ft;
      float cor_ca_r_ft;
      float cor_ca_b_ft;
      float scale_md_v1;
      dt_iop_lens_embedded_metadata_version md_version;
      float scale_md;
    } dt_iop_lens_params_v8_t;

    const dt_iop_lens_params_v8_t *o = (dt_iop_lens_params_v8_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    n->method = o->method;
    n->modify_flags = (dt_iop_lens_modflag_t)o->modify_flags;
    n->inverse = (dt_iop_lens_mode_t)o->inverse;
    n->scale = o->scale;
    n->crop = o->crop;
    n->focal = o->focal;
    n->aperture = o->aperture;
    n->distance = o->distance;
    n->target_geom = (dt_iop_lens_lenstype_t)o->target_geom;
    dt_strlcpy_fixed_to_fixed(n->camera, sizeof(n->camera), o->camera, sizeof(o->camera));
    dt_strlcpy_fixed_to_fixed(n->lens, sizeof(n->lens), o->lens, sizeof(o->lens));
    n->tca_override = o->tca_override;
    n->tca_r = o->tca_r;
    n->tca_b = o->tca_b;
    n->cor_dist_ft = o->cor_dist_ft;
    n->cor_vig_ft = o->cor_vig_ft;
    n->scale_md_v1 = o->scale_md_v1;
    n->cor_ca_r_ft = o->cor_ca_r_ft;
    n->cor_ca_b_ft = o->cor_ca_b_ft;
    n->scale_md = o->scale_md;

    // new in v9
    n->has_been_set = FALSE;

    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return 0;
  }

  if(old_version == 9)
  {
    typedef struct
    {
      dt_iop_lens_method_t method;
      dt_iop_lens_modflag_t modify_flags;
      dt_iop_lens_mode_t inverse;
      float scale;
      float crop;
      float focal;
      float aperture;
      float distance;
      dt_iop_lens_lenstype_t target_geom;
      char camera[128];
      char lens[128];
      gboolean tca_override;
      float tca_r;
      float tca_b;

      float cor_dist_ft;
      float cor_vig_ft;
      float cor_ca_r_ft;
      float cor_ca_b_ft;
      float scale_md_v1;
      dt_iop_lens_embedded_metadata_version md_version;
      float scale_md;
      gboolean has_been_set;
    } dt_iop_lens_params_v9_t;

    const dt_iop_lens_params_v9_t *o = (dt_iop_lens_params_v9_t *)old_params;
    dt_iop_lens_params_v10_t *n =
      (dt_iop_lens_params_v10_t *)calloc(1, sizeof(dt_iop_lens_params_v10_t));

    memcpy(n, o, sizeof(dt_iop_lens_params_v9_t));
    // new in v10
    n->v_strength = 0.0f;
    n->v_radius = 0.5f;
    n->v_steepness = 0.5f;
    n->reserved[0] = n->reserved[1] = 0.0f;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_lens_params_v10_t);
    *new_version = 10;
    return 0;
  }
  return 1;
}

/* Lensfun processing start */
static lfModifier * _get_modifier(int *mods_done,
                                  const int w,
                                  const int h,
                                  const dt_iop_lens_data_t *d,
                                  const int mods_filter,
                                  const gboolean force_inverse)
{
  lfModifier *mod;

  const int mods = _modflags_to_lensfun_mods(d->modify_flags);
  const int mods_todo = mods & mods_filter;
  int mods_done_tmp = 0;

#ifdef LF_0395
  mod = new lfModifier(d->crop, w, h, LF_PF_F32, (force_inverse)
                       ? !d->inverse
                       : d->inverse);

  if(mods_todo & LF_MODIFY_DISTORTION)
    mods_done_tmp |= mod->EnableDistortionCorrection(d->lens, d->focal);
  if((mods_todo & LF_MODIFY_GEOMETRY) && (d->lens->Type != d->target_geom))
    mods_done_tmp |= mod->EnableProjectionTransform(d->lens, d->focal,
                                                    d->target_geom);
  if((mods_todo & LF_MODIFY_SCALE) && (d->scale != 1.0))
    mods_done_tmp |= mod->EnableScaling(d->scale);
  if(mods_todo & LF_MODIFY_TCA)
  {
    if(d->tca_override)
      mods_done_tmp |= mod->EnableTCACorrection(d->custom_tca);
    else
      mods_done_tmp |= mod->EnableTCACorrection(d->lens, d->focal);
  }
  if(mods_todo & LF_MODIFY_VIGNETTING)
    mods_done_tmp |= mod->EnableVignettingCorrection(d->lens, d->focal,
                                                     d->aperture, d->distance);
#else
  mod = new lfModifier(d->lens, d->crop, w, h);
  mods_done_tmp = mod->Initialize(d->lens, LF_PF_F32, d->focal,
                                  d->aperture, d->distance, d->scale,
                                  d->target_geom, mods_todo,
                                  (force_inverse) ? !d->inverse : d->inverse);
#endif

  if(mods_done) *mods_done = mods_done_tmp;
  return mod;
}

static float _get_autoscale_lf(dt_iop_module_t *self,
                               dt_iop_lens_params_t *p,
                               const lfCamera *camera)
{
  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;
  float scale = 1.0;
  if(p->lens[0] != '\0')
  {
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfLens **lenslist
        = dt_iop_lensfun_db->FindLenses(camera, NULL, p->lens, 0);
    if(lenslist)
    {
      const dt_image_t *img = &(self->dev->image_storage);
      const int iwd = img->p_width;
      const int iht = img->p_height;

      // create dummy modifier
      const dt_iop_lens_data_t d =
        {
         .modify_flags = p->modify_flags,
         .lens         = (lfLens *)lenslist[0],
         .inverse      = p->inverse,
         .scale        = 1.0f,
         .crop         = p->crop,
         .focal        = p->focal,
         .aperture     = p->aperture,
         .distance     = p->distance,
         .target_geom  = _lenstype_to_lensfun_lenstype(p->target_geom),
         .custom_tca   = { .Model = LF_TCA_MODEL_NONE }
        };

      lfModifier *modifier = _get_modifier(NULL, iwd, iht, &d,
                                           LF_MODIFY_ALL, FALSE);

      scale = modifier->GetAutoScale(p->inverse);
      delete modifier;
    }
    lf_free(lenslist);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }
  return scale;
}

// halve the grid spacing until bilinear interpolation agrees with
// lensfun at sampled cell centers
#define LENS_GRID_STEP 8
#define LENS_GRID_TOL_COORD 0.01f
#define LENS_GRID_TOL_VIG 1e-4f
// the largest error accepted when it is noise in lensfun's own values
#define LENS_GRID_NOISE_COORD 0.05f

// lensfun's values for n pixels of a row, stride floats each
static inline void _lens_grid_eval(const lfModifier *modifier,
                                   const gboolean vig,
                                   const int x,
                                   const int y,
                                   const int n,
                                   float *out)
{
  if(vig)
  {
    // lensfun only multiplies its factors into pixels, so get them from
    // pixels of 0.5, which keeps them exact
    for(int k = 0; k < 4 * n; k++) out[k] = 0.5f;
    modifier->ApplyColorModification(out, x, y, n, 1, LF_CR_4(RED, GREEN, BLUE, UNKNOWN), 4 * n);
    for(int k = 0; k < 4 * n; k++) out[k] *= 2.0f;
  }
  else
    // lensfun's coordinates for a whole row are off by up to ~0.3 px from
    // the ones it gives for single pixels, so ask for one pixel at a time
    for(int k = 0; k < n; k++)
      modifier->ApplySubpixelGeometryDistortion(x + k, y, 1, 1, out + 6 * k);
}

static inline gboolean _lens_coords_finite(const lfModifier *modifier,
                                           const int x,
                                           const int y)
{
  float p[6];
  _lens_grid_eval(modifier, FALSE, x, y, 1, p);
  gboolean finite = TRUE;
  for(int n = 0; n < 6; n++) finite = finite && isfinite(p[n]);
  return finite;
}

// sample the same cells for every window. Otherwise a crop can change
// the grid spacing, even at pixels far from its edges
static int _lens_grid_step(const lfModifier *modifier,
                           const gboolean vig,
                           const int width,
                           const int height)
{
  const int count = vig ? 3 : 6;
  const float tol = vig ? LENS_GRID_TOL_VIG : LENS_GRID_TOL_COORD;
  const float noise_max = vig ? LENS_GRID_TOL_VIG : LENS_GRID_NOISE_COORD;
  float prev_err = INFINITY;
  for(int step = LENS_GRID_STEP; step > 1; step /= 2)
  {
    const int gw = ((width - 1) / step + 3) & ~1;
    const int gh = (height - 1) / step + 2;
    if(!vig)
    {
      for(int i = 0; i < gw; i++)
        if(!_lens_coords_finite(modifier, i * step, 0)
           || !_lens_coords_finite(modifier, i * step, (gh - 1) * step))
          return 1;
      for(int j = 0; j < gh; j++)
        if(!_lens_coords_finite(modifier, 0, j * step)
           || !_lens_coords_finite(modifier, (gw - 1) * step, j * step))
          return 1;
    }

    float err = 0.0f;
    DT_OMP_FOR(reduction(max: err))
    for(int j = 0; j < gh - 1; j += 4)
      for(int i = 0; i < gw - 1; i += 4)
      {
        const int x = i * step, y = j * step;
        float a[6], b[6], c[6], d[6], exact[6];
        _lens_grid_eval(modifier, vig, x, y, 1, a);
        _lens_grid_eval(modifier, vig, x + step, y, 1, b);
        _lens_grid_eval(modifier, vig, x, y + step, 1, c);
        _lens_grid_eval(modifier, vig, x + step, y + step, 1, d);
        _lens_grid_eval(modifier, vig, x + step / 2, y + step / 2, 1, exact);
        for(int n = 0; n < count; n++)
        {
          const float mid = .25f * (a[n] + b[n] + c[n] + d[n]);
          const float e = fabsf(mid - exact[n]);
          err = isfinite(e) ? fmaxf(err, e) : INFINITY;
        }
      }
    // halving the step quarters the error of a smooth field. If it
    // doesn't even halve, lensfun's iterative solution itself is noisy
    if(err <= tol) return step;
    if(err > .5f * prev_err) return err <= noise_max ? step : 1;
    prev_err = err;
  }
  return 1;
}

static gboolean _lens_grid_build(const lfModifier *modifier,
                                 const gboolean vig,
                                 const int width,
                                 const int height,
                                 const dt_iop_roi_t *roi,
                                 dt_iop_lens_grid_t *grid)
{
  const int stride = vig ? 4 : 6;
  const int count = vig ? 3 : 6;
  int step = _lens_grid_step(modifier, vig, width, height);
  for(;;)
  {
    const int x0 = floorf((float)roi->x / step);
    const int y0 = floorf((float)roi->y / step);
    // one point past the last sample for interpolation. Lensfun's SSE
    // code needs 16-byte row alignment
    const int gw = (((roi->x - x0 * step + roi->width - 1) / step + 3) & ~1);
    const int gh = (roi->y - y0 * step + roi->height - 1) / step + 2;
    float *const data = dt_alloc_align_float((size_t)gw * gh * stride);
    if(!data) return FALSE;

    int finite = 1;
    DT_OMP_FOR(reduction(&&: finite))
    for(int j = 0; j < gh; j++)
    {
      float *row = data + (size_t)j * gw * stride;
      if(step == 1)
        _lens_grid_eval(modifier, vig, x0, y0 + j, gw, row);
      else
        for(int i = 0; i < gw; i++)
        {
          float *p = row + (size_t)i * stride;
          _lens_grid_eval(modifier, vig, (x0 + i) * step, (y0 + j) * step, 1, p);
          for(int n = 0; n < count; n++) finite = finite && isfinite(p[n]);
        }
    }

    if(finite)
    {
      *grid = { data, step, stride, x0, y0, gw, gh };
      return TRUE;
    }

    // interpolating unmappable coordinates would contaminate whole cells
    dt_free_align(data);
    step = 1;
  }
}

static void _lens_grid_cache_free(dt_iop_lens_data_t *d)
{
  dt_iop_lens_grid_cache_t *c = d->grid_cache;
  if(!c) return;
  dt_free_align(c->coords.data);
  dt_free_align(c->vig.data);
  free(c);
  d->grid_cache = NULL;
}

// the per-pixel buffers of step 1 are too large to keep between runs
static void _lens_grid_cache_release(dt_iop_lens_data_t *d)
{
  const dt_iop_lens_grid_cache_t *c = d->grid_cache;
  if(c && ((c->coords.data && c->coords.step == 1) || (c->vig.data && c->vig.step == 1)))
    _lens_grid_cache_free(d);
}

static const dt_iop_lens_grid_cache_t *_lens_grids(dt_iop_lens_data_t *d,
                                                   const lfModifier *modifier,
                                                   const int modflags,
                                                   const dt_iop_roi_t *const roi_in,
                                                   const dt_iop_roi_t *const roi_out,
                                                   const float orig_w,
                                                   const float orig_h)
{
  dt_iop_lens_grid_cache_t *c = d->grid_cache;
  if(c
     && c->params_hash == d->params_hash
     && !memcmp(&c->roi_in, roi_in, sizeof(dt_iop_roi_t))
     && !memcmp(&c->roi_out, roi_out, sizeof(dt_iop_roi_t))
     && c->orig_w == orig_w && c->orig_h == orig_h
     && c->modflags == modflags)
    return c;

  _lens_grid_cache_free(d);

  const double start = dt_get_debug_wtime();
  c = (dt_iop_lens_grid_cache_t *)calloc(1, sizeof(dt_iop_lens_grid_cache_t));
  if(!c) return NULL;
  c->params_hash = d->params_hash;
  c->roi_in = *roi_in;
  c->roi_out = *roi_out;
  c->orig_w = orig_w;
  c->orig_h = orig_h;
  c->modflags = modflags;
  d->grid_cache = c;

  gboolean ok = TRUE;
  if(modflags & (LF_MODIFY_TCA | LF_MODIFY_DISTORTION | LF_MODIFY_GEOMETRY | LF_MODIFY_SCALE))
    ok = _lens_grid_build(modifier, FALSE, orig_w, orig_h, roi_out, &c->coords);
  // the vignetting correction comes after the distortion in reverse
  // mode and before it otherwise
  if(ok && (modflags & LF_MODIFY_VIGNETTING))
  {
    const dt_iop_roi_t *vroi = d->inverse ? roi_out : roi_in;
    ok = _lens_grid_build(modifier, TRUE, orig_w, orig_h, vroi, &c->vig);
  }

  if(!ok)
  {
    _lens_grid_cache_free(d);
    return NULL;
  }

  dt_print(DT_DEBUG_PERF, "[lens] lensfun grid step %d, vignetting step %d took %.3f secs",
           c->coords.step, c->vig.step, dt_get_debug_wtime() - start);
  return c;
}

static void _tiling_callback_lf(dt_iop_module_t *self,
                                dt_dev_pixelpipe_iop_t *piece,
                                const dt_iop_roi_t *roi_in,
                                const dt_iop_roi_t *roi_out,
                                dt_develop_tiling_t *tiling)
{
  tiling->factor = 5.5f; // in + out + tmp + full resolution coordinates and shading
  tiling->maxbuf = 1.5f;
  tiling->overhead = 0;
  tiling->overlap = 4;
  tiling->align = 1;
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;
  if(piece->plan.display || d->v_strength > 0.0f) tiling->factor += 1.0f;
}

static gboolean _distort_transform_lf(dt_iop_module_t *self,
                                      dt_dev_pixelpipe_iop_t *piece,
                                      float *const __restrict points,
                                      size_t points_count)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;
  if(!d->lens || !d->lens->Maker || d->crop <= 0.0f) return FALSE;

  const float orig_w = piece->buf_in.width;
  const float orig_h = piece->buf_in.height;
  int modflags;

  const lfModifier *modifier =
    _get_modifier(&modflags, orig_w, orig_h, d, LF_MODIFY_ALL, TRUE);

  if(modflags & (LF_MODIFY_TCA
                 | LF_MODIFY_DISTORTION
                 | LF_MODIFY_GEOMETRY
                 | LF_MODIFY_SCALE))
  {

    DT_OMP_FOR(if(points_count > 100))
    for(size_t i = 0; i < points_count * 2; i += 2)
    {
      float DT_ALIGNED_ARRAY buf[6];
      modifier->ApplySubpixelGeometryDistortion(points[i],
                                                points[i + 1],
                                                1, 1, buf);
      points[i] = buf[0];
      points[i + 1] = buf[3];
    }
  }

  delete modifier;
  return TRUE;
}

static gboolean _distort_backtransform_lf(dt_iop_module_t *self,
                                          dt_dev_pixelpipe_iop_t *piece,
                                          float *const __restrict points,
                                          size_t points_count)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(!d->lens || !d->lens->Maker || d->crop <= 0.0f) return FALSE;

  const float orig_w = piece->buf_in.width;
  const float orig_h = piece->buf_in.height;
  int modflags;
  const lfModifier *modifier =
    _get_modifier(&modflags, orig_w, orig_h, d, LF_MODIFY_ALL, FALSE);

  if(modflags & (LF_MODIFY_TCA
                 | LF_MODIFY_DISTORTION
                 | LF_MODIFY_GEOMETRY
                 | LF_MODIFY_SCALE))
  {

    DT_OMP_FOR(if(points_count > 100))
    for(size_t i = 0; i < points_count * 2; i += 2)
    {
      float DT_ALIGNED_ARRAY buf[6];
      modifier->ApplySubpixelGeometryDistortion(points[i],
                                                points[i + 1], 1, 1, buf);
      points[i] = buf[0];
      points[i + 1] = buf[3];
    }
  }

  delete modifier;
  return TRUE;
}

// a sample at x reaches floor(x) + filter width inclusively. Round
// the two ends independently so a fractional origin cannot drop a tap
static void _lens_input_bounds(dt_iop_roi_t *roi, const int width, const int height,
                               const float xm, const float ym, const float xM, const float yM,
                               const int radius)
{
  roi->x = CLAMP((int)floorf(xm) - radius, 0, MAX(0, width - 2));
  roi->y = CLAMP((int)floorf(ym) - radius, 0, MAX(0, height - 2));
  roi->width = CLAMP((int)ceilf(xM) + radius + 1 - roi->x, 1, width - roi->x);
  roi->height = CLAMP((int)ceilf(yM) + radius + 1 - roi->y, 1, height - roi->y);
}

static void _modify_roi_in_lf(dt_iop_module_t *self,
                              dt_dev_pixelpipe_iop_t *piece,
                              const dt_iop_roi_t *const roi_out,
                              dt_iop_roi_t *roi_in)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;
  *roi_in = *roi_out;
  // inverse transform with given params

  if(!d->lens || !d->lens->Maker || d->crop <= 0.0f) return;

  const float orig_w = roi_in->scale * piece->buf_in.width;
  const float orig_h = roi_in->scale * piece->buf_in.height;
  int modflags;

  const lfModifier *modifier =
    _get_modifier(&modflags, orig_w, orig_h, d, LF_MODIFY_ALL, FALSE);

  if(modflags & (LF_MODIFY_TCA
                 | LF_MODIFY_DISTORTION
                 | LF_MODIFY_GEOMETRY
                 | LF_MODIFY_SCALE))
  {
    const int xoff = roi_in->x;
    const int yoff = roi_in->y;
    const int width = roi_in->width;
    const int height = roi_in->height;
    const int awidth = abs(width);
    const int aheight = abs(height);
    const int xstep = (width < 0) ? -1 : 1;
    const int ystep = (height < 0) ? -1 : 1;

    float xm = FLT_MAX, xM = -FLT_MAX, ym = FLT_MAX, yM = -FLT_MAX;
    const size_t nbpoints = 2 * awidth + 2 * aheight;

    float *const buf = (float *)dt_alloc_align_float(nbpoints * 2 * 3);

    DT_OMP_PRAGMA(parallel num_threads(darktable.num_openmp_threads) default(none)
                  dt_omp_firstprivate(aheight, awidth, buf, height, nbpoints, width,
                                      xoff, xstep, yoff, ystep)
                  shared(modifier) reduction(min : xm, ym) reduction(max : xM, yM))
    {
      DT_OMP_PRAGMA(for schedule(static))
      for(int i = 0; i < awidth; i++)
        modifier->ApplySubpixelGeometryDistortion
          (xoff + i * xstep, yoff, 1, 1, buf + 6 * i);

      DT_OMP_PRAGMA(for schedule(static))
      for(int i = 0; i < awidth; i++)
        modifier->ApplySubpixelGeometryDistortion
          (xoff + i * xstep, yoff + (height - 1), 1, 1, buf + 6 * (awidth + i));

      DT_OMP_PRAGMA(for schedule(static))
      for(int j = 0; j < aheight; j++)
        modifier->ApplySubpixelGeometryDistortion
          (xoff, yoff + j * ystep, 1, 1, buf + 6 * (2 * awidth + j));

      DT_OMP_PRAGMA(for schedule(static))
      for(int j = 0; j < aheight; j++)
        modifier->ApplySubpixelGeometryDistortion
          (xoff + (width - 1), yoff + j * ystep, 1, 1,
           buf + 6 * (2 * awidth + aheight + j));

DT_OMP_PRAGMA(barrier)

      DT_OMP_PRAGMA(for schedule(static))
      for(size_t k = 0; k < nbpoints; k++)
      {
        // iterate over RGB channels x and y coordinates
        for(size_t c = 0; c < 6; c+=2)
        {
          const float x = buf[6 * k + c];
          const float y = buf[6 * k + c + 1];
          xm = isnan(x) ? xm : MIN(xm, x);
          xM = isnan(x) ? xM : MAX(xM, x);
          ym = isnan(y) ? ym : MIN(ym, y);
          yM = isnan(y) ? yM : MAX(yM, y);
        }
      }
    }

    dt_free_align(buf);

    // Lensfun can return NAN coords, so we need to handle them carefully.
    if(!isfinite(xm) || !(0 <= xm && xm < orig_w))
      xm = 0;
    if(!isfinite(xM) || !(1 <= xM && xM < orig_w))
      xM = orig_w;
    if(!isfinite(ym) || !(0 <= ym && ym < orig_h))
      ym = 0;
    if(!isfinite(yM) || !(1 <= yM && yM < orig_h))
      yM = orig_h;

    _lens_input_bounds(roi_in, orig_w, orig_h, xm, ym, xM, yM, piece->pipe->warp_filter->width);
  }
  delete modifier;
}

static void _commit_params_lf(dt_iop_module_t *self,
                              dt_iop_lens_params_t *p,
                              dt_dev_pixelpipe_t *pipe,
                              dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;

  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;
  const lfCamera *camera = NULL;
  const lfCamera **cam = NULL;
  if(d->lens)
  {
    delete d->lens;
    d->lens = NULL;
  }
  d->lens = new lfLens;

  if(p->camera[0])
  {
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    cam = dt_iop_lensfun_db->FindCamerasExt(NULL, p->camera, 0);
    if(cam)
    {
      camera = cam[0];
      d->crop = cam[0]->CropFactor;
    }
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }
  if(p->lens[0])
  {
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfLens **lens =
      dt_iop_lensfun_db->FindLenses(camera, NULL, p->lens, 0);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
    if(lens)
    {
      *d->lens = *lens[0];
      if(p->tca_override)
      {
#ifdef LF_0395
        const dt_image_t *img = &(self->dev->image_storage);

        d->custom_tca =
          {
           .Model     = LF_TCA_MODEL_LINEAR,
           .Focal     = p->focal,
           .Terms     = { p->tca_r, p->tca_b },
           .CalibAttr = {
                         .CenterX = 0.0f,
                         .CenterY = 0.0f,
                         .CropFactor = d->crop,
                         .AspectRatio = (float)img->width / (float)img->height
                         }
          };
#else
        // add manual d->lens stuff:
        lfLensCalibTCA tca = { LF_TCA_MODEL_NONE };
        tca.Focal = 0;
        tca.Model = LF_TCA_MODEL_LINEAR;
        tca.Terms[0] = p->tca_r;
        tca.Terms[1] = p->tca_b;
        if(d->lens->CalibTCA)
          while(d->lens->CalibTCA[0]) d->lens->RemoveCalibTCA(0);
        d->lens->AddCalibTCA(&tca);
#endif
      }
      lf_free(lens);
    }
  }
  lf_free(cam);
  d->inverse = p->inverse;
  d->scale = p->scale;
  d->focal = p->focal;
  d->aperture = p->aperture;
  d->distance = p->distance;
  d->target_geom = _lenstype_to_lensfun_lenstype(p->target_geom);
  d->do_nan_checks = TRUE;
  d->tca_override = p->tca_override;

  /*
   * there are certain situations when Lensfun can return NAN coordinated.
   * most common case would be when the FOV is increased.
   */
  if(d->target_geom == LF_RECTILINEAR)
  {
    d->do_nan_checks = FALSE;
  }
  else if(d->target_geom == d->lens->Type)
  {
    d->do_nan_checks = FALSE;
  }

  /* calculate which corrections will be applied by Lensfun */
  if(self->dev->gui_attached && g && dt_pipe_is_preview(piece->pipe))
  {
    const gboolean raw_monochrome = dt_image_is_monochrome(&self->dev->image_storage);
    const int used_lf_mask = (raw_monochrome)
      ? LF_MODIFY_ALL & ~LF_MODIFY_TCA
      : LF_MODIFY_ALL;

    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);

    int modflags;
    /* we use the modifier only to get which corrections will be applied, we have
     * to provide a size that won't be used so we use the image size */
    _get_modifier(&modflags, self->dev->image_storage.width,
                  self->dev->image_storage.height, d, used_lf_mask,
                  FALSE);

    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);

    dt_iop_gui_enter_critical_section(self);
    g->corrections_done = _modflags_from_lensfun_mods(modflags);
    dt_iop_gui_leave_critical_section(self);
  }
}
/* Lensfun processing end*/

static void _init_vignette_spline(dt_iop_lens_data_t *d, const dt_iop_lens_params_t *p)
{
  // basic math idea from rawtherapee code
  const double v = p->v_steepness;
  const double b = 1.0 + p->v_radius * 10.0;
  const double mul = -v / tanh(b);
  for(int i = 0; i < VIGSPLINES; i++)
  {
    const double radius = (double)i / (double)(VIGSPLINES - 1);
    d->vigspline[i] = (float)(v + mul * tanh(b * (1.0 - radius)));
  }
}

/* embedded metadata processing start */

/* This code is based on the algorithm developed by Freddie Witherden
 * <freddie@witherden.org> in pull request
 * https://github.com/darktable-org/darktable/pull/7092 */

static inline float _interpolate_linear_spline(const float *xi,
                                               const float *yi,
                                               const int ni,
                                               const float x)
{
  if(x < xi[0])
    return yi[0];

  for(int i = 1; i < ni; i++)
  {
    if(x >= xi[i - 1] && x <= xi[i])
    {
      const float dx = x - xi[i - 1];
      const float dy = yi[i] - yi[i - 1];
      const float span = xi[i] - xi[i - 1];
      const float dydx = dy / span;
      return fmaf(dx, dydx, yi[i - 1]);
    }
  }

  return yi[ni - 1];
}

static int _init_coeffs_md_v1(const dt_image_t *img,
                              const dt_iop_lens_params_t *p,
                              const float scale,
                              float knots_dist[MAXKNOTS],
                              float knots_vig[MAXKNOTS],
                              float cor_rgb[3][MAXKNOTS],
                              float vig[MAXKNOTS])
{
  const dt_image_correction_data_t *cd = &img->exif_correction_data;

  if(img->exif_correction_type == CORRECTION_TYPE_SONY)
  {
    int nc = cd->sony.nc;
    for(int i = 0; i < nc; i++)
    {
      knots_dist[i] = knots_vig[i] = (float) (i + 0.5) / (nc - 1);

      if(cor_rgb
         && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] =
          (p->cor_dist_ft * cd->sony.distortion[i] * powf(2, -14) + 1) * scale;
      }
      else if(cor_rgb)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = scale;
      }

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA)
      {
        cor_rgb[0][i] *= cd->sony.ca_r[i] * powf(2, -21) + 1;
        cor_rgb[2][i] *= cd->sony.ca_b[i] * powf(2, -21) + 1;
      }

      if(vig
         && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING)
      {
        vig[i] = powf (2, 0.5f
                       - powf(2,
                              p->cor_vig_ft * cd->sony.vignetting[i] * powf(2, -13)  - 1));
        // use the square of the correction factor
        vig[i] *= vig[i];
      }
      else if(vig)
        vig[i] = 1;
    }

    return nc;
  }
  else if(img->exif_correction_type == CORRECTION_TYPE_FUJI)
  {
    const int nc = cd->fuji.nc;
    for(int i = 0; i < nc; i++)
    {
      knots_dist[i] = knots_vig[i] = cd->fuji.cropf * cd->fuji.knots[i];

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] =
          (p->cor_dist_ft * cd->fuji.distortion[i] / 100 + 1) * scale;
      }
      else if(cor_rgb)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = scale;
      }
      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA)
      {
        cor_rgb[0][i] *= cd->fuji.ca_r[i] + 1;
        cor_rgb[2][i] *= cd->fuji.ca_b[i] + 1;
      }

      if(vig && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING)
      {
        vig[i] = 1 - p->cor_vig_ft * (1 - cd->fuji.vignetting[i] / 100);
        // use the square of the correction factor
        vig[i] *= vig[i];
      }
      else if(vig)
        vig[i] = 1;
    }

    return nc;
  }
  else if(img->exif_correction_type == CORRECTION_TYPE_DNG)
  {
    const int nc = MAXKNOTS;

    for(int i = 0; i < nc; i++)
    {
      const float r = (float) i / (float) (nc - 1);
      knots_dist[i] = knots_vig[i] = r;
      if(cor_rgb) cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = 1.0f;
      if(vig)     vig[i] = 1.0f;

      const float pw2 = powf(r, 2.0f), pw4 = powf(r, 4.0f), pw6 = powf(r, 6.0f);
      if(cor_rgb
         && cd->dng.has_warp
         && p->modify_flags & (DT_IOP_LENS_MODIFY_FLAG_DISTORTION
                               | DT_IOP_LENS_MODIFY_FLAG_TCA))
      {
        // Convert the polynomial to a spline by evaluating it at each knot
        for(int c = 0; c < cd->dng.planes; c++)
        {
          const float r_cor =
            cd->dng.cwarp[c][0] + cd->dng.cwarp[c][1]*pw2
            + cd->dng.cwarp[c][2]*pw4 + cd->dng.cwarp[c][3]*pw6;
          cor_rgb[c][i] = (p->cor_dist_ft * (r_cor - 1.0f) + 1.0f) * scale;
        }

        if(cd->dng.planes == 1)
          cor_rgb[2][i] = cor_rgb[1][i] = cor_rgb[0][i];
      }

      if(vig
         && cd->dng.has_vignette
         && (p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING))
      {
        const float dvig = cd->dng.cvig[0]*pw2 + cd->dng.cvig[1]*pw4 + cd->dng.cvig[2]*pw6
                         + cd->dng.cvig[3]*powf(r, 8.0f) + cd->dng.cvig[4]*powf(r, 10.0f);
        // Pixel value is to be divided by (1 + dvig) to correct vignetting
        // Scale dvig according to fine-tune: 0 for no correction, 1 for
        // correction specified by metadata, and 2 to double the correction.
        vig[i] = 1.0f / (1.0f + p->cor_vig_ft * dvig);
      }
    }
    return nc;
  }

  return 0;
}

static float _get_autoscale_md_v1(const dt_image_t *img,
                                  dt_iop_lens_params_t *p)
{
  if(img->exif_correction_type == CORRECTION_TYPE_DNG)
    return 1.0f;

  const float tested = 200.0f;

  float knots_dist[MAXKNOTS], knots_vig[MAXKNOTS], cor_rgb[3][MAXKNOTS];
  // Default the scale to one for the benefit of init_coeffs

  const int nc = _init_coeffs_md_v1(img, p, 1.0f, knots_dist,
                                    knots_vig, cor_rgb, NULL);
  // Compute the new scale
  float scale = 0.0f;
  for(float i = 0.0f; i < tested; i++)
  {
    for(int j = 0; j < 3; j++)
      scale = MAX(scale,
                    _interpolate_linear_spline(knots_dist, cor_rgb[j],
                                               nc,
                                               0.5f + 0.5f * i / (tested - 1.0f)));
  }
  return scale;
}

static int _init_coeffs_md_v2(const dt_image_t *img,
                              const dt_iop_lens_params_t *p,
                              float knots_dist[MAXKNOTS],
                              float knots_vig[MAXKNOTS],
                              float cor_rgb[3][MAXKNOTS],
                              float vig[MAXKNOTS])
{
  const dt_image_correction_data_t *cd = &img->exif_correction_data;

  int nc = 0;

  if(img->exif_correction_type == CORRECTION_TYPE_SONY)
  {
    nc = cd->sony.nc;
    for(int i = 0; i < nc; i++)
    {
      knots_dist[i] = knots_vig[i] = (float) (i + 0.5) / (nc - 1);

      if(cor_rgb
         && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] =
          (p->cor_dist_ft * cd->sony.distortion[i] * powf(2, -14) + 1);
      }
      else if(cor_rgb)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = 1;
      }

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA)
      {
        cor_rgb[0][i] *= p->cor_ca_r_ft * cd->sony.ca_r[i] * powf(2, -21) + 1;
        cor_rgb[2][i] *= p->cor_ca_b_ft * cd->sony.ca_b[i] * powf(2, -21) + 1;
      }

      if(vig && (p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING))
        vig[i] = powf (2, 0.5f
                       - powf(2,
                              p->cor_vig_ft * cd->sony.vignetting[i] * powf(2, -13)  - 1));
      else if(vig)
        vig[i] = 1;
    }
  }
  else if(img->exif_correction_type == CORRECTION_TYPE_FUJI)
  {
    float knots_in[MAXKNOTS] = { 0 };
    float cor_rgb_in[MAXKNOTS];
    float cor_ca_r_in[MAXKNOTS];
    float cor_ca_b_in[MAXKNOTS];

    int j = 0;

    // add a knot with no corrections at 0 value if not existing
    // TODO(sgotti) instead of adding a knot at 0 we could try using
    // a spline cubic monotonic interpolation or a polynomial fit instead of a
    // linear interpolation.
    int ncin = 0;
    if(cd->fuji.knots[0] > 0.f)
    {
      knots_in[j] = 0;
      cor_rgb_in[j] = 1;
      cor_ca_r_in[j] = 0;
      cor_ca_b_in[j] = 0;

      knots_vig[j] = 0;
      vig[j] = 1;

      ncin++;
      j++;
    }

    for(int i = 0; i < cd->fuji.nc; i++, j++)
    {
      knots_in[j] = cd->fuji.cropf * cd->fuji.knots[i];
      cor_rgb_in[j] = p->cor_dist_ft * cd->fuji.distortion[i] / 100 + 1;
      cor_ca_r_in[j] = p->cor_ca_r_ft * cd->fuji.ca_r[i];
      cor_ca_b_in[j] = p->cor_ca_b_ft * cd->fuji.ca_b[i];

      // vignetting correction is applied before distortion correction. So the
      // spline is related to the source image before distortion.
      knots_vig[j] = cd->fuji.cropf * cd->fuji.knots[i];
      if(vig && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING)
      {
        vig[j] = 1 - p->cor_vig_ft * (1 - cd->fuji.vignetting[i] / 100);
      } else if(vig) {
        vig[j] = 1;
      }

      ncin++;
    }

    // convert from spline related to source image (input is source image
    // radius) to spline related to dest image (input is dest image radius)
    nc = MAXKNOTS;

    for(int i = 0; i < nc; i++)
    {
      const float rin = (float)i / (float)(nc - 1);
      const float m = _interpolate_linear_spline(knots_in, cor_rgb_in, ncin, rin);
      const float r = rin / m;
      knots_dist[i] = r;

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
      {
        for(int c = 0; c < 3; c++)
        {
          cor_rgb[c][i] = m;
        }
      }
      else if(cor_rgb)
      {
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = 1;
      }

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA)
      {
        const float mcar = _interpolate_linear_spline(knots_in,
                                                      cor_ca_r_in, ncin, rin);
        const float mcab = _interpolate_linear_spline(knots_in,
                                                      cor_ca_b_in, ncin, rin);
        cor_rgb[0][i] *= mcar + 1;
        cor_rgb[2][i] *= mcab + 1;
      }
    }
  }
  else if(img->exif_correction_type == CORRECTION_TYPE_DNG)
  {
    nc = MAXKNOTS;

    for(int i = 0; i < nc; i++)
    {
      const float r = (float) i / (float) (nc - 1);
      knots_dist[i] = knots_vig[i] = r;
      if(cor_rgb) cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = 1.0f;
      if(vig)     vig[i] = 1.0f;

      const float pw2 = powf(r, 2.0f);
      const float pw4 = powf(r, 4.0f);
      const float pw6 = powf(r, 6.0f);
      if(cor_rgb
         && cd->dng.has_warp
         && p->modify_flags & (DT_IOP_LENS_MODIFY_FLAG_DISTORTION
                               | DT_IOP_LENS_MODIFY_FLAG_TCA))
      {
        // Convert the polynomial to a spline by evaluating it at each knot
        for(int c = 0; c < cd->dng.planes; c++)
        {
          const float r_cor =
            cd->dng.cwarp[c][0] + cd->dng.cwarp[c][1]*pw2
            + cd->dng.cwarp[c][2]*pw4 + cd->dng.cwarp[c][3]*pw6;
          cor_rgb[c][i] = (p->cor_dist_ft * (r_cor - 1.0f) + 1.0f);
        }

        if(cd->dng.planes == 1)
          cor_rgb[2][i] = cor_rgb[1][i] = cor_rgb[0][i];
      }

      if(vig
         && cd->dng.has_vignette
         && (p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING))
      {
        const float dvig = cd->dng.cvig[0]*pw2 + cd->dng.cvig[1]*pw4 + cd->dng.cvig[2]*pw6
                         + cd->dng.cvig[3]*powf(r, 8.0f) + cd->dng.cvig[4]*powf(r, 10.0f);
        // Pixel value is to be divided by (1 + dvig) to correct vignetting
        // Scale dvig according to fine-tune: 0 for no correction, 1 for
        // correction specified by metadata, and 2 to double the correction.
        vig[i] = 1.0f / (1.0f + p->cor_vig_ft * dvig);
      }
    }
  }
  else if(img->exif_correction_type == CORRECTION_TYPE_OLYMPUS)
  {
    // Get the coefficients for the distortion polynomial
    float drs = 1, dk2 = 0, dk4 = 0, dk6 = 0;
    if(cd->olympus.has_dist)
    {
      drs = cd->olympus.dist[3]; // Defines radius of corner of output image
      dk2 = cd->olympus.dist[0];
      dk4 = cd->olympus.dist[1];
      dk6 = cd->olympus.dist[2];
    }
    // Get the coefficients for the CA polynomial
    float car0 = 0, car2 = 0, car4 = 0, cab0 = 0, cab2 = 0, cab4 = 0;
    if (cd->olympus.has_ca)
    {
      car0 = cd->olympus.ca[0];
      car2 = cd->olympus.ca[1];
      car4 = cd->olympus.ca[2];
      cab0 = cd->olympus.ca[3];
      cab2 = cd->olympus.ca[4];
      cab4 = cd->olympus.ca[5];
    }

    nc = MAXKNOTS;

    for(int i = 0; i < nc; i++)
    {
      const float r = (float) i / (float) (nc - 1);
      knots_dist[i] = knots_vig[i] = r;

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
      {
        // Convert the polynomial to a spline by evaluating it at each knot
        //
        // The distortion polynomial maps a radius Rout in the output
        // (undistorted) image, where the corner is defined as Rout=1, to a
        // radius in the input (distorted) image, where the corner is defined
        // as Rin=1.
        // Rin = Rout*dk0 * (1 + dk2 * (Rout*dk0)^2 + dk4 * (Rout*dk0)^4 + dk6 * (Rout*dk0)^6)
        //
        // r_cor is Rin / Rout.
        const float rs2 = powf(r * drs, 2);
        const float r_cor = drs * (1 + rs2 * (dk2 + rs2 * (dk4 + rs2 * dk6)));

        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = (p->cor_dist_ft * (r_cor - 1) + 1);
      }
      else if(cor_rgb)
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = 1.0f;

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA)
      {
        // Radius in the input (distorted) image of the current knot
        const float rd = cor_rgb[1][i] * r;
        const float rd2 = powf(rd, 2);
        // CA correction is applied as:
        // Rin_with_CA = Rin * ((1 + car0) + car2 * Rin^2 + car4 * Rin^4)
        if(r > 0) // Avoid divide by zero
        {
          cor_rgb[0][i] += p->cor_ca_r_ft * rd * (car0 + rd2 * (car2 + rd2 * car4)) / r;
          cor_rgb[2][i] += p->cor_ca_b_ft * rd * (cab0 + rd2 * (cab2 + rd2 * cab4)) / r;
        }
      }

      if(vig)
        vig[i] = 1;
    }
  }
  else if(img->exif_correction_type == CORRECTION_TYPE_PANASONIC)
  {
    // Panasonic distortion polynomial (Rigo, trou/panasonic-rw2):
    //   Ru = Rd + scale * (a*Rd^3 + b*Rd^5 + c*Rd^7)
    // where Rd is the source (distorted) radius, Ru is the destination
    // (undistorted) radius, both normalised to the half-diagonal, and
    // scale is DistortionScale from Panasonic firmware. The pipeline
    // needs the multiplier dr = Rd/Ru at each destination radius r;
    // invert with two fixed-point iterations (Rd_new = Ru / f(Rd_old)),
    // which reduce error by ~1000x for the small distortions typical
    // of Panasonic bodies
    const float a  = cd->panasonic.a;
    const float b  = cd->panasonic.b;
    const float c  = cd->panasonic.c;
    const float sc = cd->panasonic.scale;

    nc = MAXKNOTS;

    for(int i = 0; i < nc; i++)
    {
      const float r = (float)i / (float)(nc - 1);
      knots_dist[i] = knots_vig[i] = r;

      if(cor_rgb && p->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
      {
        // invert Ru -> Rd via two fixed-point iterations
        float rd = r;
        for(int k = 0; k < 2; k++)
        {
          const float rd2 = rd * rd;
          const float rd4 = rd2 * rd2;
          const float rd6 = rd4 * rd2;
          const float f = 1.0f + sc * (a*rd2 + b*rd4 + c*rd6);
          rd = (f > 1e-6f) ? r / f : r;
        }
        const float dr = (r > 0.0f) ? rd / r : 1.0f;
        const float fine = p->cor_dist_ft * (dr - 1.0f) + 1.0f;
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = fine;
      }
      else if(cor_rgb)
        cor_rgb[0][i] = cor_rgb[1][i] = cor_rgb[2][i] = 1.0f;

      if(vig)
        vig[i] = 1.0f;
    }
  }


  // calculate the optimal scaling value to show the maximum
  // visible image box after distortion correction
  // It does so by walking from the normalized radius [0, 1] at the shorter image
  // border to 1.
  // TODO(sgotti) Theoretically, since the distortion function should always be
  // monotonic and the center is always the center of the image, we should only
  // look at the the shorter image radius and 1 ignoring intermediate values
  const float iwd2 = 0.5f * img->p_width;
  const float iht2 = 0.5f * img->p_height;

  const float r = hypotf_refined(iwd2, iht2);
  const float sr = MIN(iwd2, iht2);
  const float srr = sr / r;

  const float tested = 200.0f;

  // Compute the new scale
  float scale = 0.0f;
  for(float i = 0.0f; i < tested; i++)
  {
    for(int j = 0; j < 3; j++) {
      const float x = srr + (1.0f - srr) * i / (tested - 1.0f);
      float cur_scale = _interpolate_linear_spline(knots_dist, cor_rgb[j],
                                                   nc, x);
      scale = MAX(scale, cur_scale);
    }
  }

  // scale spline
  for(int i = 0; i < nc; i++)
  {
    knots_dist[i] *= scale;
    for(int c = 0; c < 3; c++)
    {
      cor_rgb[c][i] /= scale;
    }
  }

  return nc;
}

static void _use_latest_md_algo_callback(GtkWidget *button,
                                         dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  p->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;
  p->scale_md_v1 = 0.0f;

  gui_changed(self, NULL, NULL);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}


static void _autoscale_pressed_md(GtkWidget *button,
                                  dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;

  dt_bauhaus_slider_set(g->scale_md, 1.0f);
}

static int _check_corrections_md(dt_iop_lens_data_t *d)
{
  gboolean has_vignette = FALSE;
  gboolean has_distort = FALSE;
  gboolean has_tca = FALSE;

  for(int i = 0; i < d->nc; i++)
  {
    if(!(feqf(d->vig[i], 1.0f, 1e-7)))
       has_vignette |= TRUE;
    // green is the reference plane: chromatic aberration correction
    // alone moves red and blue away from it. both algorithms divide every
    // channel by an autoscale, so a constant green is scaling, and only a
    // green that varies with the radius is distortion
    if(!(feqf(d->cor_rgb[1][i], d->cor_rgb[1][0], 1e-7)))
       has_distort |= TRUE;
    if((d->cor_rgb[0][i] != d->cor_rgb[1][i])
       || (d->cor_rgb[0][i] != d->cor_rgb[2][i])
       || (d->cor_rgb[1][i] != d->cor_rgb[2][i]))
      has_tca |= TRUE;
  }

  return (((d->modify_flags & DT_IOP_LENS_MODIFY_FLAG_TCA) && has_tca)
          ? DT_IOP_LENS_MODIFY_FLAG_TCA
          : 0)
       | (((d->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING)
           && has_vignette)
          ? DT_IOP_LENS_MODIFY_FLAG_VIGNETTING
          : 0)
       | (((d->modify_flags & DT_IOP_LENS_MODIFY_FLAG_DISTORTION)
           && has_distort)
          ? DT_IOP_LENS_MODIFY_FLAG_DISTORTION
          : 0);
}

static void _commit_params_md(dt_iop_module_t *self,
                              dt_iop_lens_params_t *p,
                              dt_dev_pixelpipe_t *pipe,
                              dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;

  const dt_image_t *img = &pipe->image;

  d->nc = 0;

  if(!img->exif_correction_type)
    return;

  d->cor_dist_ft = p->cor_dist_ft;
  d->cor_vig_ft = p->cor_vig_ft;

  d->md_version = p->md_version;

  if(d->md_version == DT_IOP_LENS_EMBEDDED_METADATA_VERSION_1)
  {
    d->scale_md_v1 = p->scale_md_v1;
    if((d->scale_md_v1 < 0.9f)
       || (d->scale_md_v1 > 1.1f)) // enforce an autoscale if unproper data
      d->scale_md_v1 = _get_autoscale_md_v1(img, p);

    d->nc = _init_coeffs_md_v1(img, p,
                               1.0f / d->scale_md_v1,
                               d->knots_dist, d->knots_vig,
                               d->cor_rgb, d->vig);
  }
  else if(d->md_version == DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2)
  {
    d->nc = _init_coeffs_md_v2(img, p, d->knots_dist,
                               d->knots_vig, d->cor_rgb, d->vig);
  }

  d->scale_md = p->scale_md;
  if((d->scale_md < 0.1f)
     || (d->scale_md > 2.0f)) // reset image scale if unproper data
    d->scale_md = 1.0f;

  if(self->dev->gui_attached && g && dt_pipe_is_preview(piece->pipe))
  {
    dt_iop_gui_enter_critical_section(self);
    g->corrections_done = _check_corrections_md(d);
    dt_iop_gui_leave_critical_section(self);
  }
}

static void _commit_params_vig(dt_iop_module_t *self,
                               dt_iop_lens_params_t *p,
                               dt_dev_pixelpipe_t *pipe,
                               dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;

  if(self->dev->gui_attached && g && dt_pipe_is_preview(piece->pipe))
  {
    dt_iop_gui_enter_critical_section(self);
    g->corrections_done = 0;
    dt_iop_gui_leave_critical_section(self);
  }
}

static void _tiling_callback_md(dt_iop_module_t *self,
                                dt_dev_pixelpipe_iop_t *piece,
                                const dt_iop_roi_t *roi_in,
                                const dt_iop_roi_t *roi_out,
                                dt_develop_tiling_t *tiling)
{
  tiling->factor = 4.5f; // in + out + tmp + tmpbuf
  tiling->maxbuf = 1.5f;
  tiling->overhead = 0;
  tiling->overlap = 4;
  tiling->align = 1;
}

static void _tiling_callback_vg(dt_iop_module_t *self,
                                dt_dev_pixelpipe_iop_t *piece,
                                const dt_iop_roi_t *roi_in,
                                const dt_iop_roi_t *roi_out,
                                dt_develop_tiling_t *tiling)
{
  tiling->factor = 2.0f;
  tiling->maxbuf = 1.0f;
  tiling->overhead = 0;
  tiling->overlap = 4;
  tiling->align = 1;
}

static gboolean _distort_transform_md(dt_iop_module_t *self,
                                      dt_dev_pixelpipe_iop_t *piece,
                                      float *points,
                                      const size_t points_count)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(!d->nc || d->modify_flags == DT_IOP_LENS_MODFLAG_NONE)
    return FALSE;

  const float inv_scale_md = 1.0f / d->scale_md;
  const float w2 = 0.5f * piece->buf_in.width;
  const float h2 = 0.5f * piece->buf_in.height;
  const float r = 1.0f / hypotf_refined(w2, h2);

  for(size_t i = 0; i < 2*points_count; i += 2)
  {
    float p1 = points[i];
    float p2 = points[i + 1];

    for(int k = 0; k < 10; k++)
    {
      const float cx = (p1 - w2) * inv_scale_md;
      const float cy = (p2 - h2) * inv_scale_md;
      const float dr =
        _interpolate_linear_spline(d->knots_dist, d->cor_rgb[1],
                                   d->nc, r * hypotf_refined(cx, cy));

      const float dist1 = points[i] - (dr*cx + w2);
      const float dist2 = points[i + 1] - (dr*cy + h2);

      if(fabsf(dist1) < .5f
         && fabsf(dist2) < .5f)
        break;

      p1 += dist1;
      p2 += dist2;
    }

    points[i] = p1;
    points[i + 1] = p2;
  }

  return TRUE;
}

static gboolean _distort_backtransform_md(dt_iop_module_t *self,
                                          dt_dev_pixelpipe_iop_t *piece,
                                          float *points,
                                          const size_t points_count)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(!d->nc || d->modify_flags == DT_IOP_LENS_MODFLAG_NONE)
    return FALSE;

  const float inv_scale_md = 1.0f / d->scale_md;
  const float w2 = 0.5f * piece->buf_in.width;
  const float h2 = 0.5f * piece->buf_in.height;
  const float r = 1.0f / hypotf_refined(w2, h2);

  for(size_t i = 0; i < 2*points_count; i += 2)
  {
    const float cx = (points[i] - w2) * inv_scale_md;
    const float cy = (points[i + 1] - h2) * inv_scale_md;
    const float dr =
      _interpolate_linear_spline(d->knots_dist, d->cor_rgb[1],
                                 d->nc, r * hypotf_refined(cx, cy));

    points[i] = dr*cx + w2;
    points[i + 1] = dr*cy + h2;
  }

  return TRUE;
}

static void _modify_roi_in_md(dt_iop_module_t *self,
                              dt_dev_pixelpipe_iop_t *piece,
                              const dt_iop_roi_t *const roi_out,
                              dt_iop_roi_t *roi_in)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  *roi_in = *roi_out;

  if(!d->nc || d->modify_flags==DT_IOP_LENS_MODFLAG_NONE)
    return;

  const float inv_scale_md = 1.0f / d->scale_md;
  const float orig_w = roi_in->scale * piece->buf_in.width;
  const float orig_h = roi_in->scale * piece->buf_in.height;
  const float w2 = 0.5f * orig_w;
  const float h2 = 0.5f * orig_h;
  const float r = 1.0f / hypotf_refined(w2, h2);

  const int xoff = roi_in->x;
  const int yoff = roi_in->y;
  const int width = roi_in->width, height = roi_in->height;
  const float cxs[2] = { (xoff - w2) * inv_scale_md, (xoff + (width - 1) - w2) * inv_scale_md };
  const float cys[2] = { (yoff - h2) * inv_scale_md, (yoff + (height - 1) - h2) * inv_scale_md };

  float xm = FLT_MAX;
  float xM = -FLT_MAX;
  float ym = FLT_MAX;
  float yM = -FLT_MAX;

  // Sweep along the top and bottom rows of the ROI
  for(int i = 0; i < width; i++)
  {
    const float cx = (xoff + i - w2) * inv_scale_md;
    for(int j = 0; j < 2; j++)
    {
      const float cy = cys[j];
      for_three_channels(c)
      {
        const float dr = _interpolate_linear_spline(d->knots_dist,
                                                    d->cor_rgb[c], d->nc,
                                                    r*hypotf_refined(cx, cy));
        const float xs = dr*cx + w2;
        const float ys = dr*cy + h2;
        xm = MIN(xm, xs);
        xM = MAX(xM, xs);
        ym = MIN(ym, ys);
        yM = MAX(yM, ys);
      }
    }
  }

  // Sweep along the left and right columns of the ROI
  for(int j = 0; j < height; j++)
  {
    const float cy = (yoff + j - h2) * inv_scale_md;
    for(int i = 0; i < 2; i++)
    {
      const float cx = cxs[i];
      for_three_channels(c)
      {
        const float dr = _interpolate_linear_spline(d->knots_dist,
                                                    d->cor_rgb[c], d->nc,
                                                    r*hypotf_refined(cx, cy));
        const float xs = dr*cx + w2;
        const float ys = dr*cy + h2;
        xm = MIN(xm, xs);
        xM = MAX(xM, xs);
        ym = MIN(ym, ys);
        yM = MAX(yM, ys);
      }
    }
  }

  _lens_input_bounds(roi_in, orig_w, orig_h, xm, ym, xM, yM, piece->pipe->warp_filter->width);
}

static void _modify_roi_in_vg(dt_iop_module_t *self,
                              dt_dev_pixelpipe_iop_t *piece,
                              const dt_iop_roi_t *const roi_out,
                              dt_iop_roi_t *roi_in)
{
  *roi_in = *roi_out;
}

/* embedded metadata processing end */

static gboolean _manual_vignette(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_lens_data_t *const d = (const dt_iop_lens_data_t *)piece->data;
  if(piece->pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU) return FALSE;
  if(piece->plan.display) piece->pipe->mask_display = DT_DEV_PIXELPIPE_DISPLAY_MASK;
  return piece->plan.display || d->v_strength > 0.0f;
}

static void _bind_grid(dt_halide_buffer_t *buffer, const dt_iop_lens_grid_t *grid)
{
  const dt_iop_roi_t roi = { grid->x0, grid->y0, grid->gwidth, grid->gheight, 1.f };
  dt_halide_bind_channels(buffer, &roi, grid->data, grid->stride);
  buffer->buffer.flags = halide_buffer_flag_host_dirty;
}

static int _vignette_lf(const dt_halide_backend_t *backend, const dt_iop_lens_grid_t *grid,
                        halide_buffer_t *input, halide_buffer_t *output)
{
  dt_halide_buffer_t factors;
  _bind_grid(&factors, grid);
  const int err = backend->lensfun_vignette(input, &factors.buffer, grid->step, output);
  halide_device_free(NULL, &factors.buffer);
  return err;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_iop_lens_data_t *const d = (dt_iop_lens_data_t *)piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  const halide_dimension_t *const in = call->input->dim, *const out = call->output->dim;
  const dt_iop_roi_t roi_in = { in[0].min, in[1].min, in[0].extent, in[1].extent,
                                piece->processed_roi_in.scale };
  const dt_iop_roi_t roi_out = { out[0].min, out[1].min, out[0].extent, out[1].extent,
                                 piece->processed_roi_out.scale };
  const gboolean mask = in[2].extent == 1;
  const gboolean pass = mask || piece->pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU;
  const gboolean manual = !mask && _manual_vignette(piece);
  const gboolean metadata = d->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA
                            && d->nc && d->modify_flags != DT_IOP_LENS_MODFLAG_NONE;
  const float w = roi_in.scale * piece->buf_in.width;
  const float h = roi_in.scale * piece->buf_in.height;
  const float cx = .5f * w, cy = .5f * h;
  const float radius_scale = 1.f / hypotf_refined(cx, cy);

  const dt_iop_lens_grid_cache_t *grids = NULL;
  if(d->method == DT_IOP_LENS_METHOD_LENSFUN && d->lens && d->lens->Maker && d->crop > 0.f)
  {
    const int flags = pass ? LF_MODIFY_ALL & ~(LF_MODIFY_TCA | LF_MODIFY_VIGNETTING) : LF_MODIFY_ALL;
    int mods;
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfModifier *const modifier = _get_modifier(&mods, w, h, d, flags, FALSE);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
    grids = _lens_grids(d, modifier, mods, &roi_in, &roi_out, w, h);
    delete modifier;
    if(!grids) return halide_error_code_out_of_memory;
  }

  const gboolean warp = metadata || (grids && grids->coords.step);
  const gboolean vignette = (metadata && !pass && (d->modify_flags & DT_IOP_LENS_MODIFY_FLAG_VIGNETTING))
                            || (grids && grids->vig.step);
  const gboolean reverse = grids && d->inverse;
  if(!manual && !warp && !vignette)
    return backend->copy_window(call->input, 0, 0, call->output);

  // manual vignetting always works in source coordinates. Lensfun shading
  // works in destination coordinates when simulating a lens
  const gboolean prepare = manual && (warp || vignette);
  const gboolean split = warp && vignette;
  dt_halide_buffer_t *const prepared = prepare ? dt_halide_alloc(backend, &roi_in) : NULL;
  dt_halide_buffer_t *const tmp = split ? dt_halide_alloc(backend, reverse ? &roi_out : &roi_in) : NULL;
  int err = (prepare && !prepared) || (split && !tmp) ? halide_error_code_out_of_memory : 0;

  halide_buffer_t *src = call->input;
  if(!err && manual)
  {
    dt_halide_buffer_t *const spline = dt_halide_table(d->vigspline, VIGSPLINES);
    halide_buffer_t *const dst = prepared ? &prepared->buffer : call->output;
    err = backend->lens_manual(src, &spline->buffer, cx, cy, radius_scale,
                               2.f * d->v_strength, piece->plan.display, dst);
    dt_halide_free(spline);
    src = dst;
  }

  if(!err && vignette && !reverse)
  {
    halide_buffer_t *const dst = tmp ? &tmp->buffer : call->output;
    if(metadata)
    {
      dt_halide_buffer_t *const knots = dt_halide_table(d->knots_vig, d->nc);
      dt_halide_buffer_t *const factors = dt_halide_table(d->vig, d->nc);
      err = backend->lens_metadata_vignette(src, &knots->buffer, &factors->buffer,
                                            cx, cy, radius_scale, dst);
      dt_halide_free(factors);
      dt_halide_free(knots);
    }
    else
      err = _vignette_lf(backend, &grids->vig, src, dst);
    src = dst;
  }

  if(!err && warp)
  {
    const dt_interpolation_t *const filter = piece->pipe->warp_filter;
    const gboolean lanczos = filter->id == DT_INTERPOLATION_LANCZOS2 || filter->id == DT_INTERPOLATION_LANCZOS3;
    halide_buffer_t *const dst = reverse && tmp ? &tmp->buffer : call->output;
    if(metadata)
    {
      dt_halide_buffer_t *const knots = dt_halide_table(d->knots_dist, d->nc);
      dt_halide_buffer_t *const factors = dt_halide_table(d->cor_rgb[0], 3 * MAXKNOTS);
      err = backend->lens_metadata_warp(src, &knots->buffer, &factors->buffer, cx, cy, radius_scale,
                                        1.f / d->scale_md, pass, filter->width, lanczos, dst);
      dt_halide_free(factors);
      dt_halide_free(knots);
    }
    else
    {
      dt_halide_buffer_t coords;
      _bind_grid(&coords, &grids->coords);
      err = backend->lensfun_warp(src, &coords.buffer, grids->coords.step, filter->width, lanczos,
                                  d->do_nan_checks, dst);
      halide_device_free(NULL, &coords.buffer);
    }
    src = dst;
  }

  if(!err && vignette && reverse)
    err = _vignette_lf(backend, &grids->vig, src, call->output);

  dt_halide_free(tmp);
  dt_halide_free(prepared);
  _lens_grid_cache_release(d);
  return err;
}

void tiling_callback(dt_iop_module_t *self,
                     dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in,
                     const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(d->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    _tiling_callback_lf(self, piece, roi_in, roi_out, tiling);
  }
  else if(d->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
  {
    _tiling_callback_md(self, piece, roi_in, roi_out, tiling);
  }
  else
    _tiling_callback_vg(self, piece, roi_in, roi_out, tiling);
}

gboolean distort_transform(dt_iop_module_t *self,
                           dt_dev_pixelpipe_iop_t *piece,
                           float *const __restrict points,
                           const size_t points_count)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(d->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    return _distort_transform_lf(self, piece, points, points_count);
  }
  else if(d->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
  {
    return _distort_transform_md(self, piece, points, points_count);
  }
  return FALSE;
}

gboolean distort_backtransform(dt_iop_module_t *self,
                               dt_dev_pixelpipe_iop_t *piece,
                               float *const __restrict points,
                               const size_t points_count)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(d->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    return _distort_backtransform_lf(self, piece, points, points_count);
  }
  else if(d->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
  {
    return _distort_backtransform_md(self, piece, points, points_count);
  }
  return FALSE;
}

void distort_mask(dt_iop_module_t *self,
                  dt_dev_pixelpipe_iop_t *piece,
                  const float *const in,
                  float *const out,
                  const dt_iop_roi_t *const roi_in,
                  const dt_iop_roi_t *const roi_out)
{
  dt_iop_process_halide_mask(piece, in, out, roi_in, roi_out);
}

void modify_roi_in(dt_iop_module_t *self,
                   dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *const roi_out,
                   dt_iop_roi_t *roi_in)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(d->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    _modify_roi_in_lf(self, piece, roi_out, roi_in);
  }
  else if(d->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
  {
    _modify_roi_in_md(self, piece, roi_out, roi_in);
  }
  else
    _modify_roi_in_vg(self, piece, roi_out, roi_in);
}

static dt_iop_lens_method_t _get_method(const dt_image_t *image, const dt_iop_lens_method_t method)
{
  return method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA && !image->exif_correction_type
    ? DT_IOP_LENS_METHOD_LENSFUN : method;
}

void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *p1,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_lens_params_t *const input = (const dt_iop_lens_params_t *)p1;
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  // presets can select a method while leaving the camera and lens on autodetect
  dt_iop_lens_params_t p;
  memcpy(&p, input->has_been_set ? input : self->default_params, sizeof(p));
  if(!input->has_been_set) p.method = _get_method(&pipe->image, input->method);

  // stored params need not terminate the camera and lens names
  p.camera[sizeof(p.camera) - 1] = '\0';
  p.lens[sizeof(p.lens) - 1] = '\0';

  d->method = p.method;
  d->modify_flags = p.modify_flags;

  if(dt_image_is_monochrome(&pipe->image))
    d->modify_flags &= ~DT_IOP_LENS_MODIFY_FLAG_TCA;

  d->params_hash = dt_hash(DT_INITHASH, &p, sizeof(p));
  d->params_hash = dt_hash(d->params_hash, &d->modify_flags, sizeof(d->modify_flags));
  piece->resolved = &d->params_hash;
  piece->resolved_size = sizeof(d->params_hash);

  d->v_strength = p.v_strength;
  _init_vignette_spline(d, &p);

  piece->region = DT_DEV_REGION_WINDOW;

  if(d->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    _commit_params_lf(self, &p, pipe, piece);
  }
  else if(d->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
  {
    _commit_params_md(self, &p, pipe, piece);
  }
  else
   _commit_params_vig(self, &p, pipe, piece);
}

void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = calloc(1, sizeof(dt_iop_lens_data_t));
}

void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_lens_data_t *d = (dt_iop_lens_data_t *)piece->data;

  if(d->lens)
  {
    delete d->lens;
    d->lens = NULL;
  }
  _lens_grid_cache_free(d);

  free(piece->data);
  piece->data = NULL;
}

void init_global(dt_iop_module_so_t *self)
{
  dt_iop_lens_global_data_t *gd =
    (dt_iop_lens_global_data_t *)calloc(1, sizeof(dt_iop_lens_global_data_t));
  self->data = gd;
  lfDatabase *dt_iop_lensfun_db = new lfDatabase;
  gd->db = (lfDatabase *)dt_iop_lensfun_db;

#if defined(__MACH__) || defined(__APPLE__)
#else
  if(dt_iop_lensfun_db->Load() != LF_NO_ERROR)
#endif
  {
    char datadir[PATH_MAX] = { 0 };
    dt_loc_get_datadir(datadir, sizeof(datadir));

    // get parent directory
    GFile *file = g_file_parse_name(datadir);
    gchar *path = g_file_get_path(g_file_get_parent(file));
    g_object_unref(file);
#ifdef LF_MAX_DATABASE_VERSION
    gchar *sysdbpath = g_build_filename(path, "lensfun",
                                        "version_" STR(LF_MAX_DATABASE_VERSION),
                                        (char *)NULL);
#endif

#ifdef LF_0395
    const long userdbts =
      dt_iop_lensfun_db->ReadTimestamp(dt_iop_lensfun_db->UserUpdatesLocation);
    const long sysdbts = dt_iop_lensfun_db->ReadTimestamp(sysdbpath);
    const char *dbpath =
      userdbts > sysdbts ? dt_iop_lensfun_db->UserUpdatesLocation : sysdbpath;
    if(dt_iop_lensfun_db->Load(dbpath) != LF_NO_ERROR)
      dt_print(DT_DEBUG_ALWAYS,
               "[iop_lens]: could not load Lensfun database in `%s'!",
               dbpath);
    else
      dt_iop_lensfun_db->Load(dt_iop_lensfun_db->UserLocation);
#else
    // code for older Lensfun preserved as-is
#ifdef LF_MAX_DATABASE_VERSION
    g_free(dt_iop_lensfun_db->HomeDataDir);
    dt_iop_lensfun_db->HomeDataDir = g_strdup(sysdbpath);
    if(dt_iop_lensfun_db->Load() != LF_NO_ERROR)
    {
      dt_print(DT_DEBUG_ALWAYS,
               "[iop_lens]: could not load Lensfun database in `%s'!",
               sysdbpath);
#endif
      g_free(dt_iop_lensfun_db->HomeDataDir);
      dt_iop_lensfun_db->HomeDataDir = g_build_filename(path, "lensfun",
                                                        (char *)NULL);
      if(dt_iop_lensfun_db->Load() != LF_NO_ERROR)
        dt_print(DT_DEBUG_ALWAYS,
                 "[iop_lens]: could not load Lensfun database in `%s'!",
                 dt_iop_lensfun_db->HomeDataDir);
#ifdef LF_MAX_DATABASE_VERSION
    }
#endif
#endif

#ifdef LF_MAX_DATABASE_VERSION
    g_free(sysdbpath);
#endif
    g_free(path);
  }
}

static char *_lens_sanitize(const char *orig_lens)
{
  const char *found_or = strstr(orig_lens, " or ");
  const char *found_parenthesis = strstr(orig_lens, " (");

  if(found_or || found_parenthesis)
  {
    const size_t pos_or = (size_t)(found_or - orig_lens);
    const size_t pos_parenthesis = (size_t)(found_parenthesis - orig_lens);
    const size_t pos = pos_or < pos_parenthesis ? pos_or : pos_parenthesis;

    if(pos > 0)
    {
      char *new_lens = (char *)malloc(pos + 1);

      strncpy(new_lens, orig_lens, pos);
      new_lens[pos] = '\0';

      return new_lens;
    }
    else
    {
      return strdup(orig_lens);
    }
  }
  else
  {
    return strdup(orig_lens);
  }
}

void reload_defaults(dt_iop_module_t *self)
{
  char *new_lens;
  const dt_image_t *img = &self->dev->image_storage;

  // reload image specific stuff
  // get all we can from exif:
  dt_iop_lens_params_t *d = (dt_iop_lens_params_t *)self->default_params;

  new_lens = _lens_sanitize(img->exif_lens);
  dt_strlcpy_to_fixed(d->lens, new_lens, sizeof(d->lens));
  free(new_lens);
  dt_strlcpy_to_fixed(d->camera, img->exif_model, sizeof(d->camera));
  d->crop = img->exif_crop;
  d->aperture = img->exif_aperture;
  d->focal = img->exif_focal_length;
  d->scale = 1.0;
  d->modify_flags = DT_IOP_LENS_MODFLAG_ALL;

  // if we did not find focus_distance in EXIF, lets default to 1000
  d->distance = img->exif_focus_distance == 0.0f
    ? 1000.0f
    : img->exif_focus_distance;

  d->target_geom = DT_IOP_LENS_LENSTYPE_RECTILINEAR;

  if(dt_image_is_monochrome(img))
    d->modify_flags = DT_IOP_LENS_MODFLAG_DIST_VIGN;

  // init crop from Lensfun DB:
  char model[100]; // truncate often complex descriptions.
  g_strlcpy(model, img->exif_model, sizeof(model));
  for(char cnt = 0, *c = model; c < model + 100 && *c != '\0'; c++)
    if(*c == ' ')
      if(++cnt == 2) *c = '\0';

  if(img->exif_maker[0] || model[0])
  {
    dt_iop_lens_global_data_t *gd =
      (dt_iop_lens_global_data_t *)self->global_data;

    // just to be sure
    if(!gd || !gd->db) return;

    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfCamera **cam = gd->db->FindCamerasExt(img->exif_maker,
                                                  img->exif_model, 0);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
    if(cam)
    {
      dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
      const lfLens **lens = gd->db->FindLenses(cam[0], NULL, d->lens, 0);
      dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);

      if(!lens && islower(cam[0]->Mount[0]))
      {
        /*
         * This is a fixed-lens camera, and LF returned no lens.
         * (reasons: lens is "(65535)" or lens is correct lens name,
         *  but LF have it as "fixed lens")
         *
         * Let's unset lens name and re-run lens query
         */
        dt_strlcpy_to_fixed(d->lens, "", sizeof(d->lens));

        dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
        lens = gd->db->FindLenses(cam[0], NULL, d->lens, 0);
        dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
      }

      if(lens)
      {
        int lens_i = 0;

        /*
         * Current SVN Lensfun lets you test for a fixed-lens camera by looking
         * at the zeroth character in the mount's name:
         * If it is a lower case letter, it is a fixed-lens camera.
         */
        if(!d->lens[0] && islower(cam[0]->Mount[0]))
        {
          /*
           * no lens info in EXIF, and this is fixed-lens camera,
           * let's find shortest lens model in the list of possible lenses
           */
          size_t min_model_len = SIZE_MAX;
          for(int i = 0; lens[i]; i++)
          {
            if(strlen(lens[i]->Model) < min_model_len)
            {
              min_model_len = strlen(lens[i]->Model);
              lens_i = i;
            }
          }

          // and set lens to it
          dt_strlcpy_to_fixed(d->lens, lens[lens_i]->Model, sizeof(d->lens));
        }

        d->target_geom = _lenstype_from_lensfun_lenstype(lens[lens_i]->Type);
        lf_free(lens);
      }

      d->crop = cam[0]->CropFactor;
      d->scale = _get_autoscale_lf(self, d, cam[0]);

      lf_free(cam);
    }
  }

  d->method = DT_IOP_LENS_METHOD_LENSFUN;
  if(_have_embedded_metadata(self))
  {
    // prefer embedded metadata if available
    d->method = DT_IOP_LENS_METHOD_EMBEDDED_METADATA;
    // use new metadata algorithm
    d->md_version = DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;
    d->scale_md = 1.0f;
  }

  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  if(g)
  {
    dt_bauhaus_combobox_clear(g->methods_selector);
    dt_bauhaus_combobox_add_introspection
      (g->methods_selector, NULL,
       self->so->get_f("method")->Enum.values,
       _have_embedded_metadata(self)
       ? DT_IOP_LENS_METHOD_EMBEDDED_METADATA
       : DT_IOP_LENS_METHOD_LENSFUN, -1);

    // if we have a gui -> reset corrections_done message
    dt_iop_gui_enter_critical_section(self);
    g->corrections_done = -1;
    dt_iop_gui_leave_critical_section(self);
    gtk_label_set_text(g->message, "");
  }
}

void cleanup_global(dt_iop_module_so_t *self)
{
  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->data;

  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;
  delete dt_iop_lensfun_db;

  free(self->data);
  self->data = NULL;
}

/* Lensfun GUI start */

/// ############################################################
/// GUI stuff: inspired by UFRaw's Lensfun tab:

/* simple function to compute the floating-point precision
   which is enough for "normal use". The criteria is to have
   about 3 leading digits after the initial zeros.  */
static int _precision(double x, double adj)
{
  x *= adj;

  if(x == 0) return 1;

  if(x < 1.0)
    if(x < 0.1)
      if(x < 0.01)
        return 5;
      else
        return 4;
    else
      return 3;
  else if(x < 100.0)
    if(x < 10.0)
      return 2;
    else
      return 1;
  else
    return 0;
}

/* -- UFRaw ptr array functions -- */

static int _ptr_array_insert_sorted(GPtrArray *array,
                                    const void *item,
                                    GCompareFunc compare)
{
  const int length = array->len;
  g_ptr_array_set_size(array, length + 1);
  const void **root = (const void **)array->pdata;

  int m = 0;
  int l = 0;
  int r = length - 1;

  // Skip trailing NULL, if any
  if(l <= r && !root[r]) r--;

  while(l <= r)
  {
    m = (l + r) / 2;
    int cmp = compare(root[m], item);

    if(cmp == 0)
    {
      ++m;
      goto done;
    }
    else if(cmp < 0)
      l = m + 1;
    else
      r = m - 1;
  }

  if(r == m) m++;

done:
  memmove(root + m + 1, root + m, sizeof(void *) * (length - m));
  root[m] = item;
  return m;
}

static int _ptr_array_find_sorted(const GPtrArray *array,
                                  const void *item,
                                  GCompareFunc compare)
{
  const int length = array->len;
  void **root = array->pdata;

  int l = 0;
  int r = length - 1;
  int m = 0;
  int cmp = 0;

  if(!length) return -1;

  // Skip trailing NULL, if any
  if(!root[r]) r--;

  while(l <= r)
  {
    m = (l + r) / 2;
    cmp = compare(root[m], item);

    if(cmp == 0)
      return m;
    else if(cmp < 0)
      l = m + 1;
    else
      r = m - 1;
  }

  return -1;
}

static void _ptr_array_insert_index(GPtrArray *array,
                                    const void *item,
                                    const int index)
{
  const void **root;
  const int length = array->len;
  g_ptr_array_set_size(array, length + 1);
  root = (const void **)array->pdata;
  memmove(root + index + 1, root + index, sizeof(void *) * (length - index));
  root[index] = item;
}

/* -- end of UFRaw ptr array functions -- */

/* -- camera -- */

static void _camera_set(dt_iop_module_t *self, const lfCamera *cam)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;
  gchar *fm;
  const char *maker, *model, *variant;
  char _variant[100];

  if(!cam)
  {
    // Lensfun doesn't know this body. still show what the file says it
    // was shot with, so it's clear what was searched for rather than
    // leaving the user with a blank field.
    const dt_image_t *img = &self->dev->image_storage;
    g->camera = NULL;

    if(img->exif_model[0])
      fm = img->exif_maker[0]
        ? g_strdup_printf("%s, %s", img->exif_maker, img->exif_model)
        : g_strdup(img->exif_model);
    else
      fm = g_strdup(p->camera);

    gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->camera_model))),
                       fm);
    gtk_widget_set_tooltip_text
      (GTK_WIDGET(g->camera_model),
       *fm ? _("this camera is not in the Lensfun database\n"
               "click to pick one manually")
           : _("no camera information found\n"
               "click to pick one manually"));
    g_free(fm);
    return;
  }

  dt_strlcpy_to_fixed(p->camera, cam->Model, sizeof(p->camera));
  p->crop = cam->CropFactor;
  g->camera = cam;

  maker = lf_mlstr_get(cam->Maker);
  model = lf_mlstr_get(cam->Model);
  variant = lf_mlstr_get(cam->Variant);

  if(model)
  {
    if(maker)
      fm = g_strdup_printf("%s, %s", maker, model);
    else
      fm = g_strdup_printf("%s", model);
    gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->camera_model))),
                       fm);
    g_free(fm);
  }

  if(variant)
    snprintf(_variant, sizeof(_variant), " (%s)", variant);
  else
    _variant[0] = 0;

  fm = g_strdup_printf(_("maker:\t\t%s\n"
                         "model:\t\t%s%s\n"
                         "mount:\t\t%s\n"
                         "crop factor:\t%.1f"),
                       maker, model, _variant, cam->Mount, cam->CropFactor);
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->camera_model), fm);
  g_free(fm);
}

static void _camera_menu_select(GSimpleAction *action,
                                GVariant *parameter,
                                gpointer user_data)
{
  dt_iop_module_t *self = (dt_iop_module_t *)user_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;
  
  const lfCamera *cam = (lfCamera *)g_variant_get_uint64(parameter);
  _camera_set(self, cam);

  DT_GUARD_GUI_UPDATE();
  p->has_been_set = TRUE;
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static GMenu *camera_menu_fill(dt_iop_module_t *self,
                               const lfCamera *const *camlist)
{
  GMenu *camera_menu = g_menu_new();

  /* Count all existing camera makers and create a sorted list */
  GPtrArray *makers = g_ptr_array_new();
  GPtrArray *submenus = g_ptr_array_new();
  for(unsigned i = 0; camlist[i]; i++)
  {
    GMenuItem *item;
    GMenu *submenu;
    const char *m = lf_mlstr_get(camlist[i]->Maker);
    int idx = _ptr_array_find_sorted(makers, m, (GCompareFunc)g_utf8_collate);
    if(idx < 0)
    {
      /* No such maker yet, insert it into the array */
      idx = _ptr_array_insert_sorted(makers, m, (GCompareFunc)g_utf8_collate);
      /* Create a submenu for cameras by this maker */
      submenu = g_menu_new();
      _ptr_array_insert_index(submenus, submenu, idx);
    }

    submenu = (GMenu *)g_ptr_array_index(submenus, idx);
    /* Append current camera name to the submenu */
    m = lf_mlstr_get(camlist[i]->Model);
    if(!camlist[i]->Variant)
    {
      item = g_menu_item_new(m, NULL);
      g_menu_item_set_action_and_target_value(item,
                                              "camera.activate",
                                              g_variant_new("t", (guintptr)camlist[i]));
    }
    else
    {
      gchar *fm = g_strdup_printf("%s (%s)", m, camlist[i]->Variant);
      item = g_menu_item_new(fm, NULL);
      g_menu_item_set_action_and_target_value(item,
                                              "camera.activate",
                                              g_variant_new("t", (guintptr)camlist[i]));
      g_free(fm);
    }
    g_menu_append_item(submenu, item);
    g_object_unref(item);
  }

  // create the submenus for the makers
  for(unsigned i = 0; i < makers->len; i++)
  {
    GMenuItem *item = g_menu_item_new_submenu((const gchar *)g_ptr_array_index(makers, i),
                                              G_MENU_MODEL(g_ptr_array_index(submenus, i)));
    g_menu_append_item(camera_menu, item);
    g_object_unref(item);
  }

  g_ptr_array_free(submenus, TRUE);
  g_ptr_array_free(makers, TRUE);
  return camera_menu;
}

static void _parse_model(const char *txt,
                         char *model,
                         const size_t sz_model)
{
  while(txt[0] && isspace(txt[0])) txt++;
  size_t len = strlen(txt);
  if(len > sz_model - 1)
    len = sz_model - 1;
  memcpy(model, txt, len);
  model[len] = 0;
}

static void _set_camera_action_group(GtkWidget *button,
                                     dt_iop_module_t *self)
{
  GActionGroup *action_group = gtk_widget_get_action_group(button, "camera");
  if(action_group == NULL)
  {
    GActionEntry action_entries[] =
    {
      { "activate", _camera_menu_select, "t", NULL }
    };

    action_group = G_ACTION_GROUP(g_simple_action_group_new());
    g_action_map_add_action_entries(G_ACTION_MAP(action_group),
                                    action_entries,
                                    G_N_ELEMENTS(action_entries),
                                    self);
    gtk_widget_insert_action_group(button,
                                   "camera",
                                   G_ACTION_GROUP(action_group));
    g_object_unref(action_group);
  }
}

static void _camera_menusearch_clicked(GtkWidget *button,
                                       dt_iop_module_t *self)
{
  _set_camera_action_group(button, self);

  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;

  const lfCamera *const *camlist;
  dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
  camlist = dt_iop_lensfun_db->GetCameras();
  dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  if(!camlist) return;
  GMenu *menu = camera_menu_fill(self, camlist);

  GtkWidget *popover_menu = dt_gui_popover_menu_from_model(button, menu);
  g_object_unref(menu);
  gtk_popover_popup(GTK_POPOVER(popover_menu));
}

static void _camera_autosearch_clicked(GtkWidget *button,
                                       dt_iop_module_t *self)
{
  _set_camera_action_group(button, self);

  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;

  char make[200], model[200];
  const gchar *txt = (const gchar *)((dt_iop_lens_params_t *)self->default_params)->camera;

  GMenu *menu;
  if(txt[0] == '\0')
  {
    const lfCamera *const *camlist;
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    camlist = dt_iop_lensfun_db->GetCameras();
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
    if(!camlist) return;
    menu = camera_menu_fill(self, camlist);
  }
  else
  {
    _parse_model(txt, model, sizeof(model));
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfCamera **camlist = dt_iop_lensfun_db->FindCamerasExt(make, model, 0);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
    if(!camlist) return;
    menu = camera_menu_fill(self, camlist);
    lf_free(camlist);
  }

  GtkWidget *popover_menu = dt_gui_popover_menu_from_model(button, menu);
  g_object_unref(menu);
  gtk_popover_popup(GTK_POPOVER(popover_menu));
}

/* -- end camera -- */

static void _lens_comboentry_focal_update(GtkWidget *widget,
                                          dt_iop_module_t *self)
{
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;
  const char *text = dt_bauhaus_combobox_get_text(widget);
  if(text) (void)sscanf(text, "%f", &p->focal);
  p->has_been_set = TRUE;
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _lens_comboentry_aperture_update(GtkWidget *widget,
                                             dt_iop_module_t *self)
{
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;
  const char *text = dt_bauhaus_combobox_get_text(widget);
  if(text) (void)sscanf(text, "%f", &p->aperture);
  p->has_been_set = TRUE;
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _lens_comboentry_distance_update(GtkWidget *widget,
                                             dt_iop_module_t *self)
{
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;
  const char *text = dt_bauhaus_combobox_get_text(widget);
  if(text) (void)sscanf(text, "%f", &p->distance);
  p->has_been_set = TRUE;
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static void _lens_set(dt_iop_module_t *self,
                      const lfLens *lens)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  gchar *fm;
  const char *maker, *model;
  unsigned i;
  gdouble focal_values[]
      = { -INFINITY, 4.5,   8,   10,  12,  14,  15,  16,  17,  18,  20,  24,  28,   30,
                 31,  35,  38,   40,  43,  45,  50,  55,  60,  70,  75,  77,  80,   85,
                 90, 100, 105,  110, 120, 135, 150, 200, 210, 240, 250, 300, 400,  500,
		 600, 700, 800, 840, 1000, 1120, 1200, 1600, 2000, INFINITY };
  gdouble aperture_values[]
      = { -INFINITY, 0.7, 0.8, 0.9,   1, 1.1, 1.2, 1.4, 1.8,  2,  2.2, 2.5, 2.8, 3.2, 3.4,
                  4, 4.5, 5.0, 5.6, 6.3, 7.1,   8,   9,  10, 11,   13,  14,  16,  18,  20,
		  22,  25,  29,  32,  38, 45, 50, 54, 64, 90, INFINITY };

  if(!lens)
  {
    // keep whatever the file claims the lens was, and point at the
    // picker -- searching without a camera lists the whole database
    const dt_image_t *img = &self->dev->image_storage;
    const char *name = p->lens[0] ? p->lens : img->exif_lens;

    gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->lens_model))),
                       name);
    gtk_widget_set_tooltip_text
      (GTK_WIDGET(g->lens_model),
       _("no matching lens in the Lensfun database\n"
         "click to pick one from the full list"));

    g->lensfun_trouble = TRUE;
    return;
  }
  else
  {
    // no longer in trouble
    g->lensfun_trouble = FALSE;
  }

  maker = lf_mlstr_get(lens->Maker);
  model = lf_mlstr_get(lens->Model);

  dt_strlcpy_to_fixed(p->lens, lens->Model, sizeof(p->lens));

  if(model)
  {
    if(maker)
      fm = g_strdup_printf("%s, %s", maker, model);
    else
      fm = g_strdup_printf("%s", model);
    gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->lens_model))), fm);
    g_free(fm);
  }

  char focal[100], aperture[100], mounts[200];

  if(lens->MinFocal < lens->MaxFocal)
    snprintf(focal, sizeof(focal), "%g-%gmm", lens->MinFocal, lens->MaxFocal);
  else
    snprintf(focal, sizeof(focal), "%gmm", lens->MinFocal);
  if(lens->MinAperture < lens->MaxAperture)
    snprintf(aperture, sizeof(aperture), "%g-%g",
             lens->MinAperture, lens->MaxAperture);
  else
    snprintf(aperture, sizeof(aperture), "%g", lens->MinAperture);

  mounts[0] = 0;
#ifdef LF_0395
  const char* const* mount_names = lens->GetMountNames();
  i = 0;
  while (mount_names && *mount_names) {
    if(i > 0) g_strlcat(mounts, ", ", sizeof(mounts));
    g_strlcat(mounts, *mount_names, sizeof(mounts));
    i++;
    mount_names++;
  }
#else
  if(lens->Mounts)
    for(i = 0; lens->Mounts[i]; i++)
    {
      if(i > 0) g_strlcat(mounts, ", ", sizeof(mounts));
      g_strlcat(mounts, lens->Mounts[i], sizeof(mounts));
    }
#endif
  fm = g_strdup_printf(_("maker:\t\t%s\n"
                         "model:\t\t%s\n"
                         "focal range:\t%s\n"
                         "aperture:\t%s\n"
                         "crop factor:\t%.1f\n"
                         "type:\t\t%s\n"
                         "mounts:\t%s"),
                       maker ? maker : "?",
                       model ? model : "?",
                       focal,
                       aperture,
#ifdef LF_0395
                       g->camera->CropFactor,
#else
                       lens->CropFactor,
#endif
                       lfLens::GetLensTypeDesc(lens->Type, NULL), mounts);

  gtk_widget_set_tooltip_text(GTK_WIDGET(g->lens_model), fm);
  g_free(fm);

  int ffi = 1, fli = -1;
  for(i = 1; i < sizeof(focal_values) / sizeof(gdouble) - 1; i++)
  {
    if(focal_values[i] < lens->MinFocal)
      ffi = i + 1;
    if(focal_values[i] > lens->MaxFocal && fli == -1)
      fli = i;
  }
  if(focal_values[ffi] > lens->MinFocal)
  {
    focal_values[ffi - 1] = lens->MinFocal;
    ffi--;
  }
  if(lens->MaxFocal == 0 || fli < 0)
    fli = sizeof(focal_values) / sizeof(gdouble) - 2;
  if(focal_values[fli + 1] < lens->MaxFocal)
  {
    focal_values[fli + 1] = lens->MaxFocal;
    ffi++;
  }
  if(fli < ffi) fli = ffi + 1;

  GtkWidget *w;
  char txt[30];

  // focal length
  /* For prime lenses (single focal length), auto-select the only available value */
  if(lens->MinFocal >= lens->MaxFocal) p->focal = lens->MinFocal;

  w = g->focal_length;
  dt_bauhaus_widget_set_label(w, NULL, N_("mm"));
  dt_bauhaus_combobox_clear(w);
  snprintf(txt, sizeof(txt), "%.*f", _precision(p->focal, 10.0), p->focal);
  dt_bauhaus_combobox_add(w, txt);
  for(int k = 0; k < fli - ffi; k++)
  {
    snprintf(txt, sizeof(txt), "%.*f",
             _precision(focal_values[ffi + k], 10.0), focal_values[ffi + k]);
    dt_bauhaus_combobox_add(w, txt);
  }

  // f-stop
  ffi = 1, fli = sizeof(aperture_values) / sizeof(gdouble) - 1;
  for(i = 1; i < sizeof(aperture_values) / sizeof(gdouble) - 1; i++)
    if(aperture_values[i] < lens->MinAperture) ffi = i + 1;
  if(aperture_values[ffi] > lens->MinAperture)
  {
    aperture_values[ffi - 1] = lens->MinAperture;
    ffi--;
  }

  w = g->aperture;
  dt_bauhaus_widget_set_label(w, NULL, N_("f/"));
  dt_bauhaus_combobox_clear(w);
  snprintf(txt, sizeof(txt), "%.*f",
           _precision(p->aperture, 10.0),
           p->aperture);
  dt_bauhaus_combobox_add(w, txt);
  for(int k = 0; k < fli - ffi; k++)
  {
    snprintf(txt, sizeof(txt), "%.*f",
             _precision(aperture_values[ffi + k], 10.0),
             aperture_values[ffi + k]);
    dt_bauhaus_combobox_add(w, txt);
  }

  w = g->distance;
  dt_bauhaus_widget_set_label(w, NULL, N_("d"));
  dt_bauhaus_combobox_clear(w);
  snprintf(txt, sizeof(txt), "%.*f",
           _precision(p->distance, 10.0), p->distance);
  dt_bauhaus_combobox_add(w, txt);
  float val = 0.25f;
  for(int k = 0; k < 25; k++)
  {
    if(val > 1000.0f) val = 1000.0f;
    snprintf(txt, sizeof(txt), "%.*f", _precision(val, 10.0), val);
    dt_bauhaus_combobox_add(w, txt);
    if(val >= 1000.0f) break;
    val *= M_SQRT2_F;
  }
}

static void _lens_menu_select(GSimpleAction *action,
                              GVariant *parameter,
                              gpointer user_data)
{
  dt_iop_module_t *self = (dt_iop_module_t *)user_data;
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  const lfLens *lens = (lfLens *)g_variant_get_uint64(parameter);
  _lens_set(self, lens);
  DT_GUARD_GUI_UPDATE();
  p->has_been_set = TRUE;

  const float scale = _get_autoscale_lf(self, p, g->camera);
  dt_bauhaus_slider_set(g->scale, scale);
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

static GMenu *_lens_menu_fill(dt_iop_module_t *self,
                                const lfLens *const *lenslist)
{
  GMenu *lens_menu = g_menu_new();

  /* Count all existing lens makers and create a sorted list */
  GPtrArray *makers = g_ptr_array_new();
  GPtrArray *submenus = g_ptr_array_new();
  for(unsigned i = 0; lenslist[i]; i++)
  {
    GMenuItem *item;
    GMenu *submenu;
    const char *m = lf_mlstr_get(lenslist[i]->Maker);
    int idx = _ptr_array_find_sorted(makers, m, (GCompareFunc)g_utf8_collate);
    if(idx < 0)
    {
      /* No such maker yet, insert it into the array */
      idx = _ptr_array_insert_sorted(makers, m, (GCompareFunc)g_utf8_collate);
      /* Create a submenu for lenses by this maker */
      submenu = g_menu_new();
      _ptr_array_insert_index(submenus, submenu, idx);
    }

    submenu = (GMenu *)g_ptr_array_index(submenus, idx);
    /* Append current lens name to the submenu */
    item = g_menu_item_new(lf_mlstr_get(lenslist[i]->Model), NULL);
    g_menu_item_set_action_and_target_value(item,
                                            "lens.activate",
                                            g_variant_new("t", (guintptr)lenslist[i]));
    g_menu_append_item(submenu, item);    
    g_object_unref(item);
  }

  // create the submenus for the makers
  for(unsigned i = 0; i < makers->len; i++)
  {
    GMenuItem *item = g_menu_item_new_submenu((const gchar *)g_ptr_array_index(makers, i),
                                              G_MENU_MODEL(g_ptr_array_index(submenus, i)));
    g_menu_append_item(lens_menu, item);
    g_object_unref(item);
  }

  g_ptr_array_free(submenus, TRUE);
  g_ptr_array_free(makers, TRUE);
  return lens_menu;
}

static void _set_lens_action_group(GtkWidget *button,
                                   dt_iop_module_t *self)
{
  GActionGroup *action_group = gtk_widget_get_action_group(button, "lens");
  if(action_group == NULL)
  {
    GActionEntry action_entries[] =
    {
      { "activate", _lens_menu_select, "t", NULL }
    };

    action_group = G_ACTION_GROUP(g_simple_action_group_new());
    g_action_map_add_action_entries(G_ACTION_MAP(action_group),
                                    action_entries,
                                    G_N_ELEMENTS(action_entries),
                                    self);
    gtk_widget_insert_action_group(button,
                                   "lens",
                                   G_ACTION_GROUP(action_group));
    g_object_unref(action_group);
  }
}

static void _lens_menusearch_clicked(GtkWidget *button,
                                     dt_iop_module_t *self)
{
  _set_lens_action_group(button, self);

  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  const lfLens **lenslist;

  dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
  lenslist = dt_iop_lensfun_db->FindLenses(g->camera, NULL, NULL,
                                           LF_SEARCH_SORT_AND_UNIQUIFY);
  dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);

  if(!lenslist) return;
  GMenu *menu = _lens_menu_fill(self, lenslist);
  lf_free(lenslist);

  GtkWidget *popover_menu = dt_gui_popover_menu_from_model(button, menu);
  g_object_unref(menu);
  gtk_popover_popup(GTK_POPOVER(popover_menu));
}

static void _lens_autosearch_clicked(GtkWidget *button, dt_iop_module_t *self)
{
  _set_lens_action_group(button, self);

  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  const lfLens **lenslist;
  char model[200];
  const gchar *txt = ((dt_iop_lens_params_t *)self->default_params)->lens;

  _parse_model(txt, model, sizeof(model));
  dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
  lenslist = dt_iop_lensfun_db->FindLenses(g->camera, NULL,
                                           model[0] ? model : NULL,
                                           LF_SEARCH_SORT_AND_UNIQUIFY);
  dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  if(!lenslist) return;
  GMenu *menu = _lens_menu_fill(self, lenslist);
  lf_free(lenslist);

  GtkWidget *popover_menu = dt_gui_popover_menu_from_model(button, menu);
  g_object_unref(menu);
  gtk_popover_popup(GTK_POPOVER(popover_menu));
}

/* -- end lens -- */

static void _autoscale_pressed_lf(GtkWidget *button, dt_iop_module_t *self)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  const float scale = _get_autoscale_lf(self, p, g->camera);
  p->has_been_set = TRUE;
  dt_bauhaus_slider_set(g->scale, scale);
}

/* -- Lensfun GUI end -- */

static void _display_errors(dt_iop_module_t *self)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  g->shading_warned = _shading_overcorrected(self);

  if(g->shading_warned)
  {
    dt_iop_set_module_trouble_message(self,
       _("vignetting may be overcorrected"),
       _("the camera's shading compensation already corrected vignetting\n"
         "in the raw data, and Lensfun corrects it again on top of that,\n"
         "possibly brightening the corners\n"
         "leave vignetting out of the corrections, or turn shading\n"
         "compensation off in the camera for future shots"),
       "");
  }
  else if(g->lensfun_trouble
     && self->enabled
     && p->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    dt_iop_set_module_trouble_message(self,
       _("camera/lens not found"),
       _("pick a camera or lens from the buttons below --\n"
         "the lens button lists the whole database when the body is unknown\n"
         "scale, target geometry and the TCA override work without a profile\n"
         "you might also want to check if your Lensfun database is up-to-date\n"
         "by running lensfun-update-data"),
       "");
  }
  else
  {
    dt_iop_clear_module_trouble_message(self);
  }

  gtk_widget_queue_draw(self->widget);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;

  if(p->method == DT_IOP_LENS_METHOD_LENSFUN)
  {
    gtk_stack_set_visible_child_name(GTK_STACK(g->methods), "lensfun");

    // none of these need a lens profile to work -- scale, geometry and
    // the TCA override are independent of the database -- so they stay
    // usable even when the camera or lens wasn't recognised. graying
    // them out only made the panel look broken.
    gtk_widget_set_sensitive(GTK_WIDGET(g->modflags), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->target_geom), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->scale), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->reverse), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->tca_r), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->tca_b), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->message), TRUE);

    const gboolean raw_monochrome =
      dt_image_is_monochrome(&self->dev->image_storage);
    gtk_widget_set_visible(g->tca_override, !raw_monochrome);

    // show tca sliders only if tca_override is set
    gtk_widget_set_visible(g->tca_r, p->tca_override && !raw_monochrome);
    gtk_widget_set_visible(g->tca_b, p->tca_override && !raw_monochrome);

  }
  else if(p->method == DT_IOP_LENS_METHOD_EMBEDDED_METADATA)
  {
    gtk_stack_set_visible_child_name(GTK_STACK(g->methods), "metadata");

    const dt_image_t *img = &self->dev->image_storage;
    const dt_image_correction_data_t *cd = &img->exif_correction_data;

    const gboolean has_warp = (img->exif_correction_type == CORRECTION_TYPE_DNG)
      ? cd->dng.has_warp
      : TRUE;

    const gboolean has_vign = (img->exif_correction_type == CORRECTION_TYPE_DNG)
      ? cd->dng.has_vignette
      : TRUE;

    // DNG cannot provide CA fine tuning since the CA correction is embedded in
    // the warp correction.
    const gboolean has_ca =
      img->exif_correction_type != CORRECTION_TYPE_DNG
      && p->md_version >= DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2;

    // guard: the callback re-enters gui_changed -> infinite recursion
    DT_ENTER_GUI_UPDATE();
    dt_bauhaus_toggle_set(g->use_latest_md_algo, FALSE);
    DT_LEAVE_GUI_UPDATE();
    gtk_widget_set_visible
      (g->use_latest_md_algo,
       p->md_version != DT_IOP_LENS_EMBEDDED_METADATA_VERSION_2);

    gtk_widget_set_visible(g->cor_dist_ft, has_warp);
    gtk_widget_set_visible(g->cor_vig_ft, has_vign);
    gtk_widget_set_visible(g->cor_ca_r_ft, has_ca);
    gtk_widget_set_visible(g->cor_ca_b_ft, has_ca);

    gtk_widget_set_sensitive(GTK_WIDGET(g->modflags), TRUE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->message), TRUE);
  }
  else
  {
    gtk_stack_set_visible_child_name(GTK_STACK(g->methods), "onlyvig");
    gtk_widget_set_sensitive(GTK_WIDGET(g->modflags), FALSE);
    gtk_widget_set_sensitive(GTK_WIDGET(g->message), FALSE);
  }
  const gboolean onlyvig = p->method == DT_IOP_LENS_METHOD_ONLYVIGNETTE;
  gtk_widget_set_visible(GTK_WIDGET(g->modflags), !onlyvig);
  gtk_widget_set_visible(GTK_WIDGET(g->hbox1), !onlyvig);

  // set modified if user did modify something with some widget
  // (excluding the method selector)
  if(w && w != g->methods_selector)
  {
    p->has_been_set = TRUE;
  }

  _display_errors(self);
}

static void _have_corrections_done(gpointer instance, dt_iop_module_t *self)
{
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  DT_GUARD_GUI_UPDATE();

  dt_iop_gui_enter_critical_section(self);
  const int corrections_done = g->corrections_done;
  dt_iop_gui_leave_critical_section(self);

  dt_introspection_type_enum_tuple_t *modifiers =
    self->get_f("modify_flags")->Enum.values;
  while(modifiers->name && modifiers->value != corrections_done)
    modifiers++;

  const char *message = modifiers->name ? modifiers->description : "";

  gtk_label_set_text(g->message, Q_(message));
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->message), Q_(message));

  // the shading compensation warning depends on what the preview applied.
  // only on a change: every trouble message is also printed to stderr
  if(_shading_overcorrected(self) != g->shading_warned)
    _display_errors(self);
}

static void _set_vignette_display(dt_iop_module_t *self, const gboolean display)
{
  const dt_iop_lens_gui_data_t *const g = (const dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_request_operation_display(self, display);
  dt_bauhaus_widget_set_quad_active(g->v_strength, display);
}

static void _visualize_callback(GtkWidget *quad,
                                dt_iop_module_t *self)
{
  DT_GUARD_GUI_UPDATE();
  const gboolean display = dt_bauhaus_widget_get_quad_active(quad);
  dt_iop_request_focus(self);
  if(display && self->off) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->off), TRUE);
  _set_vignette_display(self, display);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_lens_gui_data_t *g = IOP_GUI_ALLOC(lens);

  dt_iop_gui_enter_critical_section(self); // not actually needed,
                                           // we're the only one with
                                           // a ref to this instance
  g->corrections_done = -1;
  dt_iop_gui_leave_critical_section(self);

  /* Lensfun widget */

  // camera selector
  g->camera_model = dt_iop_button_new(self, N_("camera model"),
                                      G_CALLBACK(_camera_menusearch_clicked),
                                      FALSE, 0, (GdkModifierType)0,
                                      NULL, 0, NULL);
  g->find_camera_button = dt_iop_button_new
    (self, N_("find camera"),
     G_CALLBACK(_camera_autosearch_clicked),
     FALSE, 0, (GdkModifierType)0,
     dtgtk_cairo_paint_solid_arrow, CPF_DIRECTION_DOWN, NULL);
  dt_gui_add_class(g->find_camera_button, "dt_big_btn_canvas");

  // lens selector
  g->lens_model = dt_iop_button_new(self, N_("lens model"),
                                    G_CALLBACK(_lens_menusearch_clicked),
                                    FALSE, 0, (GdkModifierType)0,
                                    NULL, 0, NULL);
  g->find_lens_button = dt_iop_button_new
    (self, N_("find lens"),
     G_CALLBACK(_lens_autosearch_clicked),
     FALSE, 0, (GdkModifierType)0,
     dtgtk_cairo_paint_solid_arrow, CPF_DIRECTION_DOWN, NULL);
  dt_gui_add_class(g->find_lens_button, "dt_big_btn_canvas");

  // lens properties
  g->focal_length = dt_gui_expand(dt_bauhaus_combobox_new(self));
  dt_bauhaus_widget_set_label(g->focal_length, NULL, N_("focal length"));
  gtk_widget_set_tooltip_text(g->focal_length, _("focal length (mm)"));
  g_signal_connect(G_OBJECT(g->focal_length), "value-changed",
                   G_CALLBACK(_lens_comboentry_focal_update), self);
  dt_bauhaus_combobox_set_editable(g->focal_length, 1);

  g->aperture = dt_gui_expand(dt_bauhaus_combobox_new(self));
  dt_bauhaus_widget_set_label(g->aperture, NULL, N_("aperture"));
  gtk_widget_set_tooltip_text(g->aperture, _("f-number (aperture)"));
  g_signal_connect(G_OBJECT(g->aperture), "value-changed",
                   G_CALLBACK(_lens_comboentry_aperture_update), self);
  dt_bauhaus_combobox_set_editable(g->aperture, 1);

  g->distance = dt_gui_expand(dt_bauhaus_combobox_new(self));
  dt_bauhaus_widget_set_label(g->distance, NULL, N_("distance"));
  gtk_widget_set_tooltip_text(g->distance, _("distance to subject"));
  g_signal_connect(G_OBJECT(g->distance), "value-changed",
                   G_CALLBACK(_lens_comboentry_distance_update), self);
  dt_bauhaus_combobox_set_editable(g->distance, 1);

  // _from_params methods assign widgets to self->widget, so
  // temporarily set self->widget to our widget
  GtkWidget *box_lf = self->widget = dt_gui_vbox(
    dt_gui_hbox(dt_gui_expand(g->camera_model), g->find_camera_button),
    dt_gui_hbox(dt_gui_expand(g->lens_model), g->find_lens_button),
    dt_gui_hbox(g->focal_length, g->aperture, g->distance));

#if 0
  // if unambiguous info is there, use it.
  if(self->dev->image_storage.exif_lens[0] != '\0')
  {
    char make [200], model [200];
    const gchar *txt = gtk_entry_get_text(GTK_ENTRY(g->lens_model));
    parse_maker_model (txt, make, sizeof (make), model, sizeof (model));
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfLens **lenslist = lf_db_find_lenses_hd(dt_iop_lensfun_db,
                                                   g->camera,
                                                   make [0] ? make : NULL,
                                                   model [0] ? model : NULL, 0);
    if(lenslist) lens_set (self, lenslist[0]);
    lf_free (lenslist);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }
#endif

  // target geometry
  g->target_geom = dt_bauhaus_combobox_from_params(self, "target_geom");
  gtk_widget_set_tooltip_text(g->target_geom, _("target geometry"));

  // scale
  g->scale = dt_bauhaus_slider_from_params(self, N_("scale"));
  dt_bauhaus_slider_set_digits(g->scale, 3);
  gtk_widget_set_tooltip_text(g->scale, _("auto scale"));
  dt_bauhaus_widget_set_quad(g->scale, self, dtgtk_cairo_paint_refresh, FALSE, _autoscale_pressed_lf,
                             _("automatic scale to available image size due to Lensfun data"));

  // reverse direction
  g->reverse = dt_bauhaus_combobox_from_params(self, "inverse");
  gtk_widget_set_tooltip_text(g->reverse,
                              _("correct distortions or apply them"));

  g->tca_override = dt_bauhaus_toggle_from_params(self, "tca_override");

  // override linear tca (if not 1.0):
  g->tca_r = dt_bauhaus_slider_from_params(self, "tca_r");
  dt_bauhaus_slider_set_digits(g->tca_r, 5);
  gtk_widget_set_tooltip_text(g->tca_r,
                              _("transversal chromatic aberration red"));

  g->tca_b = dt_bauhaus_slider_from_params(self, "tca_b");
  dt_bauhaus_slider_set_digits(g->tca_b, 5);
  gtk_widget_set_tooltip_text(g->tca_b,
                              _("transversal chromatic aberration blue"));

  /* empty correction mode widget */
  GtkWidget *only_vig = dt_gui_vbox();

  /* embedded metadata widgets */
  // no field: this only switches the module over to the newer correction
  // algorithm, it is not one of the module's parameters
  g->use_latest_md_algo = dt_bauhaus_toggle_new(self);
  dt_bauhaus_widget_set_label(g->use_latest_md_algo, NULL,
                              N_("use latest algorithm"));
  gtk_widget_set_tooltip_text
    (g->use_latest_md_algo,
     _("you're using an old version of the algorithm.\n"
       "once enabled, you won't be able to\n"
       "return back to old algorithm."));
  GtkWidget *box_md = dt_gui_vbox(g->use_latest_md_algo);
  g_signal_connect(G_OBJECT(g->use_latest_md_algo), "value-changed",
                   G_CALLBACK(_use_latest_md_algo_callback), self);

  // we put fine-tuning values under an expander
  dt_gui_new_collapsible_section
    (&g->fine_tune,
     "plugins/darkroom/lens/expand_fine_tune",
     _("fine-tuning"),
     GTK_BOX(box_md),
     DT_ACTION(self));
  // DT_IOP_SECTION_FOR_PARAMS doesn't work in C++ so declare local first
  dt_iop_module_t sect_mod = DT_IOP_SECTION_FOR_PARAMS_DECL(self, N_("fine-tune"),
                               GTK_WIDGET(g->fine_tune.container));
  dt_iop_module_t *sect = &sect_mod;

  g->cor_dist_ft = dt_bauhaus_slider_from_params(sect, "cor_dist_ft");
  dt_bauhaus_slider_set_digits(g->cor_dist_ft, 3);
  gtk_widget_set_tooltip_text
    (g->cor_dist_ft,
     _("tune the warp and chromatic aberration correction"));

  g->cor_vig_ft = dt_bauhaus_slider_from_params(sect, "cor_vig_ft");
  dt_bauhaus_slider_set_digits(g->cor_vig_ft, 3);
  gtk_widget_set_tooltip_text(g->cor_vig_ft,
                              _("tune the vignette correction"));

  g->cor_ca_r_ft = dt_bauhaus_slider_from_params(sect, "cor_ca_r_ft");
  dt_bauhaus_slider_set_digits(g->cor_ca_r_ft, 3);
  gtk_widget_set_tooltip_text(g->cor_ca_r_ft,
                              _("tune the TCA red correction"));

  g->cor_ca_b_ft = dt_bauhaus_slider_from_params(sect, "cor_ca_b_ft");
  dt_bauhaus_slider_set_digits(g->cor_ca_b_ft, 3);
  gtk_widget_set_tooltip_text(g->cor_ca_b_ft,
                              _("tune the TCA blue correction"));

  g->scale_md = dt_bauhaus_slider_from_params(sect, "scale_md");
  dt_bauhaus_slider_set_digits(g->scale_md, 4);
  gtk_widget_set_tooltip_text(g->scale_md, _("image scaling"));
  dt_bauhaus_widget_set_quad(g->scale_md, self, dtgtk_cairo_paint_refresh, FALSE, _autoscale_pressed_md,
                             _("automatic scale to available image size"));

  // main widget
  self->widget = dt_gui_vbox();
  gtk_widget_set_name(self->widget, "lens-module");

  // selector for correction method
  g->methods_selector = dt_bauhaus_combobox_from_params(self, "method");
  gtk_widget_set_tooltip_text
    (g->methods_selector,
     _("select a correction mode either based on\n"
       " a) data and algorithms provided by the Lensfun project\n"
       " b) embedded metadata provided by the camera or software vendor"));

  // selector for correction type (modflags): one or more out of
  // distortion, TCA, vignetting
  g->modflags = dt_bauhaus_combobox_from_params(self, "modify_flags");
  gtk_widget_set_tooltip_text(g->modflags, _("which corrections to apply"));

  // message box to inform user what corrections have been done. this
  // is useful as depending on Lensfun's profile only some of the lens
  // flaws can be corrected
  GtkWidget *label = gtk_label_new(_("corrections done: "));
  gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
  gtk_widget_set_tooltip_text(label,
                              _("which corrections have actually been done"));
  g->message = GTK_LABEL(gtk_label_new("")); // This gets filled in by process
  gtk_label_set_ellipsize(GTK_LABEL(g->message), PANGO_ELLIPSIZE_MIDDLE);
  g->hbox1 = GTK_BOX(dt_gui_hbox(label, g->message));

  g->methods = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(g->methods), FALSE);
  dt_gui_box_add(self->widget, g->hbox1, g->methods);

  gtk_stack_add_named(GTK_STACK(g->methods), box_lf, "lensfun");
  gtk_stack_add_named(GTK_STACK(g->methods), box_md, "metadata");
  gtk_stack_add_named(GTK_STACK(g->methods), only_vig, "onlyvig");

  // widget for extra manual vignette correction, FIXME manual reference
  dt_gui_new_collapsible_section
    (&g->vignette,
     "plugins/darkroom/lens/expand_vignette",
     _("manual vignette correction"),
     GTK_BOX(self->widget),
     DT_ACTION(self));
  gtk_widget_set_tooltip_text(g->vignette.expander,
      _("additional manually controlled optical vignetting correction"));

  sect_mod.widget = GTK_WIDGET(g->vignette.container);
  sect_mod.data = (gpointer)N_("vignette");

  g->v_strength = dt_bauhaus_slider_from_params(sect, "v_strength");
  gtk_widget_set_tooltip_text(g->v_strength,
      _("amount of the applied optical vignetting correction"));
  dt_bauhaus_slider_set_format(g->v_strength, "%");
  dt_bauhaus_slider_set_digits(g->v_strength, 1);
  dt_bauhaus_widget_set_quad(g->v_strength, self, dtgtk_cairo_paint_showmask, TRUE, _visualize_callback,
                             _("show applied optical vignette correction mask"));

  g->v_radius = dt_bauhaus_slider_from_params(sect, "v_radius");
  gtk_widget_set_tooltip_text(g->v_radius,
      _("radius of uncorrected center"));
  dt_bauhaus_slider_set_format(g->v_radius, "%");
  dt_bauhaus_slider_set_digits(g->v_radius, 1);

  g->v_steepness = dt_bauhaus_slider_from_params(sect, "v_steepness");
  gtk_widget_set_tooltip_text(g->v_steepness,
      _("steepness of the correction effect outside of radius"));
  dt_bauhaus_slider_set_format(g->v_steepness, "%");
  dt_bauhaus_slider_set_digits(g->v_steepness, 1);

  /* add signal handler for preview pipe finish to update message on
     corrections done */
  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_PREVIEW_PIPE_FINISHED, _have_corrections_done);
}

void gui_focus(dt_iop_module_t *self, gboolean in)
{
  if(!in) _set_vignette_display(self, FALSE);
  _display_errors(self);
}

void gui_update(dt_iop_module_t *self)
{
  // let GUI elements reflect params
  dt_iop_lens_gui_data_t *g = (dt_iop_lens_gui_data_t *)self->gui_data;
  dt_iop_lens_params_t *p = (dt_iop_lens_params_t *)self->params;

  _set_vignette_display(self, FALSE);
  if(!p->has_been_set)
  {
    /*
     * user did not modify anything in GUI after autodetection - let's
     * use current default_params as params with the exception of the
     * method that must be kept for presets and mass-export
     */
    const dt_iop_lens_method_t method = p->method;
    memcpy(self->params, self->default_params, sizeof(dt_iop_lens_params_t));
    p->method = _get_method(&self->dev->image_storage, method);
  }

  // the GUI handlers read the stored camera and lens names as C strings
  p->camera[sizeof(p->camera) - 1] = '\0';
  p->lens[sizeof(p->lens) - 1] = '\0';

  dt_iop_lens_global_data_t *gd = (dt_iop_lens_global_data_t *)self->global_data;
  lfDatabase *dt_iop_lensfun_db = (lfDatabase *)gd->db;

  // these are the wrong (untranslated) strings in general but that's
  // ok, they will be overwritten further down
  gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->camera_model))),
                     p->camera);
  gtk_label_set_text(GTK_LABEL(gtk_bin_get_child(GTK_BIN(g->lens_model))),
                     p->lens);
  gtk_widget_set_tooltip_text(g->camera_model, "");
  gtk_widget_set_tooltip_text(g->lens_model, "");

  dt_bauhaus_toggle_set(g->tca_override,
                        p->tca_override);

  const lfCamera **cam = NULL;
  g->camera = NULL;
  if(p->camera[0])
  {
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    cam = dt_iop_lensfun_db->FindCamerasExt(NULL, p->camera, 0);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }
  // always call this: with no match it falls back to the EXIF name
  _camera_set(self, cam ? cam[0] : NULL);

  // an unknown body is no reason to give up on the lens -- searching
  // without a camera simply widens the search to the whole database
  if(p->lens[0])
  {
    char model[200];
    _parse_model(p->lens, model, sizeof(model));
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    const lfLens **lenslist =
      dt_iop_lensfun_db->FindLenses(g->camera, NULL,
                                    model[0] ? model : NULL, 0);
    if(lenslist)
      _lens_set(self, lenslist[0]);
    else
      _lens_set(self, NULL);
    lf_free(lenslist);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }
  else
  {
    dt_pthread_mutex_lock(&darktable.plugin_threadsafe);
    _lens_set(self, NULL);
    dt_pthread_mutex_unlock(&darktable.plugin_threadsafe);
  }

  gui_changed(self, NULL, NULL);
}


G_END_DECLS

#undef VIGSPLINES
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
