/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/settings.h"
#include "ops/demosaic/settings.h"
#include "ops/highlights/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
using enum shortcut_effect;
using inputs::kind;
using inputs::phase;
constexpr inputs::control key{ kind::key, GDK_KEY_F8 };
constexpr inputs::control axis{ kind::axis, 1 };

bool
_press (desk &d, const shortcut_target &target)
{
  shortcuts::store (d, { { key, target } });
  auto ctl = shortcuts::service (d);
  return ctl->dispatch ({ key, phase::press })
         && ctl->dispatch ({ key, phase::release });
}

void
_method (desk &d, shortcut_effect effect, reconstruction expected,
         unsigned position, double speed = 1,
         std::source_location site = std::source_location::current ())
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  const auto &item = step<demosaic_settings> (*editor.current ());
  auto *widget = GTK_DROP_DOWN (room.panels ()->control (item.id));
  check (_press (d, { "method", "demosaic", effect, 0, speed }), site);
  check (step<demosaic_settings> (*editor.current ())
                     .params.as<demosaic_settings> ()
                     .method
                 == expected
             && gtk_drop_down_get_selected (widget) == position
             && !editor.dragging (),
         site);
}

void
_bayer (desk &d)
{
  using enum reconstruction;
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  auto &panels = *room.panels ();
  const auto id = step<demosaic_settings> (*editor.current ()).id;
  auto *method = panels.control (id);
  const auto selected = [&]
    { return editor.control (id)->params.as<demosaic_settings> ().method; };
  check (!panels.expanded (id) && gtk_widget_grab_focus (room.canvas ()));
  gtk_drop_down_set_selected (GTK_DROP_DOWN (method), 6);
  check (selected () == amaze_dual);
  const auto before = editor.current ();
  const auto focus = panels.focused ();
  shortcuts::store (d, { { key, { "method", "demosaic", up } } });
  send ("windowfocus --sync key F8");
  wait ([&] { return selected () == monochrome && !editor.dragging (); });
  check (gtk_drop_down_get_selected (GTK_DROP_DOWN (method)) == 7
         && !panels.expanded (id) && panels.focused () == focus
         && !panels.available ("cacorrect")
         && !panels.available ("highlights"));
  _method (d, down, amaze_dual, 6);
  check (d.run ("undo") && selected () == monochrome);
  check (d.run ("undo") && editor.current () == before);

  check (panels.field (id, "method") == method);
  const auto binding
      = shortcuts::pointed (d, gtk_widget_get_first_child (method));
  check (binding
         == shortcut_target{ "method", "demosaic", shortcut_effect::edit });
  auto *dual = panels.field (id, "dual_threshold");
  check (dual
         && shortcuts::pointed (d, bauhaus::track (dual))
                == shortcut_target{ "dual_threshold", "demosaic",
                                    shortcut_effect::edit });
  check (_press (d, { "dual_threshold", "demosaic", up }));
  check (editor.control (id)->params.get ("dual_threshold") > .2f);
  check (d.run ("undo") && editor.current () == before);

  _method (d, set, amaze_dual, 6, int (vng));
  check (editor.current () == before);
  _method (d, top, photosites, 8);
  const auto last = editor.current ();
  _method (d, up, photosites, 8);
  check (editor.current () == last);
  _method (d, bottom, ppg, 0);
  _method (d, reset, rcd, 3);
  const auto base = editor.current ();
  check (!_press (d, { "dual_threshold", "demosaic", up })
         && !_press (d, { "order", "lowpass", up })
         && editor.current () == base);
  shortcuts::store (d, { { axis, *binding } });
  auto ctl = shortcuts::service (d);
  check (ctl->dispatch ({ axis, phase::move, 3 })
         && selected () == amaze_dual);
  check (ctl->dispatch ({ axis, phase::move, 1 })
         && selected () == monochrome);
  check (ctl->dispatch ({ axis, phase::move, -1 })
         && selected () == amaze_dual);
  check (editor.accepted () == base
         && ctl->dispatch ({ axis, phase::release }));
  check (d.run ("undo") && editor.current () == base);
  _method (d, top, photosites, 8);
  shortcuts::store (d, { { axis, *binding } });
  check (ctl->dispatch ({ axis, phase::move, 1 })
         && ctl->dispatch ({ axis, phase::release }));
  check (!panels.expanded (id) && selected () == photosites);
  _method (d, reset, rcd, 3);

  shortcuts::store (d, {});
  auto *host = GTK_WIDGET (d.window ());
  const int scale = gtk_widget_get_scale_factor (host);
  send (std::format ("windowsize %1 {} {}", 1240 * scale, 930 * scale));
  wait ([&] { return gtk_widget_get_height (host) >= 900; });
  check (panels.focus (id) && gtk_widget_grab_focus (method));
  gtk_test_widget_wait_for_draw (method);
  float x, y;
  wait (
      [&]
        {
          graphene_rect_t box;
          check (gtk_widget_compute_bounds (method, host, &box));
          x = box.origin.x + box.size.width / 2;
          y = box.origin.y + box.size.height / 2;
          auto *hit = gtk_widget_pick (host, x, y, GTK_PICK_DEFAULT);
          return hit
                 && (hit == method || gtk_widget_is_ancestor (hit, method));
        });
  check (d.run ("shortcut/mapping"));
  send (std::format ("mousemove --window %1 {} {} key F8", int (x * scale),
                     int (y * scale)));
  wait (
      [&]
        {
          return d.actions ().lookup (key, "darkroom")
                 == shortcut{ key, *binding };
        });
  send ("key Escape");
  wait ([&] { return !ctl->mapping (); });
  check (panels.toggle ("demosaic", id) && !panels.expanded (id));
  check (gtk_widget_grab_focus (room.canvas ()));
  send ("mousemove 3 3 key F8");
  const auto popup = [&]
    {
      return find (
          method, [] (GtkWidget *w)
            { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
    };
  wait (popup);
  check (panels.focused () == id && selected () == rcd);
  send ("key Escape");
  wait ([&] { return !popup (); });
}

void
_dormant (desk &d)
{
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const shortcut_target menu{ "iterations", "cacorrect",
                              shortcut_effect::edit };
  const auto before = editor.current ();
  check (!shortcuts::resolve (d, menu));
  const auto focus = panels.focused ();
  check (_press (d, { "iterations", "cacorrect", reset }));
  check (editor.current () == before && panels.focused () == focus);
  check (_press (d, menu));
  auto id = present (panels.focused ());
  auto *chooser = panels.field (id, menu.name);
  const auto opened = [&]
    {
      return find (
          chooser, [] (GtkWidget *w)
            { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
    };
  wait (opened);
  check (editor.current () == before && _press (d, menu) && opened ());
  check (_press (d, { "iterations", "cacorrect", up }));
  check (opened ()
         && gtk_drop_down_get_selected (GTK_DROP_DOWN (chooser)) == 2);
  send ("key Escape");
  wait ([&] { return !opened (); });
  check (editor.control (id)->params.as<ops::cacorrect_settings> ().iterations
         == ops::cacorrect_settings::passes::three);
  auto *check_button = panels.field (id, "avoidshift");
  const auto checkbox = shortcuts::pointed (d, check_button);
  check (checkbox == shortcut_target{ "avoidshift", "cacorrect", toggle });
  check (_press (d, *checkbox)
         && gtk_check_button_get_active (GTK_CHECK_BUTTON (check_button)));
  check (d.run ("undo")
         && !editor.control (id)->params.get<bool> ("avoidshift"));
  check (d.run ("undo") && editor.current () == before);
  check (_press (d, { "threshold", "hotpixels", up }));
  const auto pixels
      = present (shortcuts::resolve (d, { "threshold", "hotpixels" }));
  check (editor.control (pixels)->enabled
         && editor.control (pixels)->params.get ("threshold") > .05f);
  check (d.run ("undo") && editor.current () == before);
}

void
_manual (desk &d)
{
  auto &panels = *d.editor ()->panels ();
  const auto &editor = d.editor ()->current ()->document.editor;
  const auto before = editor.current ();
  const auto id = present (panels.prepare ("ashift"));
  auto *lens = panels.field (id, "mode");
  check (lens && !gtk_widget_get_root (lens));
  check (!_press (d, { "f_length", "ashift", up }));
  check (_press (d, { "mode", "ashift", up }));
  check (gtk_drop_down_get_selected (GTK_DROP_DOWN (lens)) == 1
         && !gtk_widget_get_root (lens));
  check (_press (d, { "mode", "ashift", shortcut_effect::edit }));
  const auto popup = [&]
    {
      return find (
          lens, [] (GtkWidget *w)
            { return GTK_IS_POPOVER (w) && gtk_widget_get_mapped (w); });
    };
  wait (popup);
  send ("key Escape");
  wait ([&] { return !popup (); });
  check (d.run ("undo") && editor.current () == before);
}

void
_xtrans (desk &d)
{
  using enum reconstruction;
  _method (d, bottom, vng, 0);
  _method (d, up, markesteijn_dual, 4, 4);
  _method (d, up, monochrome, 5);
  _method (d, reset, markesteijn, 1);
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  auto &panels = *room.panels ();
  const auto id = step<ops::highlights_settings> (*editor.current ()).id;
  auto *widget = panels.field (id, "mode");
  check (shortcuts::pointed (d, widget)
         == shortcut_target{ "mode", "highlights", shortcut_effect::edit });
  auto *eye = gtk_widget_get_last_child (panels.field (id, "clip"));
  const auto target = shortcuts::pointed (d, eye);
  check (GTK_IS_TOGGLE_BUTTON (eye) && (!target || target->name != "clip"));
  using enum ops::highlight_method;
  const auto method = [&]
    {
      return editor.control (id)->params.as<ops::highlights_settings> ().mode;
    };
  check (method () == opposed && _press (d, { "mode", "highlights", up })
         && method () == lch);
  check (_press (d, { "mode", "highlights", top }) && method () == segments);
  check (_press (d, { "mode", "highlights", reset }) && method () == opposed);
  auto p = editor.control (id)->params.as<ops::highlights_settings> ();
  p.mode = laplacian;
  check (
      room.current ()->actions.send (editor.id (), replace_settings{ id, p })
      == action_result::changed);
  check (gtk_drop_down_get_selected (GTK_DROP_DOWN (widget)) == 0
         && method () == laplacian);
  const auto before = editor.current ();
  check (_press (d, { "mode", "highlights", bottom })
         && editor.current () == before);
  check (_press (d, { "mode", "highlights", set, 0, int (inpaint) })
         && editor.current () == before);
  check (_press (d, { "mode", "highlights", up }) && method () == lch);
  check (d.run ("undo") && editor.current () == before);
  p.mode = inpaint;
  check (
      room.current ()->actions.send (editor.id (), replace_settings{ id, p })
      == action_result::changed);
  const auto legacy = editor.current ();
  auto old = gtk::hold (panels.field (id, "mode"));
  shortcuts::store (
      d, { { axis, { "mode", "highlights", shortcut_effect::edit } } });
  auto ctl = shortcuts::service (d);
  check (ctl->dispatch ({ axis, phase::move, -1 }) && method () == segments);
  check (old.get () != panels.field (id, "mode")
         && !shortcuts::pointed (d, old.get ()));
  check (ctl->dispatch ({ axis, phase::move, 1 }) && method () == segments);
  check (ctl->dispatch ({ axis, phase::release }) && d.run ("undo")
         && editor.current () == legacy);
}

void
_instances (desk &d)
{
  auto &room = *d.editor ();
  auto &editor = room.current ()->document.editor;
  auto &panels = *room.panels ();
  check (room.add_operation ("cacorrectrgb")
         && room.add_operation ("cacorrectrgb"));
  shortcut_target guide{ "guide_channel", "cacorrectrgb",
                         shortcut_effect::edit };
  const auto first = present (
      shortcuts::resolve (d, { "guide_channel", "cacorrectrgb", up, 1 }));
  const auto last = present (
      shortcuts::resolve (d, { "guide_channel", "cacorrectrgb", up, -1 }));
  check (first != last && panels.focus (last));
  d.settings ().set_text ("accel", "assign_instance", "1");
  const auto target = shortcuts::pointed (d, panels.field (first, guide.name));
  guide.instance = 1;
  check (target == guide);
  shortcuts::store (d, { { axis, *target } });
  auto ctl = shortcuts::service (d);
  const auto value = [&] (instance_id id)
    { return editor.control (id)->params.get<std::int32_t> (guide.name); };
  const auto before = editor.current ();
  check (panels.focus (first) && ctl->dispatch ({ axis, phase::move, -1 })
         && value (first) == 0);
  check (panels.focus (last) && ctl->dispatch ({ axis, phase::move, 2 })
         && value (first) == 2);
  check (value (last) == 1 && ctl->dispatch ({ axis, phase::release }));
  check (d.run ("undo") && editor.current () == before);
  check (ctl->dispatch ({ axis, phase::move, 1 }) && value (first) == 2);
  ctl->unplug (kind::pad, 0);
  check (!editor.dragging () && editor.current () == before);
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_set_application_name ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.choices", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  write_mosaic (paths.output / "bayer.dng", false);
  write_mosaic (paths.output / "xtrans.dng", true);
  write_sensor (paths.output / "mono.dng", { input_kind::monochrome });
  const auto versions = import_photos (
      d.store (), d.events (),
      std::array{ prepare_import (paths.output / "bayer.dng"),
                  prepare_import (paths.output / "xtrans.dng"),
                  prepare_import (paths.output / "mono.dng") });
  wait ([&] { return !d.busy () && d.browse ().size () == 3; });
  const auto open = [&] (int i)
    {
      check (d.open (versions[i]));
      wait ([&]
              { return d.editor () && d.editor ()->current () && !d.busy (); },
            20);
      check (d.editor ()->current ()->document.version ().id == versions[i]);
    };
  open (0);
  _bayer (d);
  _dormant (d);
  _manual (d);
  _instances (d);
  open (2);
  auto &editor = d.editor ()->current ()->document.editor;
  const auto before = editor.current ();
  _method (d, up, reconstruction::monochrome, 0);
  _method (d, bottom, reconstruction::monochrome, 0);
  _method (d, reset, reconstruction::monochrome, 0);
  check (editor.current () == before);
  open (1);
  _xtrans (d);
  const auto image = d.editor ()->current ();
  const auto saved = image->document.editor.accepted ();
  shortcuts::store (d, { { axis, { "method", "demosaic", up } } });
  check (shortcuts::service (d)->dispatch ({ axis, phase::move, 1 }));
  check (image->document.editor.current () != saved);
  d.close ();
  wait ([&] { return !d.window (); });
  check (!image->document.editor.dragging ()
         && image->document.editor.current () == saved);
  const auto reopened = document_session::open (d.store (), versions[1]);
  check (*reopened.editor.current () == *saved);
}
