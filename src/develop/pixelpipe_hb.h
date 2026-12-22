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

#include "common/color_output.h"
#include "common/atomic.h"
#include "common/image.h"
#include "common/iop_order.h"
#include "control/conf.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/pixelpipe_cache.h"
#include "imageio/imageio_common.h"
#include "halide/runtime.h"
#include <float.h>
#include <math.h>

G_BEGIN_DECLS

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
  DT_DEV_REGION_WARP,        // filter support on a separate source grid
  DT_DEV_REGION_WHOLE,       // analyze the full input at the requested scale, return a window
  DT_DEV_REGION_FILTER,      // symmetric neighborhood on the output grid
  DT_DEV_REGION_FULL_FILTER, // spatial filter with support up to the image boundaries
  DT_DEV_REGION_SCALE        // sample the complete native input, then select a window
} dt_dev_region_policy_t;

// GTK resolves the active module group and its controls at dispatch
typedef struct dt_dev_pixelpipe_view_t
{
  const struct dt_iop_module_t *focus;
  const struct dt_iop_module_t *display_owner;
  int filter, filter_order;
  gboolean fast, late_scaling, interactive;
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
  struct dt_dev_pixelpipe_iop_t *previous, *next;
  gboolean active;
  dt_dev_blend_view_t blend_view;
  int display;
  const struct dt_iop_order_iccprofile_info_t *profile;
  // legacy RGB operators use fixed coefficients outside the working space
  const struct dt_iop_order_iccprofile_info_t *work_profile;
  dt_iop_roi_t domain; // full delivery on the output grid of this operation
  gboolean picker, preview_histogram, readout;
  int retain_input;
  gboolean crop_input;
  dt_hash_t drawn_grid;
  GBytes *info; // resolved for the frame before any execution attempt
  const struct dt_dev_pixelpipe_iop_t *raster_sink;
  GSList *raster_ids; // mask outputs requested by this chain
  int (*distort_mask)(const struct dt_dev_pixelpipe_iop_t *, const dt_halide_call_t *);
  dt_iop_colorspace_type_t input_cst, blend_cst;
  dt_iop_buffer_dsc_t format; // result before blending
  size_t bpp;
  dt_hash_t geometry; // coordinate transforms upstream of this operation
  dt_hash_t input, operation, output; // ordered prefixes before processing, after processing and after blending
} dt_dev_pixelpipe_plan_t;

typedef enum dt_dev_readout_source_t
{
  DT_DEV_READOUT_NONE,
  DT_DEV_READOUT_PREVIEW_GEOMETRY,
  DT_DEV_READOUT_PREVIEW_INPUT,
  DT_DEV_READOUT_PREVIEW,
  DT_DEV_READOUT_FULL_PANEL,
  DT_DEV_READOUT_FULL,
  DT_DEV_READOUT_FULL_IMAGE // a mask visualization has no photographic result
} dt_dev_readout_source_t;

typedef struct dt_dev_coverage_t
{
  struct dt_dev_pixelpipe_t *pipe;
  dt_hash_t key;
  dt_halide_buffer_t *plane;
  gboolean shared;
  dt_iop_roi_t window;
  size_t count; // nonzero samples for healing
} dt_dev_coverage_t;

typedef struct dt_dev_drawn_t
{
  dt_dev_coverage_t *value;
  const GList *resume; // first member still to fold after a saved prefix
  gboolean prefix;
} dt_dev_drawn_t;

typedef struct dt_dev_pixelpipe_iop_t
{
  struct dt_iop_module_t *module;  // the module in the dev operation stack
  struct dt_dev_pixelpipe_t *pipe; // the pipe this piece belongs to
  void *data;                      // to be used by the module to store stuff per pipe piece
  GSList *tables; // immutable parameter tables borrowed until the next commit
  dt_halide_arguments_t arguments;
  void (*release_device)(struct dt_dev_pixelpipe_iop_t *piece);
  void *blendop_data;              // to be used by the module to store blendop per pipe piece
  uint64_t edit_revision;
  int iop_order, multi_priority; // the editor can reorder or renumber the next request
  gboolean enabled, filtered;

  dt_iop_colorspace_type_t histogram_cst;
  gboolean histogram_middle_grey;
  uint32_t histogram_bins; // zero when the panel does not use a preview histogram
  dt_hash_t histogram_hash;
  dt_hash_t analysis_hash; // identity of the module's retained input statistic
  uint32_t *histogram; // pointer to histogram data; histogram_bins_count bins with 4 channels each
  dt_dev_histogram_stats_t histogram_stats; // stats of captured histogram
  uint32_t histogram_max[4];                // maximum levels in histogram, one per channel
  dt_dev_readout_source_t readout_source;
  int readout_channels; // nonzero when the operation itself supplies a preview plane
  dt_hash_t guide; // settings of a readout derived from the operation input alone
  // optional derived readout of the input alone or the unblended input and output pair
  int (*record_readout)(struct dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call);
  struct dt_dev_readout_t *readout;

  float iscale;                   // input actually just downscaled buffer? iscale*iwidth = actual width
  int iwidth, iheight;            // width and height of input buffer
  dt_hash_t hash;                 // committed operation parameters
  dt_dev_pixelpipe_plan_t plan;
  dt_dev_region_policy_t region;
  // resolved once before cache lookup, immutable throughout the attempt
  void (*resolve)(struct dt_dev_pixelpipe_iop_t *piece, const dt_iop_buffer_dsc_t *input);
  int (*process_halide)(const struct dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call);
  int (*process_mask)(const struct dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call);
  const void *resolved;
  size_t resolved_size;
  int bpc;                        // bits per channel, 32 means float
  int colors;                     // how many colors per pixel
  dt_iop_roi_t buf_in;            // theoretical full buffer regions of interest, as passed through modify_roi_out
  dt_iop_roi_t buf_out;
  dt_iop_roi_t native_in;         // same input before preview rounding
  dt_iop_roi_t processed_roi_in;  // the actual roi that was used for processing the piece
  dt_iop_roi_t processed_roi_out;
  gboolean process_tiling_ready;  // set this to FALSE in commit_params to temporarily disable tiling
  gboolean process_failed; // a void CPU callback could not produce valid output

  // upstream image, before any conversion for the operation
  dt_iop_buffer_dsc_t dsc_in;
  uint8_t xtrans[6][6];
  uint32_t filters;
  GHashTable *raster_masks; // output id -> Halide plane for one producer region
  dt_hash_t raster_hash;
  size_t raster_bytes;
  GHashTable *drawn; // form id for blend coverage, negated id for an operation's repair window

  const dt_iop_roi_t *detail_roi; // grid of the detail plane this operation can supply
  // the module's input and output images, lent to the group renderer for its
  // parametric members and feathering while dt_develop_blend_process runs;
  // NULL otherwise
  const dt_halide_call_t *blend_images;
  dt_halide_buffer_t *blend_lab[2]; // shared by the parametric members of this blend
  // the refinements previewed as off, copied at commit time so that the
  // renderer never reads the GUI's set from a worker thread
  dt_dev_refine_bypass_t refine_bypass;

  // see dt_dev_pixelpipe_linear_t
  dt_dev_pixelpipe_linear_t linear;
} dt_dev_pixelpipe_iop_t;

// a scale requested as n / size must yield n samples even if the product
// rounds down. Otherwise only the whole samples are available
static inline int dt_dev_scaled_size(const int size, const float scale)
{
  const int n = (int)roundf(size * scale);
  if(n > 0 && fabsf((float)n / size - scale) <= scale * FLT_EPSILON)
    return n;
  return MAX(1, (int)(size * scale * (1.f - 2.f * FLT_EPSILON)));
}

static inline dt_iop_roi_t dt_dev_piece_input_grid(const dt_dev_pixelpipe_iop_t *piece, const float scale)
{
  const dt_iop_roi_t grid = { 0, 0, dt_dev_scaled_size(piece->buf_in.width, scale),
                              dt_dev_scaled_size(piece->buf_in.height, scale), scale };
  return grid;
}

typedef enum dt_dev_pixelpipe_change_t
{
  DT_DEV_PIPE_UNCHANGED   = 0,      // no event
  DT_DEV_PIPE_TOP_CHANGED = 1 << 0, // edits or focus changes
  DT_DEV_PIPE_REMOVE      = 1 << 1, // possibly elements of the pipe have to be removed
  DT_DEV_PIPE_SYNCH       = 1 << 2, // all nodes up to end need to be synched,
                                    // but no removal of module pieces is necessary
  DT_DEV_PIPE_OUTPUT      = 1 << 3  // proof or window profile
} dt_dev_pixelpipe_change_t;

typedef enum dt_dev_pixelpipe_status_t
{
  DT_DEV_PIXELPIPE_DIRTY = 0,   // history stack changed or image new
  DT_DEV_PIXELPIPE_QUEUED,      // GTK has captured the requested view and observations
  DT_DEV_PIXELPIPE_RUNNING,     // one worker owns this request
  DT_DEV_PIXELPIPE_VALID,   // pixelpipe has finished; valid result
  DT_DEV_PIXELPIPE_INVALID  // pixelpipe has finished; invalid result
} dt_dev_pixelpipe_status_t;

// the first cancellation request ends the attempt and records its reason
typedef enum dt_dev_pixelpipe_stopper_t
{
  DT_DEV_PIXELPIPE_STOP_NO = 0,
  DT_DEV_PIXELPIPE_PROCESSING,
  DT_DEV_PIXELPIPE_STOP_NODES,
} dt_dev_pixelpipe_stopper_t;

typedef struct dt_dev_detail_mask_t
{
  dt_iop_roi_t roi;
  dt_hash_t hash;
  dt_halide_buffer_t *data;
  size_t size;
} dt_dev_detail_mask_t;

typedef struct dt_dev_layer_t
{
  char *name;
  float *pixels; // one channel on the final image grid
} dt_dev_layer_t;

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

  // white balance of this render, committed by temperature
  dt_dev_wb_t wb;

  /** work profile info of the image */
  struct dt_iop_order_iccprofile_info_t *work_profile_info;
  /** input profile info **/
  struct dt_iop_order_iccprofile_info_t *input_profile_info;
  /** output profile info **/
  struct dt_iop_order_iccprofile_info_t *output_profile_info;
  dt_hash_t output_profile_key;
  dt_hash_t image_profile_key;
  // what tone mappers aim for: the primaries and the peak of the output.
  // without primaries, NULL, each keeps the ones it always used
  const struct dt_iop_order_iccprofile_info_t *image_profile_info;
  float image_headroom;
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
  /** the soft proof to show: the darkroom's, taken at each
      synchronization, or what dt_dev_image() was asked for **/
  dt_proof_settings_t proof;
  /** the output the pipe works for, the image's own or icc, and how the
      screen reaches its device, both resolved by colorout **/
  dt_color_delivery_t delivery;
  dt_color_proof_t resolved_proof;
  dt_color_warning_t gamut_warning;
  int gamut_colorscheme;
  int colorout_order;
  /** the output holds values in [0, 1] only. it is clipped after every
      module: where a file is written, and by gamma for the screen **/
  gboolean output_clip;
  /** what the pipe's output values mean, resolved when a run starts:
      colorout_encoding, or the final working profile when colorout does
      not run. output_profile_info is its stand-in for matrix-only code **/
  dt_color_encoding_t output_encoding;
  // of the frame, after a device
  dt_color_encoding_t view_encoding;

  // instances of pixelpipe, stored in GList of dt_dev_pixelpipe_iop_t
  GList *nodes;
  const struct dt_interpolation_t *scale_filter, *warp_filter;
  dt_hash_t source_key;
  gboolean plan_complete; // under busy_mutex, including the device completion check
  // event flag
  dt_dev_pixelpipe_change_t changed;
  // pipe status
  gint status; // atomic dt_dev_pixelpipe_status_t
  gboolean loading;
  gboolean input_changed;
  const dt_halide_backend_t *halide;
  GSList *profile_tables; // borrowed from the develop's immutable profile list
  // output: the last frame a screen pipe published, under backbuf_mutex
  // (dt_dev_pixelpipe_frame()), which holds its geometry; the last
  // module's output for the others. the size describes either
  struct dt_frame_t *frame;
  struct dt_dev_nested_image_t *nested;
  uint32_t decode_id;
  gboolean missing_input;
  struct dt_dev_measurements_t *measurements; // latest request from GTK
  struct dt_dev_observations_t *observations; // pending GTK delivery for this frame
  void *backbuf;
  dt_iop_buffer_dsc_t backbuf_dsc;
  int backbuf_width, backbuf_height;
  dt_hash_t backbuf_hash;
  dt_pthread_mutex_t mutex, backbuf_mutex, busy_mutex;
  int final_width, final_height;

  // the demand and its active producer are determined before evaluation
  const dt_dev_pixelpipe_iop_t *detail_sink;
  dt_dev_pixelpipe_iop_t *detail_source;
  struct dt_dev_detail_mask_t scharr;

  // avoid cached data for processed module
  gboolean nocache;

  dt_imgid_t output_imgid;
  dt_atomic_int shutdown;
  gboolean device_error; // retry this plan on the host
  const struct dt_iop_module_t *device_error_module; // where it happened, NULL outside a module
  // running in a tiling context?
  gboolean tiling;
  dt_iop_roi_t settled; // last full quality viewport on this worker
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
  // image struct as it was when the pixelpipe was initialized. copied to avoid race conditions.
  dt_image_t image;
  // replaces the image's own output, unless its type is DT_COLORSPACE_NONE
  dt_color_target_t icc;
  const dt_dev_pixelpipe_iop_t *edit; // last edit when the request was bound
  GList *forms; // owned by this pipe until the next synchronization
  GHashTable *coverage; // resolved drawing and grid -> one plane for all consumers
  gboolean store_all_raster_masks;
  GSList *layers; // accepted dt_dev_layer_t values for the encoder

  // bytes held by raster producers and independent drawn groups
  size_t mask_cache_size;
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

static inline gboolean dt_pipe_pending(const dt_dev_pixelpipe_t *pipe)
{
  const dt_dev_pixelpipe_status_t status = dt_pipe_status(pipe);
  return status == DT_DEV_PIXELPIPE_DIRTY || status == DT_DEV_PIXELPIPE_QUEUED
         || status == DT_DEV_PIXELPIPE_RUNNING;
}

gboolean dt_pipe_accept(dt_dev_pixelpipe_t *pipe);

// small, module-specific values delivered with the accepted full frame
void dt_dev_pixelpipe_record_result(dt_dev_pixelpipe_iop_t *piece, const void *data, size_t size);
gboolean dt_dev_pixelpipe_read_result(const struct dt_iop_module_t *module, void *data, size_t size);

void dt_dev_pixelpipe_capture_observations(struct dt_develop_t *dev, dt_dev_pixelpipe_t *pipe);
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
// a device proof can warn even when the image output itself is unbounded
static inline gboolean dt_pipe_gamut_marks(const dt_dev_pixelpipe_t *pipe)
{
  return pipe->gamut_warning.enabled && (pipe->output_clip || pipe->delivery.separation.profile);
}
static inline gboolean dt_pipe_processing(dt_dev_pixelpipe_t *pipe)
{
  return dt_atomic_get_int(&pipe->shutdown) == DT_DEV_PIXELPIPE_PROCESSING;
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
gboolean dt_dev_piece_shutdown(const dt_dev_pixelpipe_iop_t *piece, const gboolean test);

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

/** the RGB of npixels clipped to [0, 1] into out, which may be in, as a
    file does: what an output_clip pipe's output holds */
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
  int filter_margin; // shared by spatial filters, zero requests exact support
} dt_dev_render_request_t;

// returns TRUE if the request could not be published
gboolean dt_dev_pixelpipe_render(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev,
                                 const dt_dev_render_request_t *request);
gboolean dt_dev_pixelpipe_process(dt_dev_pixelpipe_t *pipe,
                             struct dt_develop_t *dev,
                             const int x,
                             const int y,
                             const int width,
                             const int height,
                             const float scale);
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
/** release the drawn masks shared by the last attempt */
void dt_dev_pixelpipe_discard_drawn(dt_dev_pixelpipe_t *pipe);
void dt_dev_pixelpipe_retain_drawn(dt_dev_coverage_t *drawing, dt_halide_buffer_t *plane);
// the caller owns one reference on the consumer's grid
dt_halide_buffer_t *dt_dev_get_raster_mask(const dt_dev_pixelpipe_iop_t *source, dt_mask_id_t id,
                                           dt_dev_pixelpipe_iop_t *target);
const dt_halide_backend_t *dt_dev_pixelpipe_reader(const dt_dev_pixelpipe_t *pipe,
                                                   const dt_halide_buffer_t *image);
// request host samples inside an attempt, including a CPU operation on a device pipe
void *dt_dev_pixelpipe_host(dt_dev_pixelpipe_t *pipe, dt_halide_buffer_t *buffer);
// some helper functions related to the details mask interface
void dt_dev_clear_scharr_mask(dt_dev_pixelpipe_t *pipe);

int dt_dev_write_scharr_mask_halide(const dt_dev_pixelpipe_iop_t *piece, const dt_halide_call_t *call,
                                     const dt_iop_roi_t *roi, const gboolean rawmode);
void dt_dev_prepare_piece_cfa(dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi);

/* specialized version of dt_print for pixelpipe debugging */
void dt_print_pipe_ext(const char *title,
                       const dt_dev_pixelpipe_t *pipe,
                       const struct dt_iop_module_t *mod,
                       const dt_iop_roi_t *roi_in,
                       const dt_iop_roi_t *roi_out,
                       const char *msg, ...)
  __attribute__((format(printf, 6, 7)));

dt_halide_buffer_t *dt_dev_distort_detail_mask(dt_dev_pixelpipe_iop_t *piece, dt_halide_buffer_t *src);

dt_hash_t dt_dev_pixelpipe_piece_hash(const dt_dev_pixelpipe_iop_t *piece,
                                      const dt_iop_roi_t *roi,
                                      const gboolean include);

G_END_DECLS

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on
