/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/shortcuts.hpp"
#include "ui/libs/camera.hpp"

using namespace dt;
using namespace dt::cases;

namespace
{
constexpr auto toggle = "lib/live_view/toggle live view";
constexpr auto zoom = "lib/live_view/zoom live view";

void
_mount (desk &d)
{
  auto *window = GTK_WIDGET (d.window ());
  check (d.panels ().reveal ("import"));
  for (const auto *name : { "detect cameras", "mount camera" })
    {
      wait (
          [&]
            {
              auto *control = button (window, name);
              return control && gtk_widget_is_sensitive (control);
            });
      click (window, name);
    }
  wait ([&] { return button (window, "tethered shoot"); });
  send ("windowfocus --sync mousemove 0 0 key t");
  wait ([&] { return d.view () == "tethering" && !d.busy (); });
}

bool
_label (desk &d, const char *text)
{
  return find (GTK_WIDGET (d.window ()),
               [text] (GtkWidget *w)
                 {
                   return GTK_IS_LABEL (w) && gtk_widget_get_mapped (w)
                          && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)),
                                         text);
                 });
}

void
_remap (desk &d, guint old, guint next, const char *name)
{
  auto &actions = d.actions ();
  const auto key = actions.lookup ({ inputs::kind::key, old }, d.view ());
  check (key && key->target.name == name);
  shortcuts::store (d, actions.remove (*key));
  shortcuts::store (
      d, actions.assign ({ { inputs::kind::key, next }, key->target }));
}
}

int
main ()
{
  profile paths;
  g_set_application_name ("darktable");
  g_log_set_writer_func (popup_log, nullptr, nullptr);
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.live", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto source = std::make_shared<camera::test::state> ();
  const auto devices = handoff_part ({}, camera::test::simulated (source));
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  const auto config = paths.config / "desktop.ini";
  {
    settings_store settings (config);
    settings.override ("ui/welcomed=1");
    settings.override ("backup/days=0");
    desk d (app, { paths.database, settings, parts });
    wait ([&] { return !d.busy (); });
    check (!d.run (toggle) && !d.run (zoom));
    _mount (d);
    for (const auto *name : { "session", "live_view", "camera" })
      check (!d.panels ().widget (name));
    auto *graph = d.panels ().widget ("camera_scope");
    check (graph && gtk_widget_get_mapped (graph));
    send ("key space");
    run_for (.4);
    check (!source->clicks && !d.busy ());
    send ("keydown h");
    wait (
        [&]
          {
            return _label (d, "toggle live view")
                   && _label (d, "zoom live view");
          });
    send ("keyup h");
    wait ([&] { return !_label (d, "toggle live view"); });
    send ("key ctrl+shift+h");
    wait ([&] { return !gtk_widget_get_mapped (graph); });
    send ("key ctrl+shift+h");
    wait ([&] { return gtk_widget_get_mapped (graph); });
    send ("key w v");
    wait ([&] { return source->finder && source->frames > 0; });
    check (source->zoom == 1);
    send ("key w");
    wait ([&] { return source->zoom == 5 && !d.busy (); });
    send ("key w");
    wait ([&] { return source->zoom == 1 && !d.busy (); });
    send ("key v");
    wait ([&] { return !source->finder && !d.busy (); });
    _remap (d, GDK_KEY_v, GDK_KEY_F7, toggle);
    _remap (d, GDK_KEY_w, GDK_KEY_F8, zoom);
    settings.save ();
  }
  {
    settings_store settings (config);
    settings.override ("ui/welcomed=1");
    settings.override ("backup/days=0");
    desk d (app, { paths.database, settings, parts });
    wait ([&] { return !d.busy (); });
    _mount (d);
    check (d.actions ().first_key (toggle, d.view ())
           == accelerator{ GDK_KEY_F7 });
    check (d.actions ().first_key (zoom, d.view ())
           == accelerator{ GDK_KEY_F8 });
    send ("key v w");
    run_for (.4);
    check (!source->finder && source->zoom == 1);
    send ("key F7");
    wait ([&] { return source->finder && !d.busy (); });
    send ("key F8");
    wait ([&] { return source->zoom == 5 && !d.busy (); });
    source->lost = true;
    wait (
        [&]
          {
            return d.view () == "lighttable" && !source->finder
                   && posted (d, "connection with camera lost");
          });
    check (!d.show ("tethering") && posted (d, "connection with camera lost"));
    check (!button (GTK_WIDGET (d.window ()), "mount camera"));
    source->lost = false;
    _mount (d);
    check (!source->finder && source->opened == 3);
    check (d.panels ().reveal ("camera"));
    auto *window = GTK_WIDGET (d.window ());
    wait ([&] { return button (window, "capture"); });
    check (gtk_widget_grab_focus (button (window, "capture")));
    send ("key space");
    wait ([&] { return source->clicks == 1 && !d.busy (); });
    send ("key space");
    run_for (.4);
    check (source->clicks == 1);
    shortcuts::store (
        d, d.actions ().assign ({ { inputs::kind::key, GDK_KEY_space },
                                  { "lib/camera/capture image(s)" } }));
    send ("key space");
    wait ([&] { return source->clicks == 2 && !d.busy (); });
  }
}
