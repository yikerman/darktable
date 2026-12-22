# Pixelpipe Architecture

The **pixelpipe** is the core image processing engine of darktable. It is responsible for taking an input image (RAW or raster), passing it through a series of modules (IOPs), and producing an output for display (darkroom, thumbnail) or export.

## Core Structures

### `dt_develop_t`
The [dev](Core_Concepts.md) is the working context for one image, defined in
`src/develop/develop.h`. The document holds the ordered settings for every instance
in `dev->edits` and the shared shapes in `dev->forms`. The
editor restores that document from `dev->history` at `dev->history_end` on load or
history navigation. Each pipe synchronizes directly from the document.
See [Module Lifecycle](Module_Lifecycle.md) for the editing paths.

### `dt_dev_pixelpipe_t`
Defined in `src/develop/pixelpipe_hb.h`. This structure represents a single instance of a processing pipeline. A `dt_develop_t` (the main development state) holds several pipes:
- `dev->full.pipe`: Main darkroom center view (via `dt_dev_viewport_t full`).
- `dev->preview_pipe`: Navigation/overview preview (direct member of `dt_develop_t`).
- `dev->preview2.pipe`: Second darkroom window (via `dt_dev_viewport_t preview2`).
- Export pipes are created on the fly.

A pan moves the viewport on the same sampling grid. A pending render
can finish. Each redraw checks whether the accepted frame covers the
visible part of the image at the requested scale. Missing coverage
requests the latest window even if there is no overview to fill the gap.
Relative panning places the existing margin along the direction of travel,
keeping room for a step back up to the usual centered margin.
Snapshots and duplicate previews never determine that window.

During a darkroom slider drag, the widget keeps the latest position until
the main pipe can accept another change. The viewport requests one third
of its normal sample density along each axis. This changes the sampling
grid independently of the module's fast mode. The overview waits until
release, which commits any pending value and requests both views at their
normal resolution, even when the last motion already set the final value.

Key members include:
- `nodes` is the single ordered list of pieces used for processing and geometry.
  Each piece points to its module.
- `forms` holds a deep copy of the shared shapes until the next synchronization or node cleanup.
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
- `iop_order` and `multi_priority` capture position and instance number at node creation.
- `dt_dev_pixelpipe_piece_active()` requires an enabled, unfiltered piece with a position other than `INT_MAX`.
- `processed_roi_in` and `processed_roi_out` are the planned input and output regions.
- `dsc_in` describes the upstream image. `plan.format` describes the unblended result.
- `blendop_data`: Pointer to the blending parameters for this instance.
- `histogram`: Histogram data for this module.
- `process_halide` binds the operation for the current settings. Host-only paths leave it unset.
- `process_tiling_ready`: (boolean) Flag indicating if tiled processing is ready/possible.

## Processing Flow

1.  **Bind the document.** `dt_dev_pixelpipe_change()` takes the history lock and
    binds the current settings, view and mask forms before computing dimensions.
2.  **Match the instances.** Each piece corresponds to one entry of `dev->edits`,
    including disabled instances. A change of instance, order or priority, or
    `DT_DEV_PIPE_REMOVE`, rebuilds the nodes. A piece owns its `data` between
    `init_pipe()` and `cleanup_pipe()`.
3.  **Commit settings.** Both synchronization paths use `_bind_document()`.
    `dt_dev_pixelpipe_synch_all()` commits every instance in processing order.
    `dt_dev_pixelpipe_synch_top()` commits all instances that have changed since
    this pipe last ran. A revision identifies a publication within this dev.
    Pixel reuse depends on the actual inputs.
4.  **Plan the request.** `dt_dev_pixelpipe_render()` selects the active chain.
    `modify_roi_in()` propagates the requested area backward. Each operation
    then resolves its additional inputs and declares its output format.
5.  **Execute.** `_required_range()` determines the missing results.
    `_execute()` starts at the latest usable input. With a retained
    delivery it can stop at the last observation, including an operation's
    input or its unblended result. Each image carries its descriptor
    and references its host and device storage.
6.  **Publish.** A frame becomes visible with its readouts after the
    completion check. `backbuf_dsc` describes the accepted output. A
    device retry repeats execution with the same plan.

### Input color profile output

The input color profile module (`colorin`) version 8 outputs the selected
working RGB profile for new settings. The working profile menu offers
linear RGB matrix profiles because scene-referred operations assume linear
light. Histories using an encoded working profile remain readable and show
that selection as legacy. Matrix profiles combine the input-to-XYZ
and XYZ-to-working-RGB matrices; ICC fallback transforms target the working
profile directly. Gamut clipping still happens in the selected clipping gamut.
DNG hue/saturation maps operate in ProPhoto RGB before returning working RGB.

Settings migrated from versions 1–7 set the internal `output_rgb` flag to false
and retain the original Lab output and processing paths. Query the committed
piece's `output_colorspace()` rather than assuming colorin always outputs Lab.
Lab modules downstream continue to use the pipeline's normal conversions.

## Pipeline Caching

### Hash-based Caching

A render attempt starts after synchronization, export filters and output
resolution. Under `busy_mutex`, `_plan_request()` walks the pieces in
processing order. Each active piece links to its neighbors in this pipe.
The renderer follows those links backwards to request input regions
before looking up any pixels. This keeps the coordinate mapping
for [raster consumers](computation.md#raster-dependencies) current even
when the image comes from the cache.

The active pieces determine which raster outputs and detail masks are needed.
Every plan recomputes this demand, so disabling an operation or removing its
last detail threshold releases the requirement even on a single-instance update.

Each active piece records three ordered prefixes. `plan.input` identifies
the preceding result. `plan.operation` adds this operation's inputs.
`plan.output` adds blending when enabled. A skipped piece passes its
input through unchanged. The
[analysis domain](computation.md#whole-image-analysis) becomes part of
the prefix at the first operation that consumes it. The source hash
includes the image id, input dimensions, source scale and normalized
buffer descriptor. An input with a different row stride or white balance
requires a new result even if the requested rectangle is identical.
Replacing pixels in place under the same id and layout still requires a
source refresh. Input and working profiles are shared dependencies.
The warp filter is bound before canvas sizing and the scaling filter before
region planning. Both enter the source key. Geometry, image and mask sampling
and device retry use these same filters through the end of the request.
Output-dependent operations include the values they actually use.
At colorout the key includes the delivery profile and encoding, the
effective transform and any gamut warning drawn into the image.
Host simulation and paper viewing conditions belong to the frame.

`dt_iop_commit_params()` records the operation, instance and committed
parameter bytes in `piece->hash`. Planning hashes the form tree from the
same snapshot used for rendering. A clone source affects the operation
itself. A blend mask and the refinement bypass affect its blended result.

`dt_dev_pixelpipe_piece_hash(piece, roi, include)` selects the output prefix
when `include` is true and the input prefix otherwise. A NULL ROI returns
that prefix directly. Inpaint opposed also needs its sensor region. A
pixel lookup adds the device selected for the attempt, pipe type,
scaling policy, detail request and exact ROI including scale. Each lookup takes
constant time with respect to the number of preceding operations.

### Resolved inputs and observations

A piece can register a byte span (`resolved`, `resolved_size`) of additional
inputs that the operation consumes. The piece owns the storage. Use fully
initialized values, including any padding. Keep pointers to scratch buffers
out of this span. For values depending on earlier pieces, `resolve` runs
once per active piece before its output format and keys are determined.
The descriptor includes the upstream white balance, crop phase, levels
and processed maxima. The operation declares its own metadata once via
`output_format()`. The pixel callbacks can therefore run any number of
times without accumulating metadata changes. A color conversion for
blending changes the color space of the result supplied downstream.

Exposure demonstrates the distinction. Manual compensation is resolved at
commit. Automatic exposure uses the piece's raw histogram, keyed by
image and sensor crop, and the raw levels from the preceding format.
Both paths yield a linear
transform. The same coefficients feed every Halide target and the descriptor
calculation. The descriptor propagates the maximum once for the operation,
regardless of the number of tiles or attempts. The effective EV exists
even when a cache hit skips exposure's pixel processing.

A missing observation requires its producer to run. A module picker
can [reuse its input](computation.md#reading-retained-values) and
samples the operation's output before blending. Sampling coordinates
belong to the observation. The [frame handoff](computation.md#render-completion) determines whether
those results reach the GUI.

### What the Cache Key Does Not Cover

The key does not hash the pipe or the image record wholesale. It hashes selected fields, so "I can reach it through `piece->pipe` or `self->dev`" is not a reason to assume an input is covered. Three cases worth knowing:

- **Image metadata other than the id.** The id identifies the image; it does not version it. Most of `dt_image_t` is capture data fixed at import, and the darkroom works from a copy of the record taken when the image was loaded (`dev->image_storage`, `src/develop/develop.c`), so that part cannot move under a running pipe. The database-backed part can, and none of it is read from that copy: on every call, `dt_variables_expand()` takes the rating from the live image-cache record and the color labels, tags and user metadata from their own tables (`src/common/variables.c`). Where each can be edited differs — the rating and the color labels from within the darkroom, the tagging panel there too when `plugins/darkroom/tagging/visible` is set, the user-metadata editor in lighttable and tethering only (`src/libs/metadata.c`).
- **Profile contents.** Profile-info pointers identify allocations within one develop.
  Nested images can outlive that develop, so the renderer uses the profile
  type, filename, intent and the registry's identity for the loaded content. A system display
  profile can change under the same filename, so that lookup also uses the registry's
  `cmsHPROFILE`. Temporary allocation addresses cannot serve as profile identities.
- **Preferences and other process-global state.** Colorout includes the effective transform and gamut margin in its resolved inputs. Device proofing and paper simulation happen after delivery and reuse the cached pixels.

Choose the dependency's owner according to its lifetime.

- **Record editing choices in the document.** The wrapper hashes the parameters
  passed to the commit, including defaults or an export-only style.
- **Resolve derived values on the piece.** See [Resolved inputs and observations](#resolved-inputs-and-observations).
- **Declare values from other operations.** AgX resolves its base primaries after
  colorout commits. The image profile and peak include any export
  override. Filmic RGB v4 and v5 use the image profile. AgX and
  sigmoid include the target peak when following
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
Two working buffers rotate through host operations. Screen pipes can
retain distinct inputs for [resampling, editing and drag feedback](computation.md#reading-retained-values)
on the processing target.
The source upload is shared while the decoded image stays current.
A read requires an exact
key and byte count. See [reading retained values](computation.md#reading-retained-values).

A newly reserved line stays private until processing, device synchronization
and publication succeed. `dt_dev_pixelpipe_cache_finish()` discards pending
keys on failure. Previously completed entries remain valid until eviction
or invalidation.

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
-   Running darktable with `-d pipe` shows the operations that ran.
-   `-d memory` shows cache memory usage.

## Regions of Interest (ROI)

Darktable processes images in chunks (tiles) or just the visible area to save memory and improve performance.

-   **`roi_out`**: The region the module *must* produce.
-   **`roi_in`**: The region the module *needs* from the previous module.

How the two relate depends on what the module does:

-   **Point operations** (exposure, curves): `roi_in == roi_out`.
-   **Geometric operations** (lens correction, rotate): `roi_in` is a transformed version of `roi_out`.
-   **Neighborhood operations** (blur, sharpen): `roi_in` is slightly larger than `roi_out` (padding).

The [host tiler](computation.md#geometry-and-tiling) uses this mapping for each subregion.

For a finite filter, use `dt_iop_window_input()` in `modify_roi_in()`
with the support of all passes combined. The planner maps the full frame
and the requested window backward together. The full frame on this grid
(`piece->plan.domain`) bounds the extra input. For example, export scaling
can round away the last sensor row. A viewport and a tile must both stop
at the resulting edge. The kernel writes only the requested output, so
leave the tiler's extra overlap at zero. See [sharpen](../src/iop/sharpen.c).

Only filters that can treat a window edge as an image edge may opt into
bounded support. Use `DT_DEV_REGION_FILTER` for a symmetric neighborhood
and `DT_DEV_REGION_FULL_FILTER` for a filter such as a recursive Gaussian
that normally needs the entire grid. A zoomed darkroom request shares
one margin across those filters. The input rectangle enters the operation
key. Tiles still request their complete support inside that input.

Export and high quality processing use exact support. Geometry, clone
sources and sensor alignment keep their required samples. A whole-image
analysis also needs exact inputs from every preceding operation.

Use `DT_DEV_REGION_WARP` when the input is sampled through a projection
or lens map. Bound the filter taps by `dt_dev_piece_input_grid()`.
The upstream analysis frame stays fixed when the filter radius changes.
An exact crop propagates its placement through the same grid instead.

## Halide kernels

The build uses [Halide generators](https://halide-lang.org/docs/HalideCMakePackage.html)
to compile the [registered operations](../src/halide/operations.cmake) ahead of time.
Build Halide from its development branch. The [tested revision](https://github.com/halide/Halide/commit/6e4f6288e54e1024f96b915ccbf87ebfc94faf87)
reports version 23. Set `CMAKE_PREFIX_PATH` to the Halide installation if CMake cannot find it.
The generated functions share one runtime in libdarktable.

Every build includes CPU. Linux and Windows default to OpenCL and also
offer Vulkan. Windows also supports Direct3D 12. macOS uses Metal.
The processing preference
`compute_backend` is read once at startup. Pass `--core --conf compute_backend=CPU`
to darktable-cli for a CPU render.

One device serves the whole process. `dt_halide_devices_select()` prefers a
discrete GPU, then the vendor's driver over Mesa's OpenCL, then the most
memory. A driver translating to Direct3D 12 comes last. The preference
`gpu_device` can name another device, including a software one, as listed by
`-d pipe`. A name unknown to the backend means automatic.
If there is no GPU, the CPU backend is used from the start.

`opencl.c` and `vulkan.c` list the devices and bind the selected one.
Halide has no usable override for Direct3D 12, where it takes the adapter with
the most dedicated memory. Metal uses the system default.

A failed GPU attempt retries on CPU using
the same plan. The next request uses the configured backend again.

A legacy edit can request Lab output from colorin. Color calibration then
consumes a separate Lab-to-RGB conversion.
Matrix profiles, including nonlinear curves and HDR transfer functions,
can stay on the device. Working RGB can feed color calibration directly.
DNG hue/saturation maps run on the same target as the input matrix.
LittleCMS transforms still require host pixels.

Keep related generators together in [src/halide](../src/halide). Register
each family once in [operations.cmake](../src/halide/operations.cmake), e.g.
`dt_halide_kernels(sigmoid.cc sigmoid_channels sigmoid_ratio)`. Families
build independently and share a runtime. The build derives the target
table from the generated C signatures. The
[module callback](IOP_Module_API.md#halide-processing) chooses the operation
and supplies the resolved parameters. Keep profile selection, fitting,
pixel interpretation and readouts in the plan.

Image kernels use interleaved float RGBA or a single plane on a mosaic
or mask grid. The input descriptor also permits a 16-bit unsigned mosaic
before raw preparation. The same descriptor binds a host tile and a
device input. For several passes, allocate temporary float planes with
`dt_halide_alloc_channels()` on the selected target and release them with
`dt_halide_free()`. A borrowed input never owns its host pixels.

Buffer coordinates begin at the planned region's origin. The host pointer
addresses that first sample.
For C channels the strides in elements for x, y and channel are C, C times
the window width and 1. Exposure applies its linear transform to all four channels.
Colorin writes zero in the fourth channel for matrix conversion to Lab and
preserves it for RGB. Standalone color conversion, color calibration and
sigmoid preserve the fourth channel. The schedule must support a single
sample and partial vectors and blocks at either edge.

## Pipeline Ordering Asymmetry

Full synchronization follows forward pipe order. A single-instance update
can change white balance while leaving the color calibration piece untouched.
Color calibration therefore resolves the affected illuminants from `pipe->wb`
when the plan is bound.

On image load, `_dt_dev_load_pipeline_defaults()` walks in reverse pipe order.
`dt_dev_reset_chroma()` clears the camera references before that walk so color
calibration can use neutral multipliers until white balance loads the new references.
See [Module Lifecycle](Module_Lifecycle.md#5-pipeline-ordering-asymmetry) and
[How white balance and color calibration share state](iop/wb_and_colorcalibration/README.md).

## Introspection Connection

The parameters a module serializes — its `params_t` struct, which is also what `dt_dev_pixelpipe_iop_t->data` holds when the module defines no separate `data_t` — are binary blobs. The **[introspection](introspection.md)** system allows the core to copy, hash, and store these blobs without knowing their internal structure.
