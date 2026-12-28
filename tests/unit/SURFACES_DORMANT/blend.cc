/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/demosaic/settings.h"
#include "ops/profile_gamma/settings.h"
#include "ops/rawprepare/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"

#include <cmath>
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

static std::string
_move (darkroom &room, double x)
{
  auto *canvas = room.canvas ();
  const auto p = canvas_mapping (canvas)->forward ({ x, 1 });
  const graphene_point_t pos{ float (p.x), float (p.y) };
  graphene_point_t point;
  check (gtk_widget_compute_point (canvas, GTK_WIDGET (room.window ()), &pos,
                                   &point));
  const auto scale = gtk_widget_get_scale_factor (canvas);
  return std::format ("mousemove --window %1 {} {} ", int (point.x * scale),
                      int (point.y * scale));
}

static constexpr auto gray = "pick middle gray luma";

static void
_pick (desktop &d)
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto root = editor.current ();
  _search (d, "colorize");
  _press (room, "pick color from image");
  wait ([&] { return !room.busy () && canvas_mapping (room.canvas ()); });
  send ("windowfocus --sync " + _move (room, 1) + "click 1");
  wait ([&] { return !room.busy () && editor.current () != root; });
  const auto &tint = editor.current ()->stack.front ();
  check (tint.enabled && tint.params.name == "colorize"
         && std::abs (tint.params.get ("hue") - 1. / 3) < 1e-5
         && std::abs (tint.params.get ("saturation") - 1) < 1e-5);
  check (d.run ("undo") && editor.current () == root);

  check (room.add_operation (exposure_settings{ -1 }));
  const auto darker = editor.current ();
  _search (d, "unbreak input profile");
  const auto shown = [&] (double scale)
    {
      return !room.busy ()
             && room.view ()->accepted ()->request->options.grid.scale
                    == scale;
    };
  set_magnification (room.canvas (), { zoom_mode::fixed, .5 });
  wait ([&] { return shown (.5); });
  auto held = gtk::hold (_control (room, gray));
  _press (room, gray);
  wait ([&] { return !room.busy (); });
  const auto measured = editor.current ();
  check (measured->stack.size () == 2);
  const auto &transfer = measured->stack.back ();
  // green has the largest mean in [0,4) x [0,2) of the native chart
  check (transfer.enabled && transfer.params.name == "profile_gamma"
         && std::abs (transfer.params.get ("grey_point") - 100 * 4.25 / 8 / 2)
                < 1e-5);
  fit_canvas (room.canvas ());
  wait ([&] { return shown (1); });
  send (_move (room, 1) + "click 1");
  wait ([&] { return !room.busy () && editor.current () != measured; });
  const auto &again = editor.current ()->stack.back ();
  check (again.id == transfer.id
         && std::abs (again.params.get ("grey_point") - 50) < 1e-5);
  check (d.run ("undo") && editor.current () == measured);
  check (d.run ("undo") && editor.current () == darker);
  check (!(gtk_widget_get_state_flags (held.get ()) & GTK_STATE_FLAG_CHECKED));
  g_signal_emit_by_name (held.get (), "clicked");
  wait ([&] { return !room.busy (); });
  check (editor.current () == darker && d.run ("redo")
         && editor.current () == measured);
  check (room.save ());
  wait ([&] { return !room.busy (); });
  const auto version = room.current ()->document.version ().id;
  check (*document_session::open (d.store (), version).editor.current ()
         == *measured);
  check (d.run ("undo") && d.run ("undo") && editor.current () == root);
}

static photo_import
_camera (const std::filesystem::path &path)
{
  write_sensor (path, { input_kind::bayer, 32, true },
                [] (int x, int y)
                  {
                    const auto channel
                        = ((x - sensor_left) & 1) + ((y - sensor_top) & 1);
                    return std::array{ .375f, .125f, .25f }[channel];
                  });
  auto photo = prepare_import (path);
  auto initial = *photo.defaults;
  initial.working = DT_COLORSPACE_LIN_REC709;
  initial.stack
      = { { instance_id{ 1 },
            rawprepare_settings{ std::array{ 1.f, 1.f, 1.f, 1.f } } },
          { instance_id{ 2 }, demosaic_settings{} } };
  photo.defaults = valid (initial);
  return photo;
}

static void
_pick_camera (desktop &d)
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto root = editor.current ();
  _search (d, "unbreak input profile");
  _press (room, gray);
  wait ([&] { return !room.busy (); });
  const auto first = editor.current ();
  const auto &transfer = step<ops::profile_gamma_settings> (*first);
  check (transfer.enabled
         && std::abs (transfer.params.get ("grey_point") - 37.5) < 1e-5);
  check (room.key (GDK_KEY_Escape, {}));
  _press (room, gray);
  wait ([&] { return !room.busy (); });
  check (editor.current () == first && d.run ("undo")
         && editor.current () == root);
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
  for (const auto cancel : { true, false })
    {
      send ("windowfocus --sync " + _move (room, .5) + "mousedown 1");
      send (_move (room, 1.6));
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
  auto chart = prepare_import (a);
  auto initial = *chart.defaults;
  initial.working = DT_COLORSPACE_LIN_REC709;
  chart.defaults = valid (initial);
  const auto photos
      = import_photos (d.store (), d.events (),
                       std::array{ chart, prepare_import (b),
                                   _camera (paths.output / "raw.dng") });
  wait ([&] { return !d.busy () && d.browse ().size () == 3; });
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
  _pick (d);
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
  open (photos[1]);
  auto &next = room.current ()->document.editor;
  g_signal_emit_by_name (held.get (), "clicked");
  render_options clean{};
  adjust_view (room.canvas (), clean);
  check (!clean.show_mask && !clean.plane && next.untouched ()
         && editor.current () == activated);
  _search (d, "color contrast");
  _draw (room);
  _compare (room);
  open (photos.back ());
  _pick_camera (d);
  d.close ();
  wait ([&] { return !d.window (); });
}
