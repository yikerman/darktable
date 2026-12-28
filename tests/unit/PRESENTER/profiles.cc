/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "tests/unit/DESK/desktop.h"
#include "tests/unit/GTK_NATIVE/screen.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <bit>
#include <fstream>

using namespace dt;
using cases::check, cases::wait;

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.preferences", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));

  const auto atom = builtin_icc (DT_COLORSPACE_SRGB);
  std::unique_ptr<Display, decltype (&XCloseDisplay)> client (
      XOpenDisplay (nullptr), XCloseDisplay);
  auto *x = client.get ();
  XChangeProperty (x, DefaultRootWindow (x),
                   XInternAtom (x, "_ICC_PROFILE", False), XA_CARDINAL, 8,
                   PropModeReplace, atom.bytes ().data (),
                   atom.bytes ().size ());
  XSync (x, False);

  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  const auto id = [&]
    {
      catalog_store store (paths.database);
      edit_events events;
      return import_source (store, events, file);
    }();
  const auto write = [&] (const char *name, const pinned_asset &profile)
    {
      auto path = paths.output / name;
      const auto bytes = profile.bytes ();
      std::ofstream (path, std::ios::binary)
          .write (std::bit_cast<const char *> (bytes.data ()), bytes.size ());
      return path.string ();
    };
  const auto override = builtin_icc (DT_COLORSPACE_DISPLAY_P3);
  const auto valid = write ("monitor.icc", override);
  const auto xyz = write ("xyz.icc", builtin_icc (DT_COLORSPACE_XYZ));
  const auto bad = (paths.output / "bad.icc").string ();
  std::ofstream (bad) << "broken";
  const auto config = paths.config / "settings";
  {
    cases::desktop d (app, paths.database, config);
    wait ([&] { return d.output ().device.profile == atom && !d.busy (); });
    d.open (id);
    wait ([&]
            { return d.editor () && d.editor ()->current () && !d.busy (); });
    auto &room = *d.editor ();
    room.toggle_second ();
    const auto proof = bind_proof (
        { DT_COLORSPACE_SRGB, "", DT_INTENT_RELATIVE_COLORIMETRIC, 0, 203 });
    room.set_proof (proof);
    room.set_warnings (gamut_warning{}, {});
    const auto initial = room.current ()->document.editor.current ();
    const auto both = [&] (const pinned_asset &expected)
      {
        wait (
            [&]
              {
                if (d.busy () || d.output ().device.profile != expected)
                  return false;
                for (const auto secondary : { false, true })
                  {
                    const auto shown = room.view (secondary)->accepted ();
                    if (!shown
                        || shown->frame->display->monitor.profile != expected)
                      return false;
                    check (shown->frame->display->proof == proof);
                    check (shown->frame->warnings.has_value () != secondary);
                  }
                return true;
              });
        check (room.current ()->document.editor.current () == initial);
      };
    both (atom);
    const auto frozen = room.view ()->accepted ()->request;
    const auto apply = [&] (const std::string &path)
      {
        d.change_settings (
            [&] (settings_store &s)
              {
                s.set_text ("ui_last", "display_profile_source", "xatom");
                s.set_text ("ui_last", "display_profile_file", path);
              });
      };
    apply (valid);
    both (override);
    check (frozen->options.display->monitor.profile == atom);
    for (const auto &path : { bad, xyz, valid + ".missing" })
      {
        apply (path);
        both (atom);
        check (std::ranges::any_of (d.messages ().history (),
                                    [&] (const message &item)
                                      {
                                        return item.level == severity::warning
                                               && item.text.contains (path);
                                      }));
        apply (valid);
        both (override);
      }
    apply ("");
    both (atom);
    apply (bad);
    apply (valid);
    both (override);
  }
  {
    cases::desktop d (app, paths.database, config);
    wait ([&]
            { return !d.busy () && d.output ().device.profile == override; });
    check (d.settings ().text ("ui_last", "display_profile_source")
           == "xatom");
    d.change_settings (
        [] (settings_store &s)
          {
            s.set_text ("ui_last", "display_profile_file", "");
            s.set_text ("ui_last", "display_profile_source", "all");
          });
    wait ([&] { return !d.busy () && d.output ().device.profile == atom; });
  }
}
