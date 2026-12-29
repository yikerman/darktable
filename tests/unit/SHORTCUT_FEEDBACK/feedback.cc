/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/cacorrect/settings.h"
#include "ops/rawprepare/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"

#include <cmath>
#include <format>

using namespace dt;
using namespace dt::cases;
using namespace dt::ops;
using inputs::kind;
using inputs::phase;

namespace
{
void
_dismiss (desk &d, GtkWidget *notice, int button)
{
  gtk_test_widget_wait_for_draw (notice);
  auto *parent = gtk_widget_get_parent (notice);
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (notice, parent, &bounds));
  // fractional CSS padding rounds to a logical pixel
  check (std::abs (bounds.origin.y) <= .5
         && std::abs (bounds.origin.x + bounds.size.width * .5
                      - gtk_widget_get_width (parent) * .5)
                <= 1);
  check (
      gtk_widget_compute_bounds (notice, GTK_WIDGET (d.window ()), &bounds));
  const auto scale = gtk_widget_get_scale_factor (notice);
  send (std::format ("windowfocus --sync mousemove --window %1 {} {} click {}",
                     int ((bounds.origin.x + bounds.size.width * .5) * scale),
                     int ((bounds.origin.y + bounds.size.height * .5) * scale),
                     button));
  wait ([&] { return !gtk_widget_get_mapped (notice); }, .5);
}
}

int
main ()
{
  profile paths;
  g_set_prgname ("darktable");
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.feedback", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  desktop d (app, paths.database);
  const auto path = paths.output / "bayer.dng";
  write_sensor (path, { input_kind::bayer });
  const auto photo = prepare_import (path);
  const auto id
      = import_photos (d.store (), d.events (), { &photo, 1 }).front ();
  wait ([&] { return !d.busy () && d.browse ().size () == 1; });
  check (d.open (id));
  wait ([&] { return d.editor () && d.editor ()->current () && !d.busy (); });
  auto &room = *d.editor ();
  auto &panels = *room.panels ();
  auto &editor = room.current ()->document.editor;
  const auto raw = present (panels.prepare ("rawprepare"));
  const auto ca = present (panels.prepare ("cacorrect"));
  const auto black = [&]
    {
      const auto p
          = present (editor.control (raw)).params.as<rawprepare_settings> ();
      return p.levels ? p.levels->black[0] : 256.f;
    };
  const auto avoid = [&]
    {
      return present (editor.control (ca))
          .params.as<cacorrect_settings> ()
          .avoidshift;
    };
  using effect = shortcut_effect;
  constexpr inputs::control up{ kind::key, GDK_KEY_F2 },
      toggle{ kind::key, GDK_KEY_F6 }, inactive{ kind::key, GDK_KEY_F8 },
      menu{ kind::key, GDK_KEY_F9 }, ev{ kind::key, GDK_KEY_F10 };
  shortcuts::store (
      d, { { up, { "black/0", "rawprepare", effect::up } },
           { toggle, { "avoidshift", "cacorrect", effect::toggle } },
           { inactive, { "gain/fourth", "rawprepare", effect::up } },
           { menu, { "iterations", "cacorrect", effect::up } },
           { ev, { "ev", "exposure", effect::up, -1 } } });
  auto ctl = shortcuts::service (d);
  const auto press = [&] (inputs::control key)
    {
      check (ctl->dispatch ({ key, phase::press })
             && ctl->dispatch ({ key, phase::release })
             && !editor.dragging ());
    };
  check (panels.focus (raw) && gtk_widget_grab_focus (room.canvas ()));
  auto &log = d.messages ();
  log.set_condition ("catalog", { "catalog is locked" });
  d.report ("cannot save", severity::warning);
  const auto count = log.history ().size ();
  const auto intact = [&]
    {
      check (log.history ().size () == count
             && log.history ().back ().text == "cannot save"
             && log.conditions ().contains ("catalog"));
      for (const char *text : { "catalog is locked", "cannot save" })
        check (find (GTK_WIDGET (d.window ()),
                     [text] (GtkWidget *w)
                       {
                         return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                                && !g_strcmp0 (
                                    text, gtk_label_get_text (GTK_LABEL (w)));
                       }));
    };
  send ("windowfocus --sync key F2");
  wait ([&] { return black () == 257 && !editor.dragging (); });
  intact ();
  auto *notice
      = shortcut_feedback (d, "raw black/white point / black level 0 : 257");
  check (notice && gtk_widget_has_focus (room.canvas ()));
  run_for (.85);
  press (up);
  check (black () == 258);
  check (panels.focus (ca));
  run_for (.85);
  check (shortcut_feedback (d, "black level 0 : 258") == notice);
  run_for (.45);
  check (gtk_widget_get_mapped (notice));
  wait ([&] { return !gtk_widget_get_mapped (notice); }, .7);
  intact ();

  check (gtk_widget_grab_focus (room.canvas ()));
  press (toggle);
  check (avoid () && !gtk_widget_get_mapped (notice));
  check (panels.toggle ("cacorrect", ca) && !panels.expanded (ca));
  press (toggle);
  check (!avoid ()
         && shortcut_feedback (
             d, "raw chromatic aberrations / avoid colorshift : off"));
  _dismiss (d, notice, 1);
  intact ();
  const auto edited = editor.current ();
  check (!ctl->dispatch ({ inactive, phase::press })
         && editor.current () == edited);
  check (shortcut_feedback (d, "fourth channel gain : not active"));
  _dismiss (d, notice, 3);
  press (menu);
  check (
      present (editor.control (ca)).params.as<cacorrect_settings> ().iterations
          == cacorrect_settings::passes::three
      && shortcut_feedback (d, "iterations : \nthree times"));
  press (ev);
  check (shortcut_feedback (
      d, "exposure \u2022 scene-referred default / exposure : "));
  const auto exposure = present (panels.prepare ("exposure"));
  const auto before = editor.current ();
  const auto unnamed = checked (rename_instance (*before, exposure, ""));
  check (room.current ()->actions.send (editor.id (),
                                        apply_revision{ before, unnamed })
         == action_result::changed);
  press (ev);
  check (std::string_view (gtk_label_get_text (GTK_LABEL (notice)))
             .starts_with ("exposure : "));
  check (room.add_operation ("exposure"));
  press (ev);
  check (shortcut_feedback (d, "exposure \u2022 1 / exposure : "));
  _dismiss (d, notice, 2);
  intact ();

  press (up);
  check (black () == 259 && shortcut_feedback (d, "black level 0 : 259"));
  gtk::weak<GtkWidget> pending (notice);
  d.close ();
  wait ([&] { return !d.window () && !pending; });
}
