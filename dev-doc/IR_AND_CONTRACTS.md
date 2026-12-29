# The edit and its contracts

## An edit is a value

`dt::edit` in `src/ir/edit.h` says everything about the look of one photograph: the source, an ordered stack of
instances, masks, the colors of the original, the working space and the output target. It holds no widget, path,
connection or history. A change makes a new edit.

- Things are named by identity. `source_id` and `asset_id` are the SHA-256 of the bytes. `instance_id` and `mask_id`
  stay the same while the stack is reordered or undone.
- An instance has `operation_values`: the name and the fields of a registered operation. Nothing in `src/ir`,
  `src/runtime` or `src/catalog` knows an operation by its name.
- `find_instance()` returns null once an instance has left the edit. An edit changes before its event arrives, so
  every callback has to check.
- A mask belongs to the instance that produces it. Groups refer to other masks.

`validate_order()` in `src/ir/edit_order.h` turns an `edit` into a `valid_edit`, or says what is wrong with an
`edit_error`. It never throws, whatever the edit holds. Everything behind it takes the `valid_edit` and asks nothing
again: sessions, revisions, requests, the codec and the runtime. A `valid_edit` is immutable, cheap to copy, and has
the settings of its instances parsed. `*valid` is the edit.

- `insert_instance()`, `move_instance()` and the others give a `valid_edit` or the error. `insert_default()` finds the
  place by `operation_spec::order`.
- A style holds a `valid_fragment`: instances with their masks, but no original. `detach()` takes one from an edit
  and `append_fragment()` adds it to another. A manual input transfer and the operations before it go at the
  existing transfer or its default position. That fails if the settings follow a fact that the original lacks,
  such as the histogram of a raw file. A batch leaves this photograph as it is, says why, and goes on.
  `replace_operations()` is for a new edit. The operations of the style take the place of its defaults.
- In a test, `cases::valid()` from `tests/unit/support/edits.h` does it for an edit that is known to be right.

## Registered operations

The settings of an operation are a plain struct `NAME_settings` with their defaults. An `operation_definition` lists
its fields once, with the key in saved edits, the member, the label and the limits. Reading, writing, checking and
the controls follow from that list. The range of a choice is that of its names. What else the runtime needs to know:

- `needs` answers which input samples decide a window of the output. Without it each sample needs only itself.
  `around()` is the answer of a filter, `source_area()` that of a changed frame, and the whole frame that of an
  operation that depends on everything. Too much is correct, too little is not.
  A tile and the whole picture are equal only up to rounding. The last samples of a row go through the scalar tail of a
  vectorized kernel, and with another window these are other samples. Compare with a tolerance relative to the value,
  about 1e-6 of it. Up to 3e-7 was measured for values around one.
- `memory` states the scratch memory.
- `geometry` returns the output bounds and the maps `forward` and `reverse`. `source_area()` assumes that
  `forward(reverse(q)) == q` for every point of the output. A warp that can fold must state its own `needs`.
  Its kernel moves inherited masks and detail with the photograph, independently of the blend. A mask is 0
  beside the photograph.
- Only RGB warps that guarantee the same bounds and include the output window in their input support can
  declare `blend_geometry`. Liquify blends the warped candidate with the undistorted input at the same pixel.
  Its own drawings and pinned rasters follow the warp before refinement. Input and candidate guides read
  the two pictures before blending. Operations that can change dimensions never blend.
- `view` declares the settings of a diagnostic picture. They never belong to an edit. A replacement picture
  can measure the whole frame. A `mask_view` supplies coverage on the operation's output grid through
  `operation_context::raster`. Its tiles use the operation's declared support and memory.
- An `input_analysis` at the mosaic-to-RGB boundary uses the complete native sensor input. Its region
  includes the active sensor origin and precedes orientation.
- `uses_target` is set if the result depends on the output.
- `order` is the default place in the stack, and required. `initial` gives the settings in a new edit from the facts of
  the original, or nothing if a new edit goes without the operation.

A stack leads from what the original holds to a picture. `reads` and `gives` say which `picture` an operation takes and
makes: the `codes` of a sensor, a `mosaic` between black and white, or `rgb`. Without them it is a mosaic for
`color_model::none` and rgb otherwise. A stack is valid if each instance reads what the one before gives and the last
gives rgb. That alone puts raw black and white point before demosaic, and a new operation on the mosaic between them.
A step that changes the picture type cannot be disabled or blended. Operations with `sensor_blend` can blend
single samples before demosaic (568e41788a src/develop/blends/blendif_raw.c:71-390). Their masks can use shapes,
groups, raster planes and blur. A color channel, guided feathering and the detail plane need RGB. A style can
carry the sensor blend and its masks. The destination supplies its own normalization and the position
and identity of its demosaic step. A style can set that step's parameters on a mosaic photograph.

An edit fragment has no input dimensions. `check_frame()` binds the enabled geometry of a structurally valid
edit to the original before it enters history. This includes the effects of sensor borders, orientation and
upstream crops. An operation declaring `frame_error` can refuse that input, for example when a projective
denominator crosses zero. Its geometry and kernel must never silently substitute an identity transform.
A warp can guarantee `fixed_bounds` without supporting blending, as lens correction does.

An operation with `writes_raster` supplies a plane when `operation_context::raster` is set. Declare its support
and scratch space when `operation_frame::raster` is true. An `operation_raster` mask names its producer by
instance. It follows the current settings of that instance, including after an asset replacement. A missing
output contributes zero. An `asset_id` mask instead holds a pinned gray plane on the native grid. Demosaic moves
each plane from the active sensor lattice to the oriented frame without interpolating sensor colors.

Other fields for operations that follow the sensor include

- `lacks` names the fact that the settings need and this original does not have. The defaults of a settings struct need
  none, so that a user can add the operation to any photograph.
- `adapt_mosaic` maps a preset or style to the destination's single mosaic-to-RGB step before validation.
  A partial preset takes only its selected fields from the adapted settings. Direct edits must fit the
  original. The recipe stores the source mosaic because Bayer and X-Trans share passthrough choices in
  an edit. Older presets without this information keep a compatible passthrough choice.
- `unique` says whether the settings do what an edit should do once, such as adapting the light of the scene. When a
  style is added, they take the place of those in the edit. Everything else adds up. A user can still have several.
- `saturation` says how the operation moves the levels where the colors of the sensor clip. A later operation reads the
  sum of it in `operation_context::saturation`.
- `histogram` asks for the histogram of the sensor in `operation_context::histogram`.
- An operation that measures the complete sensor is declared with `RESOLVE` in its `CMakeLists.txt` and defines
  `NAME_resolve()`. It returns settings that hold the measured values, in members without a field, and the kernel of
  these on a window equals this window of the whole.

A field of the type `layer_source` refers to another picture, in this edit or in a revision. The closure, the copies of
an instance and a portable document find it by this type. The kernel reads the picture from
`operation_context::layer`.

A tool on the photograph whose view a later change of frame could hide calls `unframe()` for its request.

`operation_values` is the saved and transmitted form: a name and a map of fields. A settings struct converts to it,
and `values.as<NAME_settings>()` reads it back. `valid_operation()` checks values from outside, and
`bind_operation()` parses them once for the runtime. Kernels, tools and panels only see the struct. A definition
that cannot work, such as a preset out of range, ends the program when it starts.

Alpha is the fourth channel of a picture. Keep it, and keep negative values and values above one, unless
the operation says otherwise.

Every sample that `decode_source()` gives is finite and within +-1e9, whatever the file holds. An operation gives finite
samples for these with any valid settings, so no kernel has to look for NaN.

## Color

The working space holds linear light without an upper or a lower limit. The document owns the input and output
conversions. Neither takes a mask or an enable switch.

- `edit::color` says how the colors of the original are read. Without a profile it is what the file says, and the
  camera matrix for a sensor. A gamut moves only colors outside of it to its edge. Light above white stays.
- `edit::working` is linear Rec. 709, Rec. 2020 or ProPhoto RGB.
- `edit::output` with `output_profile` is the target of a delivery.

`decode_original()` decodes for an edit, and `matches()` tells whether an original was decoded for it. What the samples
depend on is a `decode_binding`: the file, and for rgb also the profile and the working space. The colors of a sensor
are read after demosaic, so its original fits every edit. `decoded_originals` in `src/session` keeps the originals that
the screens need. `edit::input` is what the edit knows of the file, so validation needs no pixels. Rendering refuses an
original that differs.

`valid_edit::working_start()` gives the first step in working RGB. A JPEG enters it on decode. A sensor
normally enters it at demosaic. Enabling unbreak input profile keeps camera RGB through that transfer
and its blend (568e41788a src/common/iop_order.c:344-346,569-594). Four-color and monochrome sensors supply
linear Rec.709 for this transfer (src/iop/colorin.c:2347-2350). An earlier active Lab operation, operation
normally ordered after the transfer, or layer from another revision requires working RGB there instead.
`measurement_space::input_rgb` samples the channels of the operation itself. A working measurement or a render
ending before the conversion still applies the document profile.

`set_colors` changes these properties. The bytes of a profile belong to the document before the edit names them, see
`document_session::own()`.

A sensor with three colors can have a profile in place of its camera matrix: a linear space, an ICC profile, a DCP file,
or the profile that its DNG carries (`DT_COLORSPACE_DNG_LOOK`). `check_input_profile()` says whether a file fits before
an edit refers to it, and `camera_profile` prepares it once for a render.

- For ICC tables and SDR DNG maps, the table ends where the brightest channel is one. Above it, k times the light
  gives k times the result. An HDR DNG map with more than one value plane compresses each ProPhoto component
  before the HSV lookup and expands it afterward (DNG 1.7.1, pp. 94-95, 103). This extends to negative components
  by odd symmetry. Only the lookup coordinates are bounded. A one-plane map ignores both transfer functions.
- A DNG profile renders the scene as if its light was D50. `camera_profile` puts the light of the scene back, with the
  cones of `channelmixerrgb`, so that both together give what the specification says and the light is adapted once.
- Without a choice, the matrix is that of the calibration nearest to D65. It is what the gains of `rawprepare` follow.

`rawprepare` multiplies the colors of a sensor so that D65 is neutral. The gains follow from the camera matrix and
never from the photograph. A sensor without a matrix has them in `reference_gains`. The light of the scene is up to
`channelmixerrgb`, which adapts it to D65. A new edit of a raw file that recorded its neutral begins with that light.
An operation gets linear light of a scene and must not ask for the white balance again.

## Coordinates

`src/core/coords.hpp` tags a point or a rectangle with its stage: `space::sensor`, `space::input` and
`space::output` of one operation, and `space::shown` for the requested picture. Two stages do not mix, and the
compiler says so. `next()` turns the output of one operation into the input of the next. A tag is only added with
`tag<Space>()`, at the place that knows it. `pixel_point` and `pixel_rect` have no tag, for buffers and widgets.

`transform<From, To>` is a change of frame, and `a | b` does one after the other. `edit_projection` is such a chain
from the input of an instance to the screen. Tools and mask editors use it in both directions.

## Saved edits stay readable

`encode_edit()` writes the current form and `decode_edit()` reads every one since `oldest_encoding`. It refuses older
ones and says so.

- A change of the fields of an operation needs one function at the end of `operation_spec::upgrades`. It takes the
  fields of the last version to the new one and gives the same result. Never change an earlier step.
- A change of blending, masks or the form of a field needs a higher `edit_encoding` and new fixtures in
  `tests/unit/UPGRADE`.
- A change of the catalog's tables is one more step in `src/catalog/catalog_schema/steps.cc`. Never edit an earlier
  one, and never rewrite stored edits.
- An edit with an operation that this build does not have is refused as a whole, with the name of the operation.
  The stored bytes stay as they are.

## Requests

`capture_request()` freezes what a render needs: the revision closure, the target and the options. A worker reads
nothing else. It never opens the catalog, follows a path or asks for the current edit. The closure lists nested
revisions before their users. Equal requests can share pixels, but only the current `request_id` of a view may
change that view.

## The catalog

One SQLite file holds a library. A connection belongs to one thread. Pass `catalog_store::file()` to a worker, which
opens its own. Changes go through a `catalog_write`. It takes effect with `commit()`, and is dropped otherwise.

| Opener | For |
|---|---|
| `catalog_store(file)` | may create the catalog. Only the start of the desktop and tests |
| `existing(file)` | everything else that writes |
| `read_only(file)` | readers. The file never changes |
| `maintenance(file)` | needs the catalog alone, such as `collect_unreachable()` |
| `snapshot(file)` | a finished file that nothing writes, such as a backup |

- The lock is a file `NAME-lock` beside the catalog. It stays there. Code that lists a folder has to skip it.
- `catalog_error::busy()` tells a catalog that is in use from a broken one.
- SQL stays in `src/catalog`. Other layers call functions that return values.
- `edit_events` belongs to the owner's thread. Publish after the commit. A receiver that wants another change waits
  until `publishing()` is false.

## Errors

- What a caller can expect is a return value: `std::optional`, `std::expected` with an `edit_error`, or a result such as
  `file_result`.
- What stops the work is an exception: a file, SQLite, a codec, memory, `job_canceled`. Destructors undo what was
  begun.
- A broken contract is a defect. `pre()`, `post()`, `invariant()` and `present()` in `src/core/contract.hpp` end the
  process with the place, before anything wrong is saved. They are never for input from outside.
- Check input where it enters. Behind that, rely on it.
