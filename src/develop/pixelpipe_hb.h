/*
    This file is part of darktable,
    Copyright (C) 2009-2026 darktable developers.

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

#pragma once

#include "common/atomic.h"
#include "common/image.h"
#include "common/iop_order.h"
#include "control/conf.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/pixelpipe_cache.h"
#include "imageio/imageio_common.h"

G_BEGIN_DECLS

#define DT_PIPECACHE_MIN 2

/** cached distorted mask at a geometric module's output boundary.
 *  used to avoid re-distorting masks from scratch when multiple
 *  downstream modules request the same mask type. */
typedef struct dt_dev_distorted_mask_cache_t
{
  float *data;      // the cached distorted mask at this piece's output
  size_t size;      // allocated size of data, accounted in pipe->mask_cache_size
  dt_iop_roi_t roi; // the roi this mask corresponds to (piece->processed_roi_out)
  dt_hash_t hash;     // hash of pipe/geometry state for invalidation
  dt_hash_t src_hash; // hash of source data (e.g. threshold) for invalidation
} dt_dev_distorted_mask_cache_t;

/** make sure a mask cacheline can hold num_floats, reallocating as required,
 *  and account the memory in pipe->mask_cache_size. Returns FALSE if we can't
 *  or don't want to cache (low memory), having released any data it held.
 *  Every mask cacheline must be filled through this and released through
 *  dt_dev_pixelpipe_clear_mask_cache(), or its memory escapes the pipe's cache
 *  budget and the low-memory opt-out. */
gboolean dt_dev_pixelpipe_prepare_mask_cache(struct dt_dev_pixelpipe_iop_t *piece,
                                             dt_dev_distorted_mask_cache_t *c,
                                             const size_t num_floats);
void dt_dev_pixelpipe_clear_mask_cache(struct dt_dev_pixelpipe_t *pipe,
                                       dt_dev_distorted_mask_cache_t *c);

/** the pipe's snapshot of the refinements previewed as off. The set itself
 *  (dt_iop_gui_blend_data_t.masks_refine_bypassed) changes on the GTK thread,
 *  where the renderer must not read it, so dt_masks_refine_bypass_commit()
 *  copies it here under the blend data's lock, in commit_params. The keys
 *  (dt_masks_refine_key_*() in blend.h) are sorted, so that lookups can bisect
 *  and the hash does not depend on the set's order */
typedef struct dt_dev_refine_bypass_t
{
  guint32 *keys;  // sorted bypass keys, or NULL when nothing is bypassed
  int nkeys;
} dt_dev_refine_bypass_t;

// exposure applies (in - offset) * scale. In manual mode a later module can
// undo the adjustment and use compensation to report it in slider units
typedef struct dt_dev_pixelpipe_linear_t
{
  gboolean valid; // the transform corresponds to a manual slider adjustment
  float offset;
  float scale;
  float compensation; // EV the module adds on its own on top of its exposure setting
} dt_dev_pixelpipe_linear_t;

// spatial contract of a committed operation
typedef enum dt_dev_region_policy_t
{
  DT_DEV_REGION_EXACT,       // no guarantee beyond the requested rectangle
  DT_DEV_REGION_POINTWISE,   // one input per output, possibly translated
  DT_DEV_REGION_WINDOW,      // a window of a fixed input region
  DT_DEV_REGION_WHOLE        // analyze the full input at the requested scale, return a window
} dt_dev_region_policy_t;

// GTK resolves the active module group and its controls at dispatch
typedef struct dt_dev_pixelpipe_view_t
{
  const struct dt_iop_module_t *focus;
  const struct dt_iop_module_t *display_owner;
  int filter, filter_order;
  gboolean fast, late_scaling;
  dt_dev_pixelpipe_display_mask_t display;
  int operation_display;
  float mask_mix;
  gboolean false_color;
  double dpi_factor;
  gboolean suppress;
} dt_dev_pixelpipe_view_t;

typedef struct dt_dev_blend_view_t
{
  dt_dev_pixelpipe_display_mask_t mask, raster;
  gboolean suppress;
} dt_dev_blend_view_t;

typedef struct dt_dev_pixelpipe_plan_t
{
  struct dt_dev_pixelpipe_iop_t *previous;
  gboolean active;
  dt_dev_blend_view_t blend_view;
  int display;
  const struct dt_iop_order_iccprofile_info_t *profile;
  // legacy RGB operators use fixed coefficients outside the working space
  const struct dt_iop_order_iccprofile_info_t *work_profile;
  gboolean picker, preview_histogram, readout;
  GBytes *info; // resolved for the frame before any execution attempt
  GSList *raster_ids; // mask outputs requested by this chain
  dt_hash_t geometry; // distortion chain through this output
  void (*distort_mask)(struct dt_iop_module_t *, struct dt_dev_pixelpipe_iop_t *,
                       const float *, float *, const dt_iop_roi_t *, const dt_iop_roi_t *);
  dt_iop_colorspace_type_t input_cst, blend_cst;
  dt_iop_buffer_dsc_t format; // result before blending
  size_t bpp;
  dt_hash_t input, output; // region-independent prefixes
  dt_hash_t operation; // before blending
} dt_dev_pixelpipe_plan_t;

typedef struct dt_dev_pixelpipe_reuse_t
{
  int slot; // zero uses the rotating working buffers
  gboolean rebuild; // a pixel hit would skip a required output
  dt_hash_t grid; // compatible coverage or DT_INVALID_HASH for exact lookup only
} dt_dev_pixelpipe_reuse_t;

typedef enum dt_dev_readout_source_t
{
  DT_DEV_READOUT_NONE,
  DT_DEV_READOUT_PREVIEW_INPUT,
  DT_DEV_READOUT_PREVIEW,
  DT_DEV_READOUT_FULL,
  DT_DEV_READOUT_FULL_IMAGE // a mask visualization has no photographic result
} dt_dev_readout_source_t;

typedef struct dt_dev_pixelpipe_iop_t
{
  struct dt_iop_module_t *module;  // the module in the dev operation stack
  struct dt_dev_pixelpipe_t *pipe; // the pipe this piece belongs to
  void *data;                      // to be used by the module to store stuff per pipe piece
  void *blendop_data;              // to be used by the module to store blendop per pipe piece
  uint64_t edit_revision;
  int iop_order, multi_priority; // the editor can reorder or renumber the next request
  gboolean enabled, filtered;

  dt_dev_histogram_domain_t histogram_domain;
  dt_iop_colorspace_type_t histogram_cst;
  gboolean histogram_middle_grey;
  uint32_t histogram_bins;
  dt_hash_t histogram_hash;
  dt_hash_t analysis_hash; // identity of the module's retained input statistic
  uint32_t *histogram; // pointer to histogram data; histogram_bins_count bins with 4 channels each
  dt_dev_histogram_stats_t histogram_stats; // stats of captured histogram
  uint32_t histogram_max[4];                // maximum levels in histogram, one per channel
  dt_dev_readout_source_t readout_source;
  struct dt_dev_readout_t *readout;

  float iscale;                   // input actually just downscaled buffer? iscale*iwidth = actual width
  int iwidth, iheight;            // width and height of input buffer
  dt_hash_t params_hash;          // committed parameters before blending
  dt_hash_t hash;                 // includes committed blend settings and refinement bypass
  dt_dev_pixelpipe_plan_t plan;
  dt_dev_pixelpipe_reuse_t reuse;
  dt_dev_region_policy_t region;
  // resolved once before cache lookup, immutable throughout the attempt
  void (*resolve)(struct dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input);
  const void *resolved;
  size_t resolved_size;
  int bpc;                        // bits per channel, 32 means float
  int colors;                     // how many colors per pixel
  dt_iop_roi_t buf_in;            // theoretical full buffer regions of interest, as passed through modify_roi_out
  dt_iop_roi_t buf_out;
  dt_iop_roi_t processed_roi_in;  // the actual roi that was used for processing the piece
  dt_iop_roi_t processed_roi_out;
  gboolean process_cl_ready;      // set this to FALSE in commit_params to temporarily disable the use of process_cl
  gboolean process_tiling_ready;  // set this to FALSE in commit_params to temporarily disable tiling
  gboolean process_failed; // a void CPU callback could not produce valid output

  // upstream image, before any conversion for the operation
  dt_iop_buffer_dsc_t dsc_in;
  uint8_t xtrans[6][6];
  uint32_t filters;
  GHashTable *raster_masks; // output id -> float plane for one producer region
  dt_hash_t raster_hash;
  size_t raster_bytes;

  const dt_iop_roi_t *detail_roi; // grid of the detail plane this operation can supply
  dt_dev_distorted_mask_cache_t raster_mask_cache;
  // the output of dt_masks_group_render_roi, before the whole-mask refinement
  // and inversion (key: see _render_drawn_mask_cached in blend.c). src_hash is
  // pipe->scharr.hash, for element details thresholds. Not filled when the
  // group's parametric members or feathering read the module's pixels
  dt_dev_distorted_mask_cache_t drawn_mask_cache;

  // the module's input and output images, lent to the group renderer for its
  // parametric members and feathering while dt_develop_blend_process runs;
  // NULL otherwise
  const float *blend_refine_guide_in;
  const float *blend_refine_guide_out;
  const dt_iop_roi_t *blend_refine_roi_in;
  const dt_iop_roi_t *blend_refine_roi_out;
  // the same images on the device while dt_develop_blend_process_cl runs,
  // where the guides above are not read back; NULL otherwise
  struct dt_develop_blend_cl_context_t *blend_refine_cl;

  // the refinements previewed as off, copied at commit time so that the
  // renderer never reads the GUI's set from a worker thread
  dt_dev_refine_bypass_t refine_bypass;

  // see dt_dev_pixelpipe_linear_t
  dt_dev_pixelpipe_linear_t linear;
} dt_dev_pixelpipe_iop_t;

typedef enum dt_dev_pixelpipe_change_t
{
  DT_DEV_PIPE_UNCHANGED   = 0,      // no event
  DT_DEV_PIPE_TOP_CHANGED = 1 << 0, // one or more new edits
  DT_DEV_PIPE_REMOVE      = 1 << 1, // possibly elements of the pipe have to be removed
  DT_DEV_PIPE_SYNCH       = 1 << 2, // all nodes up to end need to be synched,
                                    // but no removal of module pieces is necessary
  DT_DEV_PIPE_ZOOMED      = 1 << 3  // zoom event, preview pipe does not need changes
} dt_dev_pixelpipe_change_t;

typedef enum dt_dev_pixelpipe_status_t
{
  DT_DEV_PIXELPIPE_DIRTY = 0,   // history stack changed or image new
  DT_DEV_PIXELPIPE_RUNNING = 1, // pixelpipe is running
  DT_DEV_PIXELPIPE_VALID = 2,   // pixelpipe has finished; valid result
  DT_DEV_PIXELPIPE_INVALID = 3  // pixelpipe has finished; invalid result
} dt_dev_pixelpipe_status_t;

/* dt_dev_pixelpipe_stopper_t is used for shutdown in dt_dev_pixelpipe_t.
    By design we can write atomically on a pipe->shutdown to request an early exit
    of the pixepipe process _execute().

    When setting pipe->shutdown we should use dt_dev_pixelpipe_set_shutdown(),
    it uses dt_atomic_CAS_int so having only one shutdown request per pipe run.
    The "expected" state is DT_DEV_PIXELPIPE_PROCESSING, in other states the
    set_shutdown() request is ignored.
    As we never have valid output data we always invalidate output cacheline.

    A summary about how these shutdown modes are supposed to work:

    DT_DEV_PIXELPIPE_STOP_NO
    Set whenever we initialize or clean up the pipe, means "pipe is idle"

    DT_DEV_PIXELPIPE_PROCESSING
    Set whenever a pipe is started making this different from idling mode STOP_NO.
    Please note there is a very small timelap after the pipe thread has started.

    DT_DEV_PIXELPIPE_STOP_NODES
    Set if the pipe should stop as the pipe nodes are changed.

    DT_DEV_PIXELPIPE_STOP_HQ
    Used to switch between darkroom HQ modes.

    DT_DEV_PIXELPIPE_STOP_ZOOM
    A request to restart with different darkroom position or scale.
    We might get back to last zoom setting pretty soon so we keep cachlines
    as we do for above shutdown modes.

    DT_DEV_PIXELPIPE_STOP_DATA
    A request to restart with different module parameters,
    writing back input cl_mem to host for a faster restart if possible.

    DT_DEV_PIXELPIPE_STOP_PIECE
    A module has stopped within the piece process() variants.
    As we missed processing the correct output and all following modules
    will give different results accordingly we clear cachelines for following
    modules (possibly writing back input cl_mem to host for a faster restart).
*/

typedef enum dt_dev_pixelpipe_stopper_t
{
  DT_DEV_PIXELPIPE_STOP_NO = 0,
  DT_DEV_PIXELPIPE_PROCESSING,
  DT_DEV_PIXELPIPE_STOP_NODES,
  DT_DEV_PIXELPIPE_STOP_HQ,
  DT_DEV_PIXELPIPE_STOP_ZOOM,
  DT_DEV_PIXELPIPE_STOP_DATA,
  DT_DEV_PIXELPIPE_STOP_PIECE,
} dt_dev_pixelpipe_stopper_t;

typedef struct dt_dev_detail_mask_t
{
  dt_iop_roi_t roi;
  dt_hash_t hash;
  float *data;
  size_t size;
} dt_dev_detail_mask_t;

/**
 * this encapsulates the pixelpipe.
 * a develop module will need several of these:
 * for previews and full blits to cairo and for
 * the export function.
 */
typedef struct dt_dev_pixelpipe_t
{
  // store history/zoom caches
  dt_dev_pixelpipe_cache_t cache;
  uint64_t runs; // used only for pixelpipe cache statistics
  // input buffer
  float *input;
  // width and height of input buffer
  int iwidth, iheight;
  // input actually just downscaled buffer? iscale*iwidth = actual width
  float iscale;
  // dimensions of processed buffer
  int processed_width, processed_height;

  // current image descriptor for the legacy callbacks
  dt_iop_buffer_dsc_t dsc;

  // white balance of this render, committed by temperature
  dt_dev_wb_t wb;

  /** work profile info of the image */
  struct dt_iop_order_iccprofile_info_t *work_profile_info;
  /** input profile info **/
  struct dt_iop_order_iccprofile_info_t *input_profile_info;
  /** output profile info **/
  struct dt_iop_order_iccprofile_info_t *output_profile_info;
  /** image primaries selected by colorout, before any delivery override */
  struct dt_iop_order_iccprofile_info_t *export_profile_info;
  /** peak luminance of the output relative to the 203 nit reference white,
      1.0 for SDR; set with the output profile, read by tone mappers **/
  float output_headroom;
  /** the window the pipe renders for, DT_COLORSPACE_DISPLAY or DISPLAY2,
      recorded where the pipe is created; DT_COLORSPACE_NONE if none **/
  dt_colorspaces_color_profile_type_t window;
  /** the output of the window a presented pipe is shown in, taken at the
      start of each run, whose device encoding the UI tones are authored
      in; image type DT_COLORSPACE_NONE for pipes nobody presents **/
  dt_display_output_t output;
  /** what the transform colorout built produces, recorded by its
      commit_params(); type DT_COLORSPACE_NONE when no profile describes
      what it writes **/
  dt_color_encoding_t colorout_encoding;
  dt_proof_settings_t proof;
  dt_color_delivery_t delivery;
  dt_color_proof_t resolved_proof;
  /** what colorout was asked to render to, hashed by its commit_params():
      the resolved target, a soft proof's included, which the params of a
      presented pipe do not hold **/
  dt_hash_t colorout_request;
  /** the output clips to [0, 1] where an integer export clips: when the
      file is written, after every module. colorout sets it for a
      presented RGB target, gamma applies it at the end of the pipe **/
  gboolean output_clip;
  /** what the pipe's output values mean, resolved when a run starts:
      colorout_encoding, or the final working profile when colorout does
      not run. output_profile_info is its stand-in for matrix-only code **/
  dt_color_encoding_t output_encoding;
  // frame and scope encoding after any device round trip
  dt_color_encoding_t view_encoding;

  // instances of pixelpipe, stored in GList of dt_dev_pixelpipe_iop_t
  GList *nodes;
  dt_hash_t source_key;
  gboolean plan_complete; // under busy_mutex, including the device completion check
  // event flag
  dt_dev_pixelpipe_change_t changed;
  // pipe status
  gint status; // atomic dt_dev_pixelpipe_status_t
  gboolean loading;
  gboolean input_changed;
  int plan_device; // persists after the executor releases the OpenCL device
  // output: the last frame a screen pipe published, under backbuf_mutex
  // (dt_dev_pixelpipe_frame()), which holds its geometry; the last
  // module's output for the others. the size describes either
  struct dt_frame_t *frame;
  struct dt_dev_measurements_t *measurements; // latest request from GTK
  struct dt_dev_observations_t *observations; // pending GTK delivery for this frame
  void *backbuf;
  int backbuf_width, backbuf_height;
  dt_hash_t backbuf_hash;
  dt_pthread_mutex_t mutex, backbuf_mutex, busy_mutex;
  int final_width, final_height;

  // the demand and its active producer are determined before evaluation
  gboolean want_detail_mask;
  dt_dev_pixelpipe_iop_t *detail_source;
  struct dt_dev_detail_mask_t scharr;

  // avoid cached data for processed module
  gboolean nocache;

  dt_imgid_t output_imgid;
  /* Testing for shutting down and a running pixelpipe
     can be used in various ways defined in dt_dev_pixelpipe_stopper_t, in all cases the
       running pipe is stopped asap
     If we don't use one of the enum values this is interpreted as the iop_order of the module
     that has set this in case of an error condition or other reasons that request a re-run of the pipe.
     In those cases we assume cachelines after this module and the input of the stopper module
     are not valid cachelines any more so the pixelpipe takes care of this.
  */
  dt_atomic_int shutdown;
  // opencl enabled for this pixelpipe?
  gboolean opencl_enabled;
  // opencl error detected?
  gboolean opencl_error;
  // running in a tiling context?
  gboolean tiling;
  dt_dev_pixelpipe_view_t requested_view; // protected by history_mutex
  dt_dev_pixelpipe_view_t view; // owned by the rendering worker
  // should this pixelpipe display a mask in the end?
  dt_dev_pixelpipe_display_mask_t mask_display;
  // the focused module requested an overlay but its mask was empty
  gboolean mask_display_empty;
  // should this pixelpipe completely suppressed the blendif module?
  gboolean bypass_blendif;
  gint64 average_delay;
  dt_dev_pixelpipe_type_t type;
  // the final output pixel format this pixelpipe will be converted to
  dt_imageio_levels_t levels;
  // opencl device that has been locked for this pipe.
  int devid;
  // image struct as it was when the pixelpipe was initialized. copied to avoid race conditions.
  dt_image_t image;
  // an export's override of the image's target (dt_color_target_override())
  dt_color_target_t icc;
  int colorout_order;
  const dt_dev_pixelpipe_iop_t *edit; // last edit when the request was bound
  GList *forms; // owned by this pipe until the next synchronization
  // the masks generated in the pipe for later reusal are inside dt_dev_pixelpipe_iop_t
  gboolean store_all_raster_masks;
  // module blending cache
  float *bcache_data;
  dt_hash_t bcache_hash;
  size_t bcache_size;

  // reusable ping-pong buffers for mask distortion walks
  float *mask_distort_buf[2];
  size_t mask_distort_buf_size[2];
  // source planes and all per-piece mask caches
  size_t mask_cache_size;
  gint64 started_time; // monotonic timestamp (in microseconds) when the pipe started
} dt_dev_pixelpipe_t;

struct dt_develop_t;

static inline dt_dev_pixelpipe_status_t dt_pipe_status(const dt_dev_pixelpipe_t *pipe)
{
  return (dt_dev_pixelpipe_status_t)g_atomic_int_get(&pipe->status);
}

static inline void dt_pipe_request(dt_dev_pixelpipe_t *pipe)
{
  g_atomic_int_set(&pipe->status, DT_DEV_PIXELPIPE_DIRTY);
}

gboolean dt_pipe_accept(dt_dev_pixelpipe_t *pipe);

// small, module-specific values delivered with the accepted full frame
void dt_dev_pixelpipe_record_result(dt_dev_pixelpipe_iop_t *piece, const void *data, size_t size);
gboolean dt_dev_pixelpipe_read_result(const struct dt_iop_module_t *module, void *data, size_t size);

void dt_dev_pixelpipe_capture_observations(struct dt_develop_t *dev);
void dt_dev_pixelpipe_apply_observations(struct dt_develop_t *dev);

void dt_dev_pixelpipe_capture_view(struct dt_develop_t *dev, dt_dev_pixelpipe_t *pipe);

static inline gboolean dt_dev_pixelpipe_piece_active(const dt_dev_pixelpipe_iop_t *piece)
{
  return piece->enabled && !piece->filtered && piece->iop_order != INT_MAX;
}

static inline gboolean dt_pipe_has_focus(const dt_dev_pixelpipe_iop_t *piece)
{
  return piece->pipe->view.focus == piece->module;
}

static inline gboolean dt_pipe_is_fast(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_FAST);
}
static inline gboolean dt_pipe_is_full(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_FULL);
}
static inline gboolean dt_pipe_is_thumb(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_THUMBNAIL);
}
static inline gboolean dt_pipe_is_export(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_EXPORT);
}
static inline gboolean dt_pipe_is_basic(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_BASIC);
}
static inline gboolean dt_pipe_is_canvas(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_CANVAS);
}
static inline gboolean dt_pipe_is_preview(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_PREVIEW);
}
static inline gboolean dt_pipe_is_preview2(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_PREVIEW2);
}
static inline gboolean dt_pipe_is_screen(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_SCREEN);
}
static inline gboolean dt_pipe_is_image(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_IMAGE);
}
static inline gboolean dt_pipe_is_image_final(const dt_dev_pixelpipe_t *pipe)
{
  return (pipe->type & DT_DEV_PIXELPIPE_IMAGE_FINAL);
}
static inline gboolean dt_pipe_no_mask_display(const dt_dev_pixelpipe_t *pipe)
{
  return pipe->mask_display == DT_DEV_PIXELPIPE_DISPLAY_NONE;
}
static inline gboolean dt_pipe_mask_display(const dt_dev_pixelpipe_t *pipe)
{
  return pipe->mask_display != DT_DEV_PIXELPIPE_DISPLAY_NONE;
}
static inline gboolean dt_pipe_processing(dt_dev_pixelpipe_t *pipe)
{
  return dt_atomic_get_int(&pipe->shutdown) == DT_DEV_PIXELPIPE_PROCESSING;
}
static inline gboolean dt_pipe_started(dt_dev_pixelpipe_t *pipe)
{
  return dt_atomic_get_int(&pipe->shutdown) >= DT_DEV_PIXELPIPE_PROCESSING;
}

dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_plan(dt_dev_pixelpipe_t *pipe,
                                              const struct dt_develop_t *dev,
                                              const struct dt_iop_module_t *picker);

// report pipe->type as textual string
const char *dt_dev_pixelpipe_type_to_str(const dt_dev_pixelpipe_type_t pipe_type);
// return pipe->shutdown as textual
const char *dt_dev_pixelpipe_shutdown_to_str(const dt_dev_pixelpipe_stopper_t stopper);

// sets pipe->shutdown in atomic CAS mode so only one mode is possible per pipe run
void dt_dev_pixelpipe_set_shutdown(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_stopper_t stopper);
// Is there a pending shutdown request for the piece's pipe?
gboolean dt_dev_piece_shutdown(dt_dev_pixelpipe_iop_t *piece, const gboolean test);

// inits the pixelpipe with plain passthrough input/output and empty input and default caching settings.
gboolean dt_dev_pixelpipe_init(dt_dev_pixelpipe_t *pipe);
// inits the preview pixelpipe with plain passthrough input/output and empty input and default caching
// settings.
gboolean dt_dev_pixelpipe_init_preview(dt_dev_pixelpipe_t *pipe);
gboolean dt_dev_pixelpipe_init_preview2(dt_dev_pixelpipe_t *pipe);
// inits the pixelpipe with settings optimized for full-image export
// (no history stack cache)
gboolean dt_dev_pixelpipe_init_export(dt_dev_pixelpipe_t *pipe,
                                      const int32_t width,
                                      const int32_t height,
                                      const int levels,
                                      const gboolean store_masks);
// inits the pixelpipe with settings optimized for thumbnail export
// (no history stack cache)
gboolean dt_dev_pixelpipe_init_thumbnail(dt_dev_pixelpipe_t *pipe,
                                         const int32_t width,
                                         const int32_t height);
// inits all but the pixel caches, so you can't actually process an
// image (just get dimensions and distortions)
gboolean dt_dev_pixelpipe_init_dummy(dt_dev_pixelpipe_t *pipe,
                                     const int32_t width,
                                     const int32_t height);
// returns available memory for the pipe
size_t dt_get_available_pipe_mem(const dt_dev_pixelpipe_t *pipe);
// constructs a new input buffer from given RGB float array.
void dt_dev_pixelpipe_set_input(dt_dev_pixelpipe_t *pipe,
                                struct dt_develop_t *dev,
                                float *input,
                                const int width,
                                const int height,
                                const float iscale);
// set some metadata for colorout to avoid race conditions.
void dt_dev_pixelpipe_set_icc(dt_dev_pixelpipe_t *pipe,
                              const dt_color_target_t *override);

/** a reference to the last frame a screen pipe published, or NULL: release
 * it with dt_frame_unref() */
struct dt_frame_t *dt_dev_pixelpipe_frame(dt_dev_pixelpipe_t *pipe);

/** the RGB of npixels clipped to [0, 1] into out, which may be in, as an
    integer export clips its file: what an output_clip pipe's output holds */
void dt_dev_pixelpipe_clip_output(float *const out,
                                  const float *const in,
                                  const size_t npixels);

// returns the dimensions of the full image after processing.
void dt_dev_pixelpipe_get_dimensions(dt_dev_pixelpipe_t *pipe,
                                     struct dt_develop_t *dev,
                                     const int width_in,
                                     const int height_in,
                                     int *width,
                                     int *height);

// destroys all allocated data.
void dt_dev_pixelpipe_cleanup(dt_dev_pixelpipe_t *pipe);

// bind the document and view before deriving geometry
void dt_dev_pixelpipe_change(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// cleanup all nodes except clean input/output
void dt_dev_pixelpipe_cleanup_nodes(dt_dev_pixelpipe_t *pipe);
// one piece per instance in processing order
void dt_dev_pixelpipe_create_nodes(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// commit the current document in processing order
void dt_dev_pixelpipe_synch_all(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// bring the pipe up to date with all edits since it last ran
void dt_dev_pixelpipe_synch_top(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// force a rebuild of the pipe, needed when a module order is changed for example
void dt_dev_pixelpipe_rebuild(struct dt_develop_t *dev);

typedef struct dt_dev_render_request_t
{
  dt_iop_roi_t roi;
  gboolean omit_gamma;
  gboolean omit_finalscale;
} dt_dev_render_request_t;

// returns TRUE if the request could not be published
gboolean dt_dev_pixelpipe_render(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev,
                                 const dt_dev_render_request_t *request, int devid);
gboolean dt_dev_pixelpipe_process(dt_dev_pixelpipe_t *pipe,
                             struct dt_develop_t *dev,
                             const int x,
                             const int y,
                             const int width,
                             const int height,
                             const float scale,
                             const int devid);
// convenience method that does not gamma-compress the image.
gboolean dt_dev_pixelpipe_process_no_gamma(dt_dev_pixelpipe_t *pipe,
                                      struct dt_develop_t *dev,
                                      const int x,
                                      const int y,
                                      const int width,
                                      const int height,
                                      const float scale);

// exclude everything after the last instance for this binding
void dt_dev_pixelpipe_disable_after(dt_dev_pixelpipe_t *pipe, const char *op);
// exclude everything before the first instance for this binding
void dt_dev_pixelpipe_disable_before(dt_dev_pixelpipe_t *pipe, const char *op);

dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_raster_source(const dt_dev_pixelpipe_iop_t *sink,
                                                       const char *operation,
                                                       int instance);
gboolean dt_dev_pixelpipe_writes_raster(const dt_dev_pixelpipe_iop_t *piece);
dt_hash_t dt_dev_pixelpipe_raster_hash(const dt_dev_pixelpipe_iop_t *source,
                                       const dt_dev_pixelpipe_iop_t *target, dt_mask_id_t id);

// borrowed until the next mask lookup on this pipe
const float *dt_dev_get_raster_mask(const dt_dev_pixelpipe_iop_t *source, dt_mask_id_t id,
                                     dt_dev_pixelpipe_iop_t *target);
// export layers can outlive subsequent lookups
float *dt_dev_export_raster_mask(dt_dev_pixelpipe_iop_t *source, dt_mask_id_t id,
                                 gboolean *free_mask);
// some helper functions related to the details mask interface
void dt_dev_clear_scharr_mask(dt_dev_pixelpipe_t *pipe);

gboolean dt_dev_write_scharr_mask(dt_dev_pixelpipe_iop_t *piece,
                                  float *const rgb,
                                  const dt_iop_roi_t *const roi_in,
                                  const gboolean mode);
#ifdef HAVE_OPENCL
int dt_dev_write_scharr_mask_cl(dt_dev_pixelpipe_iop_t *piece,
                                const cl_mem in,
                                const dt_iop_roi_t *const roi_in,
                                const gboolean mode);
#endif

void dt_dev_prepare_piece_cfa(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi);

/* specialized version of dt_print for pixelpipe debugging */
void dt_print_pipe_ext(const char *title,
                       const dt_dev_pixelpipe_t *pipe,
                       const struct dt_iop_module_t *mod,
                       const int device,
                       const dt_iop_roi_t *roi_in,
                       const dt_iop_roi_t *roi_out,
                       const char *msg, ...)
  __attribute__((format(printf, 7, 8)));

// borrowed until the next mask lookup, like a raster plane
const float *dt_dev_distort_detail_mask(dt_dev_pixelpipe_iop_t *piece,
                                        const float *src, dt_hash_t key);

dt_hash_t dt_dev_pixelpipe_piece_hash(const dt_dev_pixelpipe_iop_t *piece,
                                      const dt_iop_roi_t *roi,
                                      const gboolean include);

G_END_DECLS

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
