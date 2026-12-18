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
#include "common/gdk_event_utils.h"

#include "bauhaus/bauhaus.h"
#include "common/exif.h"
#include "common/math.h"
#include "common/nlmeans_core.h"
#include "common/noiseprofiles.h"
#include "control/control.h"
#include "develop/blend.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/tiling.h"
#include "dtgtk/drawingarea.h"
#include "gui/accelerators.h"
#include "gui/gtk.h"
#include "gui/presets.h"
#include "halide/kernels.h"
#include "iop/iop_api.h"

#include <gtk/gtk.h>
#include <math.h>
#include <stdlib.h>

#define DT_IOP_DENOISE_PROFILE_INSET DT_PIXEL_APPLY_DPI(5)
#define DT_IOP_DENOISE_PROFILE_RES 64
#define DT_IOP_DENOISE_PROFILE_V8_BANDS 5
#define DT_IOP_DENOISE_PROFILE_BANDS 7

// the following fulcrum is used to help user to set shadows and
// strength parameters.  applying precondition on this value will give
// the same value even if shadows slider is changed, as strength will
// be adjusted to guarantee that.  from a user point of view, it
// separates "shadows" area from the rest of the image.
#define DT_IOP_DENOISE_PROFILE_P_FULCRUM 0.05f

typedef enum dt_iop_denoiseprofile_mode_t
{
  MODE_NLMEANS = 0,       // $DESCRIPTION: "non-local means"
  MODE_NLMEANS_AUTO = 3,  // $DESCRIPTION: "non-local means auto"
  MODE_WAVELETS = 1,      // $DESCRIPTION: "wavelets"
  MODE_WAVELETS_AUTO = 4, // $DESCRIPTION: "wavelets auto"
  MODE_VARIANCE = 2,      // $DESCRIPTION: "compute variance"
} dt_iop_denoiseprofile_mode_t;

typedef enum dt_iop_denoiseprofile_wavelet_mode_t
{
  MODE_RGB = 0,    // $DESCRIPTION: "RGB"
  MODE_Y0U0V0 = 1  // $DESCRIPTION: "Y0U0V0"
} dt_iop_denoiseprofile_wavelet_mode_t;

#define DT_DENOISE_PROFILE_NONE_V9 4
typedef enum dt_iop_denoiseprofile_channel_t
{
  DT_DENOISE_PROFILE_ALL = 0,
  DT_DENOISE_PROFILE_R = 1,
  DT_DENOISE_PROFILE_G = 2,
  DT_DENOISE_PROFILE_B = 3,
  DT_DENOISE_PROFILE_Y0 = 4,
  DT_DENOISE_PROFILE_U0V0 = 5,
  DT_DENOISE_PROFILE_NONE = 6
} dt_iop_denoiseprofile_channel_t;

// this is the version of the modules parameters,
// and includes version information about compile-time dt
DT_MODULE_INTROSPECTION(12, dt_iop_denoiseprofile_params_t)

typedef struct dt_iop_denoiseprofile_params_t
{
  float radius;     /* patch size
                       $MIN: 0.0 $MAX: 12.0 $DEFAULT: 1.0 $DESCRIPTION: "patch size" */
  float nbhood;     /* search radius
                       $MIN: 1.0 $MAX: 30.0 $DEFAULT: 7.0 $DESCRIPTION: "search radius" */
  float strength;   /* noise level after equalization
                       $MIN: 0.001 $MAX: 1000.0 $DEFAULT: 1.0 */
  float shadows;    /* control the impact on shadows
                       $MIN: 0.0 $MAX: 1.8 $DEFAULT: 1.0 $DESCRIPTION: "preserve shadows" */
  float bias;       /* allows to reduce backtransform bias
                       $MIN: -1000.0 $MAX: 100.0 $DEFAULT: 0.0 $DESCRIPTION: "bias correction" */
  float scattering; /* spread the patch search zone without increasing number of patches
                       $MIN: 0.0 $MAX: 20.0 $DEFAULT: 0.0 $DESCRIPTION: "scattering" */
  float central_pixel_weight; /* increase central pixel's weight in patch comparison
                       $MIN: 0.0 $MAX: 10.0 $DEFAULT: 0.1 $DESCRIPTION: "central pixel weight" */
  float overshooting; /* adjusts the way parameters are autoset
                         $MIN: 0.001 $MAX: 1000.0 $DEFAULT: 1.0 $DESCRIPTION: "adjust autoset parameters" */
  float a[3], b[3]; // fit for poissonian-gaussian noise per color channel.
  dt_iop_denoiseprofile_mode_t mode; /* switch between nlmeans and wavelets
                                        $DEFAULT: MODE_WAVELETS */
  float x[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
  float y[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS]; /* values to change wavelet force by frequency
                                                                     $DEFAULT: 0.5 */
  gboolean wb_adaptive_anscombe; // $DEFAULT: TRUE $DESCRIPTION: "whitebalance-adaptive transform" whether to adapt anscombe transform to wb coeffs
  gboolean fix_anscombe_and_nlmeans_norm; // $DEFAULT: TRUE $DESCRIPTION: "fix various bugs in algorithm" backward compatibility options
  gboolean use_new_vst; // $DEFAULT: TRUE $DESCRIPTION: "upgrade profiled transform" backward compatibility options
  dt_iop_denoiseprofile_wavelet_mode_t wavelet_color_mode; /* switch between RGB and Y0U0V0 modes.
                                                              $DEFAULT: MODE_Y0U0V0 $DESCRIPTION: "color mode"*/
  gboolean compensate_hilite_pres; // $DEFAULT: TRUE $DESCRIPTION: "compensate highlight preservation"
} dt_iop_denoiseprofile_params_t;

typedef struct dt_iop_denoiseprofile_gui_data_t
{
  GtkWidget *profile;
  GtkWidget *compensate_hilite_pres;
  GtkWidget *mode;
  GtkWidget *radius;
  GtkWidget *nbhood;
  GtkWidget *strength;
  GtkWidget *shadows;
  GtkWidget *bias;
  GtkWidget *scattering;
  GtkWidget *central_pixel_weight;
  GtkWidget *overshooting;
  GtkWidget *wavelet_color_mode;
  dt_noiseprofile_t interpolated; // don't use name, maker or model, they may point to garbage
  GList *profiles;
  GtkWidget *box_nlm;
  GtkWidget *box_wavelets;
  GtkWidget *box_variance;
  dt_draw_curve_t *transition_curve; // curve for gui to draw
  GtkDrawingArea *area;
  GtkNotebook *channel_tabs;
  GtkNotebook *channel_tabs_Y0U0V0;
  double mouse_x, mouse_y, mouse_pick;
  float mouse_radius;
  dt_iop_denoiseprofile_params_t drag_params;
  int dragging;
  int x_move;
  dt_iop_denoiseprofile_channel_t channel;
  float draw_xs[DT_IOP_DENOISE_PROFILE_RES], draw_ys[DT_IOP_DENOISE_PROFILE_RES];
  float draw_min_xs[DT_IOP_DENOISE_PROFILE_RES], draw_min_ys[DT_IOP_DENOISE_PROFILE_RES];
  float draw_max_xs[DT_IOP_DENOISE_PROFILE_RES], draw_max_ys[DT_IOP_DENOISE_PROFILE_RES];
  GtkWidget *wb_adaptive_anscombe;
  GtkLabel *label_var;
  GtkLabel *variance[3];
  // backward compatibility options
  GtkWidget *fix_anscombe_and_nlmeans_norm;
  GtkWidget *use_new_vst;
} dt_iop_denoiseprofile_gui_data_t;

typedef struct dt_iop_denoiseprofile_data_t
{
  float radius;                      // patch radius
  float nbhood;                      // search radius
  float strength;                    // noise level after equalization
  float shadows;                     // controls noise reduction in shadows
  float bias;                        // controls bias in backtransform
  float scattering;                  // spread the search zone without changing number of patches
  float central_pixel_weight;        // increase central pixel's weight in patch comparison
  float overshooting;                // adjusts the way parameters are autoset
  struct
  {
    float a, b;
  } noise; // every channel uses the green fit scaled by its white balance
  dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
  dt_draw_curve_t *curve[DT_DENOISE_PROFILE_NONE];
  dt_iop_denoiseprofile_channel_t channel;
  float force[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
  gboolean wb_adaptive_anscombe;          // whether to adapt anscombe transform to wb coeffs
  gboolean fix_anscombe_and_nlmeans_norm; // backward compatibility options
  gboolean use_new_vst;                   // backward compatibility options
  dt_iop_denoiseprofile_wavelet_mode_t wavelet_color_mode; // switch between RGB and Y0U0V0 modes.
  gboolean analyzed;
  halide_dimension_t channels;
  halide_buffer_t thresholds[DT_IOP_DENOISE_PROFILE_BANDS];
  float limits[DT_IOP_DENOISE_PROFILE_BANDS][3];
} dt_iop_denoiseprofile_data_t;

static dt_noiseprofile_t _get_auto_profile(const dt_image_t *img,
                                           GList *profiles,
                                           char *name,
                                           const size_t namelen,
                                           gboolean *autodetected,
                                           const gboolean compensate_hilite_pres);

/* old legacy_params routine used up to v11
   this is now called into the legacy_params supporting incremental
   updates. It was too risky to rewrite the old legacy params support
   as it is a very tricky code.
*/
int legacy_params_to11(dt_iop_module_t *self,
                       const void *const old_params,
                       const int old_version,
                       void *new_params,
                       const int new_version)
{
  typedef struct dt_iop_denoiseprofile_params_v1_t
  {
    float radius;     // search radius
    float strength;   // noise level after equalization
    float a[3], b[3]; // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
  } dt_iop_denoiseprofile_params_v1_t;

  typedef struct dt_iop_denoiseprofile_params_v4_t
  {
    float radius;     // search radius
    float strength;   // noise level after equalization
    float a[3], b[3]; // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
    float x[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS];
    float y[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS]; // values to change wavelet force by frequency
  } dt_iop_denoiseprofile_params_v4_t;

  typedef struct dt_iop_denoiseprofile_params_v5_t
  {
    float radius;                      // patch size
    float nbhood;                      // search radius
    float strength;                    // noise level after equalization
    float a[3], b[3];                  // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
    float x[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS];
    float y[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS]; // values to change wavelet force by frequency
  } dt_iop_denoiseprofile_params_v5_t;

  typedef struct dt_iop_denoiseprofile_params_v6_t
  {
    float radius;                      // patch size
    float nbhood;                      // search radius
    float strength;                    // noise level after equalization
    float scattering;                  // spread the patch search zone without increasing number of patches
    float a[3], b[3];                  // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
    float x[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS];
    float y[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS]; // values to change wavelet force by frequency
  } dt_iop_denoiseprofile_params_v6_t;

  typedef struct dt_iop_denoiseprofile_params_v7_t
  {
    float radius;                      // patch size
    float nbhood;                      // search radius
    float strength;                    // noise level after equalization
    float scattering;                  // spread the patch search zone without increasing number of patches
    float central_pixel_weight;        // increase central pixel's weight in patch comparison
    float a[3], b[3];                  // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
    float x[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS];
    float y[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS]; // values to change wavelet force by frequency
    gboolean wb_adaptive_anscombe; // whether to adapt anscombe transform to wb coeffs
    // backward compatibility options
    gboolean fix_anscombe_and_nlmeans_norm;
  } dt_iop_denoiseprofile_params_v7_t;

  typedef struct dt_iop_denoiseprofile_params_v8_t
  {
    float radius;     // patch size
    float nbhood;     // search radius
    float strength;   // noise level after equalization
    float shadows;    // control the impact on shadows
    float bias;       // allows to reduce backtransform bias
    float scattering; // spread the patch search zone without increasing number of patches
    float central_pixel_weight; // increase central pixel's weight in patch comparison
    float overshooting; // adjusts the way parameters are autoset
    float a[3], b[3]; // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
    float x[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS];
    float y[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_V8_BANDS]; // values to change wavelet force by frequency
    gboolean wb_adaptive_anscombe; // whether to adapt anscombe transform to wb coeffs
    // backward compatibility options
    gboolean fix_anscombe_and_nlmeans_norm;
    gboolean use_new_vst;
  } dt_iop_denoiseprofile_params_v8_t;


  typedef struct dt_iop_denoiseprofile_params_v9_t
  {
    float radius;     // patch size
    float nbhood;     // search radius
    float strength;   // noise level after equalization
    float shadows;    // control the impact on shadows
    float bias;       // allows to reduce backtransform bias
    float scattering; // spread the patch search zone without increasing number of patches
    float central_pixel_weight; // increase central pixel's weight in patch comparison
    float overshooting; // adjusts the way parameters are autoset
    float a[3], b[3]; // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; // switch between nlmeans and wavelets
    float x[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_BANDS];
    float y[DT_DENOISE_PROFILE_NONE_V9][DT_IOP_DENOISE_PROFILE_BANDS]; // values to change wavelet force by frequency
    gboolean wb_adaptive_anscombe; // whether to adapt anscombe transform to wb coeffs
    // backward compatibility options
    gboolean fix_anscombe_and_nlmeans_norm;
    gboolean use_new_vst;
  } dt_iop_denoiseprofile_params_v9_t;

  typedef struct dt_iop_denoiseprofile_params_v10_t
  {
    float radius;     /* patch size
                         $MIN: 0.0 $MAX: 12.0 $DEFAULT: 1.0 $DESCRIPTION: "patch size" */
    float nbhood;     /* search radius
                         $MIN: 1.0 $MAX: 30.0 $DEFAULT: 7.0 $DESCRIPTION: "search radius" */
    float strength;   /* noise level after equalization
                         $MIN: 0.001 $MAX: 1000.0 $DEFAULT: 1.0 */
    float shadows;    /* control the impact on shadows
                         $MIN: 0.0 $MAX: 1.8 $DEFAULT: 1.0 $DESCRIPTION: "preserve shadows" */
    float bias;       /* allows to reduce backtransform bias
                         $MIN: -1000.0 $MAX: 100.0 $DEFAULT: 0.0 $DESCRIPTION: "bias correction" */
    float scattering; /* spread the patch search zone without increasing number of patches
                         $MIN: 0.0 $MAX: 20.0 $DEFAULT: 0.0 $DESCRIPTION: "scattering" */
    float central_pixel_weight; /* increase central pixel's weight in patch comparison
                                   $MIN: 0.0 $MAX: 10.0 $DEFAULT: 0.1 $DESCRIPTION: "central pixel weight" */
    float overshooting; /* adjusts the way parameters are autoset
                           $MIN: 0.001 $MAX: 1000.0 $DEFAULT: 1.0 $DESCRIPTION: "adjust autoset parameters" */
    float a[3], b[3]; // fit for poissonian-gaussian noise per color channel.
    dt_iop_denoiseprofile_mode_t mode; /* switch between nlmeans and wavelets
                                          $DEFAULT: MODE_NLMEANS */
    float x[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
    float y[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS]; /* values to change wavelet force by frequency
                                                                       $DEFAULT: 0.5 */
    gboolean wb_adaptive_anscombe; // $DEFAULT: TRUE $DESCRIPTION: "whitebalance-adaptive transform" whether to adapt anscombe transform to wb coeffs
    gboolean fix_anscombe_and_nlmeans_norm; // $DEFAULT: TRUE $DESCRIPTION: "fix various bugs in algorithm" backward compatibility options
    gboolean use_new_vst; // $DEFAULT: TRUE $DESCRIPTION: "upgrade profiled transform" backward compatibility options
    dt_iop_denoiseprofile_wavelet_mode_t wavelet_color_mode; /* switch between RGB and Y0U0V0 modes.
                                                                $DEFAULT: MODE_Y0U0V0 $DESCRIPTION: "color mode"*/
  } dt_iop_denoiseprofile_params_v10_t;

  if((old_version == 1 || old_version == 2 || old_version == 3) && new_version == 4)
  {
    const dt_iop_denoiseprofile_params_v1_t *o = old_params;
    dt_iop_denoiseprofile_params_v4_t *n = new_params;
    if(old_version == 1)
    {
      n->mode = MODE_NLMEANS;
    }
    else
    {
      n->mode = o->mode;
    }
    n->radius = o->radius;
    n->strength = o->strength;
    memcpy(n->a, o->a, sizeof(float) * 3);
    memcpy(n->b, o->b, sizeof(float) * 3);
    // init curves coordinates
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_V8_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        n->x[c][b] = b / (DT_IOP_DENOISE_PROFILE_V8_BANDS - 1.0f);
        n->y[c][b] = 0.5f;
      }
    }
    // autodetect current profile:
    if(!self->dev)
    {
      // we are probably handling a style or preset, do nothing for
      // them, we can't do anything to detect if autodetection was
      // used or not
      return 0;
    }
    dt_noiseprofile_t interpolated = _get_auto_profile(&self->dev->image_storage, NULL, NULL, 0, NULL, FALSE);
    // if the profile in old_version is an autodetected one (this
    // would mean a+b params match the interpolated one, AND the
    // profile is actually the first selected one - however we can
    // only detect the params, but most people did probably not set
    // the exact ISO on purpose instead of the "found match" - they
    // probably still want autodetection!)
    if(!memcmp(interpolated.a, o->a, sizeof(float) * 3)
       && !memcmp(interpolated.b, o->b, sizeof(float) * 3))
    {
      // set the param a[0] to -1.0 to signal the autodetection
      n->a[0] = -1.0f;
    }
    return 0;
  }
  else if(new_version == 5)
  {
    dt_iop_denoiseprofile_params_v4_t v4;
    if(old_version < 4)
    {
      // first update to v4
      if(legacy_params_to11(self, old_params, old_version, &v4, 4))
        return 1;
    }
    else
      memcpy(&v4, old_params, sizeof(v4)); // was v4 already

    dt_iop_denoiseprofile_params_v5_t *v5 = new_params;
    v5->radius = v4.radius;
    v5->strength = v4.strength;
    v5->mode = v4.mode;
    for(int k=0;k<3;k++)
    {
      v5->a[k] = v4.a[k];
      v5->b[k] = v4.b[k];
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_V8_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v5->x[c][b] = v4.x[c][b];
        v5->y[c][b] = v4.y[c][b];
      }
    }
    v5->nbhood = 7; // set to old hardcoded default
    return 0;
  }
  else if(new_version == 6)
  {
    dt_iop_denoiseprofile_params_v5_t v5;
    if(old_version < 5)
    {
      // first update to v5
      if(legacy_params_to11(self, old_params, old_version, &v5, 5)) return 1;
    }
    else
      memcpy(&v5, old_params, sizeof(v5)); // was v5 already

    dt_iop_denoiseprofile_params_v6_t *v6 = new_params;
    v6->radius = v5.radius;
    v6->strength = v5.strength;
    v6->mode = v5.mode;
    v6->nbhood = v5.nbhood;
    for(int k = 0; k < 3; k++)
    {
      v6->a[k] = v5.a[k];
      v6->b[k] = v5.b[k];
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_V8_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v6->x[c][b] = v5.x[c][b];
        v6->y[c][b] = v5.y[c][b];
      }
    }
    v6->scattering = 0.0; // no scattering
    return 0;
  }
  else if(new_version == 7)
  {
    dt_iop_denoiseprofile_params_v6_t v6;
    if(old_version < 6)
    {
      // first update to v6
      if(legacy_params_to11(self, old_params, old_version, &v6, 6)) return 1;
    }
    else
      memcpy(&v6, old_params, sizeof(v6)); // was v6 already
    dt_iop_denoiseprofile_params_v7_t *v7 = new_params;
    v7->radius = v6.radius;
    v7->strength = v6.strength;
    v7->mode = v6.mode;
    v7->nbhood = v6.nbhood;
    for(int k = 0; k < 3; k++)
    {
      v7->a[k] = v6.a[k];
      v7->b[k] = v6.b[k];
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_V8_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v7->x[c][b] = v6.x[c][b];
        v7->y[c][b] = v6.y[c][b];
      }
    }
    v7->scattering = v6.scattering;
    v7->central_pixel_weight = 0.0;
    v7->fix_anscombe_and_nlmeans_norm = FALSE; // don't fix anscombe
                                               // and norm to ensure
                                               // backward
                                               // compatibility
    v7->wb_adaptive_anscombe = TRUE;
    return 0;
  }
  else if(new_version == 8)
  {
    dt_iop_denoiseprofile_params_v7_t v7;
    if(old_version < 7)
    {
      // first update to v7
      if(legacy_params_to11(self, old_params, old_version, &v7, 7)) return 1;
    }
    else
      memcpy(&v7, old_params, sizeof(v7)); // was v7 already
    dt_iop_denoiseprofile_params_v8_t *v8 = new_params;
    v8->radius = v7.radius;
    v8->strength = v7.strength;
    v8->mode = v7.mode;
    v8->nbhood = v7.nbhood;
    for(int k = 0; k < 3; k++)
    {
      v8->a[k] = v7.a[k];
      v8->b[k] = v7.b[k];
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_V8_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v8->x[c][b] = v7.x[c][b];
        v8->y[c][b] = v7.y[c][b];
      }
    }
    v8->scattering = v7.scattering;
    v8->central_pixel_weight = v7.central_pixel_weight;
    v8->fix_anscombe_and_nlmeans_norm = v7.fix_anscombe_and_nlmeans_norm;
    v8->wb_adaptive_anscombe = v7.wb_adaptive_anscombe;
    v8->shadows = 1.0f;
    v8->bias = 0.0f;
    v8->use_new_vst = FALSE;
    v8->overshooting = 1.0f;
    return 0;
  }
  else if(new_version == 9)
  {
    dt_iop_denoiseprofile_params_v8_t v8;
    if(old_version < 8)
    {
      // first update to v8
      if(legacy_params_to11(self, old_params, old_version, &v8, 8)) return 1;
    }
    else
      memcpy(&v8, old_params, sizeof(v8)); // was v8 already
    // Must be the v9 layout, not the current one: v9's x[]/y[] have
    // DT_DENOISE_PROFILE_NONE_V9 rows rather than DT_DENOISE_PROFILE_NONE, so
    // writing through the current type would place y[] 56 bytes too far.
    dt_iop_denoiseprofile_params_v9_t *v9 = new_params;
    v9->radius = v8.radius;
    v9->strength = v8.strength;
    v9->mode = v8.mode;
    v9->nbhood = v8.nbhood;
    for(int k = 0; k < 3; k++)
    {
      v9->a[k] = v8.a[k];
      v9->b[k] = v8.b[k];
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v9->x[c][b] = b / (DT_IOP_DENOISE_PROFILE_BANDS - 1.0f);
        v9->y[c][b] = 0.0f;
      }
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_V8_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v9->y[c][b + DT_IOP_DENOISE_PROFILE_BANDS - DT_IOP_DENOISE_PROFILE_V8_BANDS] =
          v8.y[c][b];
      }
    }
    v9->scattering = v8.scattering;
    v9->central_pixel_weight = v8.central_pixel_weight;
    v9->fix_anscombe_and_nlmeans_norm = v8.fix_anscombe_and_nlmeans_norm;
    v9->wb_adaptive_anscombe = v8.wb_adaptive_anscombe;
    v9->shadows = v8.shadows;
    v9->bias = v8.bias;
    v9->use_new_vst = v8.use_new_vst;
    v9->overshooting = v8.overshooting;
    return 0;
  }
  else if(new_version == 10)
  {
    dt_iop_denoiseprofile_params_v9_t v9;
    if(old_version < 9)
    {
      // first update to v9
      if(legacy_params_to11(self, old_params, old_version, &v9, 9)) return 1;
    }
    else
      memcpy(&v9, old_params, sizeof(v9)); // was v9 already
    dt_iop_denoiseprofile_params_v10_t *v10 = new_params;

    // Start with a clean default. default_params is the current (v12) layout,
    // of which v10 is a prefix, so take only what this version has room for:
    // new_params is a v11-sized allocation (see legacy_params below), and
    // assigning a whole v12 through it would run off the end.
    memcpy(v10, self->default_params, sizeof(*v10));

    v10->radius = v9.radius;
    v10->strength = v9.strength;
    v10->mode = v9.mode;
    v10->nbhood = v9.nbhood;
    for(int k = 0; k < 3; k++)
    {
      v10->a[k] = v9.a[k];
      v10->b[k] = v9.b[k];
    }
    for(int b = 0; b < DT_IOP_DENOISE_PROFILE_BANDS; b++)
    {
      for(int c = 0; c < DT_DENOISE_PROFILE_NONE_V9; c++)
      {
        v10->x[c][b] = v9.x[c][b];
        v10->y[c][b] = v9.y[c][b];
      }
      for(int c = DT_DENOISE_PROFILE_NONE_V9; c < DT_DENOISE_PROFILE_NONE; c++)
      {
        v10->x[c][b] = b / (DT_IOP_DENOISE_PROFILE_BANDS - 1.0f);
        v10->y[c][b] = 0.5f;
      }
    }
    v10->scattering = v9.scattering;
    v10->central_pixel_weight = v9.central_pixel_weight;
    v10->fix_anscombe_and_nlmeans_norm = v9.fix_anscombe_and_nlmeans_norm;
    v10->wb_adaptive_anscombe = v9.wb_adaptive_anscombe;
    v10->shadows = v9.shadows;
    v10->bias = v9.bias;
    v10->use_new_vst = v9.use_new_vst;
    v10->overshooting = v9.overshooting;
    v10->wavelet_color_mode = MODE_RGB;
    return 0;
  }
  else if(new_version == 11)
  {
    // v11 and v10 are the same, just need to update strength when needed.
    // Deliberately the v10 type: the current struct is v12, four bytes longer
    // (compensate_hilite_pres), and new_params is only v11-sized.
    dt_iop_denoiseprofile_params_v10_t *v11 = new_params;
    if(old_version < 10)
    {
      if(legacy_params_to11(self, old_params, old_version, v11, 10)) return 1;
    }
    else
      memcpy(v11, old_params, sizeof(*v11)); // was v10 already

    if((v11->mode == MODE_WAVELETS
        || v11->mode == MODE_WAVELETS_AUTO)
       && v11->wavelet_color_mode == MODE_Y0U0V0)
    {
      // in Y0U0V0, in v11, we always increase strength in the algorithm, so that
      // the amount of smoothing is closer to what we get with the other modes.
      const float compensate_strength = 2.5f;
      v11->strength /= compensate_strength;
    }
    return 0;
  }
  return 1;
}

int legacy_params(dt_iop_module_t *self,
                  const void *const old_params,
                  const int old_version,
                  void **new_params,
                  int32_t *new_params_size,
                  int *new_version)
{
  typedef struct dt_iop_denoiseprofile_params_v11_t
  {
    float radius;
    float nbhood;
    float strength;
    float shadows;
    float bias;
    float scattering;
    float central_pixel_weight;
    float overshooting;
    float a[3], b[3];
    dt_iop_denoiseprofile_mode_t mode;
    float x[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
    float y[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
    gboolean wb_adaptive_anscombe;
    gboolean fix_anscombe_and_nlmeans_norm;
    gboolean use_new_vst;
    dt_iop_denoiseprofile_wavelet_mode_t wavelet_color_mode;
  } dt_iop_denoiseprofile_params_v11_t;

  typedef struct dt_iop_denoiseprofile_params_v12_t
  {
    float radius;
    float nbhood;
    float strength;
    float shadows;
    float bias;
    float scattering;
    float central_pixel_weight;
    float overshooting;
    float a[3], b[3];
    dt_iop_denoiseprofile_mode_t mode;
    float x[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
    float y[DT_DENOISE_PROFILE_NONE][DT_IOP_DENOISE_PROFILE_BANDS];
    gboolean wb_adaptive_anscombe;
    gboolean fix_anscombe_and_nlmeans_norm;
    gboolean use_new_vst;
    dt_iop_denoiseprofile_wavelet_mode_t wavelet_color_mode;
    gboolean compensate_hilite_pres;
  } dt_iop_denoiseprofile_params_v12_t;

  if(old_version < 11)
  {
    *new_params = (dt_iop_denoiseprofile_params_v11_t *)
      malloc(sizeof(dt_iop_denoiseprofile_params_v11_t));

    const int ret = legacy_params_to11(self,
                                       old_params,
                                       old_version,
                                       *new_params,
                                       11);

    *new_params_size = sizeof(dt_iop_denoiseprofile_params_v11_t);
    *new_version = 11;
    return ret;
  }
  if(old_version == 11)
  {
    const dt_iop_denoiseprofile_params_v11_t *o = (dt_iop_denoiseprofile_params_v11_t *)old_params;
    dt_iop_denoiseprofile_params_v12_t *n = malloc(sizeof(dt_iop_denoiseprofile_params_v12_t));

    // layout is the same except for the addition of a new field
    memset(n, 0, sizeof(dt_iop_denoiseprofile_params_v12_t));
    memcpy(n, o, sizeof(dt_iop_denoiseprofile_params_v11_t));
    n->compensate_hilite_pres = FALSE;

    *new_params = n;
    *new_params_size = sizeof(dt_iop_denoiseprofile_params_v12_t);
    *new_version = 12;
    return 0;
  }

  return 1;
}


void init_presets(dt_iop_module_so_t *self)
{
  dt_iop_denoiseprofile_params_t p;
  memset(&p, 0, sizeof(p));

  // set some default values
  p.radius = 1.0;
  p.nbhood = 7.0;

  // then the wavelet ones
  p.mode = MODE_WAVELETS;
  p.wavelet_color_mode = MODE_Y0U0V0;
  p.strength = 1.2f;
  p.use_new_vst = TRUE;
  // disable variance stabilization transform to avoid any bias
  // (wavelets perform well even without the VST):
  p.shadows = 0.0f;
  p.bias = 0.0f;
  // this influences as well the way Y0U0V0 is computed:
  p.wb_adaptive_anscombe = TRUE;
  p.a[0] = -1.0f; // autodetect profile
  p.central_pixel_weight = 0.1f;
  p.overshooting = 1.0f;
  p.compensate_hilite_pres = FALSE;
  p.fix_anscombe_and_nlmeans_norm = TRUE;
  for(int b = 0; b < DT_IOP_DENOISE_PROFILE_BANDS; b++)
  {
    for(int c = 0; c < DT_DENOISE_PROFILE_NONE; c++)
    {
      p.x[c][b] = b / (DT_IOP_DENOISE_PROFILE_BANDS - 1.0f);
      p.y[c][b] = 0.5f;
    }
    p.x[DT_DENOISE_PROFILE_Y0][b] = b / (DT_IOP_DENOISE_PROFILE_BANDS - 1.0f);
    p.y[DT_DENOISE_PROFILE_Y0][b] = 0.0f;
  }
  dt_gui_presets_add_generic(_("wavelets: chroma only"), self->op, 12, &p,
                             sizeof(p), TRUE, DEVELOP_BLEND_CS_RGB_SCENE);
}

const char *name()
{
  return _("denoise (profiled)");
}

const char **description(dt_iop_module_t *self)
{
  return dt_iop_set_description(self,
                                _("denoise using noise statistics profiled on sensors"),
                                _("corrective"),
                                _("linear, RGB, scene-referred"),
                                _("linear, RGB"),
                                _("linear, RGB, scene-referred"));
}

int default_group()
{
  return IOP_GROUP_CORRECT | IOP_GROUP_TECHNICAL;
}

int flags()
{
  return IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING;
}

dt_iop_colorspace_type_t default_colorspace(dt_iop_module_t *self,
                                            dt_dev_pixelpipe_t *pipe,
                                            dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

static void compute_wb_factors(dt_aligned_pixel_t wb,
                               const dt_iop_denoiseprofile_data_t *const d,
                               const dt_dev_pixelpipe_iop_t *const piece,
                               const dt_aligned_pixel_t weights)
{
  const float *const coeffs = piece->dsc_in.temperature.coeffs;
  const float wb_mean = mean3f(coeffs);
  // we init wb by the mean of the coeffs, which corresponds to the mean
  // amplification that is done in addition to the "ISO" related amplification
  wb[0] = wb[1] = wb[2] = wb[3] = wb_mean;

  if(d->fix_anscombe_and_nlmeans_norm)
  {
    if(wb_mean != 0.0f && d->wb_adaptive_anscombe)
    {
      for(int i = 0; i < 3; i++) wb[i] = coeffs[i];
    }
    else if(wb_mean == 0.0f)
    {
      // temperature coeffs are equal to 0 if we open a JPG image.
      // in this case consider them equal to 1.
      for_each_channel(i)
        wb[i] = 1.0f;
    }
    // else, wb_adaptive_anscombe is false and our wb array is
    // filled with the wb_mean
  }
  else
  {
    for_each_channel(i)
      wb[i] = weights[i] * piece->dsc_in.processed_maximum[i];
  }
  return;
}

static gboolean invert_matrix(const dt_colormatrix_t in,
                              dt_colormatrix_t out)
{
  // use same notation as:
  // https://en.wikipedia.org/wiki/Invertible_matrix#Inversion_of_3_%C3%97_3_matrices
  const float biga = in[1][1] * in[2][2] - in[1][2] * in[2][1];
  const float bigb = -in[1][0] * in[2][2] + in[1][2] * in[2][0];
  const float bigc = in[1][0] * in[2][1] - in[1][1] * in[2][0];
  const float bigd = -in[0][1] * in[2][2] + in[0][2] * in[2][1];
  const float bige = in[0][0] * in[2][2] - in[0][2] * in[2][0];
  const float bigf = -in[0][0] * in[2][1] + in[0][1] * in[2][0];
  const float bigg = in[0][1] * in[1][2] - in[0][2] * in[1][1];
  const float bigh = -in[0][0] * in[1][2] + in[0][2] * in[1][0];
  const float bigi = in[0][0] * in[1][1] - in[0][1] * in[1][0];

  const float det = in[0][0] * biga + in[0][1] * bigb + in[0][2] * bigc;
  if(det == 0.0f)
  {
    return FALSE;
  }

  out[0][0] = 1.0f / det * biga;
  out[0][1] = 1.0f / det * bigd;
  out[0][2] = 1.0f / det * bigg;
  out[0][3] = 0.0f;
  out[1][0] = 1.0f / det * bigb;
  out[1][1] = 1.0f / det * bige;
  out[1][2] = 1.0f / det * bigh;
  out[1][3] = 0.0f;
  out[2][0] = 1.0f / det * bigc;
  out[2][1] = 1.0f / det * bigf;
  out[2][2] = 1.0f / det * bigi;
  out[2][3] = 0.0f;
  return TRUE;
}

// create the white balance adaptative conversion matrices
// supposes toY0U0V0 already contains the "normal" conversion matrix
static void set_up_conversion_matrices(dt_colormatrix_t toY0U0V0,
                                       dt_colormatrix_t toRGB,
                                       const dt_aligned_pixel_t wb)
{
  // for an explanation of the spirit of the choice of the coefficients of the
  // Y0U0V0 conversion matrix, see part 12.3.3 page 190 of
  // "From Theory to Practice, a Tour of Image Denoising"
  // https://hal.archives-ouvertes.fr/tel-01114299
  // we adapt a bit the coefficients, in a way that follows the same spirit.

  float sum_invwb = 1.0f/wb[0] + 1.0f/wb[1] + 1.0f/wb[2];
  // we change the coefs to Y0, but keeping the goal of making SNR higher:
  // these were all equal to 1/3 to get the Y0 the least noisy possible, assuming
  // that all channels have equal noise variance.
  // as white balance influences noise variance, we do a weighted mean depending
  // on white balance. Note that it is equivalent to keeping the 1/3 coefficients
  // if we divide by the white balance coefficients beforehand.
  // we then normalize the line so that variance becomes equal to 1:
  // var(Y0) = 1/9 * (var(R) + var(G) + var(B)) = 1/3
  // var(sqrt(3)Y0) = 1
  sum_invwb *= sqrtf(3);
  toY0U0V0[0][0] = sum_invwb / wb[0];
  toY0U0V0[0][1] = sum_invwb / wb[1];
  toY0U0V0[0][2] = sum_invwb / wb[2];
  toY0U0V0[0][3] = 0.0f;
  // we also normalize the other line in a way that should give a variance of 1
  // if var(B/wb[B]) == 1, then var(B) = wb[B]^2
  // note that we don't change the coefs of U0 and V0 depending on white balance,
  // apart of the normalization: these coefficients do differences of RGB channels
  // to try to reduce or cancel the signal. If we change these depending on white
  // balance, we will not reduce/cancel the signal anymore.
  const float stddevU0 = sqrtf(0.5f * 0.5f * wb[0] * wb[0]
                               + 0.5f * 0.5f * wb[2] * wb[2]);
  const float stddevV0 = sqrtf(0.25f * 0.25f * wb[0] * wb[0]
                               + 0.5f * 0.5f * wb[1] * wb[1]
                               + 0.25f * 0.25f * wb[2] * wb[2]);
  toY0U0V0[1][0] /= stddevU0;
  toY0U0V0[1][1] /= stddevU0;
  toY0U0V0[1][2] /= stddevU0;
  toY0U0V0[1][3] = 0.0f;
  toY0U0V0[2][0] /= stddevV0;
  toY0U0V0[2][1] /= stddevV0;
  toY0U0V0[2][2] /= stddevV0;
  toY0U0V0[2][3] = 0.0f;
  const gboolean is_invertible = invert_matrix(toY0U0V0, toRGB);
  if(!is_invertible)
  {
    // use standard form if whitebalance adapted matrix is not invertible
    float stddevY0 = sqrtf(1.0f / 9.0f * (wb[0] * wb[0] + wb[1] * wb[1] + wb[2] * wb[2]));
    toY0U0V0[0][0] = 1.0f / (3.0f * stddevY0);
    toY0U0V0[0][1] = 1.0f / (3.0f * stddevY0);
    toY0U0V0[0][2] = 1.0f / (3.0f * stddevY0);
    toY0U0V0[0][3] = 0.0f;
    invert_matrix(toY0U0V0, toRGB);
  }
}

static float nlmeans_norm(const int P,
                          const dt_iop_denoiseprofile_data_t *const d)
{
  // Each patch has a width of 2P+1 and a height of 2P+1
  // thus, divide by (2P+1)^2.
  // The 0.045 was derived from the old formula, to keep the
  // norm identical when P=1, as the norm for P=1 seemed
  // to work quite well: 0.045 = 0.015 * (2 * P + 1) with P=1.
  float norm = .045f / ((2 * P + 1) * (2 * P + 1));
  if(!d->fix_anscombe_and_nlmeans_norm)
  {
    // use old formula
    norm = .015f / (2 * P + 1);
  }
  return norm;
}

// adjust the user-specified scattering factor and search radius to
// account for the type of pixelpipe
static float nlmeans_scattering(int *nbhood,
                                const dt_iop_denoiseprofile_data_t *const d,
                                const dt_dev_pixelpipe_iop_t *const piece,
                                const float scale)
{
  int K = *nbhood;
  float scattering = d->scattering;

  const int maxk = (K * K * K + 7.0 * K * sqrt(K)) * scattering / 6.0 + K;
  if(dt_pipe_is_fast(piece->pipe) || dt_pipe_is_preview(piece->pipe) || dt_pipe_is_thumb(piece->pipe))
  {
    // much faster but inaccurate for previews
    K = MIN(3, K);
    scattering = (maxk - K) * 6.0 / (K * K * K + 7.0 * K * sqrt(K));
  }
  else if(dt_pipe_is_canvas(piece->pipe) && !piece->pipe->view.late_scaling)
  {
    // faster but slightly more inaccurate
    K = MAX(MIN(4, K), K * scale);
    scattering = (maxk - K) * 6.0 / (K * K * K + 7.0 * K * sqrt(K));
  }
  *nbhood = K;
  return scattering;
}

static gboolean _wavelets(const dt_iop_denoiseprofile_data_t *d)
{
  return d->mode == MODE_WAVELETS || d->mode == MODE_WAVELETS_AUTO;
}

static float _nlmeans_scale(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  return fminf(fminf(scale, 2.f) / fmaxf(piece->iscale, 1.f), 1.f);
}

static dt_nlmeans_param_t _nlmeans_params(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  const dt_iop_denoiseprofile_data_t *const d = piece->data;
  const int patch = ceilf(d->radius * scale);
  int search = d->nbhood;
  const float scattering = nlmeans_scattering(&search, d, piece, scale);
  static const float norm[] = { 1.f, 1.f };
  return (dt_nlmeans_param_t){
    .scattering = scattering, .scale = scale, .luma = 1.f, .chroma = 1.f,
    .center_weight = d->central_pixel_weight * scale, .sharpness = nlmeans_norm(patch, d),
    .patch_radius = patch, .search_radius = search, .norm = norm
  };
}

void modify_roi_in(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                   const dt_iop_roi_t *roi_out, dt_iop_roi_t *roi_in)
{
  const dt_iop_denoiseprofile_data_t *const d = piece->data;
  *roi_in = *roi_out;
  if(d->mode == MODE_NLMEANS || d->mode == MODE_NLMEANS_AUTO)
  {
    const dt_nlmeans_param_t params = _nlmeans_params(piece, _nlmeans_scale(piece, roi_out->scale));
    *roi_in = dt_iop_window_input(piece, roi_out, nlmeans_border(&params));
  }
}

void tiling_callback(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                     const dt_iop_roi_t *roi_in, const dt_iop_roi_t *roi_out,
                     dt_develop_tiling_t *tiling)
{
  default_tiling_callback(self, piece, roi_in, roi_out, tiling);
  const dt_iop_denoiseprofile_data_t *const d = piece->data;
  if(d->mode == MODE_VARIANCE)
    tiling->factor += piece->plan.readout ? 1.f : 0.f;
  else
    tiling->factor += (_wavelets(d) ? 2.f : 1.f)
                      + ((float)roi_out->width * roi_out->height) / ((float)roi_in->width * roi_in->height);
}

typedef struct dt_denoiseprofile_transform_t
{
  dt_colormatrix_t forward, inverse;
  dt_aligned_pixel_t white, power, gain, bias;
  float offset;
  gboolean legacy;
} dt_denoiseprofile_transform_t;

static void _transform(const dt_dev_pixelpipe_iop_t *piece, const float scale,
                       dt_denoiseprofile_transform_t *t)
{
  const dt_iop_denoiseprofile_data_t *const d = piece->data;
  const gboolean wavelets = _wavelets(d);
  const gboolean yuv = wavelets && d->wavelet_color_mode == MODE_Y0U0V0;
  const float strength = d->strength * scale * (yuv ? 2.5f : 1.f);
  const dt_aligned_pixel_t weights = { wavelets ? 2.f : 1.f, 1.f, wavelets ? 2.f : 1.f };
  dt_aligned_pixel_t wb;
  compute_wb_factors(wb, d, piece, weights);

  *t = (dt_denoiseprofile_transform_t){
    .forward = { { 1 }, { 0, 1 }, { 0, 0, 1 } },
    .inverse = { { 1 }, { 0, 1 }, { 0, 0, 1 } },
    .legacy = !d->use_new_vst && d->mode != MODE_VARIANCE
  };
  if(t->legacy)
  {
    t->offset = sqf(d->noise.b / d->noise.a) + 3.f / 8.f;
    for_three_channels(c)
    {
      t->white[c] = d->noise.a * wb[c] * strength;
      t->power[c] = .5f;
      t->gain[c] = 2.f;
    }
    return;
  }

  // for Var(X) = a (E[X] + b)^p the stabilizing derivative is 1 / sqrt(Var(X))
  const float fulcrum = DT_IOP_DENOISE_PROFILE_P_FULCRUM;
  const float a = d->noise.a * (fulcrum / powf(fulcrum, d->shadows));
  const float bias = d->bias - .5f * logf(scale);
  t->offset = d->noise.b;
  for_three_channels(c)
  {
    const float p = fmaxf(d->shadows + .1f * logf(scale / wb[c]), 0.f);
    t->power[c] = 1.f - .5f * p;
    t->gain[c] = 1.f / (sqrtf(a) * t->power[c]);
    t->white[c] = yuv ? 1.f : wb[c] * strength;
    t->bias[c] = yuv ? bias * wb[c] * strength : bias;
  }

  if(yuv)
  {
    dt_colormatrix_t forward = { { 0 }, { .5f, 0.f, -.5f }, { .25f, -.5f, .25f } };
    dt_colormatrix_t inverse = { { 0 } };
    set_up_conversion_matrices(forward, inverse, wb);
    for(int i = 0; i < 3; i++)
      for(int j = 0; j < 3; j++)
      {
        t->forward[i][j] = forward[j][i] / strength;
        t->inverse[i][j] = inverse[j][i] * strength;
      }
  }
}

static int _precondition(const dt_halide_call_t *call, const dt_denoiseprofile_transform_t *t,
                         halide_buffer_t *output)
{
  return call->backend->denoiseprofile_vst(call->input, t->white[0], t->white[1], t->white[2],
                                           t->power[0], t->power[1], t->power[2],
                                           t->gain[0], t->gain[1], t->gain[2],
                                           t->offset, DT_HALIDE_MATRIX(t->forward), output);
}

static int _measure_variance(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_denoiseprofile_transform_t t;
  _transform(piece, 1.f, &t);
  dt_halide_buffer_t *const signal = dt_halide_alloc(call->backend, &piece->processed_roi_in);
  if(!signal) return halide_error_code_out_of_memory;

  float rgb[3];
  halide_dimension_t dim = { 0, 3, 1, 0 };
  halide_buffer_t variance = { .host = (uint8_t *)rgb, .type = { .code = halide_type_float, .bits = 32 },
                               .dimensions = 1, .dim = &dim };
  int err = _precondition(call, &t, &signal->buffer);
  if(!err) err = call->backend->denoiseprofile_variance(&signal->buffer, &variance);
  err = dt_halide_readback(err, &variance);
  if(!err) dt_dev_pixelpipe_record_result(piece, rgb, sizeof(rgb));
  dt_halide_free(signal);
  return err;
}

static int _scales(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  // limit the largest filter to 20% of the input dimension
  const float dimension = MAX(piece->buf_in.width, piece->buf_in.height) * piece->iscale;
  const float support = fminf(2 * (1 << DT_IOP_DENOISE_PROFILE_BANDS) + 1, dimension * .2f);
  if(support <= 3.f) return 0;
  const float limit = dt_log2f((support - 1.f) * .5f);
  int count = 0;
  for(; count < DT_IOP_DENOISE_PROFILE_BANDS; count++)
  {
    const float size = (2 * (2 << count) + 1) / scale;
    if(dt_log2f((size - 1.f) * .5f) - .5f > limit) break;
  }
  return count;
}

static void _release_thresholds(dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_denoiseprofile_data_t *const d = piece->data;
  for(int s = 0; s < DT_IOP_DENOISE_PROFILE_BANDS; s++)
    halide_device_free(NULL, &d->thresholds[s]);
  d->analyzed = FALSE;
}

static void _resolve_thresholds(dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input)
{
  dt_iop_denoiseprofile_data_t *const d = piece->data;
  const dt_hash_t key = dt_dev_pixelpipe_piece_hash(piece, &piece->processed_roi_in, FALSE);
  if(piece->analysis_hash != key) d->analyzed = FALSE;
  piece->analysis_hash = key;
}

static int _process_wavelets(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                             const dt_iop_roi_t *roi, const int scales,
                             halide_buffer_t *signal, halide_buffer_t *filtered)
{
  dt_iop_denoiseprofile_data_t *const d = piece->data;
  dt_halide_buffer_t *const temporary = dt_halide_alloc(call->backend, roi);
  if(!temporary) return halide_error_code_out_of_memory;
  halide_buffer_t *const low[] = { signal, &temporary->buffer };
  // work backward from the final destination so the inverse transform has a separate input
  halide_buffer_t *const images[] = { call->output, filtered };
  halide_buffer_t *current = signal;
  int err = 0;
  for(int s = 0; s < scales; s++)
  {
    if(dt_dev_piece_shutdown(piece, TRUE))
    {
      err = halide_error_code_generic_error;
      break;
    }

    // the spline transforms unit variance by the squared norm of its taps
    const float variance = powf(70.f / 256.f, s);
    halide_buffer_t *const next = images[(scales - s) % 2];
    halide_buffer_t *const fine = low[s % 2], *const coarse = low[(s + 1) % 2];
    halide_buffer_t *const threshold = &d->thresholds[s];
    err = call->backend->denoiseprofile_wavelet(fine, 1 << s, variance, coarse);
    if(err) break;
    if(!d->analyzed)
    {
      const int band = scales - 1 - s;
      const gboolean rgb = d->wavelet_color_mode == MODE_RGB;
      const float all = rgb ? 4.f * sqf(d->force[DT_DENOISE_PROFILE_ALL][band]) : 1.f;
      float force[3];
      for(int c = 0; c < 3; c++)
      {
        const int channel = rgb ? DT_DENOISE_PROFILE_R + c
                          : c == 0 ? DT_DENOISE_PROFILE_Y0 : DT_DENOISE_PROFILE_U0V0;
        force[c] = 8.f * all * 4.f * sqf(d->force[channel][band]);
      }
      err = call->backend->denoiseprofile_threshold(fine, coarse, variance,
                                                    force[0], force[1], force[2], threshold);
      if(err) break;
    }
    err = call->backend->denoiseprofile_shrink(fine, coarse, current, threshold, next);
    if(err) break;
    current = next;
  }
  dt_halide_free(temporary);
  d->analyzed = !err && !piece->pipe->nocache;
  return err;
}

int process_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call)
{
  dt_iop_denoiseprofile_data_t *const d = piece->data;
  const dt_halide_backend_t *const backend = call->backend;
  if(d->mode == MODE_VARIANCE) return backend->copy_window(call->input, 0, 0, call->output);

  const halide_dimension_t *const in = call->input->dim;
  const halide_dimension_t *const out = call->output->dim;
  const float zoom = piece->processed_roi_in.scale;
  const dt_iop_roi_t input = { in[0].min, in[1].min, in[0].extent, in[1].extent, zoom };
  const dt_iop_roi_t output = { out[0].min, out[1].min, out[0].extent, out[1].extent, zoom };
  const gboolean wavelets = _wavelets(d);
  const float scale = wavelets ? fminf(zoom / piece->iscale, 1.f) : _nlmeans_scale(piece, zoom);
  const int scales = wavelets ? _scales(piece, scale) : 0;
  if(wavelets && (!scales || MIN(input.width, input.height) < (1 << scales)))
    return backend->copy_window(call->input, 0, 0, call->output);

  // a band threshold describes the entire input. Once known, only the
  // five-tap spline neighborhoods of the requested samples are needed
  if(piece->pipe->nocache) d->analyzed = FALSE;
  const dt_iop_roi_t work = wavelets && d->analyzed
    ? dt_iop_window_input(piece, &output, 2 * ((1 << scales) - 1)) : input;
  dt_denoiseprofile_transform_t t;
  _transform(piece, scale, &t);
  dt_halide_buffer_t *const signal = dt_halide_alloc(backend, &work);
  dt_halide_buffer_t *const filtered = dt_halide_alloc(backend, &output);
  int err = halide_error_code_out_of_memory;
  if(!signal || !filtered) goto cleanup;
  err = _precondition(call, &t, &signal->buffer);
  if(err) goto cleanup;
  if(wavelets)
    err = _process_wavelets(piece, call, &work, scales, &signal->buffer, &filtered->buffer);
  else
  {
    const dt_nlmeans_param_t params = _nlmeans_params(piece, scale);
    const dt_halide_call_t denoise = { backend, &signal->buffer, &filtered->buffer,
                                        .arguments = call->arguments };
    err = dt_nlmeans_halide(&denoise, &params);
  }
  if(!err)
    err = backend->denoiseprofile_inverse(&filtered->buffer, t.white[0], t.white[1], t.white[2],
                                          t.power[0], t.power[1], t.power[2], t.gain[0], t.gain[1], t.gain[2],
                                          t.offset, DT_HALIDE_MATRIX(t.inverse), t.bias[0], t.bias[1], t.bias[2],
                                          t.legacy, call->output);
cleanup:
  dt_halide_free(signal);
  dt_halide_free(filtered);
  return err;
}

static inline unsigned infer_radius_from_profile(const float a)
{
  return MIN((unsigned)(1.0f + a * 15000.0f + a * a * 300000.0f), 8);
}

static inline float infer_scattering_from_profile(const float a)
{
  return MIN(3000.0f * a, 1.0f);
}

static inline float infer_shadows_from_profile(const float a)
{
  return MIN(MAX(0.1f - 0.1 * logf(a), 0.7f), 1.8f);
}

static inline float infer_bias_from_profile(const float a)
{
  return -MAX(5 + 0.5 * logf(a), 0.0);
}

void init(dt_iop_module_t *self)
{
  dt_iop_default_init(self);

  dt_iop_denoiseprofile_params_t *d = self->default_params;

  for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
  {
    for(int ch = 0; ch < DT_DENOISE_PROFILE_NONE; ch++)
    {
      d->x[ch][k] = k / (DT_IOP_DENOISE_PROFILE_BANDS - 1.f);
    }
  }
}

static int _get_iso_highlight_preservation_shift(const dt_image_t *img)
{
  const float hilight_pres = img->exif_highlight_preservation;
  // Only compensate whole EV steps, as non-whole steps are (based on
  // experience and discussion in #19624) handled by different means in the
  // camera.
  const int shift = floorf(hilight_pres);
  if(shift <= 0)
  {
    return 0;
  }
  return shift;
}

/** this will be called to init new defaults if a new image is loaded
 * from film strip mode. */
void reload_defaults(dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  dt_iop_denoiseprofile_params_t *d = self->default_params;

  d->radius = 1.0f;
  d->nbhood = 7.0f;
  d->strength = 1.0f;
  d->shadows = 1.0f;
  d->bias = 0.0f;
  d->scattering = 0.0f;
  d->central_pixel_weight = 0.1f;
  d->overshooting = 1.0f;
  d->mode = MODE_WAVELETS;
  d->wb_adaptive_anscombe = TRUE;
  d->fix_anscombe_and_nlmeans_norm = TRUE;
  d->use_new_vst = TRUE;
  d->wavelet_color_mode = MODE_Y0U0V0;

  const int iso_shift = _get_iso_highlight_preservation_shift(&self->dev->image_storage);
  d->compensate_hilite_pres = iso_shift > 0;

  GList *profiles = dt_noiseprofile_get_matching(&self->dev->image_storage);
  char name[512];
  gboolean autodetected = FALSE;
  dt_noiseprofile_t interpolated = _get_auto_profile(&self->dev->image_storage, profiles, name,
                                                    sizeof(name), &autodetected, d->compensate_hilite_pres);
  if(autodetected)
  {
    // signal later autodetection in commit_params.
    interpolated.a[0] = -1.0f;
  }

  const float a = interpolated.a[1];

  d->radius = infer_radius_from_profile(a);
  d->scattering = infer_scattering_from_profile(a);
  d->shadows = infer_shadows_from_profile(a);
  d->bias = infer_bias_from_profile(a);

  for(int k = 0; k < 3; k++)
  {
    d->a[k] = interpolated.a[k];
    d->b[k] = interpolated.b[k];
  }

  if(g)
  {
    dt_bauhaus_combobox_clear(g->profile);

    // get matching profiles:
    if(g->profiles)
      g_list_free_full(g->profiles, dt_noiseprofile_free);

    // the automatic entry may be the DNG profile; keep the generic one selectable
    if(self->dev->image_storage.has_dng_noise_profile)
    {
      dt_noiseprofile_t *generic = malloc(sizeof(dt_noiseprofile_t));
      *generic = dt_noiseprofile_generic;
      generic->name = g_strdup(_(dt_noiseprofile_generic.name));
      generic->maker = g_strdup(dt_noiseprofile_generic.maker);
      generic->model = g_strdup(dt_noiseprofile_generic.model);
      profiles = g_list_append(profiles, generic);
    }
    g->profiles = profiles;
    g->interpolated = interpolated;

    dt_bauhaus_combobox_add(g->profile, name);
    for(GList *iter = g->profiles; iter; iter = g_list_next(iter))
    {
      dt_noiseprofile_t *profile = iter->data;
      dt_bauhaus_combobox_add(g->profile, profile->name);
    }
    dt_bauhaus_combobox_set(g->profile, 0);

    // depends on the image, unlike the other bool defaults set above
    dt_bauhaus_toggle_set_default(g->compensate_hilite_pres,
                                  d->compensate_hilite_pres);

    gui_update(self);
  }
  else
    g_list_free_full(profiles, dt_noiseprofile_free);
}

static dt_noiseprofile_t _get_auto_profile(const dt_image_t *img,
                                           GList *profiles,
                                           char *name,
                                           const size_t namelen,
                                           gboolean *autodetected,
                                           const gboolean compensate_hilite_pres)
{
  gboolean profiles_allocated = FALSE;
  if(profiles == NULL)
  {
    profiles = dt_noiseprofile_get_matching(img);
    profiles_allocated = TRUE;
  }
  dt_noiseprofile_t interpolated = dt_noiseprofile_generic; // default to generic poissonian

  if(autodetected != NULL)
  {
    *autodetected = FALSE;
  }
  if(name != NULL)
  {
    g_strlcpy(name, _(interpolated.name), namelen);
  }

  const int exif_iso = img->exif_iso;
  int iso = exif_iso;
  int shift = 0;
  if(compensate_hilite_pres)
  {
    shift = _get_iso_highlight_preservation_shift(img);
    iso >>= shift;
  }
  dt_noiseprofile_t *last = NULL;
  gboolean found = FALSE;
  for(GList *iter = profiles; iter; iter = g_list_next(iter))
  {
    dt_noiseprofile_t *current = iter->data;
    if(current->iso == iso)
    {
      interpolated = *current;
      found = TRUE;
      if(autodetected != NULL)
      {
        *autodetected = TRUE;
      }
      if(name != NULL)
      {
        if(iso != exif_iso)
        {
          snprintf(name, namelen, _("found ISO %d (ISO %d %+d EV)"), iso, exif_iso, -shift);
        }
        else
        {
          snprintf(name, namelen, _("found ISO %d"), iso);
        }
      }
      break;
    }
    if(last && last->iso < iso && current->iso > iso)
    {
      interpolated.iso = iso;
      dt_noiseprofile_interpolate(last, current, &interpolated);
      found = TRUE;
      if(autodetected != NULL)
      {
        *autodetected = TRUE;
      }
      if(name != NULL)
      {
        if(iso != exif_iso)
        {
          snprintf(name, namelen, _("interpolated ISO %d (ISO %d %+d EV)"), iso, exif_iso, -shift);
        }
        else
        {
          snprintf(name, namelen, _("interpolated ISO %d"), iso);
        }
      }
      break;
    }
    last = current;
  }

  // without a measured profile for this ISO use the one the DNG carries
  if(!found && img->has_dng_noise_profile)
  {
    interpolated.iso = exif_iso;
    for(int c = 0; c < 3; c++)
    {
      interpolated.a[c] = img->dng_noise_a[c];
      interpolated.b[c] = img->dng_noise_b[c];
    }
    if(autodetected != NULL)
      *autodetected = TRUE;
    if(name != NULL)
      g_strlcpy(name, _("DNG noise profile"), namelen);
  }

  if(profiles_allocated)
  {
    g_list_free_full(profiles, dt_noiseprofile_free);
  }
  return interpolated;
}

/** commit is the synch point between core and gui, so it copies
 * params to pipe data. */
void commit_params(dt_iop_module_t *self,
                   dt_iop_params_t *params,
                   dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_denoiseprofile_params_t *p = (dt_iop_denoiseprofile_params_t *)params;
  dt_iop_denoiseprofile_data_t *d = piece->data;

  d->nbhood = p->nbhood;
  d->central_pixel_weight = p->central_pixel_weight;
  d->strength = p->strength;
  d->overshooting = p->overshooting;
  d->mode = p->mode;
  d->analyzed = FALSE;
  piece->resolve = _wavelets(d) ? _resolve_thresholds : NULL;
  piece->readout_source = d->mode == MODE_VARIANCE ? DT_DEV_READOUT_FULL_PANEL : DT_DEV_READOUT_NONE;
  piece->record_readout = d->mode == MODE_VARIANCE ? _measure_variance : NULL;
  piece->region = _wavelets(d) ? DT_DEV_REGION_WHOLE
                : d->mode == MODE_VARIANCE ? DT_DEV_REGION_POINTWISE : DT_DEV_REGION_WINDOW;
  d->wavelet_color_mode = p->wavelet_color_mode;

  const gboolean automatic = p->a[0] == -1.f;
  if(automatic)
  {
    const dt_noiseprofile_t profile = _get_auto_profile(&pipe->image, NULL, NULL, 0, NULL,
                                                        p->compensate_hilite_pres);
    d->noise.a = profile.a[1];
    d->noise.b = profile.b[1];
  }
  else
  {
    d->noise.a = p->a[1];
    d->noise.b = p->b[1];
  }
  piece->resolved = &d->noise;
  piece->resolved_size = automatic ? sizeof(d->noise) : 0;

  if((p->mode == MODE_NLMEANS_AUTO) || (p->mode == MODE_WAVELETS_AUTO))
  {
    const float gain = p->overshooting;
    d->radius = infer_radius_from_profile(d->noise.a * gain);
    d->scattering = infer_scattering_from_profile(d->noise.a * gain);
    d->shadows = infer_shadows_from_profile(d->noise.a * gain);
    d->bias = infer_bias_from_profile(d->noise.a * gain);
  }
  else
  {
    d->radius = p->radius;
    d->scattering = p->scattering;
    d->shadows = p->shadows;
    d->bias = p->bias;
  }

  for(int ch = 0; ch < DT_DENOISE_PROFILE_NONE; ch++)
  {
    dt_draw_curve_set_point(d->curve[ch], 0,
                            p->x[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2] - 1.f,
                            p->y[ch][0]);
    for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
      dt_draw_curve_set_point(d->curve[ch], k, p->x[ch][k], p->y[ch][k]);
    dt_draw_curve_set_point(d->curve[ch], DT_IOP_DENOISE_PROFILE_BANDS + 1,
                            p->x[ch][1] + 1.f,
                            p->y[ch][DT_IOP_DENOISE_PROFILE_BANDS - 1]);
    dt_draw_curve_calc_values(d->curve[ch], 0.0, 1.0,
                              DT_IOP_DENOISE_PROFILE_BANDS, NULL, d->force[ch]);
  }

  d->wb_adaptive_anscombe = p->wb_adaptive_anscombe;
  d->fix_anscombe_and_nlmeans_norm = p->fix_anscombe_and_nlmeans_norm;
  d->use_new_vst = p->use_new_vst;
}

void init_pipe(dt_iop_module_t *self,
               dt_dev_pixelpipe_t *pipe,
               dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_denoiseprofile_data_t *d = malloc(sizeof(dt_iop_denoiseprofile_data_t));
  dt_iop_denoiseprofile_params_t *default_params = self->default_params;

  piece->data = (void *)d;
  piece->release_device = _release_thresholds;
  d->channels = (halide_dimension_t){ 0, 3, 1, 0 };
  for(int s = 0; s < DT_IOP_DENOISE_PROFILE_BANDS; s++)
    d->thresholds[s] = (halide_buffer_t){
      .host = (uint8_t *)d->limits[s], .type = { .code = halide_type_float, .bits = 32 },
      .dimensions = 1, .dim = &d->channels
    };
  for(int ch = 0; ch < DT_DENOISE_PROFILE_NONE; ch++)
  {
    d->curve[ch] = dt_draw_curve_new(0.0, 1.0, CATMULL_ROM);
    for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
      (void)dt_draw_curve_add_point(d->curve[ch], default_params->x[ch][k],
                                    default_params->y[ch][k]);
  }
}

void cleanup_pipe(dt_iop_module_t *self,
                  dt_dev_pixelpipe_t *pipe,
                  dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_denoiseprofile_data_t *d = piece->data;
  _release_thresholds(piece);
  for(int ch = 0; ch < DT_DENOISE_PROFILE_NONE; ch++) dt_draw_curve_destroy(d->curve[ch]);
  free(piece->data);
  piece->data = NULL;
}

static void profile_callback(GtkWidget *w, dt_iop_module_t *self)
{
  int i = dt_bauhaus_combobox_get(w);
  dt_iop_denoiseprofile_params_t *p = self->params;
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  const dt_noiseprofile_t *profile = &(g->interpolated);
  if(i > 0) profile = (dt_noiseprofile_t *)g_list_nth_data(g->profiles, i - 1);
  for(int k = 0; k < 3; k++)
  {
    p->a[k] = profile->a[k];
    p->b[k] = profile->b[k];
  }
  dt_dev_add_history_item(darktable.develop, self, TRUE);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_denoiseprofile_params_t *p = self->params;
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;

  if(!w || w == g->mode)
  {
    switch(p->mode)
    {
      case MODE_NLMEANS:
        gtk_widget_hide(g->box_wavelets);
        gtk_widget_hide(g->box_variance);
        gtk_widget_show_all(g->box_nlm);
        break;
      case MODE_NLMEANS_AUTO:
        gtk_widget_hide(g->box_wavelets);
        gtk_widget_hide(g->box_variance);
        gtk_widget_show_all(g->box_nlm);
        gtk_widget_set_visible(g->radius, FALSE);
        gtk_widget_set_visible(g->nbhood, FALSE);
        gtk_widget_set_visible(g->scattering, FALSE);
        break;
      case MODE_WAVELETS:
        gtk_widget_hide(g->box_nlm);
        gtk_widget_hide(g->box_variance);
        gtk_widget_show_all(g->box_wavelets);
        break;
      case MODE_WAVELETS_AUTO:
        gtk_widget_hide(g->box_nlm);
        gtk_widget_hide(g->box_variance);
        gtk_widget_show_all(g->box_wavelets);
        break;
      case MODE_VARIANCE:
        gtk_widget_hide(g->box_wavelets);
        gtk_widget_hide(g->box_nlm);
        gtk_widget_show_all(g->box_variance);
        break;
    }
  }

  if(!w || w == g->wavelet_color_mode)
  {
    if(p->wavelet_color_mode == MODE_RGB)
      g->channel = DT_DENOISE_PROFILE_ALL;
    else
      g->channel = DT_DENOISE_PROFILE_Y0;
  }

  if(!w || w == g->mode || w == g->wavelet_color_mode || w == g->use_new_vst)
  {
    if(!p->use_new_vst
       && p->wavelet_color_mode == MODE_Y0U0V0)
      p->wavelet_color_mode = MODE_RGB;

    gtk_widget_set_visible(GTK_WIDGET(g->channel_tabs),
                            p->wavelet_color_mode == MODE_RGB);
    gtk_widget_set_visible(GTK_WIDGET(g->channel_tabs_Y0U0V0),
                            p->wavelet_color_mode == MODE_Y0U0V0);
  }

  if(!w || w == g->overshooting || w == g->compensate_hilite_pres)
  {
    float a = p->a[1];
    if(p->a[0] == -1.0)
    {
      dt_bauhaus_combobox_set(g->profile, 0);

      char name[512];
      dt_noiseprofile_t interpolated = _get_auto_profile(&self->dev->image_storage, NULL, name,
                                                        sizeof(name), NULL, p->compensate_hilite_pres);
      dt_bauhaus_combobox_set_entry_label(g->profile, 0, name);
      a = interpolated.a[1];
    }

    if((p->mode == MODE_NLMEANS_AUTO) || (p->mode == MODE_WAVELETS_AUTO))
    {
      const float gain = p->overshooting;
      dt_bauhaus_slider_set(g->radius, infer_radius_from_profile(a * gain));
      dt_bauhaus_slider_set(g->scattering, infer_scattering_from_profile(a * gain));
      dt_bauhaus_slider_set(g->shadows, infer_shadows_from_profile(a * gain));
      dt_bauhaus_slider_set(g->bias, infer_bias_from_profile(a * gain));
    }
  }

  if(!w || w == g->mode || w == g->use_new_vst)
  {

    const gboolean auto_mode =
      (p->mode == MODE_NLMEANS_AUTO) || (p->mode == MODE_WAVELETS_AUTO);
    const gboolean wavelet_mode =
      (p->mode == MODE_WAVELETS) || (p->mode == MODE_WAVELETS_AUTO);
    gtk_widget_set_visible(g->overshooting, auto_mode);
    gtk_widget_set_visible(g->wavelet_color_mode, p->use_new_vst && wavelet_mode);
    gtk_widget_set_visible(g->shadows, p->use_new_vst && !auto_mode);
    gtk_widget_set_visible(g->bias, p->use_new_vst && !auto_mode);
  }
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  dt_iop_denoiseprofile_params_t *p = self->params;

  dt_bauhaus_combobox_set(g->profile, -1);
  int i = 1;
  for(GList *iter = g->profiles; iter; iter = g_list_next(iter), i++)
  {
    dt_noiseprofile_t *profile = iter->data;
    if(!memcmp(profile->a, p->a, sizeof(float) * 3)
        && !memcmp(profile->b, p->b, sizeof(float) * 3))
    {
      dt_bauhaus_combobox_set(g->profile, i);
      break;
    }
  }

  dt_bauhaus_toggle_set(g->wb_adaptive_anscombe,
                        p->wb_adaptive_anscombe);
  dt_bauhaus_toggle_set(g->compensate_hilite_pres, p->compensate_hilite_pres);
  dt_bauhaus_toggle_set(g->fix_anscombe_and_nlmeans_norm,
                        p->fix_anscombe_and_nlmeans_norm);
  gtk_widget_set_visible(g->fix_anscombe_and_nlmeans_norm,
                         !p->fix_anscombe_and_nlmeans_norm);
  dt_bauhaus_toggle_set(g->use_new_vst, p->use_new_vst);
  gtk_widget_set_visible(g->use_new_vst, !p->use_new_vst);

  const int iso_shift = _get_iso_highlight_preservation_shift(&self->dev->image_storage);
  gtk_widget_set_visible(g->compensate_hilite_pres, iso_shift > 0);

  if((p->wavelet_color_mode == MODE_Y0U0V0) && (g->channel < DT_DENOISE_PROFILE_Y0))
  {
    g->channel = DT_DENOISE_PROFILE_Y0;
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g->channel_tabs_Y0U0V0),
                                  g->channel - DT_DENOISE_PROFILE_Y0);
  }
  if((p->wavelet_color_mode == MODE_RGB) && (g->channel > DT_DENOISE_PROFILE_B))
  {
    g->channel = DT_DENOISE_PROFILE_ALL;
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g->channel_tabs), g->channel);
  }

  gui_changed(self, NULL, NULL);
}

void gui_reset(dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  dt_iop_denoiseprofile_params_t *p = self->params;
  if(p->wavelet_color_mode == MODE_Y0U0V0)
  {
    g->channel = DT_DENOISE_PROFILE_Y0;
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g->channel_tabs_Y0U0V0),
                                  g->channel - DT_DENOISE_PROFILE_Y0);
  }
  else
  {
    g->channel = DT_DENOISE_PROFILE_ALL;
    gtk_notebook_set_current_page(GTK_NOTEBOOK(g->channel_tabs), g->channel);
  }
  gtk_widget_set_visible(g->fix_anscombe_and_nlmeans_norm,
                         !p->fix_anscombe_and_nlmeans_norm);
  gtk_widget_set_visible(g->use_new_vst, !p->use_new_vst);
}

static void dt_iop_denoiseprofile_get_params(dt_iop_denoiseprofile_params_t *p,
                                             const int ch,
                                             const double mouse_x,
                                             const double mouse_y,
                                             const float rad)
{
  for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
  {
    const float f = expf(-(mouse_x - p->x[ch][k]) * (mouse_x - p->x[ch][k]) / (rad * rad));
    p->y[ch][k] = (1 - f) * p->y[ch][k] + f * mouse_y;
  }
}

static void _ui_pipe_done(gpointer instance, dt_iop_module_t *self)
{
  const dt_iop_denoiseprofile_params_t *const p = self->params;
  if(p->mode != MODE_VARIANCE) return;
  const dt_iop_denoiseprofile_gui_data_t *const g = self->gui_data;
  float variance[3];
  const gboolean valid = dt_dev_pixelpipe_read_result(self, variance, sizeof(variance));
  for(int c = 0; c < 3; c++)
  {
    char text[64] = "";
    if(valid && dt_isfinite(variance[c])) g_snprintf(text, sizeof(text), "%.2f", variance[c]);
    gtk_label_set_text(g->variance[c], text);
  }
}

static gboolean denoiseprofile_draw(GtkWidget *widget,
                                    cairo_t *crf,
                                    dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  dt_iop_denoiseprofile_params_t p = *(dt_iop_denoiseprofile_params_t *)self->params;

  int ch = (int)g->channel;
  dt_draw_curve_set_point(g->transition_curve, 0,
                          p.x[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2] - 1.f, p.y[ch][0]);

  for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
    dt_draw_curve_set_point(g->transition_curve, k + 1, p.x[ch][k], p.y[ch][k]);

  dt_draw_curve_set_point(g->transition_curve, DT_IOP_DENOISE_PROFILE_BANDS + 1,
                          p.x[ch][1] + 1.f,
                          p.y[ch][DT_IOP_DENOISE_PROFILE_BANDS - 1]);

  const int inset = DT_IOP_DENOISE_PROFILE_INSET;
  GtkAllocation allocation;
  gtk_widget_get_allocation(widget, &allocation);
  int width = allocation.width, height = allocation.height;
  cairo_surface_t *cst = dt_cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *cr = cairo_create(cst);
  cairo_set_source_rgb(cr, .2, .2, .2);

  cairo_paint(cr);

  cairo_translate(cr, inset, inset);
  width -= 2 * inset;
  height -= 2 * inset;

  cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(1.0));
  cairo_set_source_rgb(cr, .1, .1, .1);
  cairo_rectangle(cr, 0, 0, width, height);
  cairo_stroke(cr);

  cairo_set_source_rgb(cr, .3, .3, .3);
  cairo_rectangle(cr, 0, 0, width, height);
  cairo_fill(cr);

  // draw grid
  cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(.4));
  cairo_set_source_rgb(cr, .1, .1, .1);
  dt_draw_grid(cr, 8, 0, 0, width, height);

  if(g->mouse_y > 0 || g->dragging)
  {
    // draw min/max curves:
    dt_iop_denoiseprofile_get_params(&p, g->channel, g->mouse_x, 1., g->mouse_radius);
    dt_draw_curve_set_point(g->transition_curve, 0,
                            p.x[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2] - 1.f, p.y[ch][0]);
    for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
      dt_draw_curve_set_point(g->transition_curve, k + 1, p.x[ch][k], p.y[ch][k]);
    dt_draw_curve_set_point(g->transition_curve,
                            DT_IOP_DENOISE_PROFILE_BANDS + 1, p.x[ch][1] + 1.f,
                            p.y[ch][DT_IOP_DENOISE_PROFILE_BANDS - 1]);
    dt_draw_curve_calc_values(g->transition_curve,
                              0.0, 1.0, DT_IOP_DENOISE_PROFILE_RES, g->draw_min_xs,
                              g->draw_min_ys);

    p = *(dt_iop_denoiseprofile_params_t *)self->params;
    dt_iop_denoiseprofile_get_params(&p, g->channel, g->mouse_x, .0, g->mouse_radius);
    dt_draw_curve_set_point(g->transition_curve,
                            0, p.x[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2] - 1.f, p.y[ch][0]);
    for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
      dt_draw_curve_set_point(g->transition_curve, k + 1, p.x[ch][k], p.y[ch][k]);
    dt_draw_curve_set_point(g->transition_curve,
                            DT_IOP_DENOISE_PROFILE_BANDS + 1, p.x[ch][1] + 1.f,
                            p.y[ch][DT_IOP_DENOISE_PROFILE_BANDS - 1]);
    dt_draw_curve_calc_values(g->transition_curve,
                              0.0, 1.0, DT_IOP_DENOISE_PROFILE_RES, g->draw_max_xs,
                              g->draw_max_ys);
  }

  cairo_save(cr);

  // draw selected cursor
  cairo_translate(cr, 0, height);

  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
  cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(2.));

  for(int i = 0; i < DT_DENOISE_PROFILE_NONE; i++)
  {
    // draw curves, selected last
    ch = ((int)g->channel + i + 1) % DT_DENOISE_PROFILE_NONE;
    float alpha = 0.3;
    if(i == DT_DENOISE_PROFILE_NONE - 1) alpha = 1.0;
    if(p.wavelet_color_mode == MODE_RGB)
    {
      switch(ch)
      {
        case DT_DENOISE_PROFILE_ALL:
          cairo_set_source_rgba(cr, .7, .7, .7, alpha);
          break;
        case DT_DENOISE_PROFILE_R:
            cairo_set_source_rgba(cr, .7, .1, .1, alpha);
          break;
        case DT_DENOISE_PROFILE_G:
          cairo_set_source_rgba(cr, .1, .7, .1, alpha);
          break;
        case DT_DENOISE_PROFILE_B:
          cairo_set_source_rgba(cr, .1, .1, .7, alpha);
          break;
        default:
          cairo_set_source_rgba(cr, 7, .7, .7, 0.0f);
          break;
      }
    }
    else
    {
      switch(ch)
      {
        case DT_DENOISE_PROFILE_Y0:
          cairo_set_source_rgba(cr, .7, .7, .7, alpha);
          break;
        case DT_DENOISE_PROFILE_U0V0:
          cairo_set_source_rgba(cr, .8, .4, .0, alpha);
          break;
        default:
          cairo_set_source_rgba(cr, .7, .7, .7, 0.0f);
          break;
      }
    }

    p = *(dt_iop_denoiseprofile_params_t *)self->params;
    dt_draw_curve_set_point(g->transition_curve, 0,
                            p.x[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2] - 1.0f, p.y[ch][0]);
    for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
      dt_draw_curve_set_point(g->transition_curve, k + 1, p.x[ch][k], p.y[ch][k]);
    dt_draw_curve_set_point(g->transition_curve,
                            DT_IOP_DENOISE_PROFILE_BANDS + 1, p.x[ch][1] + 1.0f,
                            p.y[ch][DT_IOP_DENOISE_PROFILE_BANDS - 1]);
    dt_draw_curve_calc_values(g->transition_curve, 0.0, 1.0,
                              DT_IOP_DENOISE_PROFILE_RES, g->draw_xs, g->draw_ys);
    cairo_move_to(cr, 0 * width / (float)(DT_IOP_DENOISE_PROFILE_RES - 1),
                  -height * g->draw_ys[0]);
    for(int k = 1; k < DT_IOP_DENOISE_PROFILE_RES; k++)
      cairo_line_to(cr, k * width / (float)(DT_IOP_DENOISE_PROFILE_RES - 1),
                    -height * g->draw_ys[k]);
    cairo_stroke(cr);
  }

  ch = g->channel;
  // draw dots on knots
  cairo_set_source_rgb(cr, 0.7, 0.7, 0.7);
  cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(1.));
  for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
  {
    cairo_arc(cr, width * p.x[ch][k], -height * p.y[ch][k],
              DT_PIXEL_APPLY_DPI(3.0), 0.0, 2.0 * M_PI);
    if(g->x_move == k)
      cairo_fill(cr);
    else
      cairo_stroke(cr);
  }

  if(g->mouse_y > 0 || g->dragging)
  {
    // draw min/max, if selected
    cairo_set_source_rgba(cr, .7, .7, .7, .6);
    cairo_move_to(cr, 0, -height * g->draw_min_ys[0]);
    for(int k = 1; k < DT_IOP_DENOISE_PROFILE_RES; k++)
      cairo_line_to(cr, k * width / (float)(DT_IOP_DENOISE_PROFILE_RES - 1),
                    -height * g->draw_min_ys[k]);
    for(int k = DT_IOP_DENOISE_PROFILE_RES - 1; k >= 0; k--)
      cairo_line_to(cr, k * width / (float)(DT_IOP_DENOISE_PROFILE_RES - 1),
                    -height * g->draw_max_ys[k]);
    cairo_close_path(cr);
    cairo_fill(cr);
    // draw mouse focus circle
    cairo_set_source_rgba(cr, .9, .9, .9, .5);
    const float pos = DT_IOP_DENOISE_PROFILE_RES * g->mouse_x;
    int k = (int)pos;
    const float f = k - pos;
    if(k >= DT_IOP_DENOISE_PROFILE_RES - 1) k = DT_IOP_DENOISE_PROFILE_RES - 2;
    float ht = -height * (f * g->draw_ys[k] + (1 - f) * g->draw_ys[k + 1]);
    cairo_arc(cr, g->mouse_x * width, ht, g->mouse_radius * width, 0, 2. * M_PI);
    cairo_stroke(cr);
  }

  cairo_restore(cr);

  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);

  // draw labels:
  PangoLayout *layout;
  PangoRectangle ink;
  PangoFontDescription *desc = dt_gui_get_font();
  pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
  pango_font_description_set_absolute_size(desc, (.08 * height) * PANGO_SCALE);
  layout = pango_cairo_create_layout(cr);
  pango_layout_set_font_description(layout, desc);
  cairo_set_source_rgb(cr, .1, .1, .1);

  pango_layout_set_text(layout, C_("graph", "coarse"), -1);
  pango_layout_get_pixel_extents(layout, &ink, NULL);
  cairo_move_to(cr, .02 * width - ink.y, .5 * (height + ink.width));
  cairo_save(cr);
  cairo_rotate(cr, -M_PI * .5f);
  pango_cairo_show_layout(cr, layout);
  cairo_restore(cr);

  pango_layout_set_text(layout, _("fine"), -1);
  pango_layout_get_pixel_extents(layout, &ink, NULL);
  cairo_move_to(cr, .98 * width - ink.height, .5 * (height + ink.width));
  cairo_save(cr);
  cairo_rotate(cr, -M_PI * .5f);
  pango_cairo_show_layout(cr, layout);
  cairo_restore(cr);


  pango_layout_set_text(layout, _("smooth"), -1);
  pango_layout_get_pixel_extents(layout, &ink, NULL);
  cairo_move_to(cr, .5 * (width - ink.width), .08 * height - ink.height);
  pango_cairo_show_layout(cr, layout);

  pango_layout_set_text(layout, _("noisy"), -1);
  pango_layout_get_pixel_extents(layout, &ink, NULL);
  cairo_move_to(cr, .5 * (width - ink.width), .97 * height - ink.height);
  pango_cairo_show_layout(cr, layout);

  pango_font_description_free(desc);
  g_object_unref(layout);
  cairo_destroy(cr);
  cairo_set_source_surface(crf, cst, 0, 0);
  cairo_paint(crf);
  cairo_surface_destroy(cst);
  return FALSE;
}

static void denoiseprofile_motion_notify(GtkEventControllerMotion *controller,
                                          gdouble x,
                                          gdouble y,
                                          dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  dt_iop_denoiseprofile_params_t *p = self->params;
  GtkWidget *widget = dt_gui_get_widget(controller);
  const int inset = DT_IOP_DENOISE_PROFILE_INSET;
  GtkAllocation allocation;
  gtk_widget_get_allocation(widget, &allocation);
  int height = allocation.height - 2 * inset, width = allocation.width - 2 * inset;
  if(!g->dragging) g->mouse_x = CLAMP(x - inset, 0, width) / (float)width;
  g->mouse_y = 1.0 - CLAMP(y - inset, 0, height) / (float)height;
  if(g->dragging)
  {
    *p = g->drag_params;
    if(g->x_move < 0)
    {
      dt_iop_denoiseprofile_get_params(p, g->channel,
                                       g->mouse_x, g->mouse_y + g->mouse_pick,
                                       g->mouse_radius);
    }
    dt_dev_add_history_item(darktable.develop, self, TRUE);
  }
  else
  {
    g->x_move = -1;
  }
  gtk_widget_queue_draw(widget);
}

static void denoiseprofile_button_press(GtkGestureSingle *gesture,
                                         gint n_press,
                                         gdouble x,
                                         gdouble y,
                                         dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  const int ch = g->channel;
  if(gtk_gesture_single_get_current_button(gesture) != GDK_BUTTON_PRIMARY)
    return;

  GtkWidget *widget = dt_gui_get_widget(gesture);

  if(n_press >= 2)
  {
    // reset current curve
    dt_iop_denoiseprofile_params_t *p = self->params;
    const dt_iop_denoiseprofile_params_t *const d = self->default_params;

    for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
    {
      p->x[ch][k] = d->x[ch][k];
      p->y[ch][k] = d->y[ch][k];
    }
    dt_dev_add_history_item(darktable.develop, self, TRUE);
    gtk_widget_queue_draw(GTK_WIDGET(g->area));
  }
  else
  {
    g->drag_params = *(dt_iop_denoiseprofile_params_t *)self->params;
    const int inset = DT_IOP_DENOISE_PROFILE_INSET;
    GtkAllocation allocation;
    gtk_widget_get_allocation(widget, &allocation);
    int height = allocation.height - 2 * inset, width = allocation.width - 2 * inset;
    g->mouse_pick
        = dt_draw_curve_calc_value(g->transition_curve,
                                   CLAMP(x - inset, 0, width) / (float)width);
    g->mouse_pick -= 1.0 - CLAMP(y - inset, 0, height) / (float)height;
    g->dragging = 1;
  }
}

static void denoiseprofile_button_release(GtkGestureSingle *gesture,
                                           gint n_press,
                                           gdouble x,
                                           gdouble y,
                                           dt_iop_module_t *self)
{
  if(gtk_gesture_single_get_current_button(gesture) != GDK_BUTTON_PRIMARY)
    return;

  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  g->dragging = 0;
}

static void denoiseprofile_leave_notify(GtkEventControllerMotion *controller,
                                         dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  if(!g->dragging) g->mouse_y = -1.0;
  gtk_widget_queue_draw(dt_gui_get_widget(controller));
}

static void denoiseprofile_scrolled(GtkEventControllerScroll *controller,
                                     gdouble dx,
                                     gdouble dy,
                                     dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;

  if(dt_modifier_eq(controller, GDK_MOD1_MASK))
  {
    // alt+scroll switches the channel tab (as before the controller conversion)
    dt_gui_forward_scroll(controller,
                          GTK_WIDGET(g->channel > DT_DENOISE_PROFILE_B
                                     ? g->channel_tabs_Y0U0V0
                                     : g->channel_tabs));
    return;
  }

  if(dy != 0.0)
  {
    g->mouse_radius = CLAMP(g->mouse_radius * (1.f - 0.1f * dy),
                            0.2f / DT_IOP_DENOISE_PROFILE_BANDS, 1.f);
    gtk_widget_queue_draw(dt_gui_get_widget(controller));
  }
}

static void denoiseprofile_tab_switch(GtkNotebook *notebook,
                                      GtkWidget *page,
                                      const guint page_num,
                                      dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_params_t *p = self->params;
  DT_GUARD_GUI_UPDATE();
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  if(p->wavelet_color_mode == MODE_Y0U0V0)
    g->channel = (dt_iop_denoiseprofile_channel_t)page_num + DT_DENOISE_PROFILE_Y0;
  else
    g->channel = (dt_iop_denoiseprofile_channel_t)page_num;
  gtk_widget_queue_draw(GTK_WIDGET(g->area));
}

void gui_init(dt_iop_module_t *self)
{
  self->readout_pipe = DT_DEV_PIXELPIPE_FULL;
  dt_iop_denoiseprofile_gui_data_t *g = IOP_GUI_ALLOC(denoiseprofile);
  const dt_iop_denoiseprofile_params_t *const p = self->default_params;

  g->profiles = NULL;

  g->channel = 0;

  // First build sub-level boxes
  g->box_nlm = self->widget = dt_gui_vbox();

  g->radius = dt_bauhaus_slider_from_params(self, "radius");
  dt_bauhaus_slider_set_soft_range(g->radius, 0.0, 8.0);
  dt_bauhaus_slider_set_digits(g->radius, 0);
  g->nbhood = dt_bauhaus_slider_from_params(self, "nbhood");
  dt_bauhaus_slider_set_digits(g->nbhood, 0);
  g->scattering = dt_bauhaus_slider_from_params(self, "scattering");
  dt_bauhaus_slider_set_soft_max(g->scattering, 1.0f);
  g->central_pixel_weight = dt_bauhaus_slider_from_params(self, "central_pixel_weight");
  dt_bauhaus_slider_set_soft_max(g->central_pixel_weight, 1.0f);

  g->box_wavelets = self->widget = dt_gui_vbox();

  g->wavelet_color_mode = dt_bauhaus_combobox_from_params(self, "wavelet_color_mode");

  g->channel_tabs = GTK_NOTEBOOK(gtk_notebook_new());
  dt_action_define_iop(self, NULL, N_("channel"), GTK_WIDGET(g->channel_tabs),
                       &dt_action_def_tabs_rgb);
  dt_ui_notebook_page(g->channel_tabs, N_("all"), NULL);
  dt_ui_notebook_page(g->channel_tabs, N_("R"), NULL);
  dt_ui_notebook_page(g->channel_tabs, N_("G"), NULL);
  dt_ui_notebook_page(g->channel_tabs, N_("B"), NULL);
  g_signal_connect(G_OBJECT(g->channel_tabs), "switch_page",
                   G_CALLBACK(denoiseprofile_tab_switch), self);

  g->channel_tabs_Y0U0V0 = GTK_NOTEBOOK(gtk_notebook_new());
  dt_ui_notebook_page(g->channel_tabs_Y0U0V0, N_("luma"), N_("Y0"));
  dt_ui_notebook_page(g->channel_tabs_Y0U0V0, N_("chroma"), N_("U0V0"));
  g_signal_connect(G_OBJECT(g->channel_tabs_Y0U0V0), "switch_page",
                   G_CALLBACK(denoiseprofile_tab_switch), self);

  const int ch = (int)g->channel;
  g->transition_curve = dt_draw_curve_new(0.0, 1.0, CATMULL_ROM);
  (void)dt_draw_curve_add_point(g->transition_curve,
                                p->x[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2] - 1.0f,
                                p->y[ch][DT_IOP_DENOISE_PROFILE_BANDS - 2]);
  for(int k = 0; k < DT_IOP_DENOISE_PROFILE_BANDS; k++)
    (void)dt_draw_curve_add_point(g->transition_curve, p->x[ch][k], p->y[ch][k]);
  (void)dt_draw_curve_add_point(g->transition_curve, p->x[ch][1] + 1.0f, p->y[ch][1]);

  g->mouse_x = g->mouse_y = g->mouse_pick = -1.0;
  g->dragging = 0;
  g->x_move = -1;
  g->mouse_radius = 1.0f / (DT_IOP_DENOISE_PROFILE_BANDS * 2);

  g->area = GTK_DRAWING_AREA(dt_ui_resize_wrap(NULL,
                                               0,
                                               "plugins/darkroom/denoiseprofile/graphheight"));
  dt_action_define_iop(self, NULL, N_("graph"), GTK_WIDGET(g->area), NULL);

  g_signal_connect(G_OBJECT(g->area), "draw", G_CALLBACK(denoiseprofile_draw), self);
  dt_gui_connect_click(g->area, denoiseprofile_button_press, denoiseprofile_button_release, self);
  dt_gui_connect_motion(g->area, denoiseprofile_motion_notify, NULL, denoiseprofile_leave_notify, self);
  dt_gui_connect_scroll(g->area, GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES
                                   | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE,
                        denoiseprofile_scrolled, self);

  dt_gui_box_add(g->box_wavelets, g->channel_tabs, g->channel_tabs_Y0U0V0, g->area);


  g->label_var = GTK_LABEL(dt_ui_label_new(_("use only with a perfectly\n"
                                             "uniform image if you want to\n"
                                             "estimate the noise variance.")));

  g->variance[0] = GTK_LABEL(dt_ui_label_new(""));
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->variance[0]),
                              _("variance computed on the red channel"));

  g->variance[1] = GTK_LABEL(dt_ui_label_new(""));
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->variance[1]),
                              _("variance computed on the green channel"));


  g->variance[2] = GTK_LABEL(dt_ui_label_new(""));
  gtk_widget_set_tooltip_text(GTK_WIDGET(g->variance[2]),
                              _("variance computed on the blue channel"));

  g->box_variance = dt_gui_vbox(g->label_var,
                                dt_gui_hbox(dt_ui_label_new(_("variance red: ")), g->variance[0]),
                                dt_gui_hbox(dt_ui_label_new(_("variance green: ")), g->variance[1]),
                                dt_gui_hbox(dt_ui_label_new(_("variance blue: ")), g->variance[2]));

  DT_CONTROL_SIGNAL_HANDLE(DT_SIGNAL_DEVELOP_UI_PIPE_FINISHED, _ui_pipe_done);

  // start building top level widget

  g->profile = dt_bauhaus_combobox_new(self);
  dt_bauhaus_widget_set_label(g->profile, NULL, N_("profile"));
  g_signal_connect(G_OBJECT(g->profile), "value-changed",
                   G_CALLBACK(profile_callback), self);
  self->widget = dt_gui_vbox(g->profile);

  g->compensate_hilite_pres = dt_bauhaus_toggle_from_params(self, "compensate_hilite_pres");
  g->wb_adaptive_anscombe = dt_bauhaus_toggle_from_params(self, "wb_adaptive_anscombe");

  g->mode = dt_bauhaus_combobox_from_params(self, N_("mode"));
  const gboolean compute_variance =
    dt_conf_get_bool("plugins/darkroom/denoiseprofile/show_compute_variance_mode");
  const int pos = dt_bauhaus_combobox_get_from_value(g->mode, MODE_VARIANCE);
  if(!compute_variance && pos != -1)
    dt_bauhaus_combobox_remove_at(g->mode, pos);

  dt_gui_box_add(self->widget, g->box_nlm, g->box_wavelets);

  g->overshooting = dt_bauhaus_slider_from_params(self, "overshooting");
  dt_bauhaus_slider_set_soft_max(g->overshooting, 4.0f);
  g->strength = dt_bauhaus_slider_from_params(self, N_("strength"));
  dt_bauhaus_slider_set_soft_max(g->strength, 4.0f);
  dt_bauhaus_slider_set_digits(g->strength, 3);
  g->shadows = dt_bauhaus_slider_from_params(self, "shadows");
  g->bias = dt_bauhaus_slider_from_params(self, "bias");
  dt_bauhaus_slider_set_soft_range(g->bias, -10.0f, 10.0f);

  dt_gui_box_add(self->widget, g->box_variance);

  g->fix_anscombe_and_nlmeans_norm = dt_bauhaus_toggle_from_params
    (self, "fix_anscombe_and_nlmeans_norm");

  g->use_new_vst = dt_bauhaus_toggle_from_params(self, "use_new_vst");

  gtk_widget_set_tooltip_text(g->wb_adaptive_anscombe,
                              _("adapt denoising according to the\n"
                                "white balance coefficients.\n"
                                "should be enabled on a first instance\n"
                                "for better denoising.\n"
                                "should be disabled if an earlier instance\n"
                                "has been used with a color blending mode."));
  gtk_widget_set_tooltip_text(g->compensate_hilite_pres, _("if enabled, reduces the ISO used for denoise\n"
                                                           "by the factor of the camera's hidden exposure\n"
                                                           "bias used in HDR / highlight preservation /\n"
                                                           "dynamic range / HLG tone modes."));
  gtk_widget_set_tooltip_text(g->fix_anscombe_and_nlmeans_norm,
                              _("fix bugs in Anscombe transform resulting\n"
                                "in undersmoothing of the green channel in\n"
                                "wavelets mode, combined with a bad handling\n"
                                "of white balance coefficients, and a bug in\n"
                                "non-local means normalization resulting in\n"
                                "undersmoothing when patch size was increased.\n"
                                "enabling this option will change the denoising\n"
                                "you get. once enabled, you won't be able to\n"
                                "return back to old algorithm."));
  gtk_widget_set_tooltip_text(g->profile,
                              _("profile used for variance stabilization"));
  gtk_widget_set_tooltip_text(g->mode,
                              _("method used in the denoising core.\n"
                                "non-local means works best for `lightness' blending,\n"
                                "wavelets work best for `color' blending"));
  gtk_widget_set_tooltip_text(g->wavelet_color_mode,
                              _("color representation used within the algorithm.\n"
                                "RGB keeps the RGB channels separated,\n"
                                "while Y0U0V0 combine the channels to\n"
                                "denoise chroma and luma separately."));
  gtk_widget_set_tooltip_text(g->radius,
                              _("radius of the patches to match.\n"
                                "increase for more sharpness on strong edges,"
                                " and better denoising of smooth areas.\n"
                                "if details are oversmoothed, reduce this value or"
                                " increase the central pixel weight slider."));
  gtk_widget_set_tooltip_text(g->nbhood,
                              _("emergency use only: radius of the neighborhood to"
                                " search patches in. "
                                "increase for better denoising performance,"
                                " but watch the long runtimes! "
                                "large radii can be very slow. you have been warned"));
  gtk_widget_set_tooltip_text(g->scattering,
                              _("scattering of the neighborhood to search patches in.\n"
                                "increase for better coarse-grain noise reduction.\n"
                                "does not affect execution time."));
  gtk_widget_set_tooltip_text(g->central_pixel_weight,
                              _("increase the weight of the central pixel\n"
                                "of the patch in the patch comparison.\n"
                                "useful to recover details when patch size\n"
                                "is quite big."));
  gtk_widget_set_tooltip_text(g->strength, _("finetune denoising strength"));
  gtk_widget_set_tooltip_text(g->overshooting,
                              _("controls the way parameters are autoset.\n"
                                "increase if shadows are not denoised enough\n"
                                "or if chroma noise remains.\n"
                                "this can happen if your image is underexposed."));
  gtk_widget_set_tooltip_text(g->shadows,
                              _("finetune shadows denoising.\n"
                                "decrease to denoise more aggressively\n"
                                "dark areas of the image."));
  gtk_widget_set_tooltip_text(g->bias,
                              _("correct color cast in shadows.\n"
                                "decrease if shadows are too purple.\n"
                                "increase if shadows are too green."));
  gtk_widget_set_tooltip_text(g->use_new_vst,
                              _("upgrade the variance stabilizing algorithm.\n"
                                "new algorithm extends the current one.\n"
                                "it is more flexible but could give small\n"
                                "differences in the images already processed."));

}

void gui_cleanup(dt_iop_module_t *self)
{
  dt_iop_denoiseprofile_gui_data_t *g = self->gui_data;
  g_list_free_full(g->profiles, dt_noiseprofile_free);
  dt_draw_curve_destroy(g->transition_curve);
  // nothing else necessary, gtk will clean up the slider.
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
