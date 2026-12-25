# Adding to the GTK4 desktop

A panel, view, action, setting or service reaches the application through a `part`. No shared file changes.
The types are in `src/gui/view_router.hpp`, `src/gui/actions.hpp`, `src/gui/settings.hpp` and `src/libs/utility.hpp`.

```cmake
if(BUILD_DESKTOP)
  dt_part(ratings_panel REPLACES ratings SOURCES ${DT_SRC}/libs/ratings.cc LIBRARIES dt_library)
endif()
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

- `REPLACES` drops other parts by name at configure time. The built-in ones are the `dt_part` lines in
  `src/fork/units`. `TEST test_X` keeps a part inside that test, `dt_desktop(target)` gives an executable all parts.
- A part is built before `main`. Do not read objects of other files in its initializer. What needs them, such as
  one action for each operation, is added in `start` with `desk.actions().add()` or `desk.panels().add()`.
  Both return a handle, and dropping it removes the entry. Scripts and styles use the same calls.
- `start` returns a service. It ends before the catalog closes. State that belongs to one open catalog lives there,
  never in a static, because another catalog can be opened in the same process.

## Rules of the host

- `desk.browse()` owns the collection, the selection and the current photograph. Move the current photograph with
  `focus()`, `step()` or `desk.open()`. The darkroom and all panels follow.
- Panels are built when first expanded in a view and dropped before it is left. `update` runs once after any number
  of changes to the collection, selection, current photograph or settings.
- `action_call::photos` is captured when the user acts. Use it, not the selection, after asking a question.
- An action may throw. The text is shown as an error.
- `view_instance::leave` stores what is pending and returns why it could not, or an empty string.
- Long work goes through `desk.jobs().start(label, work, finish)`. `finish` runs on the main thread and returns what
  to report. A problem that lasts is a `message_log::set_condition()`, cleared with an empty text.
- Declare a value once as `static const setting<T>` and list it in `part::settings`. The preferences and the first
  start build their controls from it. `apply` runs at start and after a change, and throws to refuse the values.

## Saving

Completed edits are saved in the background within `darkroom::save_bound`, counted from the first change, on a
thread of their own. There is no unsaved state to ask about, except while saving fails. If the version was changed
elsewhere, the edit is stored as a new version. Saving only adds revisions, since a queued export or a copied edit
can still refer to an earlier one. `collect_unreachable()` removes the rest when a catalog is opened, before
anything can refer to it.

## Tools on the photograph

`panel_context::take_canvas` gives a module panel the canvas until another tool takes it. See `canvas_tool` in
`src/gui/presenter.hpp`.
