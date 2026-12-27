# The GTK4 boundary

`src/ui` shows state and sends changes. It decides nothing that a test could check without a display. Undo, saving,
selection, jobs and the arithmetic of a tool live in `session`, `ops` or lower. Before you write a widget, look for
the part that needs none, as `src/ops/crop/tool.h` does.

| Directory in `src/ui` | Content |
|---|---|
| `gui/` | the host of the views, actions, settings, dialogs, canvas and monitors |
| `gui/desktop/` | input, dialogs, theme, clipboard and curve editor |
| `views/` | darkroom, lighttable, map, slideshow, print, tethering |
| `libs/` | side panels |
| `panels/` | controls of operations |
| `masks/` | mask editor and outlines on the canvas |
| `bauhaus/`, `dtgtk/` | sliders and choices, icons, thumbnails |

## Rules for widgets

- Use ordinary imperative GTK4: event controllers, `GMenu`, list models, CSS. Input goes through `bind_input()` in
  `gui/desktop/input.h`.
- GTK calls only on the main thread. A worker returns its result, and `desk.jobs()` or a `gtk::wakeup` brings it
  over. No timer asks whether a worker is done.
- An edit changes before its event reaches a panel. A callback gets its instance with `panel_context::find()` and
  drops the input if the answer is null. Only `build` and `defaults` may rely on the instance.
- `unbind` ends gestures, subscriptions and tools, even if GTK keeps the widget longer.
- C calls C++ only through `ui/gtk_ffi.hpp`, see below. There is no `g_signal_connect()`, `g_object_set_data()`,
  `reinterpret_cast` or owning `new` anywhere else.
- Visible text is lowercase and goes through `_()`, or `N_()` in a static description.

## Callbacks, state and wakeups

`src/ui/gtk_ffi.hpp`, namespace `dt::gtk`, is the only place where C and C++ meet:

```cpp
struct preview
{
  work_queue &workers;
  gtk::weak<GtkWidget> canvas;                      // null once the widget is disposed
  std::optional<job<frame>> pending{};
  gtk::wakeup done{ [this] { show (); } };          // on the main thread, after a call from any other
  gtk::source pause{};                              // a timer. dropping it stops it
  gtk::connections links{};                         // handlers that end with this object

  explicit preview (GtkWidget *w, work_queue &q) : workers (q), canvas (w)
  {
    links.push_back (gtk::connect (w, "map", [this] { pause = gtk::after (80, [this] { load (); }); }));
  }
  void load () { pending = workers.submit (render, done.remote ()); }
  void show ();                                     // the job has its final status
};
gtk::on (button, "clicked", [] (GtkButton *self) { gtk_widget_set_sensitive (GTK_WIDGET (self), false); });
```

- **Connect** with `connect()` if the handler refers to anything that can go before the widget, and keep the result
  there. `on()` is for a handler that needs nothing but the widget and what it captured by value or `weak_ptr`. The
  parameters are those of the C handler without the user data, and can end early. A wrong signal or type ends the
  program where it is connected.
- **Attach** C++ state to an object with `attach<T> (object, ...)`, read it with `attached<T>()`, take it back with
  `detach<T>()`. There is one for each type, and it ends with the object, after its last signal.
- **Wake up** with `gtk::wakeup`. Give `remote()` to `work_queue::submit()`, which calls it after the final status, or
  call it after publishing a result. Several calls can become one, so look at everything that can be ready, with
  `take_finished()` for a job. A call after the end of the wakeup does nothing.
- **Wait** with `after()`, `every()` or `idle()`, but only for time: a pause in the input, an animation, a retry.
- **Hold** a widget with `gtk::weak`, or with `gtk::owned` from `hold()` to keep it alive.
- `async()` starts a call with a `GAsyncReadyCallback`, `draw()` and `each_frame()` set those functions of a widget, and
  `entry<function>` is a function for a class or a Wayland listener.
- An exception in any of them stops there. It goes to standard error with the name of the signal, and to the messages
  of the desk. GTK gets a zero, which means "not handled". Catch it yourself only to answer in another way.
- GTK can keep a window or widget longer than its owner, for example while a file dialog is open. A handler must not
  count on the order.

## Adding a panel, view, action or setting

These reach the application through a `part`, without a change to a shared file. The types are in
`src/ui/gui/view_router.hpp`, `gui/actions.hpp`, `gui/settings.hpp` and `libs/utility.hpp`. Declare the part in a
`.cmake` file beside its source, for example `src/ui/libs/ratings_panel.cmake`:

```cmake
dt_part(ratings_panel REPLACES ratings SOURCES libs/ratings_panel.cc LIBRARIES dt_library)
```

```cpp
namespace dt::parts
{
extern const part ratings_panel{
  .panels = {{.name = "ratings", .label = N_("ratings"), .views = {"lighttable"}, .side = panel_side::left,
              .position = 40, .build = _panel}},
  .actions = {{"ratings/clear", N_("clear ratings"), [](const action_call &c) { /* c.host, c.photos */ }}}
};
}
```

- `.views` adds a `view_spec`, whose `build` returns the widget and what to do on leaving.
- `.settings` adds a group to the preferences. Declare each value once as `static const setting<T>`. The preferences
  and the first start build their controls from it. `apply` runs at start and after a change, and throws to refuse
  the values.
- `.header` adds to the header of every module in the darkroom.
- `.start` returns a service of the open catalog, which ends before the catalog closes. State of one catalog lives
  there and never in a static, because the same process can open another one.
- `REPLACES` drops other parts by name. The built-in ones are the `dt_part` lines in `src/ui/CMakeLists.txt`.
- A part is built before `main`. Do not read objects of other files in it. Add what needs them in `start`, with
  `desk.actions().add()` or `desk.panels().add()`. Both return a handle, and dropping it removes the entry.
- In a test, `dt_desktop(test_X)` gives the program all parts, and `dt_part(... TEST test_X)` adds one to it alone.

A panel for an operation is not a part. See `PANEL` in [ARCHITECTURE.md](ARCHITECTURE.md).

The two color panels belong to the whole document. `panel_stack` places `input_colors` at `valid_edit::working_start()`
and `output_colors` at the end. They have no instance or enable switch. Their presets use the same names as their
icons, `colorin` and `colorout`, in the operation column of the catalog. A preset includes its profiles. Apply it
with `color_document::change()` so the profile is checked against the photograph before the edit changes.

## Rules of the host

- `desk.browse()` owns the collection, the selection and the current photograph. Move that one with `focus()`,
  `step()` or `desk.open()`. The darkroom and all panels follow.
- Panels are built when first expanded in a view and dropped before it is left. `update` runs once after any number
  of changes to the collection, selection, current photograph or settings.
- `action_call::photos` is fixed when the user acts. Use it, not the selection, after asking a question.
- An action may throw. The text is shown as an error.
- `view_instance::leave` stores what is pending. It returns why it could not, or an empty string.
- Long work goes through `desk.jobs().start(label, work, finish)`. `finish` runs on the main thread and returns what
  to report. A problem that lasts is a `message_log::set_condition()`, cleared with an empty text.

## Saving

Completed edits are saved in the background within `darkroom::save_bound`, counted from the first change, on a thread
of their own. There is no unsaved state to ask about, except while saving fails. If the version was changed
elsewhere, the edit is stored as a new version. Saving only adds revisions, because a queued export or a copied edit
can still refer to an earlier one. `collect_unreachable()` removes the rest when a catalog is opened, before anything
can refer to it.

## Tools on the photograph

`panel_context::take_canvas` gives a module panel the canvas until another tool takes it. The panel supplies a
`canvas_tool`, see `src/ui/gui/presenter.hpp`. `canvas_frame::project()` maps between the screen and the input of an
instance. If a later change of frame can hide what the tool edits, its `view` callback calls `unframe()`.

## Tests

Tests with a display run only through `ctest`. `tests/unit/GTK_BUILD/run.sh` gives each an X server, a session bus
and a home directory of its own. To start the desktop by hand without touching the session of the user:

```sh
env -u WAYLAND_DISPLAY -u DISPLAY GDK_BACKEND=x11 GSK_RENDERER=cairo timeout 60 xvfb-run -d \
  build/dev/bin/darktable --configdir /path/to/empty --catalog /path/to/empty/test.db
```
