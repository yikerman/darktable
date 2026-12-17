/*
    This file is part of darktable,
    Copyright (C) 2011-2026 darktable developers.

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

#include "blend.h"
#include "common/gaussian.h"
#include "common/colorspaces_inline_conversions.h"
#include "common/imagebuf.h"
#include "control/control.h"
#include "develop/imageop.h"
#include "develop/masks.h"
#include "develop/masks/group_internal.h"
#include "develop/tiling.h"
#include "develop/imageop_math.h"
#include "halide/filters.h"
#include "halide/trc.h"
#include <math.h>

typedef enum _develop_mask_post_processing
{
  DEVELOP_MASK_POST_BLUR = 1,
  DEVELOP_MASK_POST_FEATHER_IN = 2,
  DEVELOP_MASK_POST_FEATHER_OUT = 3,
  DEVELOP_MASK_POST_TONE_CURVE = 4,
} _develop_mask_post_processing;

static dt_develop_blend_params_t _default_blendop_params
    = { DEVELOP_MASK_DISABLED,
        DEVELOP_BLEND_CS_NONE,
        DEVELOP_BLEND_NORMAL2,
        0.0f,
        100.0f,
        DEVELOP_COMBINE_NORM_EXCL,
        0,
        0,
        0.0f,
        DEVELOP_MASK_GUIDE_IN_AFTER_BLUR,
        0.0f,
        0.0f,
        0.0f,
        0.0f, // detail mask threshold
        1, // feather_version
        0, // mask_lock
        NO_MASKID, // blend_mask_id
        { 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
          0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
          0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f,
          0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f },
        { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },
        { 0 }, 0, INVALID_MASKID, FALSE };

static inline dt_develop_blend_colorspace_t _blend_default_module_blend_colorspace(dt_iop_module_t *module,
                                                                                   const gboolean is_scene_referred)
{
  if(module->flags() & IOP_FLAGS_SUPPORTS_BLENDING)
  {
    switch(module->blend_colorspace(module, NULL, NULL))
    {
      case IOP_CS_RAW:
        return DEVELOP_BLEND_CS_RAW;
      case IOP_CS_LAB:
      case IOP_CS_LCH:
        return DEVELOP_BLEND_CS_LAB;
      case IOP_CS_RGB:
        return is_scene_referred
          ? DEVELOP_BLEND_CS_RGB_SCENE
          : DEVELOP_BLEND_CS_RGB_DISPLAY;
      case IOP_CS_HSL:
        return DEVELOP_BLEND_CS_RGB_DISPLAY;
      case IOP_CS_JZCZHZ:
        return DEVELOP_BLEND_CS_RGB_SCENE;
      default:
        return DEVELOP_BLEND_CS_NONE;
    }
  }
  else
    return DEVELOP_BLEND_CS_NONE;
}

dt_develop_blend_colorspace_t dt_develop_blend_default_module_blend_colorspace(dt_iop_module_t *module)
{
  const gboolean is_scene_referred = dt_is_scene_referred();
  return _blend_default_module_blend_colorspace(module, is_scene_referred);
}

static void _blend_init_blendif_boost_parameters(dt_develop_blend_params_t *blend_params,
                                                 const dt_develop_blend_colorspace_t cst)
{
  if(cst == DEVELOP_BLEND_CS_RGB_SCENE)
  {
    // update the default boost parameters for Jz and Cz so that the
    // sRGB white is represented by a value "close" to 1.0. sRGB white
    // (R=1.0, G=1.0, B=1.0) after conversion becomes Jz=0.01758 and
    // will be shown as 1.8. In order to allow enough sensitivity in
    // the low values, the boost factor should be set to log2(0.001) =
    // -6.64385619. To keep the minimum boost factor at zero an offset
    // of that value is added in the GUI. To display the initial boost
    // factor at zero, the default value will be set to that value
    // also.
    blend_params->blendif_boost_factors[DEVELOP_BLENDIF_Jz_in] = -6.64385619f;
    blend_params->blendif_boost_factors[DEVELOP_BLENDIF_Cz_in] = -6.64385619f;
    blend_params->blendif_boost_factors[DEVELOP_BLENDIF_Jz_out] = -6.64385619f;
    blend_params->blendif_boost_factors[DEVELOP_BLENDIF_Cz_out] = -6.64385619f;
  }
}

void dt_develop_blend_init_blend_parameters(dt_develop_blend_params_t *blend_params,
                                            const dt_develop_blend_colorspace_t cst)
{
  memcpy(blend_params, &_default_blendop_params, sizeof(dt_develop_blend_params_t));
  blend_params->blend_cst = cst;
  _blend_init_blendif_boost_parameters(blend_params, cst);
}

void dt_develop_blend_init_blendif_parameters(dt_develop_blend_params_t *blend_params,
                                              const dt_develop_blend_colorspace_t cst)
{
  blend_params->blend_cst = cst;
  blend_params->blend_mode = _default_blendop_params.blend_mode;
  blend_params->blend_parameter = _default_blendop_params.blend_parameter;
  blend_params->blendif = _default_blendop_params.blendif;
  memcpy(blend_params->blendif_parameters, _default_blendop_params.blendif_parameters,
         sizeof(_default_blendop_params.blendif_parameters));
  memcpy(blend_params->blendif_boost_factors, _default_blendop_params.blendif_boost_factors,
         sizeof(_default_blendop_params.blendif_boost_factors));
  _blend_init_blendif_boost_parameters(blend_params, cst);
}

dt_iop_colorspace_type_t dt_develop_blend_colorspace(const dt_dev_pixelpipe_iop_t *const piece,
                                                     const dt_iop_colorspace_type_t cst)
{
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  if(!bp) return cst;
  switch(bp->blend_cst)
  {
    case DEVELOP_BLEND_CS_RAW:
      return IOP_CS_RAW;
    case DEVELOP_BLEND_CS_LAB:
      return IOP_CS_LAB;
    case DEVELOP_BLEND_CS_RGB_DISPLAY:
    case DEVELOP_BLEND_CS_RGB_SCENE:
      return IOP_CS_RGB;
    default:
      return cst;
  }
}

void dt_develop_blendif_process_parameters(float *const restrict parameters,
                                           const dt_develop_blend_params_t *const params)
{
  const dt_develop_blend_colorspace_t blend_csp = params->blend_cst;
  const uint32_t blendif = params->blendif;
  const float *blendif_parameters = params->blendif_parameters;
  const float *boost_factors = params->blendif_boost_factors;
  for(size_t i = 0, j = 0;
      i < DEVELOP_BLENDIF_SIZE;
      i++, j += DEVELOP_BLENDIF_PARAMETER_ITEMS)
  {
    if(blendif & (1 << i))
    {
      float offset = 0.0f;
      if(blend_csp == DEVELOP_BLEND_CS_LAB
         && (i == DEVELOP_BLENDIF_A_in
             || i == DEVELOP_BLENDIF_A_out
             || i == DEVELOP_BLENDIF_B_in
             || i == DEVELOP_BLENDIF_B_out))
      {
        offset = 0.5f;
      }
      parameters[j + 0] =
        (blendif_parameters[i * 4 + 0] - offset) * exp2f(boost_factors[i]);
      parameters[j + 1] =
        (blendif_parameters[i * 4 + 1] - offset) * exp2f(boost_factors[i]);
      parameters[j + 2] =
        (blendif_parameters[i * 4 + 2] - offset) * exp2f(boost_factors[i]);
      parameters[j + 3] =
        (blendif_parameters[i * 4 + 3] - offset) * exp2f(boost_factors[i]);
      // pre-compute increasing slope and decreasing slope
      parameters[j + 4] = 1.0f / fmaxf(0.001f, parameters[j + 1] - parameters[j + 0]);
      parameters[j + 5] = 1.0f / fmaxf(0.001f, parameters[j + 3] - parameters[j + 2]);
      // handle the case when one end is open to avoid clipping input/output values
      if(blendif_parameters[i * 4 + 0] <= 0.0f && blendif_parameters[i * 4 + 1] <= 0.0f)
      {
        parameters[j + 0] = -FLT_MAX;
        parameters[j + 1] = -FLT_MAX;
      }
      if(blendif_parameters[i * 4 + 2] >= 1.0f && blendif_parameters[i * 4 + 3] >= 1.0f)
      {
        parameters[j + 2] = FLT_MAX;
        parameters[j + 3] = FLT_MAX;
      }
    }
    else
    {
      parameters[j + 0] = -FLT_MAX;
      parameters[j + 1] = -FLT_MAX;
      parameters[j + 2] = FLT_MAX;
      parameters[j + 3] = FLT_MAX;
      parameters[j + 4] = 0.0f;
      parameters[j + 5] = 0.0f;
    }
  }
}

// See function definition in blend.h for important information
gboolean dt_develop_blendif_init_masking_profile(dt_dev_pixelpipe_iop_t *piece,
                                                 dt_iop_order_iccprofile_info_t *blending_profile,
                                                 const dt_develop_blend_colorspace_t cst)
{
  // Bradford adaptation matrix from
  // http://www.brucelindbloom.com/index.html?Eqn_ChromAdapt.html
  const dt_colormatrix_t M = {
      {  0.9555766f, -0.0230393f,  0.0631636f, 0.0f },
      { -0.0282895f,  1.0099416f,  0.0210077f, 0.0f },
      {  0.0122982f, -0.0204830f,  1.3299098f, 0.0f } };

  const dt_iop_order_iccprofile_info_t *const profile = cst == DEVELOP_BLEND_CS_RGB_SCENE
    ? piece->plan.profile : piece->plan.work_profile;
  if(!profile) return FALSE;

  memcpy(blending_profile, profile, sizeof(dt_iop_order_iccprofile_info_t));
  for(size_t y = 0; y < 3; y++)
  {
    for(size_t x = 0; x < 3; x++)
    {
      float sum = 0.0f;
      for(size_t i = 0; i < 3; i++)
        sum += M[y][i] * profile->matrix_in[i][x];
      blending_profile->matrix_out[y][x] = sum;
      blending_profile->matrix_out_transposed[x][y] = sum;
    }
  }

  return TRUE;
}

static inline float _detail_mask_threshold(const float level,
                                           const gboolean detail)
{
  // this does some range calculation for smoother ui experience
  return 0.005f * (detail ? sqrf(level) : 1.0f - sqrtf(fabs(level)));
}

static int _refine_detail(dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t **plane,
                          const dt_iop_roi_t *roi, const float level)
{
  if(feqf(level, 0.f, 1e-6f) || !piece->pipe->scharr.data) return 0;
  const gboolean detail = level > 0.f;
  const float threshold = _detail_mask_threshold(level, detail);
  const dt_dev_detail_mask_t *const scharr = &piece->pipe->scharr;
  float *const lum = dt_masks_calc_detail_mask(scharr->data, &scharr->roi, threshold, detail);
  const float *const warped = lum ? dt_dev_distort_detail_mask(piece, lum) : NULL;
  if(!warped)
  {
    dt_free_align(lum);
    dt_control_log(_("detail mask blending error"));
    return halide_error_code_generic_error;
  }

  const dt_halide_backend_t *const backend = piece->blend_images ? piece->blend_images->backend
                                                                : dt_halide_backend(NULL);
  dt_halide_buffer_t guide;
  dt_halide_bind_channels(&guide, roi, (void *)warped, 1);
  guide.buffer.flags = halide_buffer_flag_host_dirty;
  dt_halide_buffer_t *const result = dt_halide_alloc_channels(backend, roi, 1);
  const int err = result ? backend->mask_combine(&(*plane)->buffer, &guide.buffer, DT_MASKS_COMBINE_PRODUCT,
                                                 1.f, FALSE, &result->buffer)
                         : halide_error_code_out_of_memory;
  halide_device_free(NULL, &guide.buffer);
  dt_free_align(lum);
  dt_halide_free(*plane);
  *plane = result;
  return err;
}

// ---------------------------------------------------------------------------
// refinement bypass: the pipe's snapshot of a preview toggle of the GUI.
//
// The set lives in blend_data and changes on the GTK thread, under bd->lock.
// dt_masks_refine_bypass_commit() copies it into the piece under that lock,
// from commit_params on a pipe worker (dev-doc/GUI_Threading.md). It is never
// stored: without a GUI the snapshot is empty, so export, CLI and thumbnails
// are unaffected

// binary search over the sorted key array
gboolean dt_masks_refine_bypass_lookup(const dt_dev_refine_bypass_t *const bypass,
                                       const guint32 key)
{
  if(!bypass || !bypass->keys) return FALSE;
  int lo = 0, hi = bypass->nkeys - 1;
  while(lo <= hi)
  {
    const int mid = lo + (hi - lo) / 2;
    if(bypass->keys[mid] == key) return TRUE;
    if(bypass->keys[mid] < key) lo = mid + 1;
    else hi = mid - 1;
  }
  return FALSE;
}

dt_hash_t dt_masks_refine_bypass_hash(const dt_dev_refine_bypass_t *const bypass)
{
  if(!bypass || !bypass->nkeys) return DT_INITHASH;
  // the array is sorted, so hashing it in order is already canonical
  return dt_hash(DT_INITHASH, bypass->keys, sizeof(guint32) * bypass->nkeys);
}

void dt_masks_refine_bypass_cleanup(dt_dev_refine_bypass_t *const bypass)
{
  if(!bypass) return;
  g_free(bypass->keys);
  bypass->keys = NULL;
  bypass->nkeys = 0;
}

static int _refine_key_compare(const void *a, const void *b)
{
  const guint32 ka = *(const guint32 *)a;
  const guint32 kb = *(const guint32 *)b;
  return (ka > kb) - (ka < kb);
}

typedef struct _refine_bypass_collect_t
{
  GHashTable *set;
  GArray *out;
} _refine_bypass_collect_t;

// the bypassed keys of a point into `out`. Walked over the nested groups too:
// they render their members through the same fold, which looks up the same
// keys (see dt_masks_group_render_roi)
static gboolean _refine_bypass_collect(const dt_masks_point_group_t *pt,
                                       const dt_masks_form_t *form,
                                       const dt_masks_form_t *owner,
                                       void *data)
{
  _refine_bypass_collect_t *c = data;
  const guint32 ek = dt_masks_refine_key_element(pt->formid);
  const guint32 gk = dt_masks_refine_key_group(pt->formid);
  // a group is keyed by its marker, so only a marker matches a group key;
  // testing every point costs one lookup and needs no other logic
  if(g_hash_table_lookup(c->set, GUINT_TO_POINTER(ek))) g_array_append_val(c->out, ek);
  if(g_hash_table_lookup(c->set, GUINT_TO_POINTER(gk))) g_array_append_val(c->out, gk);
  return FALSE;
}

void dt_masks_refine_bypass_commit(const dt_iop_module_t *const module,
                                   dt_dev_pixelpipe_iop_t *const piece)
{
  dt_masks_refine_bypass_cleanup(&piece->refine_bypass);

  dt_iop_gui_blend_data_t *const bd = module ? module->blend_data : NULL;
  if(!bd) return;

  // the widgets may already describe a later edit
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  if(!bp || !(bp->mask_mode & DEVELOP_MASK_FLEXI)) return;

  GArray *found = g_array_new(FALSE, FALSE, sizeof(guint32));
  guint table_size = 0;

  dt_pthread_mutex_lock(&bd->lock);
  GHashTable *const set = bd->masks_refine_bypassed;
  if(set && (table_size = g_hash_table_size(set)))
  {
    // look up the keys this mask can use rather than copying the table, which
    // holds what the user bypassed in any mask
    dt_masks_form_t *const grp =
      dt_masks_get_from_id_ext(piece->pipe->forms, dt_develop_blend_mask_group_id(module, bp));
    if(g_hash_table_lookup(set, GUINT_TO_POINTER(DT_MASKS_REFINE_KEY_GLOBAL)))
    {
      const guint32 gk = DT_MASKS_REFINE_KEY_GLOBAL;
      g_array_append_val(found, gk);
    }
    _refine_bypass_collect_t c = { set, found };
    dt_masks_group_walk(piece->pipe->forms, grp, _refine_bypass_collect, &c);
  }
  dt_pthread_mutex_unlock(&bd->lock);

  const int n = found->len;
  guint32 *keys = (guint32 *)g_array_free(found, n == 0);
  if(n == 0) return;

  qsort(keys, n, sizeof(guint32), _refine_key_compare);
  piece->refine_bypass.keys = keys;
  piece->refine_bypass.nkeys = n;

  dt_print(DT_DEBUG_MASKS,
           "[masks] refine bypass '%s': %d of %u table entries apply to this"
           " mask (mask_id=%d)",
           module->op, n, table_size, dt_develop_blend_mask_group_id(module, bp));
}

static dt_masks_refinement_t _global_refinement(const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_develop_blend_params_t *const bp = piece->blendop_data;
  if(piece->plan.blend_view.suppress
     || ((bp->mask_mode & DEVELOP_MASK_FLEXI)
         && dt_masks_refine_bypass_lookup(&piece->refine_bypass, DT_MASKS_REFINE_KEY_GLOBAL)))
    return (dt_masks_refinement_t){ 0 };

  return (dt_masks_refinement_t){
    .enabled = DT_MASKS_REFINE_GROUP,
    .details = bp->details,
    .feathering_radius = bp->feathering_radius,
    .feathering_guide = bp->feathering_guide,
    .blur_radius = bp->blur_radius,
    .contrast = bp->contrast,
    .brightness = bp->brightness
  };
}

/* May the blend render `mask_id`'s group as this module's blend mask?

   An IOP_FLAGS_NO_MASKS module (retouch, spots) uses its drawn forms itself in
   process() (see pixelpipe_hb.c), so the blend must not render its classic
   drawn mask: it would paint the module's own shapes as a mask.

   Its flexi group is never those shapes: it lives in blend_mask_id, apart
   from the shapes in mask_id (dt_develop_blend_mask_group_id). Do not test the
   flag alone: a parametric mask of such a module lives in a flexi group once
   migrated, and would collapse to a flat opacity. */
gboolean dt_blend_may_render_group(dt_iop_module_t *self,
                                   const dt_develop_mask_mode_t mask_mode)
{
  if(!(self->flags() & IOP_FLAGS_NO_MASKS)) return TRUE;
  return (mask_mode & DEVELOP_MASK_FLEXI) != 0;
}

static size_t _get_post_operations(const dt_masks_refinement_t *r,
                                   const int channels,
                                   const float opacity,
                                   _develop_mask_post_processing operations[3])
{
  const gboolean feather = r->feathering_radius > 0.1f && channels >= 3;
  const gboolean before = r->feathering_guide == DEVELOP_MASK_GUIDE_IN_BEFORE_BLUR
                          || r->feathering_guide == DEVELOP_MASK_GUIDE_OUT_BEFORE_BLUR;
  const gboolean out = r->feathering_guide == DEVELOP_MASK_GUIDE_OUT_BEFORE_BLUR
                       || r->feathering_guide == DEVELOP_MASK_GUIDE_OUT_AFTER_BLUR;
  const _develop_mask_post_processing guide = out ? DEVELOP_MASK_POST_FEATHER_OUT
                                                  : DEVELOP_MASK_POST_FEATHER_IN;

  size_t n = 0;
  if(feather && before) operations[n++] = guide;
  if(r->blur_radius > 0.1f) operations[n++] = DEVELOP_MASK_POST_BLUR;
  if(feather && !before) operations[n++] = guide;
  if(opacity > 1e-4f && (fabsf(r->contrast) >= 0.01f || fabsf(r->brightness) >= 0.01f))
    operations[n++] = DEVELOP_MASK_POST_TONE_CURVE;
  return n;
}

/** Restrict the maximum window width to size of provided data.
    Anything larger is just more maths without output difference.
    Using sqrtf(scale) is a better approach to decrease perceived
    differences (both in darkroom and when exporting in non HQ mode.
*/
static inline int _required_w(const float radius, const float scale, const int maxdim)
{
  return MIN(maxdim, MAX(1, (int)ceilf(2.0f * radius * sqrtf(scale))));
}

/* Reminder: stability of the feathering guide filter depends on input data range
   and signal but also on the chose weight and eps.
*/

static float _get_guide_weight(const dt_dev_pixelpipe_iop_t *piece)
{
  const uint32_t fmode = ((const dt_develop_blend_params_t *)piece->blendop_data)->feather_version;
  const dt_iop_colorspace_type_t cst = dt_develop_blend_colorspace(piece, IOP_CS_NONE);
  if(cst == IOP_CS_RGB)
    return (fmode == 0) ? 100.0f : 10.0f;
  else
    return 1.0f;
}

static float _get_feathering_eps(const dt_dev_pixelpipe_iop_t *piece)
{
  const uint32_t fmode = ((const dt_develop_blend_params_t *)piece->blendop_data)->feather_version;
  const dt_iop_colorspace_type_t cst = dt_develop_blend_colorspace(piece, IOP_CS_NONE);

  return (cst == IOP_CS_RGB && fmode) ? 0.5f : 1.0f;
}

static gboolean _raster_mask(dt_dev_pixelpipe_iop_t *piece, float *mask,
                             const dt_iop_roi_t *roi, const float opacity)
{
  const dt_develop_blend_params_t *const d = piece->blendop_data;
  const dt_dev_pixelpipe_iop_t *const src =
    dt_dev_pixelpipe_raster_source(piece, d->raster_mask_source, d->raster_mask_instance);
  const float *const raster = dt_dev_get_raster_mask(src, d->raster_mask_id, piece);
  if(!raster)
  {
    dt_iop_image_fill(mask, 0.f, roi->width, roi->height, 1);
    return FALSE;
  }

  if(d->raster_mask_invert)
  {
    const size_t count = (size_t)roi->width * roi->height;
    DT_OMP_FOR_SIMD(aligned(mask, raster:64))
    for(size_t i = 0; i < count; i++)
      mask[i] = (1.f - raster[i]) * opacity;
  }
  else
    dt_iop_image_scaled_copy(mask, raster, opacity, roi->width, roi->height, 1);
  return TRUE;
}

static int _mask_step(const dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi,
                      const dt_masks_refinement_t *r, const float opacity,
                      const _develop_mask_post_processing op, const dt_halide_backend_t *backend,
                      halide_buffer_t *input, halide_buffer_t *output)
{
  const float scale = roi->scale / piece->iscale;
  if(op == DEVELOP_MASK_POST_BLUR)
  {
    const dt_halide_gaussian_t g = dt_halide_gaussian(r->blur_radius * scale, DT_IOP_GAUSSIAN_ZERO);
    return backend->mask_blur(input, DT_HALIDE_GAUSSIAN(g), output);
  }
  if(op == DEVELOP_MASK_POST_TONE_CURVE)
    return backend->mask_tone(input, expf(3.f * r->contrast), r->brightness, opacity, output);

  const dt_halide_call_t *const images = piece->blend_images;
  const int w = _required_w(r->feathering_radius, scale, MAX(roi->width, roi->height));
  halide_buffer_t *const guide = op == DEVELOP_MASK_POST_FEATHER_OUT ? images->output : images->input;
  return backend->mask_feather(input, guide, w, _get_feathering_eps(piece), _get_guide_weight(piece), output);
}

static int _refine_plane(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi,
                         const dt_masks_refinement_t *r, const float opacity, dt_halide_buffer_t **plane)
{
  const dt_halide_backend_t *const backend = piece->blend_images ? piece->blend_images->backend
                                                                : dt_halide_backend(NULL);
  _develop_mask_post_processing ops[3];
  const size_t n = _get_post_operations(r, piece->colors, opacity, ops);
  for(size_t i = 0; i < n; i++)
  {
    dt_halide_buffer_t *const result = dt_halide_alloc_channels(backend, roi, 1);
    if(!result) return halide_error_code_out_of_memory;
    const int err = _mask_step(piece, roi, r, opacity, ops[i], backend, &(*plane)->buffer, &result->buffer);
    dt_halide_free(*plane);
    *plane = result;
    if(err) return err;
  }
  return 0;
}

int dt_develop_blend_refine_form_mask(dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t **plane,
                                       const dt_iop_roi_t *roi, const dt_masks_refinement_t *r)
{
  // opacity is applied by the parent group after refinement and inversion
  const int err = _refine_detail(piece, plane, roi, r->details);
  return err ? err : _refine_plane(piece, roi, r, 1.f, plane);
}

static const char *_develop_blend_colorspace_to_str(const dt_develop_blend_colorspace_t type)
{
  switch(type)
  {
    case DEVELOP_BLEND_CS_NONE:         return "BLEND_CS_NONE";
    case DEVELOP_BLEND_CS_RAW:          return "BLEND_CS_RAW";
    case DEVELOP_BLEND_CS_LAB:          return "BLEND_CS_LAB";
    case DEVELOP_BLEND_CS_RGB_DISPLAY:  return "BLEND_CS_RGB_DISPLAY";
    case DEVELOP_BLEND_CS_RGB_SCENE:    return "BLEND_CS_RGB_SCENE";
    default:                            return "invalid BLEND_CS";
  }
}

static void _publish_mask_display(dt_dev_pixelpipe_iop_t *piece, const gboolean uniform_fallback)
{
  const dt_dev_blend_view_t *const view = &piece->plan.blend_view;
  // the empty mask has no overlay, but a requested channel is already in the pixels
  dt_dev_pixelpipe_display_mask_t display = view->mask;
  if(uniform_fallback && (display & DT_DEV_PIXELPIPE_DISPLAY_MASK))
  {
    piece->pipe->mask_display_empty = TRUE;
    display &= ~DT_DEV_PIXELPIPE_DISPLAY_MASK;
  }
  const int visible = DT_DEV_PIXELPIPE_DISPLAY_MASK | DT_DEV_PIXELPIPE_DISPLAY_CHANNEL;
  if(display & visible)
    piece->pipe->mask_display = display;
  else if(view->raster & visible)
    piece->pipe->mask_display = view->raster;
}

// an absent group leaves the module active. A missing stored mask
// applies nowhere, even after inversion
typedef struct _drawn_mask_t
{
  dt_halide_buffer_t *plane;
  float fill;
  gboolean missing;
  gboolean empty;
} _drawn_mask_t;

static _drawn_mask_t _drawn_mask(dt_iop_module_t *self,
                                 dt_dev_pixelpipe_iop_t *piece,
                                 const dt_iop_roi_t *roi_in,
                                 const dt_iop_roi_t *roi_out,
                                 const float details)
{
  const dt_develop_blend_params_t *const d = piece->blendop_data;
  const gboolean draw = (d->mask_mode & (DEVELOP_MASK_MASK | DEVELOP_MASK_FLEXI))
                        && dt_blend_may_render_group(self, d->mask_mode);
  const gboolean inverted = d->mask_combine & DEVELOP_COMBINE_MASKS_POS;
  const gboolean flexi = d->mask_mode & DEVELOP_MASK_FLEXI;
  dt_masks_form_t *const form = draw
    ? dt_masks_get_from_id_ext(piece->pipe->forms, dt_develop_blend_mask_group_id(self, d))
    : NULL;

  gboolean ok = FALSE;
  _drawn_mask_t result = { 0 };
  if(form && (form->points || !flexi))
  {
    gboolean pixels_missing = FALSE;
    result.plane = dt_masks_group_render_roi(self, piece, form, roi_out, &pixels_missing);
    if(piece->process_failed) return result;
    ok = result.plane != NULL;
    if(!ok && (pixels_missing || !flexi))
    {
      result.missing = TRUE;
      // a sidecar may become readable on the next render under the same key
      if(form->points) dt_dev_pixelpipe_cache_request(piece->pipe, piece->iop_order);
    }
    else if(ok && inverted)
    {
      const dt_halide_backend_t *const backend = piece->blend_images->backend;
      dt_halide_buffer_t *const next = dt_halide_alloc_channels(backend, roi_out, 1);
      if(!next || backend->blend_opacity(&result.plane->buffer, 1.f, TRUE, &next->buffer))
        piece->process_failed = TRUE;
      dt_halide_free(result.plane);
      result.plane = next;
    }
  }

  if(!ok && !result.missing)
  {
    result.fill = (draw ? inverted : (d->mask_combine & DEVELOP_COMBINE_INCL)) ? 0.f : 1.f;
    // a uniform overlay would hide the image while placing the first shape
    result.empty = draw && !inverted && feqf(details, 0.f, 1e-6f);
  }
  dt_print_pipe(DT_DEBUG_PIPE, ok ? "blend with form" : "blend without form",
                piece->pipe, self, roi_in, roi_out, "%s, %s%s%s",
                dt_iop_colorspace_to_name(dt_develop_blend_colorspace(piece, IOP_CS_NONE)),
                _develop_blend_colorspace_to_str(d->blend_cst),
                inverted ? ", inverted" : "",
                roi_in->width == roi_out->width && roi_in->height == roi_out->height ? "" : ", roi differ");
  return result;
}

static int _blend_pixels(dt_dev_pixelpipe_iop_t *piece,
                         const dt_halide_backend_t *backend,
                         halide_buffer_t *input,
                         halide_buffer_t *processed,
                         halide_buffer_t *mask,
                         halide_buffer_t *output)
{
  const dt_develop_blend_params_t *const d = piece->blendop_data;
  const int keep_alpha = (piece->pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK) != 0;
  const uint32_t mode = d->blend_mode;
  switch(d->blend_cst)
  {
    case DEVELOP_BLEND_CS_RGB_SCENE:
      return backend->blend_scene(input, processed, mask, mode, exp2f(d->blend_parameter), keep_alpha, output);
    case DEVELOP_BLEND_CS_RGB_DISPLAY:
      return backend->blend_display(input, processed, mask, mode, keep_alpha, output);
    case DEVELOP_BLEND_CS_LAB:
      return backend->blend_lab(input, processed, mask, mode, keep_alpha, output);
    case DEVELOP_BLEND_CS_RAW:
      return backend->blend_raw(input, processed, mask, mode, output);
    default:
      return backend->copy_window(processed, 0, 0, output);
  }
}

static gboolean _blend_profile(dt_dev_pixelpipe_iop_t *piece, dt_iop_order_iccprofile_info_t *profile,
                               const dt_develop_blend_colorspace_t cst)
{
  if(dt_develop_blendif_init_masking_profile(piece, profile, cst)) return TRUE;
  *profile = (dt_iop_order_iccprofile_info_t){
    .matrix_in = { [1] = { .3f, .59f, .11f } },
    .matrix_out_transposed = { { 1.f }, { 0.f, 1.f }, { 0.f, 0.f, 1.f } }
  };
  return FALSE;
}

// only profiles without a matrix require LittleCMS to supply the Lab guide
static dt_halide_buffer_t *_blend_lab_guide(dt_dev_pixelpipe_iop_t *piece, halide_buffer_t *source)
{
  const dt_iop_roi_t roi = { .x = source->dim[0].min, .y = source->dim[1].min,
                             .width = source->dim[0].extent, .height = source->dim[1].extent };
  dt_halide_buffer_t *const lab = dt_halide_alloc(dt_halide_backend(NULL), &roi);
  if(!lab) return NULL;
  halide_buffer_t view = *source;
  if(view.flags & halide_buffer_flag_device_dirty)
  {
    view.host = lab->buffer.host;
    if(halide_copy_to_host(NULL, &view))
    {
      dt_halide_free(lab);
      return NULL;
    }
  }

  dt_iop_colorspace_type_t cst = IOP_CS_RGB;
  dt_ioppr_transform_image_colorspace(piece->module, (const float *)view.host, lab->storage,
                                     roi.width, roi.height, IOP_CS_RGB, IOP_CS_LAB, &cst,
                                     piece->plan.profile);
  if(cst != IOP_CS_LAB)
  {
    dt_halide_free(lab);
    return NULL;
  }
  lab->buffer.flags = halide_buffer_flag_host_dirty;
  return lab;
}

static int _blend_coverage(dt_dev_pixelpipe_iop_t *piece,
                           const dt_develop_blend_params_t *d,
                           const dt_halide_backend_t *backend,
                           halide_buffer_t *input,
                           halide_buffer_t *processed,
                           halide_buffer_t *drawn,
                           halide_buffer_t *mask)
{
  const float opacity = CLIP(d->opacity / 100.f);
  const gboolean inverse = (d->mask_combine & DEVELOP_COMBINE_INV) != 0;
  const gboolean inclusive = (d->mask_combine & DEVELOP_COMBINE_INCL) != 0;
  const gboolean lab = d->blend_cst == DEVELOP_BLEND_CS_LAB;
  const gboolean scene = d->blend_cst == DEVELOP_BLEND_CS_RGB_SCENE;
  if(!lab && !scene && d->blend_cst != DEVELOP_BLEND_CS_RGB_DISPLAY)
    return d->blend_cst == DEVELOP_BLEND_CS_RAW ? backend->blend_opacity(drawn, opacity, inverse, mask)
                                               : backend->blend_opacity(drawn, 1.f, FALSE, mask);

  // an inclusive mask is the complement of the product of the complemented channels
  const uint32_t channels = lab ? DEVELOP_BLENDIF_Lab_MASK : DEVELOP_BLENDIF_RGB_MASK;
  const uint32_t flags = d->blendif ^ (inclusive ? channels << 16 : 0);
  if(!(d->mask_mode & DEVELOP_MASK_CONDITIONAL))
    return backend->blend_opacity(drawn, opacity, inverse, mask);
  if((flags >> 16) & ~flags & channels)
    return backend->blend_fill(inverse != inclusive ? opacity : 0.f, mask);
  if(!(flags & channels))
    return backend->blend_opacity(drawn, opacity, inverse, mask);

  dt_iop_order_iccprofile_info_t profile;
  if(!lab && !_blend_profile(piece, &profile, d->blend_cst) && scene)
    return backend->blend_opacity(drawn, 1.f, FALSE, mask);

  float limits[DEVELOP_BLENDIF_SIZE * DEVELOP_BLENDIF_PARAMETER_ITEMS] DT_ALIGNED_ARRAY;
  dt_develop_blendif_process_parameters(limits, d);
  dt_halide_buffer_t *const parameters = dt_halide_table(limits, G_N_ELEMENTS(limits));
  const uint32_t polar = scene ? flags & (DEVELOP_BLENDIF_RGB_MASK & 0xff00) : 0;
  const gboolean gray = flags & ((1u << DEVELOP_BLENDIF_GRAY_in) | (1u << DEVELOP_BLENDIF_GRAY_out));
  int err;
#define MASK_ARGS input, processed, drawn, &parameters->buffer, flags, inclusive, inverse != inclusive, opacity
#define RGB_ARGS DT_HALIDE_RGB(profile.matrix_in[1]), DT_HALIDE_MATRIX(profile.matrix_out_transposed), polar != 0
  if(lab)
    err = backend->blend_mask_lab(MASK_ARGS, mask);
  else if(polar && !dt_is_valid_colormatrix(profile.matrix_out_transposed[0][0]))
  {
    const gboolean need_in = polar & ~DEVELOP_BLENDIF_OUTPUT_MASK;
    const gboolean need_out = polar & DEVELOP_BLENDIF_OUTPUT_MASK;
    dt_halide_buffer_t *const a = need_in ? _blend_lab_guide(piece, input) : NULL;
    dt_halide_buffer_t *const b = need_out ? _blend_lab_guide(piece, processed) : NULL;
    err = (need_in && !a) || (need_out && !b) ? -1
      : backend->blend_mask_icc(MASK_ARGS, DT_HALIDE_RGB(profile.matrix_in[1]),
                                a ? &a->buffer : &b->buffer, b ? &b->buffer : &a->buffer, mask);
    dt_halide_free(a);
    dt_halide_free(b);
  }
  else if((polar || gray) && profile.nonlinearlut)
  {
    const dt_halide_trc_t trc = dt_halide_trc(DT_HALIDE_RGB(profile.lut_in), profile.lutsize);
    err = backend->blend_mask_rgb_trc(MASK_ARGS, RGB_ARGS,
                                      DT_HALIDE_TRC(trc, profile.unbounded_coeffs_in), mask);
    dt_halide_trc_free(trc);
  }
  else
    err = backend->blend_mask_rgb(MASK_ARGS, RGB_ARGS, mask);
#undef RGB_ARGS
#undef MASK_ARGS
  dt_halide_free(parameters);
  return err;
}

static int _blend_channel(dt_dev_pixelpipe_iop_t *piece,
                          const dt_halide_backend_t *backend,
                          halide_buffer_t *input,
                          halide_buffer_t *processed,
                          halide_buffer_t *mask,
                          halide_buffer_t *output)
{
  const dt_develop_blend_params_t *const d = piece->blendop_data;
  if(d->blend_cst == DEVELOP_BLEND_CS_RAW) return backend->blend_fill(0.f, output);
  const dt_iop_gui_blendif_channel_t *ch = dt_develop_blendif_channels_for_csp(d->blend_cst);
  if(!ch) return backend->copy_window(processed, 0, 0, output);
  const int display = piece->plan.blend_view.mask & DT_DEV_PIXELPIPE_DISPLAY_ANY;
  const gboolean out = (display & DT_DEV_PIXELPIPE_DISPLAY_OUTPUT) != 0;
  while(ch->label && ch->display_channel != (display & ~DT_DEV_PIXELPIPE_DISPLAY_OUTPUT)) ch++;
  const int channel = ch->label ? ch->param_channels[0] : DEVELOP_BLENDIF_unused;
  const float scale = ch->boost_factor_enabled ? 1.f / exp2f(d->blendif_boost_factors[ch->param_channels[out]]) : 1.f;
  const gboolean lab = d->blend_cst == DEVELOP_BLEND_CS_LAB;
  const float offset = lab && (channel == DEVELOP_BLENDIF_A_in || channel == DEVELOP_BLENDIF_B_in) ? .5f : 0.f;
  const gboolean keep_alpha = (piece->pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK) != 0;
  halide_buffer_t *const source = out ? processed : input;

  dt_iop_order_iccprofile_info_t rgb;
  const dt_iop_order_iccprofile_info_t *profile;
  if(lab)
    profile = dt_ioppr_get_pipe_work_profile_info(piece->pipe);
  else
  {
    _blend_profile(piece, &rgb, d->blend_cst);
    profile = &rgb;
  }
  const gboolean polar = d->blend_cst == DEVELOP_BLEND_CS_RGB_SCENE && channel >= DEVELOP_BLENDIF_Jz_in;
  const gboolean nonlinear = profile && profile->nonlinearlut && (lab || polar || channel == DEVELOP_BLENDIF_GRAY_in);
  dt_halide_trc_t trc = { 0 };
  if(nonlinear) trc = dt_halide_trc(DT_HALIDE_RGB(profile->lut_in), profile->lutsize);
  int err;
#define CHANNEL_ARGS input, source, mask, channel, keep_alpha, scale, offset
#define TRC_ARGS DT_HALIDE_TRC(trc, profile->unbounded_coeffs_in)
  if(lab)
  {
    const float (*matrix)[4] = profile ? profile->matrix_in_transposed : sRGB_to_xyz_transposed;
    err = nonlinear ? backend->blend_channel_lab_trc(CHANNEL_ARGS, DT_HALIDE_MATRIX(matrix), TRC_ARGS, output)
                    : backend->blend_channel_lab(CHANNEL_ARGS, DT_HALIDE_MATRIX(matrix), output);
  }
  else
  {
#define RGB_ARGS DT_HALIDE_RGB(rgb.matrix_in[1]), DT_HALIDE_MATRIX(rgb.matrix_out_transposed), polar
    err = nonlinear ? backend->blend_channel_rgb_trc(CHANNEL_ARGS, RGB_ARGS, TRC_ARGS, output)
                    : backend->blend_channel_rgb(CHANNEL_ARGS, RGB_ARGS, output);
#undef RGB_ARGS
  }
#undef TRC_ARGS
#undef CHANNEL_ARGS
  if(nonlinear) dt_halide_trc_free(trc);
  return err;
}

int dt_develop_blendif_make_mask(dt_dev_pixelpipe_iop_t *piece, const dt_develop_blend_params_t *d,
                                 const dt_iop_roi_t *roi, dt_halide_buffer_t *mask)
{
  const dt_halide_call_t *const images = piece->blend_images;
  const dt_halide_backend_t *const backend = images->backend;
  dt_halide_buffer_t *const drawn = dt_halide_alloc_channels(backend, roi, 1);
  if(!drawn) return halide_error_code_out_of_memory;
  int err = backend->blend_fill(1.f, &drawn->buffer);
  if(!err) err = _blend_coverage(piece, d, backend, images->input, images->output, &drawn->buffer, &mask->buffer);
  dt_halide_free(drawn);
  return err;
}

static int _make_coverage(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *in, const dt_iop_roi_t *out,
                          dt_halide_buffer_t **plane, gboolean *empty)
{
  const dt_develop_blend_params_t *const d = piece->blendop_data;
  const dt_halide_call_t *const images = piece->blend_images;
  const dt_halide_backend_t *const backend = images->backend;
  const dt_masks_refinement_t r = _global_refinement(piece);
  const float opacity = CLIP(d->opacity / 100.f);
  const gboolean uniform = d->mask_mode == DEVELOP_MASK_ENABLED || piece->plan.blend_view.suppress;
  const gboolean raster = !uniform && (d->mask_mode & DEVELOP_MASK_RASTER);
  _drawn_mask_t shape = { .fill = opacity };
  if(!uniform && !raster)
    shape = _drawn_mask(piece->module, piece, in, out, r.details);
  *plane = shape.plane;
  *empty = shape.empty;
  if(piece->process_failed) return halide_error_code_generic_error;

  int err = 0;
  if(!*plane)
  {
    const dt_halide_backend_t *const base = raster ? dt_halide_backend(NULL) : backend;
    *plane = dt_halide_alloc_channels(base, out, 1);
    if(!*plane) return halide_error_code_out_of_memory;
    if(raster)
    {
      const gboolean available = _raster_mask(piece, (*plane)->storage, out, opacity);
      (*plane)->buffer.flags = halide_buffer_flag_host_dirty;
      if(!available) return _refine_plane(piece, out, &r, opacity, plane);
    }
    else
      err = base->blend_fill(shape.missing ? 0.f : shape.fill, &(*plane)->buffer);
  }
  if(!err) err = _refine_detail(piece, plane, out, r.details);
  if(err || uniform) return err;

  // a missing stored mask stays empty even if the requested combination inverts it
  if(!raster && !shape.missing)
  {
    dt_halide_buffer_t *const result = dt_halide_alloc_channels(backend, out, 1);
    if(!result) return halide_error_code_out_of_memory;
    err = _blend_coverage(piece, d, backend, images->input, images->output, &(*plane)->buffer, &result->buffer);
    dt_halide_free(*plane);
    *plane = result;
    if(err) return err;
  }
  return _refine_plane(piece, out, &r, opacity, plane);
}

int dt_develop_blend_halide(dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *images,
                            dt_halide_buffer_t *result, const dt_iop_roi_t *in, const dt_iop_roi_t *out)
{
  const dt_iop_roi_t window = dt_iop_roi_relative(in, out);
  if(window.x < 0 || window.y < 0 || window.x + out->width > in->width || window.y + out->height > in->height)
    return halide_error_code_access_out_of_bounds;

  dt_halide_buffer_t *plane = NULL;
  gboolean empty = FALSE;
  piece->blend_images = images;
  int err = _make_coverage(piece, in, out, &plane, &empty);
  piece->blend_images = NULL;
  if(!err)
  {
    const gboolean channel = piece->plan.blend_view.mask & DT_DEV_PIXELPIPE_DISPLAY_ANY;
    err = (channel ? _blend_channel : _blend_pixels)(piece, images->backend, images->input,
                                                    images->output, &plane->buffer, &result->buffer);
  }

  float *retained = NULL;
  if(!err && dt_iop_is_raster_mask_stored(piece, BLEND_RASTER_ID))
  {
    retained = g_steal_pointer(&plane->storage);
    if(!retained)
    {
      retained = dt_iop_image_alloc(out->width, out->height, 1);
      err = retained ? dt_halide_download(plane, retained) : halide_error_code_out_of_memory;
    }
  }
  dt_halide_free(plane);
  if(!err) _publish_mask_display(piece, empty);
  if(!err && retained)
    dt_iop_piece_set_raster(piece, retained, in, out);
  else
    dt_iop_piece_clear_raster(piece, retained);
  return err;
}

void dt_develop_blend_process(dt_iop_module_t *self, dt_dev_pixelpipe_iop_t *piece,
                              const void *ivoid, void *ovoid,
                              const dt_iop_roi_t *in, const dt_iop_roi_t *out)
{
  const dt_halide_backend_t *const backend = dt_halide_backend(NULL);
  dt_halide_buffer_t src, dst;
  dt_halide_bind_channels(&src, in, (void *)ivoid, piece->colors);
  dt_halide_bind_channels(&dst, out, ovoid, piece->colors);
  const dt_halide_call_t images = { backend, &src.buffer, &dst.buffer };
  dt_halide_buffer_t *const result = dt_halide_alloc_channels(backend, out, piece->colors);
  if(!result || dt_develop_blend_halide(piece, &images, result, in, out))
    piece->process_failed = TRUE;
  else
    dt_iop_image_copy_by_size(ovoid, result->storage, out->width, out->height, piece->colors);
  dt_halide_free(result);
}

/** blend version */
int dt_develop_blend_version(void)
{
  return DEVELOP_BLEND_VERSION;
}

void tiling_callback_blendop(dt_iop_module_t *self,
                             dt_dev_pixelpipe_iop_t *piece,
                             const dt_iop_roi_t *roi_in,
                             const dt_iop_roi_t *roi_out,
                             dt_develop_tiling_t *tiling)
{
  tiling->factor = 0.0f;
  tiling->maxbuf = 1.0f;
  tiling->overhead = 0;
  tiling->overlap = 0;
  tiling->align = 1;

  dt_develop_blend_params_t *const bldata = piece->blendop_data;
  if(bldata == NULL)
    return;

  if(bldata->details != 0.0f)
  {
    // details mask requires 2 additional quarter buffers of details data size
    // so normalize to roi_size
    dt_dev_detail_mask_t *details = &piece->pipe->scharr;
    if(details->data)
      tiling->factor = 0.5f * (float)(details->roi.width * details->roi.height) / (roi_in->width * roi_in->height);
  }

  if(bldata->feathering_radius > 0.1f) // we don't feather below that
  {
    tiling->factor = MAX(tiling->factor, 18.0f * 0.25f); // we need all 18 intermediate guided filter mask buffers

    tiling->factor += 1.5f; // in + (guide, tmp) + two quarter buffers for the mask
  }

  const float outnorm = (float)(roi_out->width * roi_out->height) / (roi_in->width * roi_in->height);
  tiling->factor += outnorm;
}

/** check if content of params is all zero, indicating a
   non-initialized set of blend parameters which needs special care. */
static gboolean _develop_blend_params_is_all_zero(const void *params, const size_t length)
{
  const char *data = (const char *)params;

  for(size_t k = 0; k < length; k++)
    if(data[k]) return FALSE;

  return TRUE;
}

static dt_develop_blend_mode_t _blend_legacy_blend_mode(const dt_develop_blend_mode_t legacy_blend_mode)
{
  dt_develop_blend_mode_t blend_mode = legacy_blend_mode & DEVELOP_BLEND_MODE_MASK;
  gboolean blend_reverse = FALSE;
  switch(blend_mode) {
    case DEVELOP_BLEND_NORMAL_OBSOLETE:
      blend_mode = DEVELOP_BLEND_BOUNDED;
      break;
    case DEVELOP_BLEND_INVERSE_OBSOLETE:
      blend_mode = DEVELOP_BLEND_BOUNDED;
      blend_reverse = TRUE;
      break;
    case DEVELOP_BLEND_DISABLED_OBSOLETE:
    case DEVELOP_BLEND_UNBOUNDED_OBSOLETE:
      blend_mode = DEVELOP_BLEND_NORMAL2;
      break;
    case DEVELOP_BLEND_MULTIPLY_REVERSE_OBSOLETE:
      blend_mode = DEVELOP_BLEND_MULTIPLY;
      blend_reverse = TRUE;
      break;
    default:
      break;
  }
  return (blend_reverse ? DEVELOP_BLEND_REVERSE : 0) | blend_mode;
}

static void _fix_masks_combine(dt_develop_blend_params_t *bp)
{
  // only for drawn masks where DEVELOP_COMBINE_INV has been
  // deprecated.

  if(bp->mask_mode & DEVELOP_MASK_MASK)
  {
    // if set we replace it with DEVELOP_COMBINE_MASKS_POS
    // both DEVELOP_COMBINE_INV & DEVELOP_COMBINE_MASKS_POS are giving
    // the very same result.
    const gboolean m_inv = bp->mask_combine & DEVELOP_COMBINE_INV;
    const gboolean m_pos = bp->mask_combine & DEVELOP_COMBINE_MASKS_POS;

    if(m_inv && !m_pos)
    {
      // remove INV add POS to give the same effect
      bp->mask_combine &= ~DEVELOP_COMBINE_INV;
      bp->mask_combine |= DEVELOP_COMBINE_MASKS_POS;
    }
    else if(m_inv && m_pos)
    {
      // both set, remove INV and remove POS, invert of invert is a nop
      bp->mask_combine &= ~DEVELOP_COMBINE_INV;
      bp->mask_combine &= ~DEVELOP_COMBINE_MASKS_POS;
    }
  }
}

static void _fix_raster_blend(dt_develop_blend_params_t *n)
{
  if(n->mask_mode & DEVELOP_MASK_RASTER)
  {
    n->details = 0.0f;
    n->feathering_radius = 0.0f;
    n->blur_radius = 0.0f;
    n->contrast = 0.0f;
    n->brightness = 0.0f;
    n->feathering_guide = DEVELOP_MASK_GUIDE_IN_AFTER_BLUR;
  }
}

/** update the blendop params layout to the current version.
    dt_develop_blend_legacy_params_ext() below then migrates the mask */
static gboolean _develop_blend_legacy_params_convert(dt_iop_module_t *module,
                                                      const void *const old_params,
                                                      const int old_version,
                                                      void *new_params,
                                                      const int new_version,
                                                      const int length)
{
  // edits before version 10 default to a display referred workflow
  dt_develop_blend_colorspace_t cst = _blend_default_module_blend_colorspace(module, 0);

  dt_develop_blend_params_t default_display_blend_params;
  dt_develop_blend_init_blend_parameters(&default_display_blend_params, cst);

  // first deal with all-zero parameter sets, regardless of version
  // number.  these occurred in previous darktable versions when
  // modules without blend support stored zero-initialized data in
  // history stack. that's no problem unless the module gets blend
  // support later (e.g. module exposure).  remedy: we simply
  // initialize with the current default blend params in this case.
  if(_develop_blend_params_is_all_zero(old_params, length))
  {
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params;
    return FALSE;
  }

  if(old_version == 1 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 1 */
    typedef struct dt_develop_blend_params1_t
    {
      uint32_t mode;
      float opacity;
      dt_mask_id_t mask_id;
    } dt_develop_blend_params1_t;

    if(length != sizeof(dt_develop_blend_params1_t)) return TRUE;

    dt_develop_blend_params1_t *o = (dt_develop_blend_params1_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = (o->mode == DEVELOP_BLEND_DISABLED_OBSOLETE)
      ? DEVELOP_MASK_DISABLED
      : DEVELOP_MASK_ENABLED;
    n->blend_mode = _blend_legacy_blend_mode(o->mode);
    n->opacity = o->opacity;
    n->mask_id = o->mask_id;
    n->feather_version = 0;
    return FALSE;
  }

  if(old_version == 2 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 2 */
    typedef struct dt_develop_blend_params2_t
    {
      /** blending mode */
      uint32_t mode;
      /** mixing opacity */
      float opacity;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** blendif parameters */
      float blendif_parameters[4 * 8];
    } dt_develop_blend_params2_t;

    if(length != sizeof(dt_develop_blend_params2_t)) return TRUE;

    dt_develop_blend_params2_t *o = (dt_develop_blend_params2_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = (o->mode == DEVELOP_BLEND_DISABLED_OBSOLETE)
      ? DEVELOP_MASK_DISABLED
      : DEVELOP_MASK_ENABLED;
    n->mask_mode |= ((o->blendif & (1u << DEVELOP_BLENDIF_active))
                     && (n->mask_mode == DEVELOP_MASK_ENABLED))
      ? DEVELOP_MASK_CONDITIONAL
      : 0;
    n->blend_mode = _blend_legacy_blend_mode(o->mode);
    n->opacity = o->opacity;
    n->mask_id = o->mask_id;
    n->blendif = o->blendif & 0xff; // only just in case: knock out all bits
                                    // which were undefined in version
                                    // 2; also switch off old "active" bit
    for(int i = 0; i < (4 * 8); i++) n->blendif_parameters[i] = o->blendif_parameters[i];

    n->feather_version = 0;
    return FALSE;
  }

  if(old_version == 3 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 3 */
    typedef struct dt_develop_blend_params3_t
    {
      /** blending mode */
      uint32_t mode;
      /** mixing opacity */
      float opacity;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
    } dt_develop_blend_params3_t;

    if(length != sizeof(dt_develop_blend_params3_t)) return TRUE;

    dt_develop_blend_params3_t *o = (dt_develop_blend_params3_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = (o->mode == DEVELOP_BLEND_DISABLED_OBSOLETE)
      ? DEVELOP_MASK_DISABLED
      : DEVELOP_MASK_ENABLED;
    n->mask_mode |= ((o->blendif & (1u << DEVELOP_BLENDIF_active))
                     && (n->mask_mode == DEVELOP_MASK_ENABLED))
      ? DEVELOP_MASK_CONDITIONAL
      : 0;
    n->blend_mode = _blend_legacy_blend_mode(o->mode);
    n->opacity = o->opacity;
    n->mask_id = o->mask_id;
    // knock out old unused "active" flag
    n->blendif = o->blendif & ~(1u << DEVELOP_BLENDIF_active);
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);

    n->feather_version = 0;
    return FALSE;
  }

  if(old_version == 4 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 4 */
    typedef struct dt_develop_blend_params4_t
    {
      /** blending mode */
      uint32_t mode;
      /** mixing opacity */
      float opacity;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** blur radius */
      float radius;
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
    } dt_develop_blend_params4_t;

    if(length != sizeof(dt_develop_blend_params4_t)) return TRUE;

    dt_develop_blend_params4_t *o = (dt_develop_blend_params4_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = (o->mode == DEVELOP_BLEND_DISABLED_OBSOLETE)
      ? DEVELOP_MASK_DISABLED
      : DEVELOP_MASK_ENABLED;
    n->mask_mode |= ((o->blendif & (1u << DEVELOP_BLENDIF_active))
                     && (n->mask_mode == DEVELOP_MASK_ENABLED))
      ? DEVELOP_MASK_CONDITIONAL
      : 0;
    n->blend_mode = _blend_legacy_blend_mode(o->mode);
    n->opacity = o->opacity;
    n->mask_id = o->mask_id;
    n->blur_radius = o->radius;
    // knock out old unused "active" flag
    n->blendif = o->blendif & ~(1u << DEVELOP_BLENDIF_active);
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    n->feather_version = 0;
    return FALSE;
  }

  if(old_version == 5 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 5 (identical to version 6)*/
    typedef struct dt_develop_blend_params5_t
    {
      /** what kind of masking to use: off, non-mask (uniformly),
       * hand-drawn mask and/or conditional mask */
      uint32_t mask_mode;
      /** blending mode */
      uint32_t blend_mode;
      /** mixing opacity */
      float opacity;
      /** how masks are combined */
      uint32_t mask_combine;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** blur radius */
      float radius;
      /** some reserved fields for future use */
      uint32_t reserved[4];
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
    } dt_develop_blend_params5_t;

    if(length != sizeof(dt_develop_blend_params5_t)) return TRUE;

    dt_develop_blend_params5_t *o = (dt_develop_blend_params5_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = o->mask_mode;
    n->blend_mode = _blend_legacy_blend_mode(o->blend_mode);
    n->opacity = o->opacity;
    n->mask_combine = o->mask_combine;
    n->mask_id = o->mask_id;
    n->blur_radius = o->radius;
    // this is needed as version 5 contained a bug which screwed up history
    // stacks of even older
    // versions. potentially bad history stacks can be identified by an active
    // bit no. 32 in blendif.
    n->blendif = (o->blendif & (1u << DEVELOP_BLENDIF_active)
                  ? o->blendif | 31
                  : o->blendif)
      & ~(1u << DEVELOP_BLENDIF_active);
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    n->feather_version = 0;
    _fix_masks_combine(n);
    return FALSE;
  }

  if(old_version == 6 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 6 (identical to version 7) */
    typedef struct dt_develop_blend_params6_t
    {
      /** what kind of masking to use: off, non-mask (uniformly),
       * hand-drawn mask and/or conditional mask */
      uint32_t mask_mode;
      /** blending mode */
      uint32_t blend_mode;
      /** mixing opacity */
      float opacity;
      /** how masks are combined */
      uint32_t mask_combine;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** blur radius */
      float radius;
      /** some reserved fields for future use */
      uint32_t reserved[4];
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
    } dt_develop_blend_params6_t;

    if(length != sizeof(dt_develop_blend_params6_t)) return TRUE;

    dt_develop_blend_params6_t *o = (dt_develop_blend_params6_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = o->mask_mode;
    n->blend_mode = _blend_legacy_blend_mode(o->blend_mode);
    n->opacity = o->opacity;
    n->mask_combine = o->mask_combine;
    n->mask_id = o->mask_id;
    n->blur_radius = o->radius;
    n->blendif = o->blendif;
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    n->feather_version = 0;
    _fix_masks_combine(n);
    return FALSE;
  }

  if(old_version == 7 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 7 */
    typedef struct dt_develop_blend_params7_t
    {
      /** what kind of masking to use: off, non-mask (uniformly),
       * hand-drawn mask and/or conditional mask */
      uint32_t mask_mode;
      /** blending mode */
      uint32_t blend_mode;
      /** mixing opacity */
      float opacity;
      /** how masks are combined */
      uint32_t mask_combine;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** blur radius */
      float radius;
      /** some reserved fields for future use */
      uint32_t reserved[4];
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
    } dt_develop_blend_params7_t;

    if(length != sizeof(dt_develop_blend_params7_t)) return TRUE;

    dt_develop_blend_params7_t *o = (dt_develop_blend_params7_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = o->mask_mode;
    n->blend_mode = _blend_legacy_blend_mode(o->blend_mode);
    n->opacity = o->opacity;
    n->mask_combine = o->mask_combine;
    n->mask_id = o->mask_id;
    n->blur_radius = o->radius;
    n->blendif = o->blendif;
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    n->feather_version = 0;
    _fix_masks_combine(n);
    return FALSE;
  }

  if(old_version == 8 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 8 */
    typedef struct dt_develop_blend_params8_t
    {
      /** what kind of masking to use: off, non-mask (uniformly),
       * hand-drawn mask and/or conditional mask */
      uint32_t mask_mode;
      /** blending mode */
      uint32_t blend_mode;
      /** mixing opacity */
      float opacity;
      /** how masks are combined */
      uint32_t mask_combine;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** feathering radius */
      float feathering_radius;
      /** feathering guide */
      uint32_t feathering_guide;
      /** blur radius */
      float blur_radius;
      /** mask contrast enhancement */
      float contrast;
      /** mask brightness adjustment */
      float brightness;
      /** some reserved fields for future use */
      uint32_t reserved[4];
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
    } dt_develop_blend_params8_t;

    if(length != sizeof(dt_develop_blend_params8_t)) return TRUE;

    dt_develop_blend_params8_t *o = (dt_develop_blend_params8_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = o->mask_mode;
    n->blend_mode = _blend_legacy_blend_mode(o->blend_mode);
    n->opacity = o->opacity;
    n->mask_combine = o->mask_combine;
    n->mask_id = o->mask_id;
    n->blendif = o->blendif;
    n->feathering_radius = o->feathering_radius;
    n->feathering_guide = o->feathering_guide;
    n->blur_radius = o->blur_radius;
    n->contrast = o->contrast;
    n->brightness = o->brightness;
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    n->feather_version = 0;
    _fix_masks_combine(n);
    return FALSE;
  }

  if(old_version == 9 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 9 */
    typedef struct dt_develop_blend_params9_t
    {
      /** what kind of masking to use: off, non-mask (uniformly),
       *  hand-drawn mask and/or conditional mask or raster mask */
      uint32_t mask_mode;
      /** blending mode */
      uint32_t blend_mode;
      /** mixing opacity */
      float opacity;
      /** how masks are combined */
      uint32_t mask_combine;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** feathering radius */
      float feathering_radius;
      /** feathering guide */
      uint32_t feathering_guide;
      /** blur radius */
      float blur_radius;
      /** mask contrast enhancement */
      float contrast;
      /** mask brightness adjustment */
      float brightness;
      /** some reserved fields for future use */
      uint32_t reserved[4];
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
      dt_dev_operation_t raster_mask_source;
      int raster_mask_instance;
      dt_mask_id_t raster_mask_id;
      gboolean raster_mask_invert;
    } dt_develop_blend_params9_t;

    if(length != sizeof(dt_develop_blend_params9_t)) return TRUE;

    dt_develop_blend_params9_t *o = (dt_develop_blend_params9_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = o->mask_mode;
    n->blend_mode = _blend_legacy_blend_mode(o->blend_mode);
    n->opacity = o->opacity;
    n->mask_combine = o->mask_combine;
    n->mask_id = o->mask_id;
    n->blendif = o->blendif;
    n->feathering_radius = o->feathering_radius;
    n->feathering_guide = o->feathering_guide;
    n->blur_radius = o->blur_radius;
    n->contrast = o->contrast;
    n->brightness = o->brightness;
    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    memcpy(n->raster_mask_source, o->raster_mask_source,
           sizeof(n->raster_mask_source));
    n->raster_mask_instance = o->raster_mask_instance;
    n->raster_mask_id = o->raster_mask_source[0] ? o->raster_mask_id : INVALID_MASKID;
    n->raster_mask_invert = o->raster_mask_invert;
    n->feather_version = 0;
    _fix_masks_combine(n);
    _fix_raster_blend(n);
    return FALSE;
  }

  if(old_version == 10 && new_version == DEVELOP_BLEND_VERSION)
  {
    /** blend legacy parameters version 10 */
    typedef struct dt_develop_blend_params10_t
    {
      /** what kind of masking to use: off, non-mask (uniformly),
       *  hand-drawn mask and/or conditional mask or raster mask */
      uint32_t mask_mode;
      /** blending color space type */
      int32_t blend_cst;
      /** blending mode */
      uint32_t blend_mode;
      /** parameter for the blending */
      float blend_parameter;
      /** mixing opacity */
      float opacity;
      /** how masks are combined */
      uint32_t mask_combine;
      /** id of mask in current pipeline */
      dt_mask_id_t mask_id;
      /** blendif mask */
      uint32_t blendif;
      /** feathering radius */
      float feathering_radius;
      /** feathering guide */
      uint32_t feathering_guide;
      /** blur radius */
      float blur_radius;
      /** mask contrast enhancement */
      float contrast;
      /** mask brightness adjustment */
      float brightness;
      /** some reserved fields for future use */
      uint32_t reserved[4];
      /** blendif parameters */
      float blendif_parameters[4 * DEVELOP_BLENDIF_SIZE];
      float blendif_boost_factors[DEVELOP_BLENDIF_SIZE];
      dt_dev_operation_t raster_mask_source;
      int raster_mask_instance;
      dt_mask_id_t raster_mask_id;
      gboolean raster_mask_invert;
    } dt_develop_blend_params10_t;

    if(length != sizeof(dt_develop_blend_params10_t)) return TRUE;

    dt_develop_blend_params10_t *o = (dt_develop_blend_params10_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = default_display_blend_params; // start with a fresh copy of default parameters
    n->mask_mode = o->mask_mode;
    n->blend_cst = o->blend_cst;
    n->blend_mode = _blend_legacy_blend_mode(o->blend_mode);
    n->blend_parameter = o->blend_parameter;
    n->opacity = o->opacity;
    n->mask_combine = o->mask_combine;
    n->mask_id = o->mask_id;
    n->blendif = o->blendif;
    n->feathering_radius = o->feathering_radius;
    n->feathering_guide = o->feathering_guide;
    n->blur_radius = o->blur_radius;
    n->contrast = o->contrast;
    n->brightness = o->brightness;
    // fix intermediate devel versions for details mask and initialize
    // n->details to proper values if something was wrong
    memcpy(&n->details, &o->reserved, sizeof(float));
    if(dt_isnan(n->details)) n->details = 0.0f;
    n->details = fminf(1.0f, fmaxf(-1.0f, n->details));

    memcpy(n->blendif_parameters, o->blendif_parameters,
           sizeof(float) * 4 * DEVELOP_BLENDIF_SIZE);
    memcpy(n->blendif_boost_factors, o->blendif_boost_factors,
           sizeof(float) * DEVELOP_BLENDIF_SIZE);
    memcpy(n->raster_mask_source, o->raster_mask_source,
           sizeof(n->raster_mask_source));
    n->raster_mask_instance = o->raster_mask_instance;
    n->raster_mask_id = o->raster_mask_source[0] ? o->raster_mask_id : INVALID_MASKID;
    n->raster_mask_invert = o->raster_mask_invert;
    n->feather_version = 0;

    _fix_masks_combine(n);
    _fix_raster_blend(n);
    return FALSE;
  }
  if(old_version == 11 && new_version == DEVELOP_BLEND_VERSION)
  {
    if(length != sizeof(dt_develop_blend_params_t)) return TRUE;

    dt_develop_blend_params_t *o = (dt_develop_blend_params_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = *o;
    _fix_masks_combine(n);
    n->raster_mask_id = o->raster_mask_source[0] ? o->raster_mask_id : INVALID_MASKID;
    n->feather_version = 0;
    _fix_raster_blend(n);
    return FALSE;
  }
  if(old_version == 12 && new_version == DEVELOP_BLEND_VERSION)
  {
    if(length != sizeof(dt_develop_blend_params_t)) return TRUE;

    dt_develop_blend_params_t *o = (dt_develop_blend_params_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = *o;
    n->raster_mask_id = o->raster_mask_source[0] ? o->raster_mask_id : INVALID_MASKID;
    n->feather_version = 0;
    _fix_raster_blend(n);
    return FALSE;
  }
  if(old_version == 13 && new_version == DEVELOP_BLEND_VERSION)
  {
    if(length != sizeof(dt_develop_blend_params_t)) return TRUE;

    dt_develop_blend_params_t *o = (dt_develop_blend_params_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = *o;
    _fix_raster_blend(n);
    return FALSE;
  }
  if(old_version == 14 && new_version == DEVELOP_BLEND_VERSION)
  {
    if(length != sizeof(dt_develop_blend_params_t)) return TRUE;

    dt_develop_blend_params_t *o = (dt_develop_blend_params_t *)old_params;
    dt_develop_blend_params_t *n = new_params;

    *n = *o;
    return FALSE;
  }

  return TRUE;
}

gboolean dt_develop_blend_legacy_params_ext(dt_iop_module_t *module,
                                            const void *const old_params,
                                            const int old_version,
                                            void *new_params,
                                            const int new_version,
                                            const int length,
                                            const int history_num)
{
  const gboolean failed = _develop_blend_legacy_params_convert(module, old_params, old_version,
                                                                new_params, new_version, length);
  if(failed) return TRUE;

  // every conversion goes to the current version, so new_params has the
  // current layout, maybe with a classic mask_mode, whatever version it came
  // from. Migration cannot fail
  dt_develop_blend_params_t *n = new_params;
  // a reserved field before, which older versions do not keep zero
  n->blend_mask_id = NO_MASKID;
  dt_masks_migrate_classic_to_flexi(module, n, history_num);
  // every conversion is from a version older than the lock, whose reserved
  // field it took over
  n->mask_lock = 0;
  return FALSE;
}

gboolean dt_develop_blend_params_read(dt_iop_module_t *module,
                                      const void *const blob,
                                      const int length,
                                      const int version,
                                      dt_develop_blend_params_t *bp,
                                      const int history_num,
                                      const gboolean ignore_mask,
                                      gboolean *converted)
{
  if(converted) *converted = FALSE;
  if(!blob || length <= 0) return TRUE;

  // a mask that is not kept must leave no form behind, and migration creates
  // forms only for a module with an image (dt_masks_migrate_classic_to_flexi())
  dt_develop_t *const dev = module ? module->dev : NULL;
  if(ignore_mask && module) module->dev = NULL;

  gboolean failed = FALSE;
  if(version != DEVELOP_BLEND_VERSION)
  {
    // no tail: only this version writes one
    failed = dt_develop_blend_legacy_params_ext(module, blob, version, bp,
                                                DEVELOP_BLEND_VERSION, length, history_num);
    if(!failed && converted) *converted = TRUE;
  }
  else
  {
    GList *forms = NULL;
    failed = !dt_masks_blend_blob_decode(blob, length, bp, &forms);
    if(forms && (ignore_mask || (module && (module->flags() & IOP_FLAGS_NO_MASKS))))
    {
      // the shapes of a module that has no mask are its own content,
      // referenced by id from its params, which fresh ids would break
      if(!ignore_mask)
        dt_print(DT_DEBUG_ALWAYS, "[blend] '%s': mask forms of a module without masks ignored",
                 module->op);
      g_list_free_full(forms, (GDestroyNotify)dt_masks_free_form);
    }
    else if(forms)
      dt_masks_import_stored_forms(module, bp, forms, history_num);
    else if(!failed && !ignore_mask
            && dt_develop_blend_migrate_classic_mask(module, bp, history_num) && converted)
      *converted = TRUE;
  }

  if(module) module->dev = dev;
  return failed;
}

gboolean dt_develop_blend_migrate_classic_mask(dt_iop_module_t *module,
                                               dt_develop_blend_params_t *bp,
                                               const int history_num)
{
  // a uniform blend with no flexi bit, which development builds of 5.7 stored
  // as the migration of a classic mask rendering a constant: a flexi mask with
  // no group, as the panel expects, which needs no image
  if(module && bp && bp->mask_mode == DEVELOP_MASK_ENABLED)
  {
    dt_masks_migrate_classic_to_flexi(module, bp, history_num);
    return TRUE;
  }

  // dt_masks_migrate_classic_to_flexi() rewrites a mask with no classic mode
  // bit, a flexi one included: only a classic mask may reach it
  if(!module || !module->dev || !dt_develop_blend_mask_is_classic(bp)) return FALSE;

  // mask_lock is left alone: the params are current, so the field is the lock
  dt_masks_migrate_classic_to_flexi(module, bp, history_num);
  return TRUE;
}

void dt_develop_blend_keep_locked_mask(const dt_iop_module_t *module,
                                       dt_develop_blend_params_t *incoming,
                                       const dt_develop_blend_params_t *const locked)
{
  if(!dt_develop_blend_mask_locked(locked))
  {
    incoming->mask_lock = 0;
    return;
  }

  const uint32_t blend_mode = incoming->blend_mode;
  const float blend_parameter = incoming->blend_parameter;
  const float opacity = incoming->opacity;
  const dt_mask_id_t own_shapes = incoming->mask_id;
  *incoming = *locked;
  incoming->blend_mode = blend_mode;
  incoming->blend_parameter = blend_parameter;
  incoming->opacity = opacity;
  // a NO_MASKS module's mask_id is its own shapes, which go with its params
  if(module && (module->flags() & IOP_FLAGS_NO_MASKS))
    incoming->mask_id = own_shapes;
}

dt_mask_id_t dt_develop_blend_mask_group_id(const dt_iop_module_t *module,
                                            const dt_develop_blend_params_t *const bp)
{
  if(!bp) return NO_MASKID;
  return module && (module->flags() & IOP_FLAGS_NO_MASKS) ? bp->blend_mask_id : bp->mask_id;
}

void dt_develop_blend_set_mask_group_id(const dt_iop_module_t *module,
                                        dt_develop_blend_params_t *bp,
                                        const dt_mask_id_t id)
{
  if(module && (module->flags() & IOP_FLAGS_NO_MASKS))
    bp->blend_mask_id = id;
  else
    bp->mask_id = id;
}

gboolean dt_develop_blend_legacy_params(dt_iop_module_t *module,
                                        const void *const old_params,
                                        const int old_version,
                                        void *new_params,
                                        const int new_version,
                                        const int length)
{
  return dt_develop_blend_legacy_params_ext(module, old_params, old_version,
                                            new_params, new_version, length, -1);
}

gboolean dt_develop_blend_legacy_params_from_so(dt_iop_module_so_t *module_so,
                                                const void *const old_params,
                                                const int old_version,
                                                void *new_params,
                                                const int new_version,
                                                const int length)
{
  // we need a dt_iop_module_t for dt_develop_blend_legacy_params()
  dt_iop_module_t *module = calloc(1, sizeof(dt_iop_module_t));
  if(dt_iop_load_module_by_so(module, module_so, NULL))
  {
    free(module);
    return TRUE;
  }

  if(module->params_size == 0)
  {
    dt_iop_cleanup_module(module);
    free(module);
    return TRUE;
  }

  // convert the old blend params to new
  const gboolean res = dt_develop_blend_legacy_params(module, old_params, old_version,
                                                 new_params, dt_develop_blend_version(),
                                                 length);
  dt_iop_cleanup_module(module);
  free(module);
  return res;
}

// tools/update_modelines.sh
// remove-trailing-space on;
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
