/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/CAMERA/device.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/camera.hpp"

using namespace dt;
using namespace dt::cases;
using namespace std::chrono_literals;

int
main ()
{
  profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.shoot", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  auto source = std::make_shared<camera::test::state> ();
  auto provider = camera::test::simulated (source);
  std::atomic<int> attempts = 0;
  provider.detect = [&] (std::stop_token)
    {
      if (!attempts++)
        return std::vector<camera::address>{};
      return std::vector{ camera::test::where };
    };
  const auto devices = handoff_part ({}, provider);
  const auto all = desktop_parts ();
  std::vector<const part *> parts (all.begin (), all.end ());
  std::ranges::replace (parts, &dt::parts::handoff, &devices);
  settings_store config (paths.config / "darktable" / "desktop-gtk4.ini");
  config.override ("ui/welcomed=1");
  config.override ("backup/days=0");
  {
    desk d (app, { paths.database, config, parts });
    auto *window = GTK_WIDGET (d.window ());
    wait ([&] { return !d.busy (); });
    check (!attempts && !source->opened);
    const auto tether = d.actions ().match ({ GDK_KEY_t }, d.view ());
    check (tether && tether->name == "view/tethering"
           && !d.show ("tethering"));
    check (d.view () == "lighttable" && !attempts);
    check (d.panels ().reveal ("import"));
    auto ready = [&] (const char *name)
      {
        auto *w = button (window, name);
        return w && gtk_widget_is_sensitive (w);
      };
    auto press = [&] (const char *name)
      {
        wait ([&] { return ready (name); });
        click (window, name);
      };
    press ("detect cameras");
    wait ([&] { return attempts == 1 && posted (d, "no camera detected"); });
    check (!source->opened && !d.show ("tethering"));
    press ("detect cameras");
    press ("mount camera");
    press ("tethered shoot");
    wait ([&] { return d.view () == "tethering" && ready ("capture"); });
    check (source->opened == 1 && attempts == 2);
    auto *capture = button (window, "capture");
    g_object_ref (capture);
    source->block_file = true;
    click (window, "capture");
    wait ([&] { return source->clicks == 1; });
    check (source->entered.try_acquire_for (1s));
    check (!gtk_widget_get_sensitive (capture));
    check (d.show ("lighttable"));
    g_signal_emit_by_name (capture, "clicked");
    g_object_unref (capture);
    check (d.panels ().reveal ("import"));
    press ("unmount camera");
    press ("mount camera");
    wait ([&] { return source->opened == 2 && ready ("tethered shoot"); });
    source->proceed.release ();
    wait ([&] { return d.browse ().size () == 1 && source->closed == 1; });
    check (source->clicks == 1 && source->downloaded == 1);
    check (d.show ("tethering"));
    source->stall = true;
    press ("live view");
    wait ([&] { return source->frames == 1; });
    check (source->entered.try_acquire_for (1s));
    check (d.show ("lighttable"));
    source->proceed.release ();
    wait ([&] { return !source->finder; });
    check (source->frames == 1);
    check (d.show ("tethering"));
    source->lose_receipt = true;
    press ("capture");
    wait ([&] { return source->closed == 2 && !d.busy (); });
    check (source->clicks == 2
           && unresolved_handoffs (d.store ()).size () == 1);
    check (d.show ("lighttable") && !d.show ("tethering"));
  }
  {
    desk d (app, { paths.database, config, parts });
    wait ([&] { return !d.busy (); });
    check (posted (d, "camera/Simulated")
           && posted (d, "delivery outcome unknown"));
    check (d.browse ().size () == 1 && attempts == 2 && source->opened == 2
           && source->clicks == 2);
  }
}
