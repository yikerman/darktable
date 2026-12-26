/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gui/view_router.hpp"
#include "ui/panels/color_boundary.hpp"
#include "ui/views/darkroom.hpp"

#include <glib/gi18n.h>

namespace dt
{
namespace
{
constexpr const char *page_names[]{ "modules", "quick", "history",
                                    "masks" }; // by panel_page

// binds the editor to the current photograph of the desk, in both directions
struct editing
{
  desk &owner;
  std::optional<version_id> wanted; // asked for, not yet bound
  std::optional<version_id> bound;
  std::unique_ptr<darkroom> room;

  explicit editing (desk &d) : owner (d)
  {
    room = std::make_unique<darkroom> (
        editor_host{
            .window = d.window (),
            .report = [&d] (const std::string &text) { d.report (text); },
            .unsaved =
                [this] (const std::string &reason)
              {
                condition state;
                if (!reason.empty ())
                  state = { std::string (_ ("the edit is not saved")) + " - "
                                + reason,
                            _ ("try again"), [this] { (void)room->save (); } };
                owner.messages ().set_condition (_ ("saving"),
                                                 std::move (state));
              },
            .changed = [this] { follow (); },
            .reveal = [&d] (panel_page page)
              { d.panels ().reveal (page_names[unsigned (page)]); },
            .modules = d.modules () },
        d.store (), d.events (), d.workers (), d.engine ());
    room->set_monitor (d.monitor ());
  }

  void
  focus (version_id id)
  {
    auto &browse = owner.browse ();
    if (browse.anchor () != id && browse.position (id))
      browse.focus ({ browse.generation (), id });
  }

  // the editor has settled on a photograph, or failed to open one
  void
  follow ()
  {
    if (!room)
      return;
    const auto image = room->current ();
    const auto previous = bound;
    bound
        = image ? std::optional (image->document.version ().id) : std::nullopt;
    wanted.reset ();
    if (bound)
      focus (*bound);
    if (auto *tiles = owner.table (); tiles && previous && previous != bound)
      tiles->reload (*previous);
    owner.changed ();
  }

  void
  update ()
  {
    const auto next = owner.browse ().anchor ();
    if (!next)
      {
        owner.show ("lighttable");
        return;
      }
    if (next == (wanted ? wanted : bound))
      return;
    wanted = next;
    // the photograph shown stays if it cannot be left, or the next one opened
    if (room->open (*next))
      return;
    wanted.reset ();
    if (bound)
      focus (*bound);
  }

  std::string
  leave ()
  {
    if (room->save ())
      return {};
    return room->save_error ().empty () ? _ ("new edits remain unsaved")
                                        : room->save_error ();
  }
};

view_instance
_build (desk &d)
{
  if (!d.browse ().anchor ())
    throw std::invalid_argument (_ ("select a photograph"));
  auto view = std::make_shared<editing> (d);
  auto *e = view.get ();
  return { .widget = e->room->widget (),
           .owner = view,
           .leave = [e] { return e->leave (); },
           .update = [e] { e->update (); },
           .display = [e] { e->room->set_monitor (e->owner.monitor ()); },
           .key = [e] (guint key, GdkModifierType modifiers)
             { return e->room->key (key, modifiers); },
           .busy = [e] { return e->wanted || e->room->busy (); },
           .editor = e->room.get () };
}

panel_spec
_page (panel_page page, const char *label, panel_side side, int position,
       bool expanded, const char *help)
{
  return { .name = page_names[unsigned (page)],
           .label = label,
           .views = { "darkroom" },
           .side = side,
           .position = position,
           .build = [page] (desk &d)
             { return panel_instance{ d.editor ()->page (page) }; },
           .expanded = expanded,
           .heading = page != panel_page::modules,
           .help = help };
}

action_spec
_edit (const char *name, const char *label, std::vector<accelerator> keys,
       int position, void (*run) (darkroom &),
       action_place place = action_place::menu, painter icon = {})
{
  return { name,
           label,
           [run] (const action_call &c) { run (*c.host.editor ()); },
           { "darkroom" },
           std::move (keys),
           place,
           position,
           [] (const action_call &c)
             { return c.host.editor () && c.host.editor ()->current (); },
           {},
           std::move (icon) };
}

action_spec
_colors (const char *name, const char *label, const color_panel &panel)
{
  return { name,
           label,
           [&panel] (const action_call &c)
             { c.host.editor ()->panels ()->focus (panel); },
           { "darkroom" },
           {},
           {},
           0,
           [] (const action_call &c)
             { return c.host.editor () && c.host.editor ()->panels (); } };
}

// other specifications are not readable before main, so these come at start
std::shared_ptr<void>
_operations (desk &d)
{
  auto list = std::make_shared<std::vector<action_list::handle>> ();
  for (const auto *spec : operations ())
    list->push_back (d.actions ().add (
        { std::string ("add/") + spec->name,
          spec->label,
          [name = spec->name] (const action_call &c)
            {
              if (!c.host.editor ()->add_operation (name))
                c.host.report (_ ("operation unavailable at this stage"),
                               severity::warning);
            },
          { "darkroom" } }));
  return list;
}
}

namespace parts
{
extern const part darkroom{
  .views = { { "darkroom",
               N_ ("darkroom"),
               10,
               _build,
               { { GDK_KEY_d } },
               false,
               "darkroom/overview/" } },
  .actions
  = { _edit ("undo", N_ ("undo"), { { GDK_KEY_z, GDK_CONTROL_MASK } }, 50,
             [] (dt::darkroom &r) { r.history (false); }),
      _edit (
          "redo", N_ ("redo"),
          { { GDK_KEY_z, GdkModifierType (GDK_CONTROL_MASK | GDK_SHIFT_MASK) },
            { GDK_KEY_y, GDK_CONTROL_MASK } },
          51, [] (dt::darkroom &r) { r.history (true); }),
      _edit ("add_exposure", N_ ("add exposure"), {}, 60,
             [] (dt::darkroom &r) { r.add_exposure (); }),
      _edit ("fit", N_ ("fit"), {}, 70,
             [] (dt::darkroom &r)
               {
                 if (auto *canvas = r.canvas ())
                   fit_canvas (canvas);
               }),
      { "save",
        N_ ("save now"),
        [] (const action_call &c) { (void)c.host.editor ()->save (); },
        { "darkroom" },
        { { GDK_KEY_s, GDK_CONTROL_MASK } } },
      { "lighttable",
        N_ ("back to lighttable"),
        [] (const action_call &c) { c.host.show ("lighttable"); },
        { "darkroom", "map" },
        { { GDK_KEY_Escape } } },
      { "next",
        N_ ("next photograph"),
        [] (const action_call &c) { c.host.table ()->step (1); },
        { "darkroom" },
        { { GDK_KEY_Page_Down }, { GDK_KEY_space } },
        {},
        0,
        [] (const action_call &c) { return c.host.table () != nullptr; } },
      { "previous",
        N_ ("previous photograph"),
        [] (const action_call &c) { c.host.table ()->step (-1); },
        { "darkroom" },
        { { GDK_KEY_Page_Up }, { GDK_KEY_BackSpace } },
        {},
        0,
        [] (const action_call &c) { return c.host.table () != nullptr; } } }
};
extern const part operations{ .start = _operations };
extern const part colors{
  .actions
  = { _colors ("input_colors", N_ ("input color profile"), input_colors),
      _colors ("output_colors", N_ ("output color profile"), output_colors) }
};
}

namespace parts
{
extern const part proof{
  .actions = { _edit (
      "proof", N_ ("soft proof"), { { GDK_KEY_s, GDK_ALT_MASK } }, 71,
      [] (dt::darkroom &r) { r.soft_proof (); }, action_place::footer_end,
      [] (const paint_context &ctx)
        {
          auto *cr = ctx.cr;
          cairo_move_to (cr, .3, 1);
          cairo_curve_to (cr, .14, .91, .03, .12, .18, 0);
          cairo_curve_to (cr, .32, -.08, .69, .37, .97, .68);
          cairo_close_path (cr);
          cairo_move_to (cr, .28, .93);
          cairo_line_to (cr, .37, .25);
          cairo_line_to (cr, .82, .58);
          cairo_set_fill_rule (cr, CAIRO_FILL_RULE_EVEN_ODD);
          cairo_fill (cr);
        }) }
};
extern const part scopes{
  .panels
  = { { .name = "scopes",
        .label = N_ ("scopes"),
        .views = { "darkroom" },
        .side = panel_side::right,
        .position = 0,
        .build
        = [] (desk &d) { return panel_instance{ d.editor ()->scopes () }; },
        .heading = false,
        .slot = panel_slot::start,
        .help = "module-reference/utility-modules/shared/scopes/" } }
};
extern const part modules{
  .panels
  = { _page (panel_page::modules, N_ ("modules"), panel_side::right, 20, true,
             "darkroom/organization/manage-module-layouts/") }
};
extern const part quick{
  .panels = { _page (panel_page::quick, N_ ("quick access"), panel_side::right,
                     10, false, "darkroom/organization/quick-access-panel/") }
};
extern const part history{
  .panels
  = { _page (panel_page::history, N_ ("history"), panel_side::left, 10, false,
             "module-reference/utility-modules/darkroom/history-stack/") }
};
extern const part masks{
  .panels
  = { _page (panel_page::masks, N_ ("masks"), panel_side::left, 20, false,
             "module-reference/utility-modules/darkroom/mask-manager/") }
};
}
}
