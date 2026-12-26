/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

// the picture in the darkroom follows the colors of the document

#include "ui/views/darkroom.hpp"
#include "codecs/input.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/workspace.hpp"

using namespace dt;
using cases::check, cases::close;

static void
_settle (darkroom &room, bool fails = false)
{
  const auto end = g_get_monotonic_time () + 20 * G_TIME_SPAN_SECOND;
  while (room.busy ())
    {
      check (g_get_monotonic_time () < end);
      while (g_main_context_iteration (nullptr, false))
        {
        }
      g_usleep (500);
    }
  check (fails != room.error ().empty ());
}

// ITU-R BT.2087, from linear BT.2020 to linear BT.709
constexpr double to_709[3][3]{ { 1.6605, -.5876, -.0728 },
                               { -.1246, 1.1329, -.0083 },
                               { -.0182, -.1006, 1.1187 } };

// the chart as it is read in the space of its working picture, or as numbers
// of BT.2020 on a screen of BT.709
static void
_shows (const darkroom &room, bool proof, bool converted)
{
  const auto seen = room.view (proof)->accepted ();
  check (seen != nullptr);
  const auto &pixels = seen->frame->pixels;
  const auto r = pixels.bounds ();
  for (int y = 0; y < r.height; ++y)
    for (int x = 0; x < r.width; ++x)
      {
        const auto &patch = cases::chart[y * r.width + x];
        for (int c = 0; c < 3; ++c)
          {
            double expected = converted ? 0 : patch[c];
            if (converted)
              for (int i = 0; i < 3; ++i)
                expected += to_709[c][i] * patch[i];
            close (pixels (x, y, c), expected, 1e-3);
          }
      }
}

int
main ()
{
  const cases::profile paths;
  auto *app = gtk_application_new ("org.darktable.test.colors",
                                   G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  const auto file = paths.output / "chart.tif";
  cases::write_chart (file);
  work_queue workers (2);
  edit_events events;
  catalog_store store (paths.database);
  const auto version = import_source (store, events, file);
  {
    auto document = document_session::open (store, version);
    auto image = *document.editor.current ();
    image.output.type = DT_COLORSPACE_LIN_REC709;
    document.editor.apply (cases::valid (image));
    check (document.save (store, events));
  }
  {
    darkroom room (app, store, events, workers);
    check (room.open (version));
    _settle (room);
    _shows (room, false, false);
    auto &document = room.current ()->document;
    auto &actions = room.current ()->actions;
    const auto send = [&] (edit_command command)
      {
        check (actions.send (document.editor.id (), std::move (command))
               == action_result::changed);
      };
    const auto start = document.editor.current ();
    const auto first = room.view ()->accepted ();

    // the last picture stays until the new one is there
    send (set_colors{ { .input = input_color{ DT_COLORSPACE_LIN_REC2020 } } });
    check (room.busy () && room.view ()->accepted () == first);
    _settle (room);
    _shows (room, false, true);
    const auto assigned = document.editor.current ();
    check (room.view ()->accepted ()->request->closure.root == assigned);

    // undo, redo and another revision
    send (undo{});
    _settle (room);
    _shows (room, false, false);
    send (redo{});
    _settle (room);
    _shows (room, false, true);
    send (select_revision{ start });
    _settle (room);
    _shows (room, false, false);
    send (select_revision{ assigned });

    // the working space changes no color
    send (set_colors{ { .working = DT_COLORSPACE_PROPHOTO_RGB } });
    _settle (room);
    _shows (room, false, true);

    // only the last of quick changes counts
    for (const auto working :
         { DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020,
           DT_COLORSPACE_LIN_REC709, DT_COLORSPACE_LIN_REC2020 })
      send (set_colors{ { .working = working } });
    _settle (room);
    _shows (room, false, true);
    check (room.view ()->accepted ()->request->closure.root
           == document.editor.current ());

    // two windows with originals of their own
    room.toggle_second ();
    _settle (room);
    send (set_colors{ { .input = input_color{} } });
    _settle (room);
    _shows (room, false, false);
    check (room.view (true)->accepted ()->request->closure.root
           == document.editor.current ());

    // a profile that is none. the picture stays, and the next edit is shown
    const auto good = document.editor.current ();
    const auto displayed = room.view ()->accepted ();
    // an in-flight frame must not replace the display during a new decode
    send (set_colors{
        { .input = input_color{ .gamut = color_gamut::rec709 } } });
    check (room.view ()->busy ());
    const auto broken = document.own (
        pinned_asset (std::array<std::uint8_t, 4>{ 1, 2, 3, 4 }));
    send (
        set_colors{ { .input = input_color{ DT_COLORSPACE_FILE, broken } } });
    _settle (room, true);
    check (room.view ()->accepted () == displayed);
    check (!room.view ()->current (displayed->id));
    send (undo{});
    send (undo{});
    _settle (room, true);
    _shows (room, false, false);
    check (room.view ()->accepted ()->request->closure.root == good);

    // leave while a decoder is at work
    send (set_colors{ { .input = input_color{ DT_COLORSPACE_LIN_REC2020 } } });
    check (room.busy ());
  }
  workers.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  g_object_unref (app);
}
