# Module Lifecycle: What Happens When the User Interacts

[IOP_Module_API.md](IOP_Module_API.md) documents the callback API. This companion describes
when the callbacks fire and how document edits, pipe change flags, cache invalidation and
cross-module data flow interact.

After reading the API doc you can implement a module. After reading this one you should also
have a mental model of what darktable does when the user loads an image, drags a slider,
toggles a module, resets it, or undoes an edit.

References point to code by **file, function, and the relevant block** (an `if`, `for`, or
`while`), and use short snippets where that is clearer. They avoid line numbers, which drift
as the source changes.

---

## 1. Background concepts

These are the moving parts the later sections rely on. Each one gets a short definition, not
a full reference. [Core_Concepts.md](Core_Concepts.md) introduces the objects they act on:
dev, module instance, pipe, and piece.

### History stack (`dt_dev_history_item_t`)

The [dev](pixelpipe_architecture.md#dt_develop_t) holds the history and its
cursor, `dev->history_end`. When restoring the document, the editor uses the
last entry for each instance in `[0, history_end)`, or its image-specific defaults,
to populate `dev->edits` in processing order.
This includes disabled instances. Each entry stores `enabled` separately from `params`.

The last entry carrying a forms snapshot supplies the shared mask tree, even if
a later entry has superseded that instance's parameters. A pipe reads the
document directly. It needs no history to render a pinned copy.

### Pipe types

The darkroom dev has three pixelpipes. They run the same module chain independently, at
different resolutions:

- **full**: the main darkroom image
- **preview**: the low-resolution image used for the navigation thumbnail and the histogram
- **preview2**: the optional second window

Each is marked dirty and re-run on its own, often in parallel on separate threads. "Mark all
pipes dirty" below means all of the pipes that exist for the dev.

### Pipe change flags

These are set on `pipe->changed`. They tell `dt_dev_pixelpipe_change()` (pixelpipe_hb.c)
which resync strategy to use when the pipeline next runs. The constants are defined in
pixelpipe_hb.h.

| Flag | Meaning | Strategy |
|---|---|---|
| `DT_DEV_PIPE_TOP_CHANGED` | Settings changed | `synch_top` commits every instance whose revision changed |
| `DT_DEV_PIPE_SYNCH` | Refresh the settings with the existing topology | `synch_all` commits each instance once in processing order |
| `DT_DEV_PIPE_REMOVE` | The topology changed | `cleanup_nodes` + `create_nodes` + `synch_all` |
| `DT_DEV_PIPE_ZOOMED` | Zoom or pan only | Reuse the committed parameters |

Full synchronization takes precedence over an incremental update. Even when no
parameter commit is needed, `dt_dev_pixelpipe_change()` takes a fresh snapshot of the
view and mask forms under `dev->history_mutex`. A shared shape can change independently
of the parameters of its consumers.

### Pipe status

Use `dt_pipe_status()` to read a screen pipe's atomic state. An edit sets
`DIRTY`. GTK captures the view and observations and sets `QUEUED`. Only one
worker can claim that request and enter `RUNNING`. It can publish a frame
only if it can still transition from `RUNNING` to `VALID`. A superseded
worker leaves its successor's state intact. `INVALID` means the job could
not produce a result.

### `focus_hash`

Despite its name, `dev->focus_hash` is a flag. `dt_iop_request_focus()` sets it to `TRUE` when
the user moves focus to a different module (opens its panel or clicks into one of its widgets),
and `dt_dev_reload_history_items()` sets it back to `FALSE`. Each new history item stores the
value it had when the item was created.

`_record_edit()` normally updates the last item when it describes the same
instance. A change in focus together with a change in parameters or masks
starts a new item. This grouping decision is independent of rendering.

### Pixelpipe cache

Each active piece's output key includes its input, committed settings, resolved values
and relevant forms from the pipe's snapshot. A full parameter commit can still reuse
pixels when the requested region and all inputs match. See
[pixelpipe_architecture.md](pixelpipe_architecture.md#pipeline-caching).

### `module->params` vs `module->default_params`

[`reload_defaults()`](IOP_Module_API.md#reload_defaults---per-image-defaults) sets
image-specific defaults. The pipe uses these for instances with no committed edit.
`module->params` holds the editor's working copy. A slider can change it while a
pipe still processes the previous edit.

---

## 2. Image loading

A pristine (never edited) image and one with saved history both go through the **same**
`dt_dev_load_image()` -> `dt_dev_read_history_ext()` chain. The "no history" versus "has
history" distinction is handled **inside** `dt_dev_read_history_ext()`, not by different
callers.

### Load sequence (`dt_dev_load_image()`, develop.c)

1. **`_dt_dev_load_raw()`** triggers the raw decode through the mipmap cache (this blocks),
   then reads the decoded image struct into `dev->image_storage`. The large mipmap buffer is
   released right after the decode; `image_storage` keeps the metadata. (The *mipmap cache*
   holds pre-scaled copies of each image at several resolutions, used for fast thumbnail and
   preview generation.)
2. Mark all pipes `DIRTY` and set `loading = TRUE`.
3. **`dt_iop_load_modules()`** builds the IOP module list (`dev->iop`).
4. **`dt_dev_read_history_ext()`** loads defaults, presets, history and masks, then
   restores the document. The darkroom updates `module->params`
   [after loading](#after-loading-replay-into-the-modules).

### Inside `dt_dev_read_history_ext()` (develop.c)

When the image is available, the `if(!no_image)` block prepares its defaults and presets.

- Clear the scratch `memory.history` table.
- **`dt_dev_reset_chroma()`** clears the camera references in `dev->chroma`
  (see [section 5](#5-pipeline-ordering-asymmetry) for why).
- **`_dt_dev_load_pipeline_defaults()`** calls `dt_iop_reload_defaults()` on every module
  instance already in `dev->iop`, in **reverse** pipe order
  ([section 5](#5-pipeline-ordering-asymmetry) explains the consequences). This sets each
  module's image-specific `default_params`. Because it goes through the wrapper, it also
  copies them into `params` (via `dt_iop_load_default_params()`).
  Some modules also write shared state here: white balance stores the camera's reference
  coefficients in `dev->chroma`.
- **`_dev_add_default_modules()`** prepends the workflow-mandated modules into the in-memory
  history.
- **`_dev_auto_apply_presets()`** applies auto-presets. It is gated on the
  `DT_IMAGE_AUTO_PRESETS_APPLIED` image flag, **not** on `change_timestamp == -1` (that test
  guards only the separate legacy pre-3.0 white balance recovery branch). It is a no-op for an
  image whose presets were already applied, so only a first import actually gains preset
  entries here.
- **`_dev_merge_history()`** merges the in-memory default and preset history into
  `main.history`, so the database read below picks it up.

The database loop builds `dev->history`. Each item starts with its instance's defaults.
An empty parameter blob asks for automatic initialization. A catalog-only load keeps
`hist->auto_init` set so the writer preserves the empty blob until the image is available.
The module's parameter size stays the same for every row.

A row can name an instance that is not in `dev->iop` yet, for example a second exposure
instance (`multi_priority > 0`). The loop then creates it with `dt_iop_load_module()`
(imageop.c), which calls `init()` but **not** `reload_defaults()`. The new instance has the
`default_params` set by `init()`, not image-specific ones, and a row without params falls
back to them. Whether `reload_defaults()` runs for it later depends on the caller: see
[After loading](#after-loading-replay-into-the-modules).

After the loop, in the `none` workflow, if both white balance (`temperature`) and color
calibration (`channelmixerrgb`) are enabled in the history, the function calls
`temperature->reload_defaults(temperature)` **directly**. This bypasses the wrapper, so
`params` is only partially updated; see the `reload_defaults()` caveat in
[IOP_Module_API.md](IOP_Module_API.md#reload_defaults---per-image-defaults).

Once the cursor is known, the loader finishes mask migrations, reads and normalizes
the forms, then calls `_restore_edits()` under `dev->history_mutex`. In the darkroom,
`dt_dev_pipe_synch_all()` and `dt_dev_invalidate_all()` request a full synchronization
on the next render ([section 6](#6-pipeline-execution-detail)).

### After loading: replay into the modules

Once the module GUIs exist, `dt_dev_pop_history_items(dev, dev->history_end)`
restores the selected settings into the editable modules, updates the widgets and
requests pipe synchronization (see [section 3f](#3f-undo-redo-and-history-panel-navigation)).

The two darkroom paths differ in what runs before that call (both in views/darkroom.c):

- **Entering darkroom** (`enter()`): calls `dt_dev_load_image()`, then, for every visible
  module instance, `dt_iop_gui_init()` followed by `dt_iop_reload_defaults()`, then
  `dt_dev_pop_history_items()`. Instances created from the history get their image-specific
  defaults here.
- **Switching image** (`_dev_load_requested_image()`, queued by `_dev_change_image()`): does
  not call `dt_dev_load_image()`. It keeps each module's base instance and calls
  `dt_iop_reload_defaults()` on it, destroys the other instances, then calls
  `dt_dev_read_history()`. For each instance that the history creates, it calls
  `dt_iop_gui_init()` but **not** `dt_iop_reload_defaults()`; for each base instance it calls
  `change_image()`. Then it calls `dt_dev_pop_history_items()`.

So a module cannot assume that `reload_defaults()`, or any side effect in it, has run for an
instance created from the history.

**Headless callers** can render the saved cursor directly after `dt_dev_load_image()`.
Export can also select another cursor or apply a style to its own dev before
synchronizing the pipe. See the [document tests](../src/tests/unittests/catalog/test_catalog_document.c).

---

## 3. Editing operations

`dt_dev_publish_edit()` copies the instance's settings and publishes the
current order. It can run independently of undo. For an ordinary edit,
`_dev_add_history_item_ext()` publishes the settings, drops the redo branch,
then calls `_record_edit()` to append or update an item. An explicit request
for a new step or a change after `dt_dev_history_seal()` can start a new item
even when focus stays on the same instance.

### 3a. Adjust a slider: the common `TOP_CHANGED` path

1. For a widget created with a `_from_params` helper, the bauhaus value-change handler
   (`bauhaus.c`) writes the new value into `self->params` and calls
   `dt_iop_gui_changed(module, widget, &prev)`. A manually connected widget calls
   `dt_dev_add_history_item()` from its own callback instead.
2. `dt_iop_gui_changed()` runs the module's `gui_changed()` (module-specific; it may update
   dependent widgets), then `dt_dev_add_history_item_target()`.
3. `_dev_add_history_item_ext()` publishes the edit and records it in history.
4. `dt_dev_invalidate_all()` requests all three screen pipes.
5. `DT_SIGNAL_DEVELOP_HISTORY_CHANGE` is emitted **only when `need_end_record` is true**, not
   on every slider tick. It is tied to the undo-record start/end pairing, so one logical edit
   emits the signal once.
6. On the worker, `dt_dev_pixelpipe_change()` uses the [pipe change flags](#pipe-change-flags)
   to commit changed instances or the whole document.
7. The planner determines which outputs the request needs and which can be reused.

### 3b. Enable / disable a module

1. The toggle button fires its `toggled` signal, which reaches `_gui_off_callback()`
   (imageop.c).
2. The callback sets `module->enabled` and calls `dt_dev_add_history_item()`. The
   `hist->enabled` flag is recorded **separately from params**.
3. The next request sees the new enabled state and the same parameter block.

### 3c. Reset to defaults

A click on the reset button in the module header reaches `_gui_reset_clicked()` (imageop.c).
A shortcut reaches `_gui_reset_callback()`, which has the same logic. A plain reset does this:

1. If the module has a drawn mask, `dt_masks_form_remove()` (masks.c) removes it. This
   changes the history before the reset itself: it clears the module's `mask_id` and calls
   `dt_dev_add_history_item()`, then calls `dt_dev_add_masks_history_item()`, which stores
   the new mask list in the history and sets `SYNCH` on all pipes.
   This can change other modules too. The "add existing shape" menu of a drawn mask also
   lists the mask groups of other modules, so the group of module B can contain the group
   of module A. A reset of A removes A's group from B's group. If B's group becomes empty,
   it is removed as well: B's `mask_id` is cleared and B gets its own history item.
2. `dt_iop_reload_defaults(module)` recomputes the image-specific `default_params` and copies
   them into `module->params` (this is the wrapper path, so the copy does happen). The blend
   params are reset to `default_blendop_params`.
3. `dt_iop_gui_reset(module)` calls the module's `gui_reset()`, if it has one, and
   `dt_iop_gui_update(module)` syncs the widgets to the new params.
4. `dt_dev_add_history_item(module->dev, module, TRUE)` publishes the reset
   and records it. A previous mask edit may already have requested a full sync.

**Ctrl+reset** first calls `dt_gui_presets_autoapply_for_module()` (gui/presets.c). If an
auto-apply preset matches the image, or the module has a built-in preset for the current
workflow (such as "scene-referred default"), that preset is applied instead of steps 1-4:
`dt_gui_presets_apply_preset()` copies the preset's params, enabled flag and blend params into
the module, updates the GUI, and calls `dt_dev_add_history_item(..., FALSE)`. If no preset
matches, a plain reset is done.

### 3d. Add a module instance (+ button)

1. `dt_iop_gui_duplicate()` (imageop.c) starts the duplication.
2. It records the base module's state: `dt_dev_add_history_item(base->dev, base, FALSE)`.
3. `dt_dev_module_duplicate()` creates the new instance in `dev->iop`.
4. `dt_iop_reload_defaults(new_module)` sets the image-specific defaults for the new instance.
5. `dt_dev_add_history_item(new_module->dev, new_module, TRUE)` adds a new history entry.
6. `dt_dev_pixelpipe_rebuild()` sets `pipe->changed |= DT_DEV_PIPE_REMOVE`, which forces a
   full topology rebuild: the node graph changed, so it is rebuilt from scratch.

### 3e. Remove a module instance (- button)

`dt_dev_module_remove()` removes the instance from `dev->edits` and `dev->iop`,
clearing `dev->last_edit` if it named that instance. In the darkroom it also
prunes the instance's history entries. Only entries below the cursor count
toward the reduction in `history_end`. The screen pipes rebuild their nodes.

### 3f. Undo, redo, and history-panel navigation

`dt_dev_pop_history_items_ext()` selects the cursor and calls `_restore_edits()`.
Each module gets its committed settings or defaults. Extra instances absent at
this position get `iop_order = INT_MAX` and stay outside the active chain.
The latest shape snapshot below the cursor supplies the forms. A different
history can have the same cursor position. Compare the forms, including
their names, before replacing the live shapes.

The darkroom wrapper `dt_dev_pop_history_items()` also updates the widgets
and marks the pipes dirty. Unchanged instances keep their revisions. A
change to the shared forms requests a full synchronization.

**Clicking an entry in the history panel** (`libs/history.c`) calls
`dt_dev_pop_history_items(dev, num)` directly, with the clicked position.

**Undo and redo** (`_pop_undo()` in `libs/history.c`) swap in the saved history,
cursor and module order. When the instances and order match, restore the
document in memory through the same path as the history panel. An instance
or order change can require recreating widgets. Stop the workers, restore
the instances and reload the saved topology before restarting them.

---

## 4. Cross-module interactions

### 4a. White balance -> color calibration (through `dev->chroma` and `pipe->wb`)

White balance records the image id and camera references in `dev->chroma` on image
load. Its `commit_params()` writes the effective coefficients into `pipe->wb`.
Color calibration reads that value in `commit_params()` and when binding the plan.
Its GUI uses `dt_dev_get_gui_wb()` to resolve the editable settings.

A full synchronization commits white balance before color calibration in the
usual pipe order. A single-instance update can change `pipe->wb` alone.
Color calibration therefore looks up `DT_ILLUMINANT_CAMERA` and
`DT_ILLUMINANT_FROM_WB` again in `_resolve()`.

[How white balance and color calibration
share state](iop/wb_and_colorcalibration/README.md) lists which module writes and reads each
field, explains the per-pipe copy `pipe->wb` and the proxies between the two modules' GUIs, and
shows why the reverse-order default load stays correct.

### 4b. Color-profile change (colorin / colorout)

A profile change follows the same path as a slider edit. The module's
`commit_params()` rebuilds the color transforms. The new profile changes
the keys of the downstream operations that consume it.

---

## 5. Pipeline ordering asymmetry

The loader calls `_dt_dev_load_pipeline_defaults()` in **reverse pipe order**.
The editor reads history in chronological order when restoring the document.
Full synchronization and pixel processing follow **forward pipe order**.
For example, editing white balance last still puts its commit before color
calibration during a full synchronization in the usual pipe order.

### Developer rule

An upstream edit can leave a downstream piece's `commit_params()` untouched.
Use the planning or processing pass for dependencies that must track such changes.

Shared state that a `reload_defaults()` depends on must therefore be **reset to a neutral
value before the reverse default-load**. The framework does this for white balance: it calls
`dt_dev_reset_chroma()` just before `_dt_dev_load_pipeline_defaults()`. The neutral white
balance coefficients make color calibration compute its default illuminant from the image's own
as-shot coefficients, instead of from values left by the previous image. [How white balance
and color calibration share state](iop/wb_and_colorcalibration/README.md) has the details.

---

## 6. Pipeline execution detail

How pixels actually flow once the pipes are marked dirty:

- `dt_dev_process_image_job()` (develop.c) holds the job mutex for one pipe
  across all attempts. An edit can still request another render while the
  worker holds this mutex.
- The job calls `dt_dev_pixelpipe_change()` before calculating the viewport.
  The pipe's pieces supply the order and enabled state for dimensions,
  coordinate transforms and rendering.
- `_plan_request()` links the active pieces and determines mask demand,
  regions, formats and [output keys](#pixelpipe-cache). Each attempt checks
  which results are already available. `_execute()` evaluates the missing
  operations in pipe order.
- The pipe accepts the frame and pending observations together. On
  `DT_SIGNAL_DEVELOP_PREVIEW_PIPE_FINISHED`, GTK takes the current
  preview's module observations once. See [render completion](computation.md#render-completion).
- The full and preview pipes run identical logic at different input resolutions and can run in
  parallel on separate threads.

---

## Key symbols

Grouped by file. Look these up by name; the surrounding block is described in the relevant
section above.

**develop.c**

| Symbol | Role |
|---|---|
| `dt_dev_load_image` | Top-level image load |
| `dt_dev_read_history_ext` | Loads defaults, presets, history and masks, then restores the document |
| `_restore_edits` | Selects the latest settings per instance and the shared forms snapshot at the cursor |
| `_dt_dev_load_pipeline_defaults` | Calls `reload_defaults` on the instances already in `dev->iop`, in reverse pipe order |
| `dt_dev_reset_chroma` | Resets shared white balance state before the reverse default-load |
| `dt_dev_add_history_item` / `_dev_add_history_item_ext` | Publish the edit and record the history step |
| `dt_dev_pop_history_items` / `_ext` | Restore the selected document and editable settings |
| `dt_dev_reload_history_items` | Reload the document and update the darkroom after structural changes |
| `dt_dev_module_remove` | Removes a module instance and prunes its history entries |
| `dt_dev_invalidate_all` | Requests each screen pipe independently |
| `_dev_auto_apply_presets` | Auto-presets; gated on `DT_IMAGE_AUTO_PRESETS_APPLIED` |
| `dt_dev_process_image_job` | Pixel-processing entry point |

**imageop.c**

| Symbol | Role |
|---|---|
| `dt_iop_load_module` | Creates a module instance; calls `init()`, not `reload_defaults()` |
| `dt_iop_reload_defaults` | Wrapper: calls the module's `reload_defaults()` then `dt_iop_load_default_params()` |
| `dt_iop_load_default_params` | Copies `default_params` into `params` |
| `dt_iop_commit_params` | Translates params into `piece->data`; sets `piece->hash` |
| `dt_iop_gui_changed` | Entry point for `_from_params` widget changes |
| `dt_iop_request_focus` | Changes the focused module; sets `dev->focus_hash` |
| `_gui_off_callback` | Enable/disable toggle handler |
| `_gui_reset_clicked` | Reset button handler (`_gui_reset_callback` for shortcuts) |
| `dt_iop_gui_duplicate` | Add a module instance |

**pixelpipe_hb.c / .h**

| Symbol | Role |
|---|---|
| `DT_DEV_PIPE_*` flags | Pipe change flags (defined in pixelpipe_hb.h) |
| `dt_dev_pixelpipe_change` | Binds the document and computes dimensions |
| `dt_dev_pixelpipe_synch_top` | Commits every instance that changed since this pipe last ran |
| `dt_dev_pixelpipe_synch_all` | Commits each instance once in pipe order |
| `_plan_request` | Resolves active pieces, dependencies, regions and output formats |
| `_execute` | Evaluates a plan from the latest usable input |

**Other**

| Symbol | File | Role |
|---|---|---|
| `_pop_undo` | libs/history.c | Undo/redo handler |
| `enter` | views/darkroom.c | Loads the image and initializes widgets from the document |
| `_dev_load_requested_image` | views/darkroom.c | Keeps base instances and restores the new image's document |

The white balance and color calibration symbols (`temperature.*`, `channelmixerrgb.*`, and the
`dev->chroma` helpers) are listed in [How white balance and color calibration share
state](iop/wb_and_colorcalibration/README.md#key-symbols).

## See also

- [IOP_Module_API.md](IOP_Module_API.md): the callback API reference (signatures, the two
  [`reload_defaults`](IOP_Module_API.md#reload_defaults---per-image-defaults) jobs).
- [pixelpipe_architecture.md](pixelpipe_architecture.md): pipeline architecture, including the
  [ordering-asymmetry note](pixelpipe_architecture.md#pipeline-ordering-asymmetry).
- [How white balance and color calibration share
  state](iop/wb_and_colorcalibration/README.md): the data that the two modules exchange through
  `dev->chroma` and `pipe->wb`, as a worked example of the ordering rule in
  [section 5](#5-pipeline-ordering-asymmetry).
