# RFC 23005 - rendering from committed inputs

[Issue 23005](https://github.com/darktable-org/darktable/issues/23005)
asks how an edit, a cached result and an observation can describe the
same computation. This document distinguishes the contract we want from
the subset implemented in the [pixelpipe](pixelpipe_architecture.md).

## Contract

1. **Explicit inputs.** The editor resolves the selected history,
   defaults, instance order and any export style. Each operation consumes
   committed inputs. Capture external resources at the boundary that owns
   them. A cache key identifies those same inputs for their lifetime.
2. **Explicit outputs.** Pixels, their interpretation, masks, reductions
   and observations are values. A consumer requests a value. Reuse of
   cached pixels must leave the requested value available.
3. **Equivalent execution.** Fix the sampling geometry, quality and
   numerical contract. Under those conditions a cache hit, a fresh render,
   a tiled render and a retry must agree. A fused implementation must
   preserve every requested intermediate value.

History remains the persistent representation. A render request adds the
viewport or export geometry, the resolved delivery and proof settings,
and the observations to produce. A change to the viewer can reuse the
photographic result. A mastering peak change reaches tone mappers that
consume it. These dependencies follow the [delivery and frame
model](display_presentation.md).

## The document boundary

`dev->edits` contains one entry per instance in processing order. It
includes disabled instances and resolved defaults. `dt_dev_publish_edit()`
publishes working settings. Recording an undo step is a separate operation.
Loading an image or selecting a history position restores this same
representation. Pinning the open image copies the document without copying
its history. The editor resolves first-open behavior when loading the
document. Saving the original cannot change how a pinned view interprets
a zero-radius capture sharpening preset.

At binding, each pipe takes its own view and copy of the shared forms.
A shape change can be visible during a drag before the editor records an
undo step. Subsequent changes reach the next bind. Geometry, raster source
lookup and execution use the same ordered pieces.

Two pipes can miss different sets of edits. Each compares its pieces with
the published revisions, then commits the changed instances in order. A
full bind must give the same result. Revision numbers stay out of the
pixel keys. The [document tests](../src/tests/unittests/catalog/test_catalog_document.c)
exercise both paths, including publication without a history change.

## Execution

A request selects a window, scale, delivery and measurements. Each pipe
owns its bound pieces through planning and all attempts. The planner
links active operations, propagates regions backward, then computes
formats and identities forward. A disabled or omitted operation passes
its input through. An export can omit gamma or final scaling without
changing the bound settings.

For each active operation the input, the unblended result and the
blended result can have different consumers. The executor searches
backward for the latest usable input and evaluates the remaining
operations in order. Host and device execution share the same order
of conversions, measurements, processing and blending. An attempt
owns its working buffers and unpublished results.

A device failure can require a new attempt. Keep the plan, including
any resolved file contents and measurement selections. Discard the
failed attempt's work and bind storage for the new device.

Exact pixel keys include the target of the attempt that produced the
frame. A CPU retry preserves its identity until the next render starts.
A host-only operation inside a GPU attempt belongs to that attempt.
A query without a region describes the same edit across targets.

Exposure illustrates the split between resolving settings and applying them.

```text
raw samples + sensor crop  -> histogram
histogram + percentile + raw levels + target  -> effective EV
manual slider + EXIF compensation             -> manual EV

selected EV + black  -> offset and scale
                              |
             +----------------+------------------+
             v                                   v
     input pixels -> output pixels       input maximum -> output maximum
```

The raw histogram belongs to the image's piece. A percentile edit reuses
it. The effective EV is also the preview observation. The label and proxy
read the accepted result for the matching image and settings. The exposure kernels only transform pixels. The output format
propagates the maximum from the upstream descriptor. Tiling and device
retry therefore cannot multiply the maximum repeatedly.

The global picker and scopes share the preview's proofed pixels, view
encoding and scope profile. The final readback supplies the delivery
image. Proofing operates on the frame's private copy, so a later picker
can request native inks from the same delivery without another readback.
Mask display can require a separate clean measurement image. The
attempt owns these extra results through publication or discard.

White balance resolves one set of coefficients per pipe. Color calibration
[chooses the first unmasked adaptation](iop/wb_and_colorcalibration/README.md#which-instance-performs-chromatic-adaptation)
from the edit when setting defaults or warnings. Rebuilding a preview cannot
change which adaptation a new instance saves in history.

## Raster dependencies

GTK captures the focused instance, operation tag filter, scaling policy
and mask controls before dispatch. A module can request its own display
from Quick Access even when it lacks blend focus. The worker uses the resulting
view for geometry, processing and blending. A suppression request changes
the blend result while preserving the identity of the operation. A visible
overlay also needs the blend step's empty-mask decision, which both
targets publish through the same helper.

Planning links the active pieces and records each requested output id on
its producer. Classic blends name the operation and instance directly.
The planner walks the pipe's copy of each flexi group to resolve its raster
elements. Export can request all outputs. Binding a pipe copies the
published blend parameters into the piece. The
mask menu holds output names. Renumbering a live source updates its
references in the edit and history, including flexi form snapshots.

The planner propagates the requested region back through the whole
active chain before any pixel hit can stop execution. This matters when
undoing a crop. A hit can supply the right image while the next blend
still needs the coordinate mapping from an earlier source to that crop.

Detail and raster planes use the same distortion path. Demosaic produces
detail on its input grid, before resampling. Rawprepare produces it on
its output grid, after cropping. Reusing the plane requires the same
producer result and grid. A different edit can have the same dimensions.

Drawn shapes are independent of pixel values. Blends on the same
geometry and output grid can share coverage. A gradient can be the
whole mask in one blend and the first member of a mixed group in
another. A smaller window can use the same samples when their
interpolation phase agrees. Each group remembers where to resume its
own [ordered fold](masks_data_model.md#operators). After a member that needs pixels,
independent drawings keep their positions. Grouping them together
would change the result of exclusion. Refinement consumes the original
coverage and the current guide.

A raster producer holds one region of planes, indexed by output id.
The region key includes the producer result, sampling grid and device.
Classic and flexi blends take a reference to a plane and transform it
through the active chain on the consuming target. Each transform
releases the preceding temporary. Moving a crop can leave the form
and destination rectangle unchanged while moving the shape in that
rectangle. A hover preview requests host samples explicitly.

A layered export transforms each requested mask to the delivery grid
and makes its pixels readable before accepting the image. If a device
transfer fails, the same retry covers the image and all its layers.
Encoders receive names and complete channels in `pipe->layers`.

A missing plane forces execution from its producer. The prefix stays
reusable. If the producer returns pixels without a requested plane, the
rest of that attempt runs without caching. The same restriction applies
to downstream statistics, so the next render uses the recovered plane for
analysis too. Classic blending uses zero coverage for the missing plane.
Flexi passes a zero mask to the group. If the producer
normally supplies a mask, the group can still invert that zero on the
affected frame.

A module that produces its own raster runs on the full requested region
until the tiler can assemble mask tiles. Masks produced by blending
already cover the assembled output.

The current plan determines which raster planes can be reused. A changed
input or a removed consumer releases its old plane. Preview hover and
layered export still need their source planes. Failed attempts discard
raster planes before releasing the pipe.

The [raster tests](../src/tests/unittests/catalog/test_catalog_raster.c)
exercise crop undo, panning, eviction, an interrupted attempt, missing
and replaced inputs, concurrent pipes and retained export layers.

## External raster inputs

An active external raster source resolves its mask before image cache
lookup when a later operation or mask display needs it. The source
selection comes from the committed parameters and the pipe's image id.
The module keeps a single decoded result. A pipe holds its own reference
to the immutable float pixels, so changing the shared entry cannot
change a running render. Vectorization acquires the GUI selection through
the same loader.

The image key includes a hash of the decoded dimensions and samples.
The loader checks the file identity, etag and change time to decide
whether it can reuse a decode. If the filesystem reports no identity or
etag, it decodes on each request. A filesystem that reports an unchanged
revision for modified bytes can still hide a change. A new render checks
the file. There is no background file watcher.

See [the external raster tests](../src/tests/unittests/iop/test_rasterfile.c)
for interleaved pipes, channel selection, replacement under the same
path, removal and restoration.

## Watermarks

Before a cache lookup, the watermark piece selects the user file or the
installed template and captures its bytes. For SVG, it substitutes the
module's text and style and expands variables such as the rating, tags
and metadata fields. The resulting document is both the resolved input
to the key and the input to rasterization. For PNG, the renderer decodes
the stored bytes through Cairo's stream interface.

Changing an unused field can leave the document identical. Metadata
signals request a render, and the normal lookup can then reuse the
watermark output. A changed document keeps the upstream image reusable.
The thumbnail history hash has its own lifetime. Replacing a file takes
effect on the next render or when the user refreshes the marker list.

The [catalog test](../src/tests/unittests/catalog/test_catalog_watermark.c)
changes metadata or removes a file between planning and processing.
The current attempt retains its original input. The next plan sees the
change.

## Overlays and film simulation

An overlay resolves its source image in a private develop context.
The nested region key covers the full-resolution decode, active
operations, resolved resources and grid. A new decode gets a new identity even
under the same catalog id. The float compositor reads the retained
buffer directly. Cairo compositing and CPU retries request host
pixels. If the device copy is lost, a CPU replay must match the same
nested input key. Reimporting a missing file
can change its catalog id. Only GTK can relink the edit after the full
view accepts the new result. The [overlay tests](../src/tests/unittests/catalog/test_catalog_overlay.c)
cover replacement and cycles in saved histories.

Spektrafilm resolves its simulation against the bound working profile
and data pack. The preview publishes the resulting status independently
of whether the operation ran. An unavailable pack leaves the image
unchanged and a later request can try again.

## Conversion and retry

Each image travels with its format and a reference to its Halide buffer.
The first host reader makes device samples readable. Other readers
share that representation. A conversion replaces the consumer's
reference, leaving a retained input intact. The final readback can
write directly into the slot borrowed by the presenter or encoder.

A blend consumes both images in its requested color space and a separate
one-channel coverage plane. The result has its own storage. A downstream
operation receives only that result. The raster and shape interfaces can
request host coverage independently of the images. The [Halide tests](../src/tests/unittests/catalog/test_catalog_halide.c)
check device residency with a parametric mask and after a failed attempt.

A [Halide buffer](pixelpipe_architecture.md#halide-kernels) stays alive
until its last consumer. A host blend produces a new value, so a subsequent
GPU operation uploads the blended pixels. A device failure discards the
unpublished results and retries the same plan on CPU. The
[conversion tests](../src/tests/unittests/catalog/test_catalog_conversion.c)
inject failures around a Lab conversion. The catalog tests use CPU by
default. Pass `opencl` or `vulkan` on Linux and Windows, or `metal` on macOS.
Windows also accepts `d3d12`.

Halide device contexts outlive individual pipes. All Vulkan renders
share one allocation pool. An export returns unused
[allocation blocks](https://github.com/halide/Halide/blob/6e4f6288e54e1024f96b915ccbf87ebfc94faf87/src/runtime/internal/block_allocator.h#L229-L261)
when no other render is active. Interactive renders collect on a
background worker after a quiet interval. Starting an export in the
editor can end that interval early. Live values keep their allocations.
Release the contexts once in
`dt_cleanup()`, after the render workers finish and before driver teardown.
The [AOT runtime contract](https://github.com/halide/Halide/blob/6e4f6288e54e1024f96b915ccbf87ebfc94faf87/src/runtime/HalideRuntime.h#L977-L984)
requires explicit release with no active pipelines.

## Reading retained values

Two working slots suffice for the main image chain. Exports, thumbnails
and screen pipes started with `--disable-pipecache` use those slots only.
Each attempt recomputes the pipe's reductions, including automatic levels
and the RAW histogram for deflicker. A preview still publishes its own
histogram and picker values. A layered export still owns the mask planes
the encoder needs. Reusing an allocation does not validate its contents.
Module-private state outside this contract is discussed [below](#what-remains).

The canvas keeps its last full quality rectangle while it covers the
viewport on the requested grid. A screen pipe can retain the input to
the current edit. A module picker selects that edit while sampling.
If the viewport moves and a later operation reads the complete image,
the same slot holds that operation's input for the next pan. The first
edit after a pan may need to start earlier. Reduced feedback has a
separate input that expires on release. Canceling an edit preserves
previously accepted masks in the skipped prefix.

The native input to the scaler can serve multiple grids. For a moving
window, retain a complete reduced image instead when it and the
horizontal pass together take no more space than the native input.
The consumer samples its window and masks on that same grid. At native
size the complete grid passes through unchanged. If the edit and scaler
need the same input they share one value.

Retaining a result extends the lifetime of its buffer without reading
it back. A device copy of the decoded source can also survive a job.
Workers borrowing the same full-resolution decode share its device
allocation. Each worker borrows its own host view from the mipmap for
the duration of its job. The first device consumer uploads the samples.
The last reader to release the decode frees the allocation. A new
decode under the same image id has its own identity.
Across accepted screen frames the image slots keep only the selected
inputs and the unproofed delivery. If a new operation consumes the old
delivery as its edit input, the cache moves that value out of the
rotating pair without copying it. A device-only intermediate needs no
host slot.

The executor finds the earliest producer of a missing result, such as
a mask plane, histogram or picker sample. Only earlier operations can
be skipped. Without a missing result the search starts at the end of
the chain. Every hit supplies pixels and their descriptor for the
exact requested region. An empty cache executes the same sequence
from the source.

GTK captures which panels need a readout or histogram, alongside the
picker and one-shot queries. Opening a panel can require a new result
without changing any image key. Automatic processing and first-open
decisions keep their own requirements when a panel closes.

Each piece owns its histogram. Its key covers the input prefix, region,
input and histogram color spaces, bin count and middle gray compensation.
Automatic levels reduces the lightness distribution on the processing
target. Only a requested preview histogram crosses to GTK.

The host tiler accounts for retained storage when sizing tiles. Keep
the prepared input across frames because evicting it can force a pan
to repeat full-size reconstruction and raise peak usage.
Leaving darkroom releases the working slots, retained inputs and source.
The accepted frame owns its pixels. In a single-use render, release the
decoded input after its consumer and the detail and raster planes after
the last requesting blend. Layered export and preview hover extend the
lifetime of raster planes. Only the host result remains in the export
slots for the encoder.

## Whole-image analysis

An operation that declares `DT_DEV_REGION_WHOLE` consumes the complete
frame at the requested scale and writes the requested window. The
planner maps the complete delivery back through exact placements.
A scaled export can exclude a row present in the nominal sensor extent.
A downstream crop can change the domain even when the visible rectangle
stays the same. At a warp the upstream frame is the complete source
grid. The bounding box of the filter taps depends on the interpolation
kernel and only determines which samples the warp needs. The domain
enters the operation's key and every dependent result. Mask propagation
uses the same window. Independent tiles cannot supply this domain.

Filmic RGB uses this contract for highlight reconstruction. The decision
to reconstruct depends on how many pixels clip, and the texture depends
on noise coordinates and successive wavelet passes. Repeating these
calculations on independent rectangles changes the image. Tone mapping
alone is pointwise.

Inpaint opposed uses a fixed sensor domain. The clipping mask covers
every photosite, including partial cells along the right and bottom
edges. The rendering piece owns the chroma estimate and clipping
decision. For linear RAW files the reconstruction writes a window
directly at unit scale. Downsampling needs the reconstructed image.
The first-open auto-disable check on GTK reads a result only from
the current image's accepted full pipe. A canceled attempt or mask
visualization discards that result. In two-slot mode the result stays
readable for GTK until the next attempt, which recomputes it.

Drago reduces its full input to a peak luminance on the selected
Halide target. The peak and optional bilateral grid belong to the
invocation. The tone curve and detail pass produce only the requested
window. The GUI can be absent, as in the
[analysis tests](../src/tests/unittests/catalog/test_catalog_analysis.c).

Haze removal estimates atmospheric light and maximum depth from the
whole input for each invocation. The two 95th percentiles, ambient
average and guided filter run on the selected Halide target. Only the
preview warning and verbose logging read the four estimates on the host.

Color reconstruction builds one bilateral grid per invocation. The
memory estimate and both targets use the same grid dimensions. Each
backend slices the window at its offset in that grid. The device
alternates two allocations for the three blur passes, then slices
directly from the last result. The preview retains no grid for another
pipe to copy or wait for.

Automatic levels requests its whole input at the current scale. Its
percentiles therefore describe the same distribution when panning.
Both targets compute the percentiles and apply the curve in one
generated operation. They write the requested rectangle at its offset.
A new scale can change the distribution. A flat distribution has no range to
stretch and uses the neutral curve.

Profiled wavelet denoising measures three thresholds per band over
the complete input. A pan on that grid can reuse the thresholds on
the processing target. Only the requested window and its cumulative
spline support need filtering again. A new input, scale, target or
denoise setting requires a fresh measurement.

## Module picking

A module picker requests a sample at the operation's input and
optionally its unblended output. Both come from the ordinary execution
path, even when the input was retained. The image key stays independent
of sample coordinates. A picker reads the requested representation before
blending. Denoising uses two pixels of support on each side of the box,
repeating the image edge. The [generated reduction](../src/halide/picker.cc)
returns sums, counts and extrema by row. The host combines the row sums
in double precision. A LittleCMS conversion needs the selected pixels
on the host. A [module histogram](../src/halide/histogram.cc) returns only
bin counts.

## Render completion

Each screen pipe has one worker and one replaceable queue entry.
An edit marks just the affected pipes dirty. GTK captures sampling
quality, view controls and observations before queuing work. A
worker claims a queued request under the job mutex, binds the document
and resolves the viewport against the resulting geometry. Only GTK
can queue a successor. The main frame requests a redraw that services
the pending overview and its observations. A worker can exchange
`RUNNING` for `VALID` only if no newer request has marked it dirty.
The check happens at the frame swap after device completion and
frame construction. Cancellation ends the attempt regardless of which
operation is running. The worker discards pending writes and observations.
The preceding frame stays available. Only a device error can trigger a
CPU retry of the same plan.

The frame itself identifies an accepted result. Its pending
observations occupy the same slot under `backbuf_mutex`. Replacing a
frame drops any unclaimed observations with it. A queued preview-finished
signal tells GTK to take the latest results once. The signal carries
no pointers to working histograms or picker statistics.

Preview planes and one-dimensional reductions also travel with the
accepted frame. The producer, a pending frame and GTK may share an
immutable allocation. Changing the image or disabling the producer
clears its readout. A cursor sample uses the bound operation order and
input region. See [preview data](GUI_Threading.md#the-framework-service-for-per-pixel-readouts).

A button can request a single [measurement](GUI_Threading.md#one-shot-measurements)
on an operation's input or unblended output. Its result can propose an
edit. If applying that edit changes a later operation's input, its
measurement waits for a new frame. The document only records accepted
edits.

A module picker samples the input and output
using the same selection and requested color space. GTK checks the
active picker, module, coordinates and options before delivering the
result. Moving the selection can make the measurement obsolete without
changing the image.

GTK captures the primary picker, unlocked live samples and requested
scope reductions before queuing the preview. A worker holds a reference
to this request through the attempt. The final picker and a restricted
scope use the same transformed pixel rectangle. A point covers one
pixel. The vectorscope shows a point as a marker over the full graph.
A selection outside the crop clears the restricted graph.

The worker computes private statistics and graphs before the frame
swap. GTK matches each live sample by its creation id and selection.
A locked sample keeps its values and profile. Vectorscope markers use
those profiles at draw time, so changing the selected marker needs
only a redraw. A split scope requests waveform and vectorscope results
together. Parade uses the same data as waveform. If the selection
changes before GTK receives the result, GTK requests the missing
measurement on the next preview.

The [preview tests](../src/tests/unittests/catalog/test_catalog_preview.c)
interrupt both pixel processing and measurement, replace a sample
during processing and change selections before delivery. They also
check the measured rectangle and the image key.

## Geometry and tiling

A window identifies a rectangle on a sampling grid. Changing the
storage origin must preserve sample locations. Resampling computes
taps in image coordinates before translating them into buffer indices.
RCD pairs and AMaZE blocks start at the origin of the prepared mosaic
even when a downstream operation requests only part of the sensor.
The preview carries the native input extent through the same geometry
as its reduced buffers. Mirroring points needs the last native sample.
An earlier stretch can round to different widths at the two scales.
Borders and enlarged canvas use the same image placement for pixels,
shapes and coordinates.

The tiler partitions the output into disjoint rectangles. It adds
overlap for neighborhood operations, maps the padded rectangle back
through `modify_roi_in()` and checks the resulting input and output
against the host memory budget. If either is too large it splits the
interior and repeats. Only the interior is copied to the destination.
A piece that requires a whole-image statistic runs on its declared domain.

The [region tests](../src/tests/unittests/catalog/test_catalog_regions.c)
check a transposed sensor window with an offset color filter array,
overlap, a format change and a failed tile. The
[document tests](../src/tests/unittests/catalog/test_catalog_document.c)
compare resampled windows with their locations in the full output.
Cross-region cache assembly, as discussed in
[issue 15450](https://github.com/darktable-org/darktable/issues/15450),
is outside this storage model.

## What remains

The executor can reject an attempt only when a producer reports a
failure. CPU blending propagates failures through the same status as
processing. Some shape callbacks still return the same result for an
empty shape and a failed allocation.

The legacy callbacks still receive a module pointer. They can reach
global registries, logging and trouble reporting. The execution contract
covers declared inputs and results. A rejected frame cannot retract a
diagnostic already sent by a callback.

## Extending the planner

A later backend can select precompiled implementations for contiguous
operations. Resolve the actual order and instances first. Split at a
requested output, a required cache boundary or an incompatible numerical
contract. An export and a slider drag can choose different boundaries.
The unfused plan remains the reference for each schedule. A failed attempt
must restart from an intact value with no device-only dependency on the
failed context.

When changing execution, compare cold and warm renders, canceled and
retried work, and each device against the same edit. Check intermediate
values and readouts as well as exported pixels. Record transfer volume,
peak memory and interaction latency separately from export throughput.
The focused executable tests are in
[`test_computation.c`](../src/tests/unittests/iop/test_computation.c).
