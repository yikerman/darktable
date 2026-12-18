# Thread Safety — Sharing `gui_data` Between Threads

How an IOP module shares `gui_data` between the GTK main thread and the pixelpipe
worker threads, and between two pipe worker threads: which callback runs where, when the
GUI critical section is required, how to send an update to the GUI without outliving the
module, and which parts of this the framework already does for you.

See also:
- [GUI.md](GUI.md) — GUI architecture: UI construction, events and callbacks, reparenting
- [IOP_Module_API.md](IOP_Module_API.md) — Module API reference, `commit_params()`, lifecycle
- [pixelpipe_architecture.md](pixelpipe_architecture.md) — Pixelpipe data flow, caching, ROI, ordering

---

## The Problem

A widget can change while several workers render an earlier edit. A
worker can retry an operation, skip it on a cache hit or abandon the
frame. Writing a widget's state from that operation would let execution
order decide what the user sees.

- Build the piece from the [committed parameters](#using-gui_data-from-commit_params).
- Return measurements with the [accepted frame](#the-framework-service-for-per-pixel-readouts).
  Use a [one-shot request](#one-shot-measurements) for an action such as auto levels.
- Let the GTK thread update widgets and publish any resulting edit.
- For fields still shared at binding, take the [GUI lock last](#gui_lock-is-the-innermost-lock).
  Release it before recording an edit, mapping a point or requesting a render.

## Which Thread Am I On?

| Always the GTK main thread | Pipeline callbacks — no thread guarantee |
| --- | --- |
| `gui_init()`, `gui_cleanup()` | `commit_params()` |
| `gui_update()`, `gui_changed()` | `process()`, `process_halide()` |
| widget callbacks (sliders, buttons, combos) | `process_tiling()`, `process_tiling_cl()` |
| draw / expose callbacks, `gui_post_expose()` | `modify_roi_in()`, `modify_roi_out()`, `tiling_callback()` |
| mouse and scroll handlers | `init_pipe()`, `cleanup_pipe()` |
| `color_picker_apply()` | `output_format()`, the four colorspace callbacks |
| | `distort_transform()`, `distort_backtransform()`, `distort_mask()` |

The right column is the per-instance `src/iop/iop_api.h` callbacks the pipe drives that
can reach `gui_data`. It is not the whole API surface — the pipe also calls metadata
callbacks such as `flags()` and `operation_tags()`, but their signatures give them no
module instance, so they cannot touch `gui_data`. (`input_format()` is declared but has
no caller in the tree, so it is not listed.)

`color_picker_apply()` runs on the GTK thread. Each preview attempt
keeps the picked input and output statistics and copies of module
histograms private. The accepted frame and its pending observations
share the same publication lock. On the preview-finished signal, GTK
takes the pending results once and releases the lock.

`dt_dev_pixelpipe_apply_observations()` transfers the histograms to live
modules. For a matching picker, it copies the statistics into the
module's `picked_color` and `picked_output_color` arrays and their
minima and maxima, then raises `DT_SIGNAL_CONTROL_PICKERDATA_READY`.
The picker proxy calls `color_picker_apply()` when the sample has changed.
No worker writes the module's picker arrays while that callback runs.
Use the GUI lock for any other fields that a worker also accesses.

Each column covers the static helpers called from it too. A `process()` that hands
`gui_data` to a helper does not make the access GTK-thread-safe, and that is where
mistakes hide: the offending line is two or three frames down, in a function whose name
says nothing about which thread reaches it. When you audit a field, follow the call
chain, not just the callback name.

This would be wrong:

```c
static void _rebuild_cache(dt_iop_module_t *self, ...)
{
  dt_iop_mymodule_gui_data_t *g = self->gui_data;
  ...
  g->readout = value;                            // no critical section
  gtk_widget_set_tooltip_text(g->area, text);    // GTK, on whatever thread got here
  gtk_widget_queue_draw(g->area);
}

void process(...)
{
  if(_cache_is_stale(...)) _rebuild_cache(self, ...);   // a pipe worker thread
  ...
}
```

A lock cannot give a worker GTK thread affinity or make a canceled
render valid. Use an [accepted readout](#the-framework-service-for-per-pixel-readouts)
and update the widget in the GTK callback.

### Thread-Safe Redraw Helpers

These marshal the redraw onto the GTK main context internally and are safe to call from
any thread:

- `dt_control_queue_redraw_widget(widget)` — redraw a specific widget
- `dt_control_queue_redraw_center()` — redraw the center view

### The Picture for Your Own Instance

The right column has no fixed thread, but for the instance that owns your `gui_data`
the picture is narrower:

- **Your darkroom instance** — `process()` runs on one of the three screen pipes' worker
  threads (full, preview, preview2), never on the GTK main thread. `commit_params()`
  usually does too, as part of synchronizing a pipe, but it has a route onto the GTK
  thread as well: rebuilding a pipe's nodes calls every module's `init_pipe()`, and
  `basecurve`'s calls `commit_params()` straight back (`src/iop/basecurve.c`) — while
  the image switch rebuilds the screen pipes from an idle callback
  (`src/views/darkroom.c`). So not even this instance gives `commit_params()` an
  affinity you can rely on.
- **Every instance in another develop context** — export, thumbnail generation,
  snapshots, the duplicate manager, the tethering view's histogram of the last captured
  image, and the `overlay` module rendering its second image, among others — belongs to
  a separate `dt_develop_t` with its own module instances and no GUI
  (`gui_data == NULL`). Most of those develop contexts last for one render.
  The pinned second-window preview keeps its own document, modules and pipes
  until it is unpinned (`src/develop/develop.c`).
  What they have in common is the absent `gui_data`, not a short life. Several of them
  run the pipe synchronously from a GTK draw handler, so there the very same callbacks
  *do* run on the GTK main thread.

Hence the two-sided rule: `commit_params()` must never touch GTK, and must never wait
for the GTK main loop to run anything. Contending for `gui_lock` is not that — it is a
short mutex both sides release quickly, and taking it is the whole point of the next
section. It stays short only while whoever holds it blocks on none of the locks the pipe
already holds when it takes `gui_lock`; that is
[`gui_lock` Is the Innermost Lock](#gui_lock-is-the-innermost-lock). A *synchronous
round-trip* through the main loop deadlocks even when the locking is right, because the
GTK thread may itself be waiting on a pipe.

### Exceptions: Pipeline Callbacks That GTK-Thread Code Also Calls

Four entries in the right column are also called directly from GTK-thread code, so they
run on either thread and need the same care for a different reason:
`distort_transform()` and `distort_backtransform()` (mask handling and darkroom zoom
both call them), `blend_colorspace()` (the blend GUI calls it) and
`default_colorspace()` (the color picker calls it while building a picker button,
`src/gui/color_picker_proxy.c`). `distort_mask()` does *not* have that property despite
the similar name — it is invoked only from pipeline code.

Those two colorspace callbacks are called with `NULL` for both `pipe` and `piece` from
the GTK side, so each has to tolerate that. `default_colorspace()` is also reached
indirectly: if you leave `blend_colorspace()` at its default,
`default_blend_colorspace()` forwards its two arguments straight through.

## Using `gui_data` from `commit_params()`

`commit_params()` is the one that surprises people. It reads like module setup code
that belongs to the GUI, but it is called while a pipe is being synchronized. The
three screen pipes each run on their own worker thread, yet synchronization holds
`dev->history_mutex` across the commit, so `commit_params()` does not run concurrently
with itself for one module instance. It can still overlap with `process()` on another
pipe and with any GTK-thread callback — that is what the lock is for.

Two preconditions, both mandatory:

- **The GUI may not exist.** `gui_data` is `NULL` in export and batch mode, and the GUI
  critical section — `dt_iop_gui_enter_critical_section()`, i.e. the module's `gui_lock`
  — is only initialized by `dt_iop_gui_init()`. Entering it without a GUI locks a mutex
  that was never set up.
- **Build processing data from the supplied parameters.** The darkroom and
  export both use the instance's committed edit or its defaults.
  `self->params` can already contain a newer widget value. Even holding
  `gui_lock` cannot make a curve computed from that value match the edit
  being rendered. See [the callback contract](IOP_Module_API.md#commit_params---transform-parameters-into-processing-data).

For example, `src/iop/toneequal.c` uses the same solver for two independent
curves. In `commit_params()` each pipe computes its own weights from the
argument `p1`.

```c
const dt_iop_toneequalizer_params_t *p = p1;
dt_iop_toneequalizer_data_t *d = piece->data;
float matrix[CHANNELS * PIXEL_CHAN] DT_ALIGNED_ARRAY;
float samples[CHANNELS] DT_ALIGNED_ARRAY;
_solve_curve(p, matrix, samples, d->factors, TRUE);
```

On the GTK thread, `update_curve_lut()` uses `self->params` for the live controls
and keeps its weights in `gui_data`. The luminance readout still crosses threads
and uses the [preview data service](#the-framework-service-for-per-pixel-readouts).

`g != NULL` is the whole guard, because a dev whose modules were loaded without a GUI
leaves `gui_data` NULL, and on the normal lifecycle the lock is ready by then:
`dt_iop_gui_init()` initializes `gui_lock` immediately before it calls `gui_init()`.

Treat that as the lifecycle, not as an invariant you can lean on.

> **In tree today:** `dt_iop_gui_init()` is the wrapper that creates the lock, and it is
> the wrapper that guarantees the pairing. A framework path that calls a module's
> `gui_init()` directly instead leaves `gui_data` allocated and `gui_lock` as it found
> it — and at least one history route in tree does exactly that today. Nothing in a
> module can detect it, and nothing you write in `commit_params()` fixes it. It is noted
> here only so that "`gui_data != NULL` means the lock is ready" is read as what normally
> happens rather than as something the framework promises.

Check the instance's `gui_data` before using the lock. The global
develop context can have `gui_attached` set under `darktable-cli`.
Conversely, the [startup instance](#publishing-gui_data-through-a-proxy)
can have `gui_data` with no develop context.

## Writing `gui_data` from a Widget Callback

A field owned by GTK, such as the currently dragged node or a gradient
used only for drawing, needs no lock. A field also used by
`commit_params()` needs the same lock on both sides. For example, the
capture sharpening reset in [demosaic](../src/iop/demosaic.c) records a
request under `gui_lock` and releases it before requesting a new bind.

A reprocess request or history entry invalidates subsequent work.
It cannot synchronize a write with a running worker.

## Publishing `gui_data` Through a Proxy

Some modules publish a value to the rest of darktable through `dev->proxy` — `exposure`
publishes its effective exposure that way, and `agx` reads it from a GTK-thread helper
(`src/iop/agx.c`). The caller sits in another module and has no way to take your
`gui_lock`, so the accessor has to make its own access safe.

**Derive, don't cache.** Before asking how to lock the field, ask whether it has to be a
field at all. A value that is a function of `params` and of the image can be recomputed
inside the accessor, on the caller's thread, from data that thread already owns. Then
there is no shared field, no lock, and no window in which the pipe and the GUI disagree.
Having a pipe worker thread compute the same value into `gui_data` so that the GUI can
read it back buys nothing and costs a data race.

`exposure` shows both halves of the answer, because its two modes are genuinely
different:

- **Manual mode** — the effective exposure is the exposure parameter plus the two
  optional compensations, and both compensations come from the image's EXIF data. All of
  that is available to the accessor, so the accessor derives the value and does not read
  `gui_data` at all. Nothing is shared, so nothing needs locking, provided the accessor
  runs on the GTK thread, which owns `params`. The thread contract on
  `dt_dev_proxy_exposure_t` requires that of every caller (`src/develop/develop.h`).
- **Deflicker mode** resolves a correction from a raw histogram before
  pixel lookup. The label and proxy read the same accepted preview
  value, which includes the image id and settings used to compute it.

A proxy function can outlive its module. The [startup accelerator
probe](GUI.md#gui_init-overview) calls `gui_init()` on a temporary
instance with no `dev`. Its `gui_cleanup()` clears the module pointer
but leaves the function pointers in the proxy. Resolve a live instance
before calling the accessor, as `dt_dev_exposure_get_effective_exposure()`
does in [develop.c](../src/develop/develop.c).

## Whole-image analysis on a pipe

The preview and the full view can have different scales, histories and
completion times. A worker must be able to compute its result without a
running preview. Waiting on a hash in `gui_data` cannot guarantee that the
matching payload is still there when the consumer reads it.

For a module whose analysis needs the whole image, declare
`DT_DEV_REGION_WHOLE` on the committed piece. The planner identifies the
input that would produce the whole delivery and the module writes only
the requested window. See [whole-image analysis](computation.md#whole-image-analysis).

Drago stores a scalar on its piece. Haze removal keeps a small result
whose key also includes the relevant algorithm settings. Color
reconstruction builds a temporary bilateral grid and releases it after
slicing. None of these operations transfers processing state through
a widget. The separate [preview observations](computation.md#render-completion)
are for the GUI to consume after a frame is accepted.

## The Lock Is Recursive

`dt_iop_gui_init()` initializes `gui_lock` with `PTHREAD_MUTEX_RECURSIVE`. The same thread
may take it again through `dt_iop_gui_enter_critical_section()`. Other
threads have to wait for every matching leave. A helper that drops its
own acquisition before waiting can still be holding the caller's lock.

### `gui_lock` Is the Innermost Lock

Recursion does not prevent a deadlock between threads: a helper inside a critical
section can still block on a lock that the pipe already holds when *it* takes `gui_lock`.
This includes a helper that releases `gui_lock` itself before blocking, if you call it
inside your section.

Every pipe path that takes `gui_lock` takes it last. `dt_dev_pixelpipe_change()` takes
`dev->history_mutex` and keeps it across the whole node sync. The sync takes the pipe's
`busy_mutex` and calls `commit_params()` under both locks. An incremental update
commits the instances whose revisions changed. A full synchronization commits
every instance once in pipe order (`dt_dev_pixelpipe_synch_all()`). `process()` runs with
`busy_mutex` held for the whole pipe run (`src/develop/pixelpipe_hb.c`). A module that
uses `gui_data` from either callback therefore takes `gui_lock` inside those:

```
dev->history_mutex  ->  pipe->busy_mutex  ->  gui_lock     commit_params(), node sync
                        pipe->busy_mutex  ->  gui_lock     process(), pipe run
```

These are two paths. What they have in common is that `gui_lock` is taken last.

So nothing may block on them the other way round. Holding `gui_lock` across a call that
blocks on `history_mutex` or on a pipe's `busy_mutex` is an AB-BA inversion: your thread
holds `gui_lock` and waits for the mutex, a pipe worker holds the mutex and waits for
`gui_lock`, and neither ever gets what it is waiting for. When your thread is the GTK
one, the darkroom is frozen for good. No round trip through the main loop is involved,
and nothing in the module's own file looks wrong. It is not only a GTK-side rule,
either: `gui_lock` belongs to the module instance, which all three screen pipes share,
so `process()` on one pipe holding it across such a call deadlocks against a node sync
on another, and the next GTK callback that enters the section hangs behind them.

That `dev->history_mutex` is recursive too does not help, for the same reason.

The other mutex is usually hidden inside a call. The common ones that
take `history_mutex` (all in `src/develop/develop.c`):

- `dt_dev_distort_transform_plus()` and `dt_dev_distort_backtransform_plus()`, the usual
  way to map a cursor position onto a buffer pixel;
- `dt_dev_add_history_item()` and `dt_dev_add_masks_history_item()`.

```c
// WRONG — gui_lock held across a call that takes history_mutex
dt_iop_gui_enter_critical_section(self);
g->cursor_exposure = log2f(_luminance_at_cursor(self));   // backtransforms inside
dt_iop_gui_leave_critical_section(self);

// RIGHT — map the cursor first, then lock for the buffer read and the write
float pt[2] = { x, y };
dt_dev_distort_backtransform_plus(self->dev, self->dev->preview_pipe, self->iop_order,
                                  DT_DEV_TRANSFORM_DIR_FORW_EXCL, pt, 1);

dt_iop_gui_enter_critical_section(self);
g->cursor_exposure = log2f(_luminance_at(g, pt[0], pt[1]));   // reads g's buffer only
dt_iop_gui_leave_critical_section(self);
```

The RIGHT form moves only the transform out of the section. Moving the whole helper out
would fix the inversion and open the other trap: the buffer read then happens with no
lock held, which
[Hold the Lock as Long as the Value Must Stay Valid](#hold-the-lock-as-long-as-the-value-must-stay-valid)
rules out.

For per-pixel readouts the [preview data service](#the-framework-service-for-per-pixel-readouts)
handles both ownership and coordinate mapping.

## Hold the Lock as Long as the Value Must Stay Valid

Shortening a critical section past the point where the value is still needed is its own
bug, and a nastier one, because the module now looks locked.

```c
// WRONG — the pointer load is protected, the pointee is not
dt_iop_gui_enter_critical_section(self);
my_cache_t *c = g->cache;
dt_iop_gui_leave_critical_section(self);

use_cache(c);   // another thread may have freed g->cache by now
```

The lock has to cover the whole span in which the value must stay valid, not just the
load. For a plain scalar that span ends at the load, and a snapshot is exactly right.
For anything the other thread can free or resize — a heap pointer, a buffer plus the
width and height that describe it — it ends when you stop using the value, and you have
to pick one of:

- **Hold the lock through the last use.** The simplest thing that works — but only if
  *every* path that frees or replaces the object takes the same lock. `gui_cleanup()`
  does not, and does not have to — see
  [The Callback Must Not Outlive the Module or the Image](#the-callback-must-not-outlive-the-module-or-the-image).
  Every *other* path that frees or replaces the object — a widget callback, a reset, a
  reload — still has to take it. It also needs that use to be short: holding the mutex
  across an allocation, a device transfer or a full-buffer copy blocks the other thread
  for as long as it takes, and when the blocked thread is the GTK one the user sees it.
- **Copy the data, not the pointer**, inside the section, then work on your copy.
- **Reference-count the object, or hand ownership over explicitly**, so the other thread
  cannot free something you still hold.

The same trap catches tuples. If a buffer and its dimensions are written together under
the lock, read them together under the lock too. Reading the dimensions again after
releasing can pair a new size with an old allocation.

## The Framework Service for Per-Pixel Readouts

Each module can publish a readout with the frame. Its origin determines
when it is available and whether the operation has to run.

| Value | Producer | Example |
| --- | --- | --- |
| Known when planning | Assign an owned `GBytes` to `piece->plan.info` in `resolve()` for the intended pipe | Deflicker correction, wavelet scales, film simulation status |
| Preview geometry | Set `piece->readout_source = DT_DEV_READOUT_PREVIEW_GEOMETRY` | Perspective correction |
| Preview input reduction | Set `DT_DEV_READOUT_PREVIEW_INPUT` and `record_readout` | Saturation histogram |
| Intermediate preview plane | Set `DT_DEV_READOUT_PREVIEW` and `readout_channels`, then write to `call->readout` when supplied | Tone equalizer luminance |
| Derived preview result | Set `record_readout` and transfer an aligned float buffer with `dt_preview_data_record()` | Zone pairs |
| Full view panel | Set `DT_DEV_READOUT_FULL_PANEL` and copy the value with `dt_dev_pixelpipe_record_result()` | Hot pixel count |
| Full view measurement | Set `DT_DEV_READOUT_FULL` for a result needed independently of the panel | Automatic capture sharpening radius |
| Measurement requiring the normal image | Set `DT_DEV_READOUT_FULL_IMAGE` and record as above | First-open clipping decision |

For computed readouts, check `piece->plan.readout` on both backends.
A transferred buffer is immutable. A missing result on a cache hit
requires execution from its producer. A planning result survives a
retry without executing the kernel again.

GTK requests panel measurements on focus or when the panel is mapped.
Set `self->readout_pipe` in `gui_init()` for a full view panel or a
preview histogram. The preview data service sets it for its consumers.
Register a [preview consumer](../src/develop/preview_data.h) with
`dt_preview_data_alloc()` in `gui_init()` and release it with
`dt_preview_data_free()` in `gui_cleanup()`. Its optional `changed`
callback runs on GTK for a new value and on invalidation. Check
`dt_preview_data_is_fresh()` when an action needs the latest preview.
`dt_preview_data_position()` maps a normalized canvas position into
the producer's input grid. It can fail when a worker owns the
transforms or the point falls outside the plane.

For the full view, call `dt_dev_pixelpipe_read_result()` from GTK.
It copies the requested value while holding the publication lock.
It fails if the result is absent, superseded or belongs to another image.

## One-shot measurements

Use `dt_preview_request_measurement()` when a button needs the input
or unblended output of an operation. The request and current parameters
are copied. Include all inputs such as the selected chart or initial
cluster centers. Any pointers in these bytes must remain valid across
asynchronous execution. The worker receives a borrowed image and returns
an owned `GBytes`. Use `dt_dev_pixelpipe_reader()` to reduce the image
where it is readable. A host solver such as line detection can request
samples with `dt_dev_pixelpipe_host()`. A null result indicates processing failure. A
measurement can instead return an empty value to signal a valid frame
with no usable answer, as color calibration does for an empty chart.

The GTK callback receives the answer once, while the request, image
and settings match. A new click supersedes the old one. Cancel with
`dt_preview_cancel_measurement()` when a control outside the parameters
changes the question. Applying an answer may invalidate the frame.
Remaining requests then wait for the next preview.

For whole-image and rectangular slider adjustments,
`dt_preview_request_adjustment()` maps the selection and gives the
worker a private copy of the parameters. Only a changed proposal
records an edit. See [the preview tests](../src/tests/unittests/catalog/test_catalog_preview.c)
for selection geometry, pre-blend output and cancellation.

## Guards Before Sending GUI Updates

Use the frame services above for processing results. They handle
superseded frames, device retries and signal ordering. A worker posting
an idle callback has no way to know which frame GTK will accept.

## The Callback Must Not Outlive the Module or the Image

The framework guarantees one thing here: **on all four darkroom teardown paths, no module
GUI is torn down while a pipe is running.** Those four sites — leaving the darkroom,
switching image, deleting an instance, and undoing or redoing a module add or delete —
hold all three screen-pipe mutexes across `dt_iop_gui_cleanup_module()`. Deleting an
instance and undo/redo take them through the `dt_dev_pixelpipe_stop_and_lock_all()` /
`dt_dev_pixelpipe_unlock_all()` pair (`src/develop/develop.c`), which also flags the
pipes for shutdown; darkroom exit and the image switch lock the same three mutexes
directly (`src/views/darkroom.c`), the image switch with `trylock` and a re-queue for
as long as a pipe is busy. One consequence for module authors: on those four paths
`gui_cleanup()` runs with all three screen-pipe mutexes held, so it must not call
anything that waits on a pipe. Those four are not the only callers, though — the startup accelerator
probe tears its throw-away instance down with no pipe lock held at all
(`src/develop/imageop.c`; on that startup instance `dev` is NULL as well, see
[GUI.md](GUI.md#gui_init-overview)). So take the mutexes as a constraint on what
`gui_cleanup()` may do, never as a guarantee it can lean on.

The framework cancels one-shot measurements when tearing down the
module GUI or switching images. It also invalidates registered preview
values on an image switch. A base instance can survive the switch,
so clear any other image-specific state in `change_image()`.

For GTK timers unrelated to rendering, retain the source id and remove
the source before its owner goes away. Checking `self->gui_data` inside
a delayed callback cannot establish the lifetime of `self` or the
identity of the current image.
