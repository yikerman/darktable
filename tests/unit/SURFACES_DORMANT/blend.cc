/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <format>

using namespace dt;
using namespace dt::cases;

static GtkWidget *
_control (darkroom &room, const char *tip)
{
  return find (room.page (panel_page::modules),
               [tip] (GtkWidget *w)
                 {
                   return GTK_IS_BUTTON (w) && gtk_widget_get_mapped (w)
                          && !g_strcmp0 (gtk_widget_get_tooltip_text (w), tip);
                 });
}

static void
_press (darkroom &room, const char *tip,
        std::source_location site = std::source_location::current ())
{
  auto *w = _control (room, tip);
  check (w && gtk_widget_is_sensitive (w), site);
  g_signal_emit_by_name (w, "clicked");
}

static void
_search (desktop &d, const char *term)
{
  auto *bar = d.panels ().widget ("modulegroups");
  auto *entry = GTK_EDITABLE (
      find (bar, [] (GtkWidget *w) { return GTK_IS_SEARCH_ENTRY (w); }));
  check (entry);
  gtk_editable_set_text (entry, term);
  g_signal_emit_by_name (entry, "activate");
  wait ([&] { return _control (*d.editor (), "blending and masks"); });
}

static void
_draw (darkroom &room)
{
  auto &editor = room.current ()->document.editor;
  auto *canvas = room.canvas ();
  const auto root = editor.current ();
  _press (room, "blending and masks");
  wait (
      [&]
        { return _control (room, "add circle") && canvas_mapping (canvas); });
  _press (room, "add circle");
  gtk_test_widget_wait_for_draw (canvas);
  check (editor.current () == root);
  const auto move = [&] (double x)
    {
      const auto p = canvas_mapping (canvas)->forward ({ x, 1 });
      const graphene_point_t pos{ float (p.x), float (p.y) };
      graphene_point_t point;
      check (gtk_widget_compute_point (canvas, GTK_WIDGET (room.window ()),
                                       &pos, &point));
      const auto scale = gtk_widget_get_scale_factor (canvas);
      return std::format ("mousemove --window %1 {} {} ",
                          int (point.x * scale), int (point.y * scale));
    };
  for (const auto cancel : { true, false })
    {
      send ("windowfocus --sync " + move (.5) + "mousedown 1");
      send (move (1.6));
      wait ([&] { return editor.dragging () && editor.current () != root; });
      check (editor.accepted () == root);
      if (cancel)
        {
          send ("key Escape");
          wait ([&] { return !editor.dragging (); });
          check (editor.current () == root && editor.untouched ());
        }
      send ("mouseup 1");
      wait ([&] { return !editor.dragging (); });
    }
  check (editor.revisions ().size () == 2
         && editor.current ()->stack.size () == 1);
  const auto &item = editor.current ()->stack.front ();
  check (item.enabled && item.coverage && item.params.name == "colorcontrast");
  const auto &masks = editor.current ()->masks;
  const auto &group = std::get<mask_group> (masks.at (*item.coverage).value);
  check (group.members.size () == 1
         && std::holds_alternative<ellipse> (
             masks.at (group.members[0].child).value));
}

static constexpr auto compare_mask = "temporarily switch off the mask";

static void
_compare (darkroom &room)
{
  const auto &editor = room.current ()->document.editor;
  const auto root = editor.current ();
  const auto count = editor.revisions ().size ();
  const auto target = root->stack.front ().id;
  const auto shown = [&] (bool secondary = false)
    {
      const auto view = room.view (secondary);
      return view && view->accepted ()
             && view->current (view->accepted ()->id);
    };
  wait (
      [&]
        {
          return shown () && _control (room, compare_mask)
                 && gtk_widget_is_sensitive (_control (room, compare_mask));
        });
  _press (room, compare_mask);
  wait (
      [&]
        {
          return shown ()
                 && room.view ()->accepted ()->request->options.suppress_mask
                        == target;
        });
  room.toggle_second ();
  wait ([&] { return shown (true); });
  check (!room.view (true)->accepted ()->request->options.suppress_mask);
  room.set_proof (
      bind_target ({ DT_COLORSPACE_SRGB, "", DT_INTENT_PERCEPTUAL, 0, 203 }));
  wait (
      [&]
        {
          return shown ()
                 && room.view ()
                        ->accepted ()
                        ->request->options.display->proof.has_value ();
        });
  check (!room.view ()->accepted ()->request->options.suppress_mask);
  room.set_proof ({});
  wait (
      [&]
        {
          return shown ()
                 && room.view ()->accepted ()->request->options.suppress_mask
                        == target;
        });
  room.toggle_second ();
  _press (room, compare_mask);
  wait (
      [&]
        {
          return shown ()
                 && !room.view ()->accepted ()->request->options.suppress_mask;
        });
  _press (room, compare_mask);
  wait (
      [&]
        {
          return shown ()
                 && room.view ()->accepted ()->request->options.suppress_mask
                        == target;
        });
  check (room.panels ()->toggle ("crop", {}));
  wait (
      [&]
        {
          return shown ()
                 && !room.view ()->accepted ()->request->options.suppress_mask;
        });
  check (editor.current () == root && editor.revisions ().size () == count);
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.dormantblend", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto a = paths.output / "a.tif", b = paths.output / "b.tif";
  write_chart (a, 1);
  write_chart (b, 2);
  const auto photos
      = import_photos (d.store (), d.events (),
                       std::array{ prepare_import (a), prepare_import (b) });
  wait ([&] { return !d.busy () && d.browse ().size () == 2; });
  const auto open = [&] (version_id photo)
    {
      check (d.open (photo));
      wait (
          [&]
            {
              return !d.busy () && d.editor ()->current ()
                     && d.editor ()->current ()->document.version ().id
                            == photo;
            });
    };
  open (photos.front ());
  auto &room = *d.editor ();
  auto first = room.current ();
  auto &editor = first->document.editor;
  const auto original = editor.current ();
  _search (d, "color look up table");
  _press (room, "blending and masks");
  wait ([&] { return _control (room, "reverse"); });
  check (editor.untouched () && editor.current () == original);
  _press (room, "reverse");
  const auto after = editor.current ();
  check (after->stack.size () == 1 && after->stack.front ().enabled
         && after->stack.front ().params.name == "colorchecker"
         && after->stack.front ().coverage
         && (after->stack.front ().mode & DEVELOP_BLEND_REVERSE)
         && editor.revisions ().size () == 2);
  check (d.run ("undo") && editor.current () == original);
  check (d.run ("redo") && editor.current () == after);
  check (d.run ("undo") && editor.current () == original);
  _search (d, "color contrast");
  check (!gtk_widget_is_sensitive (_control (room, compare_mask)));
  _press (room, "enable mask");
  const auto enabled = editor.current ();
  check (enabled->stack.size () == 1 && enabled->stack.front ().enabled
         && enabled->stack.front ().coverage
         && editor.revisions ().size () == 2);
  render_options ordinary{};
  adjust_view (room.canvas (), ordinary);
  check (!ordinary.show_mask && !ordinary.channel && !ordinary.plane);
  wait ([&] { return _control (room, "add circle"); });
  check (d.run ("undo") && editor.current () == original);
  _search (d, "color contrast");
  auto held = gtk::hold (_control (room, "enable mask"));
  check (held.get ());
  _press (room, "show mask");
  const auto activated = editor.current ();
  check (activated->stack.size () == 1 && activated->stack.front ().enabled
         && activated->stack.front ().params.name == "colorcontrast"
         && activated->stack.front ().coverage
         && editor.revisions ().size () == 2);
  render_options options{};
  adjust_view (room.canvas (), options);
  check (options.show_mask
         && options.plane == activated->stack.front ().coverage);
  check (d.run ("undo") && editor.current () == original);
  g_signal_emit_by_name (held.get (), "clicked");
  check (editor.current () == original);
  check (d.run ("redo") && editor.current () == activated);
  open (photos.back ());
  auto &next = room.current ()->document.editor;
  g_signal_emit_by_name (held.get (), "clicked");
  render_options clean{};
  adjust_view (room.canvas (), clean);
  check (!clean.show_mask && !clean.plane && next.untouched ()
         && editor.current () == activated);
  _search (d, "color contrast");
  _draw (room);
  _compare (room);
  d.close ();
  wait ([&] { return !d.window (); });
}
