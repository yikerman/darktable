# How white balance and color calibration share state

White balance (`temperature.c`) resolves camera references when an image loads.
Each pipe uses those references and its own committed settings to compute the
multipliers consumed by color calibration (`channelmixerrgb.c`) and other modules.

The two modules' GUIs ask each other through proxies, function pointers in `dev->proxy`. White
balance's GUI asks color calibration whether any instance applies chromatic adaptation. Color
calibration's GUI asks white balance for the values that white balance's current params give,
instead of reading `dev->chroma`. [White balance asks color calibration through a
proxy](#white-balance-asks-color-calibration-through-a-proxy) and [Color calibration asks white
balance through a proxy](#color-calibration-asks-white-balance-through-a-proxy) describe these
calls.

This page describes that state and the ordering it relies on. For the general mechanics (pipe
change flags, `synch_all` and `synch_top`, the reverse-order default load), see
[Module_Lifecycle.md](../../Module_Lifecycle.md).

---

## Where the state lives

| Value | Owner | Lifetime |
|---|---|---|
| Camera reference and as-shot coefficients | `dev->chroma` | Current image |
| Editable settings | White balance instance in `dev->iop` | Current edit |
| Effective coefficients and correction mode | `pipe->wb` | Current commit in that pipe |
| Applied coefficients and enabled flag | Buffer descriptor | Lifetime of the pixels |

The preview, main view and second window can process different edits concurrently.
Each calls `_wb_from_params()` at commit time. The GUI calls the same function with
the live settings. A pipe never publishes its coefficients back to the edit.

### Which instance performs chromatic adaptation?

Color calibration scans the current edit in processing order. The first enabled,
unmasked instance that applies adaptation determines the defaults for a new instance
and owns the shared white balance warning. An instance outside the active order
does not participate. A masked instance can still depend on white balance locally.

Creating, processing or destroying a pipe leaves this choice alone. See the
[regression tests](../../../src/tests/unittests/catalog/test_catalog_chroma.c).

### Two modes apply the image's own coefficients

In "as shot" (`DT_IOP_TEMP_AS_SHOT`) and camera reference (`DT_IOP_TEMP_D65`) mode, white
balance applies the image's own coefficients, `dev->chroma.as_shot[]` and
`dev->chroma.D65coeffs[]`, which `temperature.reload_defaults()` computes for each image.
It ignores the coefficients stored in the params. Those belong to the image on which the mode was
chosen, and a pasted history, a style or a module preset can bring them to another image.

`_own_coeffs()` (`temperature.c`) holds this rule. Three functions use it:

- `_wb_from_params()`, for `pipe->wb` and for the proxy that color calibration's GUI calls.
  Both processing paths apply `pipe->wb.coeffs[]` directly.
- `gui_update()`, which writes the own coefficients into `self->params`. The sliders then show
  what is applied, and a slider edit starts from those values. The history keeps the stored
  coefficients until the next white balance history item, which renders the same.
- `_preset_tune_callback()`, when the user selects one of the two modes.

The other modes apply the stored coefficients. `DT_IOP_TEMP_UNKNOWN` is the mode of params from
before darktable stored one. For those, `_params_mode()` infers "as shot" or camera reference
when the stored coefficients equal the image's own, for both `_wb_from_params()` and
`gui_update()`, so the pipe and the GUI agree; unmatched, they apply the stored coefficients. No
saved mode is relabeled "as shot" or camera reference, even when its stored coefficients equal
the image's own: relabeled, it would ignore them from the next history item on.

---

## Who writes and reads each field

### `dev->chroma`

- `temperature.reload_defaults()` writes `as_shot[]` and `D65coeffs[]` on every image load,
  even when white balance is disabled or absent from the history. So color calibration always
  has the camera's reference. The exception is a call without a valid image, from the presets
  code, which returns before it writes them. For images without a camera matrix, `as_shot[]`
  stays `1.0`.
- In the `none` workflow, when both modules are enabled in the history,
  `dt_dev_read_history_ext()` calls `temperature->reload_defaults(temperature)` a second time,
  directly. This call skips the framework wrapper, so it updates only some fields of
  `self->params`.
  [IOP_Module_API.md](../../IOP_Module_API.md#reload_defaults---per-image-defaults) and
  [Module_Lifecycle.md](../../Module_Lifecycle.md) describe the consequences.
- `channelmixerrgb` does not read `as_shot[]`. Color calibration takes its default illuminant
  from `dev->image_storage.wb_coeffs`, as described in [Why the reverse-order default load is
  safe](#why-the-reverse-order-default-load-is-safe).

### `pipe->wb`

`temperature.commit_params()` writes all four fields through `_wb_from_params()`. White balance
applies nothing when the piece is disabled or the image is true monochrome:

- `coeffs[]` from the params, or from `dev->chroma` in "as shot" and camera reference mode
  ([Two modes apply the image's own
  coefficients](#two-modes-apply-the-images-own-coefficients)), or `1.0` when white balance
  applies nothing.
- `late_correction` from the params. It is `FALSE` in camera reference mode
  (`DT_IOP_TEMP_D65`) and when white balance applies nothing.
- `D65coeffs[]`, copied from `dev->chroma`.
- `camera_reference`, which records the effective camera reference mode.

`dt_dev_wb_set_neutral()` sets `pipe->wb` to neutral when the pipe is created.

These functions read `pipe->wb`, all in the pipe thread:

| Module | Functions | Use |
|---|---|---|
| color calibration | `commit_params()`, `process()`, `process_cl()` | the `DT_ILLUMINANT_CAMERA` and `DT_ILLUMINANT_FROM_WB` illuminants |
| colorin | `process()`, `process_cl()` | the late correction to D65 |
| highlights, clip mode | `process_clip()`, `process_cl()` | clip thresholds under late correction |
| opposed highlight reconstruction | `_process_opposed()`, `process_opposed_cl()` | the late correction |
| segmentation-based highlight reconstruction | `_process_segmentation()` | the late correction |

---

## White balance asks color calibration through a proxy

White balance asks color calibration two questions:

- When the user switches from camera reference to "as shot" or a camera preset, `_update_preset()`
  (`temperature.c`) sets `p->late_correction` to the result of `dt_dev_cat_is_active()`
  (`develop.c`). The answer becomes part of white balance's params, and so of the history.
  Switching to "user modified" or "from image area" keeps the stored flag, as camera reference
  ignores it (`_wb_from_params()`) and the D65-screen workaround needs it off.
- `_update_controls_lock()` (`temperature.c`) calls `dt_dev_cat_overrides_wb()` to decide whether
  to disable the controls that choose multipliers. This changes no params.

Both functions (`develop.c`) use `_cat_source()`. It calls `dev->proxy.cat_source` for each
`channelmixerrgb` instance in `dev->iop` that is in the pipe (`iop_order != INT_MAX`), and
returns the maximum of the answers. The values of `dt_dev_cat_source_t` are ordered for this:

| Value | Instance | Maximum over all instances means |
|---|---|---|
| `DT_DEV_CAT_NONE` | does no CAT | no instance does CAT |
| `DT_DEV_CAT_OWN_ILLUMINANT` | does CAT with an illuminant set in color calibration | CAT, and white balance's multipliers do not set the colors |
| `DT_DEV_CAT_FROM_WB` | does CAT with `DT_ILLUMINANT_FROM_WB` | at least one instance follows white balance |

`dt_dev_cat_is_active()` tests for "not `NONE`", and `dt_dev_cat_overrides_wb()` for
`OWN_ILLUMINANT`. Masks play no part in this query. So swapping the illuminants of two masked instances changes
neither answer.

Color calibration's `gui_init()` sets the pointer to `_cat_proxy_source()`. That function reads
the instance's current params. An instance does CAT when `_applies_cat()` is true: it is enabled,
its illuminant is not `DT_ILLUMINANT_PIPE`, the image is not monochrome, and its adaptation is
not `DT_ADAPTATION_RGB`. The illuminants derived from multipliers count whatever adaptation the
params hold, because `commit_params()` forces CAT16 for them.

Color calibration does not notify white balance. White balance calls `_update_controls_lock()`
from `_update_preset()`, which its own GUI paths all reach, and on
`DT_SIGNAL_DEVELOP_PREVIEW_PIPE_FINISHED`. Every change in color calibration, including adding,
removing or switching off an instance, runs the preview pipe. The handler does not call
`gui_update()`, which would reset the color picker. It cancels an active picker while the
controls are locked. The signal does not fire if the pipe aborts, for example on an image
change, but `gui_update()` then runs anyway.

The proxy has three limits:

- Call it from the GTK main thread only (`develop.h`). It reads params that the GUI changes.
- Only `darktable.develop` gets the pointer. For any other dev, such as the one that
  `_pin_image()` creates, and in `darktable-cli`, `dt_dev_cat_is_active()` returns `FALSE`.
- Nothing clears the pointer. The instance that `_init_module_so()` (`imageop.c`) creates and
  destroys at startup also sets it, so a set pointer does not mean that a live instance exists.
  This is why `dt_dev_cat_is_active()` asks only the instances in `dev->iop`.

---

## Color calibration asks white balance through a proxy

Color calibration's GUI uses white balance's values in several places. It sets `p->x` and
`p->y` from them in `gui_changed()` when the user selects `DT_ILLUMINANT_CAMERA` or
`DT_ILLUMINANT_FROM_WB`, or switches away from one of them, so the values go into the history.
It also uses them for the illuminant swatch, the approximate CCT, the spot measurement, and the
trouble messages.

These functions call `dt_dev_get_gui_wb()` (`develop.c`). It looks up the white balance
instance in `dev->iop` and calls `dev->proxy.gui_wb` for it. White balance's `gui_init()` sets
that pointer to `_gui_wb_proxy()`, which passes the instance's current params,
`self->enabled`, `self->hide_enable_button`, `dev->chroma.as_shot[]`, and
`dev->chroma.D65coeffs[]` to `_wb_from_params()`. `commit_params()` uses the same
function, so the GUI gets the values that the next commit writes into `pipe->wb`. The GTK
thread owns the params, so the GUI sees an edit before any pipe commits it.

This proxy has the same three limits as `cat_source`. Call it from the GTK main thread
only. Only `darktable.develop` gets the pointer. Nothing clears the pointer, so
`dt_dev_get_gui_wb()` asks only an instance that it finds in `dev->iop`. Without a current image's references or a live proxy, it
returns neutral values.

---

## Commit order changes the stored illuminant, not the rendered one

`synch_all` commits in two passes:

1. The defaults of every piece, in **pipe order**.
2. The active history items, in **history order** (`_dev_pixelpipe_synch()`).

During the history pass, `temperature.commit_params()` writes `pipe->wb`.
`channelmixerrgb.commit_params()` reads `pipe->wb` to build its chromatic
adaptation matrix. History order is not pipe order. If the history ends in `[..., color
calibration, white balance]`, color calibration commits before white balance's last commit. It
reads the `pipe->wb` left by white balance's previous commit on the same pipe.

`synch_top` re-commits only the top history item. If the user edits white balance while it is
the top item, `_dev_add_history_item_ext()` (`develop.c`) sets `DT_DEV_PIPE_TOP_CHANGED`, and
only white balance re-commits. Color calibration's `piece->data` keeps the illuminant that its
last commit or its last processing run computed.

In both cases, processing replaces that illuminant. Only two illuminants depend on white
balance, `DT_ILLUMINANT_CAMERA` and `DT_ILLUMINANT_FROM_WB` (`_get_corrected_illuminant_xy()` in
`channelmixerrgb.c`). `channelmixerrgb.process()` and `process_cl()` look up both again from
`pipe->wb` into a local variable (`_get_pipe_illuminant()`), and leave `piece->data` as it is.
Processing starts only after all of the pipe's commits are done, so the lookup sees white
balance's final `pipe->wb`. The one exception is a failed `DT_ILLUMINANT_CAMERA` lookup, which
uses the illuminant from `piece->data`. [A failed as-shot lookup keeps
the saved illuminant](#a-failed-as-shot-lookup-keeps-the-saved-illuminant) explains why that is
safe.

### A failed lookup from white balance gives D50

Every `DT_ILLUMINANT_FROM_WB` lookup goes through `_illuminant_xy_from_wb_or_D50()`
(`channelmixerrgb.c`). `commit_params()`, `process()`, `process_cl()`, and the GUI call it. If
the lookup fails, the helper returns D50. D50 is the pipe's own illuminant, so chromatic
adaptation then leaves the image unchanged.

The helper calls `find_illuminant_xy_from_wb_coeffs()` when `late_correction` or
`camera_reference` is set. Otherwise it calls `_illuminant_xy_from_unprepared_wb()`, which uses the
as-shot lookup with the ratios `D65coeffs[] / coeffs[]`. White balance's multipliers then stay in the data and take
the place of the reference multipliers, as in the D65-screen workaround. They say nothing about
the scene, and using them as the illuminant would adapt from the calibration screen. A new
scene-referred edit reaches this case when an auto-applied workaround preset meets the default
illuminant. This is the calculation of `DT_ILLUMINANT_CAMERA`, with two differences that keep the
illuminant continuous and the failed lookup as described here. `_get_d65_correction_ratios()`
returns ratios of 1 when all multipliers are at most 1 (`changed_chroma`), which would make the
illuminant depend on their scale, and it accepts a zero multiplier, which fails here. The test
uses the mode, not `_dev_is_D65_chroma()`: multipliers that only happen to equal the reference
must not jump in color away from their neighbors.

The lookup fails when the image has no usable camera matrix, or when one of the first three
values in `pipe->wb.coeffs[]` is zero or is not a normal float (`_wb_coeffs_invalid()` in
`illuminants.h`). White balance allows a zero coefficient. Its params start at `0.0`, and its
sliders take their range from the params.

The fallback does not use the saved `p->x` and `p->y`. In this mode nothing keeps them up to
date. They hold the values from when the user selected the illuminant, or whatever a preset or
a pasted history stored.

Commit order still changes the illuminant that `commit_params()` stores. Take a history whose
last two entries are color calibration in `DT_ILLUMINANT_FROM_WB` mode and white balance with a
zero red coefficient:

- If color calibration commits first, its lookup uses the valid coefficients of white
  balance's previous commit, and it stores that illuminant.
- If white balance commits first, color calibration's lookup fails, and it stores D50.

Processing fails the same lookup in both cases and replaces the stored illuminant with D50, so
the two renders are the same. After `synch_top`, processing replaces the illuminant from before
the user's white balance edit in the same way. The stored illuminant has no other effect.
`commit_params()` also derives `d->p` from it, but only Bradford adaptation uses `d->p`, and
`commit_params()` always selects CAT16 for this illuminant.

### A failed as-shot lookup keeps the saved illuminant

A failed `DT_ILLUMINANT_CAMERA` lookup does not depend on commit order. The lookup scales the
image's own as-shot coefficients by ratios that are positive in the three channels the lookup
checks (`_get_d65_correction_ratios()`). So it fails only because of the image, for example
when the image has no camera matrix. It then fails at commit time too, and the illuminant
comes from `p->x` and `p->y` in every order. A D50 fallback for this illuminant would change
how existing edits render.

---

## Why the reverse-order default load is safe

Before `_dt_dev_load_pipeline_defaults()` visits the modules in reverse order,
`dt_dev_reset_chroma()` clears the image id and camera references. Color
calibration runs before white balance. It sees no active adaptation and gets
neutral multipliers, so it derives its initial illuminant from the new image's
`wb_coeffs`. White balance then stores the references and their image id.

An interactive reset can read the live white balance settings. Eligibility
for "from the white balance module" still depends only on the workflow and
whether the as-shot lookup succeeds with identity ratios.

---

## Keep the first commit of each image a `synch_all`

`synch_top` re-commits only the top history item. It needs an earlier full commit to have
written `pipe->wb`. Two facts make this hold today:

- The first commit on every pipe is a `synch_all`. In the darkroom, `dt_dev_read_history_ext()`
  calls `dt_dev_pipe_synch_all()` at load, and `dt_dev_pixelpipe_change()` skips `synch_top`
  when the `SYNCH` flag is set (`... && !sync_all`). Export calls
  `dt_dev_pixelpipe_synch_all()` directly.
- The first pass of `synch_all` commits every piece in pipe order. White balance therefore
  writes `pipe->wb` before any later module commits or processes.

`pipe->wb` is neutral only when the pipe is created (`dt_dev_wb_set_neutral()` in
`_dev_pixelpipe_init_cached()`). The darkroom keeps its pipes when it switches images. Until
white balance's first commit, `pipe->wb` still holds the previous image's values, and the first
`synch_all` overwrites them before anything reads them.

Do not add a path that runs `synch_top` before the first `synch_all` of an image. Such a path
would let later modules read the previous image's `pipe->wb`.

---

## Developer rules

- Use `pipe->wb` during processing and `dt_dev_get_gui_wb()` for the live edit.
- Keep module defaults independent of the direction of the defaults walk.
  Initialize shared camera references before the reverse walk and bind them
  to the image that supplied them.
- Derive adaptation from the edit. A worker can be processing an older history.

---

## Key symbols

| Symbol | File | Role |
|---|---|---|
| `dt_dev_wb_t` | format.h | Holds `coeffs[]`, `D65coeffs[]`, `late_correction`, and `camera_reference`; the type of `pipe->wb` |
| `dt_dev_wb_get_rgb_correction` | format.h | `D65coeffs[] / coeffs[]` for channels 0 to 2, or 1 where correction is off or `coeffs[k]` is at most 1e-6; channel 3 is always 1 |
| `dt_dev_reset_chroma` | develop.c | Clears warnings, image id and camera references |
| `dt_dev_wb_set_neutral` | develop.c | Sets a `dt_dev_wb_t` to neutral; also used when a pipe is created (`pixelpipe_hb.c`) |
| `temperature.reload_defaults` | temperature.c | Writes `dev->chroma.as_shot[]` and `dev->chroma.D65coeffs[]` |
| `temperature.commit_params` | temperature.c | Fills `pipe->wb` through `_wb_from_params()` |
| `_wb_from_params` | temperature.c | Computes the `dt_dev_wb_t` that white balance applies with the given params; used by `commit_params()` and `_gui_wb_proxy()` |
| `_params_mode` | temperature.c | The mode that decides which coefficients the params apply and whether `camera_reference` is set: the saved mode, or for `DT_IOP_TEMP_UNKNOWN` "as shot" or camera reference if the stored coefficients match the image's own; used by `_wb_from_params()`, and by `gui_update()` as the starting label, which it can still change for modes that apply the stored coefficients (a camera preset match, "user modified") |
| `_own_coeffs` | temperature.c | The image's own coefficients in "as shot" and camera reference mode, `NULL` in the modes that apply the stored ones; used by `_wb_from_params()`, `gui_update()`, and `_preset_tune_callback()` |
| `_gui_wb_proxy` | temperature.c | The proxy that white balance's `gui_init()` registers; returns `_wb_from_params()` for the instance's current params |
| `dt_dev_get_gui_wb` | develop.c | Queries the live white balance instance or returns neutral values |
| `_update_preset` | temperature.c | GUI: when the user leaves camera reference for "as shot" or a camera preset, sets `p->late_correction` from `dt_dev_cat_is_active()`; calls `_update_controls_lock()` |
| `_update_controls_lock` | temperature.c | GUI: disables the controls that choose multipliers while `dt_dev_cat_overrides_wb()` is true, and shows the message |
| `dt_dev_cat_source_t` | develop.h | Where a color calibration instance gets its illuminant; ordered, so that the maximum describes the pipe |
| `dt_dev_cat_is_active` | develop.c | GUI: true if a color calibration instance in `dev->iop` applies chromatic adaptation |
| `dt_dev_cat_overrides_wb` | develop.c | GUI: true if an instance applies chromatic adaptation and none uses `DT_ILLUMINANT_FROM_WB` |
| `_cat_proxy_source` | channelmixerrgb.c | The proxy that color calibration's `gui_init()` registers; returns the instance's `dt_dev_cat_source_t` |
| `_applies_cat` | channelmixerrgb.c | True if the instance applies chromatic adaptation, matching what `commit_params()` does |
| `channelmixerrgb.reload_defaults` | channelmixerrgb.c | Computes the default illuminant from `img->wb_coeffs`; selects `DT_ILLUMINANT_FROM_WB` in the scene-referred workflow |
| `channelmixerrgb.commit_params` | channelmixerrgb.c | Reads `pipe->wb` to build the chromatic adaptation matrix |
| `_get_corrected_illuminant_xy` | channelmixerrgb.c | Illuminant xy for the params' illuminant; uses the given `dt_dev_wb_t` for `DT_ILLUMINANT_CAMERA` and `DT_ILLUMINANT_FROM_WB` |
| `_first_unmasked_cat` | channelmixerrgb.c | Finds the first global adaptation in processing order |
| `_get_d65_correction_ratios` | channelmixerrgb.c | `D65coeffs[] / coeffs[]` of the given `dt_dev_wb_t`, gated by `changed_chroma` |
| `_dev_is_D65_chroma` | channelmixerrgb.c | True when `late_correction` is set or `coeffs[]` equals `D65coeffs[]` |
| `find_illuminant_xy_from_as_shot_coeffs` | illuminants.h | Default illuminant xy from `img->wb_coeffs` |
| `find_illuminant_xy_from_wb_coeffs` | illuminants.h | Illuminant xy from white balance coefficients (the `DT_ILLUMINANT_FROM_WB` illuminant) |
| `_illuminant_xy_from_wb_or_D50` | channelmixerrgb.c | Illuminant xy from `find_illuminant_xy_from_wb_coeffs()` with late correction or in camera reference mode, otherwise from `_illuminant_xy_from_unprepared_wb()`, or D50 if that fails; used by every `DT_ILLUMINANT_FROM_WB` lookup |
| `_illuminant_xy_from_unprepared_wb` | channelmixerrgb.c | Illuminant xy from the as-shot coefficients, rescaled for multipliers that take the place of the camera reference |

## See also

- [Module_Lifecycle.md](../../Module_Lifecycle.md): the general lifecycle (load, edits, history
  replay, pipe flags) and the rule for forward and reverse module order.
- [pixelpipe_architecture.md](../../pixelpipe_architecture.md): the pipeline architecture and
  an overview of the ordering asymmetry.
