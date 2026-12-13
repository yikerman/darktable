# Pixelpipe Architecture

The **pixelpipe** is the core image processing engine of darktable. It is responsible for taking an input image (RAW or raster), passing it through a series of modules (IOPs), and producing an output for display (darkroom, thumbnail) or export.

## Core Structures

### `dt_develop_t`
Defined in `src/develop/develop.h`. The dev: the working context for processing one image at a time. The darkroom has one, reused when switching images; exports, thumbnails and some other features create their own (see [Core_Concepts.md](Core_Concepts.md)). Besides the pixelpipes (below) it holds the module list (`dev->iop`, a `GList` of `dt_iop_module_t`), the history stack (`dev->history` plus the `dev->history_end` cursor), and shared inter-module state such as `dev->chroma` (camera references for white balance). Most lifecycle operations (image load, history replay, parameter commits) act on this structure. For the event-by-event walkthrough see [Module_Lifecycle.md](Module_Lifecycle.md).

### `dt_dev_pixelpipe_t`
Defined in `src/develop/pixelpipe_hb.h`. This structure represents a single instance of a processing pipeline. A `dt_develop_t` (the main development state) holds several pipes:
- `dev->full.pipe`: Main darkroom center view (via `dt_dev_viewport_t full`).
- `dev->preview_pipe`: Navigation/overview preview (direct member of `dt_develop_t`).
- `dev->preview2.pipe`: Second darkroom window (via `dt_dev_viewport_t preview2`).
- Export pipes are created on the fly.

Key members include:
- `nodes`: A `GList` of `dt_dev_pixelpipe_iop_t` representing the processing chain.
- `image`: The `dt_image_t` being processed.
- `input`: The source image data (float buffer).
- `cache`: The hash-based pixel cache (`dt_dev_pixelpipe_cache_t`).
- `dt_pipe_status()` reports whether this pipe needs work, is rendering or has finished.
- `bypass_blendif`: (boolean) If true, blending is bypassed (e.g., for mask display).
- `mask_display`: Controls how/if masks are displayed in the UI.
- `output`, `output_encoding`, `frame`, `backbuf`: What a screen pipe is asked to render to, what its output values actually are, the last frame it published in that encoding, and, for the other pipes, the last module's output. See [display_presentation.md](display_presentation.md).

### `dt_dev_pixelpipe_iop_t`
Defined in `src/develop/pixelpipe_hb.h`. Represents a specific instance of a module *within a pipe*. While `dt_iop_module_t` represents the module's global state and settings, `dt_dev_pixelpipe_iop_t` ("piece") holds the state specific to one execution context.

Key members:
- `module`: Pointer to the logic definition (`dt_iop_module_t`).
- `data`: Pointer to this piece's processing data — either a plain copy of the module's `params_t`, or a module-defined `data_t` produced by `commit_params()` (see [IOP_Module_API.md](IOP_Module_API.md#params_t-vs-data_t--the-two-parameter-structs)).
- `enabled`: Whether this node is active in this run.
- `roi_in`, `roi_out`: Regions of Interest (see below).
- `blendop_data`: Pointer to the blending parameters for this instance.
- `histogram`: Histogram data for this module.
- `process_cl_ready`: (boolean) Flag indicating if OpenCL processing is ready/possible.
- `process_tiling_ready`: (boolean) Flag indicating if tiled processing is ready/possible.

## Processing Flow

1.  **Change Detection**: `dt_dev_pixelpipe_change()` checks flags to see what changed (history, params, zoom).
2.  **Node construction** — only when the topology changed (`DT_DEV_PIPE_REMOVE`), not on every run: `dt_dev_pixelpipe_cleanup_nodes()` tears the node list down and `dt_dev_pixelpipe_create_nodes()` rebuilds it.
    -   Creation walks *every* module in `dev->iop`, enabled or not, and gives each one a `dt_dev_pixelpipe_iop_t`. Enablement is recorded in `piece->enabled`, not by leaving the node out.
    -   Each node's `piece->data` is allocated here, by `dt_iop_init_pipe()` calling the module's `init_pipe()` (or the default, which `calloc()`s `params_size` bytes). Teardown calls `piece->module->cleanup_pipe()` directly.
    -   This is the `piece->data` *lifetime*: it spans however many processing runs happen before the next topology change, and `commit_params()` overwrites its contents in place.
3.  **Synchronization**:
    -   `dt_dev_pixelpipe_synch_all()`: first commits every module's `default_params` over all nodes, then replays the history stack on top.
    -   Calls `commit_params()` on modules to transform or copy parameters from the global module state into the pipe-specific `piece->data`.
    -   This ensures thread safety: the pipe runs on a copy of parameters.
4.  **Processing**: `dt_dev_pixelpipe_process()` is the main driver.
    -   It determines the "Region of Interest" (ROI) starting from the requested output (screen area or export size).
    -   **Back-propagation**: It iterates *backwards* from the last module to the first. It calls `modify_roi_in()` on each module to ask: "If I need this output area, what input area do you need?".
        -   Calculates distorts, lens corrections, crops, etc.
    -   **Forward-processing**: It iterates *forwards* from the first module.
        -   Checks the cache (`pixelpipe_cache`). If a hash matches, it reuses the buffer.
        -   If not cached, it calls `process()` (or `process_cl` for OpenCL).
        -   Stores the result in the cache if appropriate.

### Input color profile output

The input color profile module (`colorin`) version 8 outputs the selected
working RGB profile for new settings. Matrix profiles combine the input-to-XYZ
and XYZ-to-working-RGB matrices; ICC fallback transforms target the working
profile directly. Gamut clipping still happens in the selected clipping gamut.
DNG hue/saturation maps operate in ProPhoto RGB before returning working RGB.

Settings migrated from versions 1–7 set the internal `output_rgb` flag to false
and retain the original Lab output and processing paths. Query the committed
piece's `output_colorspace()` rather than assuming colorin always outputs Lab.
Lab modules downstream continue to use the pipeline's normal conversions.

## Pipeline Caching

### Hash-based Caching

A render attempt starts after history replay, export filters and output
resolution. Under `busy_mutex`, `dt_dev_pixelpipe_plan()` walks the pieces in
processing order. Each active piece points back to the previous active piece
of **this pipe**. The renderer follows those links backwards to request input
regions before looking up any pixels. This keeps the coordinate mapping
for [raster consumers](computation.md#raster-dependencies) current even
when the image comes from the cache. A CPU restart
after a device error builds a fresh plan.

The plan records a pair of hashes for each piece. The
input hash identifies the preceding result. The output hash includes this
piece. A skipped piece passes its input through unchanged. The
[analysis domain](computation.md#whole-image-analysis) becomes part of
the prefix at the first operation that consumes it. The source hash
includes the image id, input dimensions, source scale and normalized
buffer descriptor. An input with a different row stride or white balance
requires a new result even if the requested rectangle is identical.
Replacing pixels in place under the same id and layout still requires a
source refresh. Input and working profiles are shared dependencies.
Output-dependent operations include the values they actually use.
At colorout the key also includes the output profile, encoding, proof
request and device encoding used for UI tones.

`dt_iop_commit_params()` records the operation, instance and parameter bytes
it actually committed in `piece->params_hash`. The fast blend cache needs
this identity before blending. The committed `piece->hash` also covers blend
settings and the refinement bypass. Planning hashes the form tree from
the same snapshot used for rendering. A clone source affects the operation
itself. A change to a blend mask alone can reuse the operation.

`dt_dev_pixelpipe_piece_hash(piece, roi, include)` selects the output prefix
when `include` is true and the input prefix otherwise. A NULL ROI returns
that prefix directly. Inpaint opposed also needs its sensor region. A
pixel lookup adds the device selected for the attempt, pipe type,
detail request, exact ROI including scale, and Scharr hash. Each lookup takes
constant time with respect to the number of preceding operations. The canvas also supports [regional coverage](computation.md#regional-coverage)
when the operation declares a compatible sampling contract.

### Resolved inputs and observations

A piece can register a byte span (`resolved`, `resolved_size`) of additional
inputs that the operation consumes. The piece owns the storage. Use fully
initialized values, including any padding. Keep pointers to scratch buffers
out of this span. For values depending on earlier pieces, `resolve` runs
once per active piece before its output format and keys are determined.
The descriptor available at this point contains source and format information
such as rawprepare levels. Values computed while processing pixels only
become available on the forward return through the pipe. A cache hit
restores the descriptor stored with the pixels into `pipe->dsc`. The
next operation takes its input snapshot from that descriptor. A cache
miss follows the same rule and stores the result after processing.

Exposure demonstrates the distinction. Manual compensation is resolved at
commit. Automatic exposure uses the piece's raw histogram, keyed by
image and sensor crop, and the raw levels from the preceding format.
Both paths yield a linear
transform. The same coefficients feed the CPU, OpenCL and descriptor
calculation. The descriptor propagates the maximum once for the operation,
regardless of the number of tiles or attempts. The effective EV exists
even when a cache hit skips exposure's pixel processing.

Module pickers and preview histograms can [read retained
values](computation.md#reading-retained-values) before execution. Only
a missing measurement forces the pipe to evaluate its producer. A
picker that requests the operation's output needs its value before
blending. Sampling coordinates belong to the observation. The
[frame handoff](computation.md#render-completion) determines whether
those results reach the GUI.

### What the Cache Key Does Not Cover

The key does not hash the pipe or the image record wholesale. It hashes selected fields, so "I can reach it through `piece->pipe` or `self->dev`" is not a reason to assume an input is covered. Three cases worth knowing:

- **Image metadata other than the id.** The id identifies the image; it does not version it. Most of `dt_image_t` is capture data fixed at import, and the darkroom works from a copy of the record taken when the image was loaded (`dev->image_storage`, `src/develop/develop.c`), so that part cannot move under a running pipe. The database-backed part can, and none of it is read from that copy: on every call, `dt_variables_expand()` takes the rating from the live image-cache record and the color labels, tags and user metadata from their own tables (`src/common/variables.c`). Where each can be edited differs — the rating and the color labels from within the darkroom, the tagging panel there too when `plugins/darkroom/tagging/visible` is set, the user-metadata editor in lighttable and tethering only (`src/libs/metadata.c`).
- **Profile contents.** Interned profile-info pointers identify profiles within a develop session.
  The profile registry supplies an identity for the loaded content. A system display
  profile can change under the same filename, so that lookup also uses the registry's
  `cmsHPROFILE`. Temporary allocation addresses cannot serve as profile identities.
- **Preferences and other process-global state.** `colorout` reads `plugins/lighttable/export/force_lcms2` from the config, and on a presented pipe the soft proof's settings, the export module's color settings among them (`src/iop/colorout.c`). What it resolves from them reaches the key through `pipe->colorout_request`, below.

Choose the dependency's owner according to its lifetime.

- **Persist editing choices in history.** The wrapper hashes the parameters
  passed to the commit, including defaults or an export-only history.
- **Resolve derived values on the piece.** See [Resolved inputs and observations](#resolved-inputs-and-observations).
- **Declare values from other operations.** AgX resolves its base primaries after
  colorout commits. Its "export profile" choice means the profile set on the image,
  before any format or proof override. Filmic RGB v4 and v5 color science use the
  actual output profile. AgX and sigmoid include the mastering peak when following
  the output. The [delivery tests](../src/tests/unittests/catalog/test_catalog_delivery.c)
  cover edits during a render, a fixed export override and a changing peak.
- **Read RGB profiles from the plan.** The ordered walk sets `piece->plan.profile`
  to the profile at that instance. `piece->plan.work_profile` is available between
  colorin and colorout. Legacy RGB operations and display-space masks use fixed
  coefficients outside that interval. A picker or a scene-space mask uses the
  current profile. Changing the live order or editing colorin cannot change a
  render already in progress. Color balance RGB, color equalizer and saturation
  curve resolve gamut tables here too. The table depends on the profile matrix
  and saturation formula. A profile change can leave the module parameters
  untouched.
- **Commit display controls with the pipe.** The clipping indicators resolve
  their thresholds and marker colors before lookup. Both backends consume
  those values. Changing the solid RAW marker color leaves CFA mode unchanged.
- **Resolve external resources before lookup.** The
  [rasterfile example](computation.md#external-raster-inputs) holds a
  reference to exactly the pixels covered by its content hash.
- **Capture the result of variable expansion.** The
  [watermark](computation.md#watermarks) hashes the expanded SVG, so
  metadata and tag notifications can request a render while retaining
  cached results for unchanged inputs.

### Cache Storage (`dt_dev_pixelpipe_cache_t`)
Each canvas rotates working buffers and can reserve up to two inputs
selected by the active plan. An input's position determines whether it
is worth copying from a device. Its key determines whether it can be
read. See [reading retained values](computation.md#reading-retained-values).

A newly reserved line is pending. Both lookup paths ignore pending
lines. After processing, final readback and the device event check,
`dt_dev_pixelpipe_cache_finish()` makes the surviving writes reusable.
Invalidation during processing takes precedence. A failed attempt drops
its pending keys and the fast blend result. Previously completed entries
that survived eviction and invalidation remain valid. OpenCL restart still
flushes the cache.

The plan and preview data become eligible for reading after successful
completion. See [the computation RFC](computation.md) for the limits of
this first implementation.

### Invalidation
The GUI queues a refresh with `dt_dev_pixelpipe_cache_request(pipe, order)`.
Requests combine by taking the earliest order. A redraw at `INT_MAX`
leaves the pending range unchanged. The worker takes that range before
lookup and invalidates both cached pixels and retained histograms from
that operation onward. Requests arriving after that point remain pending
for the next attempt.

Only the worker may invalidate a range immediately with
`dt_dev_pixelpipe_cache_invalidate_later()` or clear the whole range with
`dt_dev_pixelpipe_cache_flush()`.

Debugging flags:
-   Running darktable with `-d pipe` shows cache hits/misses.
-   `-d memory` shows cache memory usage.

## Regions of Interest (ROI)

Darktable processes images in chunks (tiles) or just the visible area to save memory and improve performance.

-   **`roi_out`**: The region the module *must* produce.
-   **`roi_in`**: The region the module *needs* from the previous module.

How the two relate depends on what the module does:

-   **Point operations** (exposure, curves): `roi_in == roi_out`.
-   **Geometric operations** (lens correction, rotate): `roi_in` is a transformed version of `roi_out`.
-   **Neighborhood operations** (blur, sharpen): `roi_in` is slightly larger than `roi_out` (padding).

## Threading and OpenCL

The pixelpipe is designed to be threaded.
-   **CPU**: Modules use OpenMP (`DT_OMP_FOR`) within their `process()` function to parallelize loops.
-   **GPU**: If OpenCL is available and enabled, the pipe looks for `process_cl()` callbacks. The pipe handles data transfer to/from the GPU.

## Pipeline Ordering Asymmetry

Two key pipeline operations iterate modules in **different** orders:

- **`commit_params()`** (through `synch_all`) first commits every piece's defaults in forward pipe order, then replays the history items in **history order**, which is the order of the user's edits. So a downstream module can commit before an upstream one. Only processing itself is guaranteed to run in pipe order.
- **`_dt_dev_load_pipeline_defaults()`** runs in **reverse** pipe order (e.g., channelmixerrgb before temperature). It is called when an image is loaded (`dt_dev_read_history_ext()`).

During reverse-order default loading, color calibration runs before white balance. `dt_dev_reset_chroma()` clears the camera references and image id before that walk. Color calibration can then use neutral multipliers until white balance loads the new image's references. A history replay may also commit color calibration first. Processing recomputes the illuminant using the pipe's own committed `pipe->wb`. See [Module_Lifecycle.md](Module_Lifecycle.md#5-pipeline-ordering-asymmetry). For the white balance and color calibration case in full, see [How white balance and color calibration share state](iop/wb_and_colorcalibration/README.md).

## Introspection Connection

The parameters a module serializes — its `params_t` struct, which is also what `dt_dev_pixelpipe_iop_t->data` holds when the module defines no separate `data_t` — are binary blobs. The **[introspection](introspection.md)** system allows the core to copy, hash, and store these blobs without knowing their internal structure.
