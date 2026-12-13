# Pixelpipe Architecture

The **pixelpipe** is the core image processing engine of darktable. It is responsible for taking an input image (RAW or raster), passing it through a series of modules (IOPs), and producing an output for display (darkroom, thumbnail) or export.

## Core Structures

### `dt_develop_t`
Defined in `src/develop/develop.h`. The dev: the working context for processing one image at a time. The darkroom has one, reused when switching images; exports, thumbnails and some other features create their own (see [Core_Concepts.md](Core_Concepts.md)). Besides the pixelpipes (below) it holds the module list (`dev->iop`, a `GList` of `dt_iop_module_t`), the history stack (`dev->history` plus the `dev->history_end` cursor), and shared inter-module state such as `dev->chroma` (white balance data passed from `temperature.c` to `channelmixerrgb.c`). Most lifecycle operations (image load, history replay, parameter commits) act on this structure. For the event-by-event walkthrough see [Module_Lifecycle.md](Module_Lifecycle.md).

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
- `input_timestamp`: Timestamp of the input data, used for invalidation.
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
regions, then computes forwards as the recursion returns. A CPU restart
after a device error builds a fresh plan.

The plan records a pair of region-independent hashes for each piece. The
input hash identifies the preceding result. The output hash includes this
piece. A skipped piece passes its input through unchanged. The source hash
includes the image id, input, working, output and export profile identities
and output headroom. At colorout the key also acquires the resolved output
encoding, proof request and device encoding used for UI tones.

`dt_iop_commit_params()` records the operation, instance and parameter bytes
it actually committed in `piece->params_hash`. The fast blend cache needs
this identity before blending. The full `piece->hash` also covers blending,
mask groups and the refinement bypass. Both keys include the resolved
inputs described below. A change to blending alone can reuse the operation.

`dt_dev_pixelpipe_piece_hash(piece, roi, include)` selects the output prefix
when `include` is true and the input prefix otherwise. A NULL ROI returns
that prefix directly, as used by highlights' opposed reconstruction. A
pixel lookup adds the pipe type, detail request, exact ROI including scale,
and Scharr hash. Each lookup takes constant time with respect to the number
of preceding operations. Cache storage still uses exact regions.

### Resolved inputs and observations

A piece can register a byte span (`resolved`, `resolved_size`) of additional
inputs that the operation consumes. The piece owns the storage. Use fully
initialized values, including any padding. Keep pointers to scratch buffers
out of this span. For values depending on earlier pieces, `resolve` runs
once per active piece before its output format and keys are determined.
The descriptor available at this point contains source and format information
such as rawprepare levels. Values computed while processing pixels only
become available on the forward return through the pipe.

Exposure demonstrates the distinction. Manual compensation is resolved at
commit. Automatic exposure uses the raw histogram owned by the pipe piece
and the raw levels from the preceding format. Both paths yield a linear
transform. The same coefficients feed the CPU, OpenCL and descriptor
calculation. The descriptor propagates the maximum once for the operation,
regardless of the number of tiles or attempts. The effective EV exists
even when a cache hit skips exposure's pixel processing.

Preview scopes, module pickers and expanded histograms still use processing
callbacks. The plan marks the suffix starting at the earliest requested
observation. A cache hit there would skip the producer, so those outputs
use scratch storage. The prefix remains reusable. Sampling coordinates
belong to the observation and no longer enter the image hash.

### What the Cache Key Does Not Cover

The key does not hash the pipe or the image record wholesale. It hashes selected fields, so "I can reach it through `piece->pipe` or `self->dev`" is not a reason to assume an input is covered. Three cases worth knowing:

- **Image metadata other than the id.** The id identifies the image; it does not version it. Most of `dt_image_t` is capture data fixed at import, and the darkroom works from a copy of the record taken when the image was loaded (`dev->image_storage`, `src/develop/develop.c`), so that part cannot move under a running pipe. The database-backed part can, and none of it is read from that copy: on every call, `dt_variables_expand()` takes the rating from the live image-cache record and the color labels, tags and user metadata from their own tables (`src/common/variables.c`). Where each can be edited differs — the rating and the color labels from within the darkroom, the tagging panel there too when `plugins/darkroom/tagging/visible` is set, the user-metadata editor in lighttable and tethering only (`src/libs/metadata.c`).
- **Profile contents.** The four profiles are in the key by identity — the pipe's profile-info *pointers* are hashed, not what they point at. They are in the base hash of every lookup, rather than in a `piece->hash`, because profile changes are committed globally rather than per-module and so cannot be tracked per piece. A develop keeps one profile info per profile content (`dt_ioppr_add_profile_info_to_list()`): by type and file name, and for the system display entries, whose profile changes under the same name with their window's device encoding, also by the registry's `cmsHPROFILE`, so such a change gets a new info, and a new key.
- **Preferences and other process-global state.** `colorout` reads `plugins/lighttable/export/force_lcms2` from the config, and on a presented pipe the soft proof's settings, the export module's color settings among them (`src/iop/colorout.c`). What it resolves from them reaches the key through `pipe->colorout_request`, below.

Choose the dependency's owner according to its lifetime.

- **Persist editing choices in history.** The wrapper hashes the parameters
  passed to the commit, including defaults or an export-only history.
- **Resolve derived values on the piece.** See [Resolved inputs and observations](#resolved-inputs-and-observations).
- **Use a pipe field the framework already hashes.** `colorout` publishes its export profile with `dt_ioppr_set_pipe_export_profile_info()` precisely so that part *is* hashed. Likewise colorout hashes the target it resolved, a soft proof's included, into `pipe->colorout_request`, which the key takes from colorout's node on, with the window's device encoding, which the UI tones of the gamut check and the clipping indicators are authored in: only colorout and the stages after it read them, so a proof toggle keeps the cache lines before it. The headroom the target renders for is in the base hash, because tone mappers before colorout render for it. This is not a general escape hatch — these, the four profile-info pointers, the pipe type and the detail-mask flag are fixed slots, not somewhere to hang arbitrary state.
- **Invalidate explicitly.** For anything that cannot reach the key at all — an external file's contents, the image's tags — drop the stale cache lines yourself. `dt_iop_refresh_center()` and its siblings (see [IOP_Module_API.md — Pipeline Refresh Functions](IOP_Module_API.md#pipeline-refresh-functions)) invalidate every cache line from a given `iop_order` onwards immediately; `dt_dev_reprocess_center()` records the same boundary and the next pipe run applies it. The call is the easy half — the hard half is knowing when to make it, and neither example in the tree has a precise trigger. `rasterfile` hashes its own params and image id to decide when to re-read its file (`src/iop/rasterfile.c`), which catches a change of *which* file but not an edit to the file at that path, so it also reprocesses unconditionally from `gui_focus()`. Database metadata is the same shape: `DT_SIGNAL_METADATA_CHANGED` and `DT_SIGNAL_TAG_CHANGED` announce that something changed, but neither carries an image id, and `DT_SIGNAL_TAG_CHANGED` also fires for tag-dictionary edits that touch no image at all (`src/common/tags.c`). Either invalidate on every event, or re-read the value you depend on and compare it with the one you last used.

### Cache Storage (`dt_dev_pixelpipe_cache_t`)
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
Cache invalidation is handled via `dt_dev_pixelpipe_cache_invalidate_later` and `dt_dev_pixelpipe_cache_flush`.
-   `invalidate_later(pipe, order)`: Invalidates all cache lines for modules with `iop_order` >= `order`.
-   `flush(pipe)`: Invalidates everything.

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

This matters for modules that communicate via shared state. For example, `temperature.c` writes white balance coefficients into `dev->chroma.wb.coeffs` and into each pipe's `pipe->wb`. `channelmixerrgb.c` reads `dev->chroma` in `reload_defaults()`, and `pipe->wb` in `commit_params()` and `process()`. During reverse-order default loading, channelmixerrgb runs first, before temperature has refreshed its values, so any shared state a `reload_defaults()` depends on must be reset to a neutral value beforehand. During history replay, channelmixerrgb may commit before temperature, so it recomputes its white-balance-dependent illuminant in `process()`.

**Consequence:** Shared state (like `dev->chroma`) must be reset before reverse-order iteration. The framework does this via `dt_dev_reset_chroma()` immediately before `_dt_dev_load_pipeline_defaults()`; the neutral `wb.coeffs` it writes is what keeps the dependent defaults image-local. See [Module_Lifecycle.md](Module_Lifecycle.md#5-pipeline-ordering-asymmetry). For the white balance and color calibration case in full, see [How white balance and color calibration share state](iop/wb_and_colorcalibration/README.md).

## Introspection Connection

The parameters a module serializes — its `params_t` struct, which is also what `dt_dev_pixelpipe_iop_t->data` holds when the module defines no separate `data_t` — are binary blobs. The **[introspection](introspection.md)** system allows the core to copy, hash, and store these blobs without knowing their internal structure.
