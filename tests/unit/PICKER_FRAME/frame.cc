/*
    This file is part of darktable,
    Copyright (C) 2027 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/highlights/settings.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/PICKER_CONTROLS/widgets.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/workspace.hpp"
#include "ui/views/darkroom.hpp"

#include <semaphore>

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::wait;

namespace
{
version_id
_gray (catalog_store &store, edit_events &events,
       const std::filesystem::path &file, float level)
{
  {
    const auto tiff = cases::create_tiff (file);
    auto *t = tiff.get ();
    TIFFSetField (t, TIFFTAG_IMAGEWIDTH, 64);
    TIFFSetField (t, TIFFTAG_IMAGELENGTH, 48);
    TIFFSetField (t, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_RGB);
    TIFFSetField (t, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_IEEEFP);
    TIFFSetField (t, TIFFTAG_BITSPERSAMPLE, 32);
    TIFFSetField (t, TIFFTAG_SAMPLESPERPIXEL, 3);
    TIFFSetField (t, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
    std::array<float, 64 * 3> row;
    row.fill (level);
    for (int y = 0; y < 48; ++y)
      check (TIFFWriteScanline (t, row.data (), y) >= 0);
  }
  const auto photo = import_source (store, events, file);
  auto doc = document_session::open (store, photo);
  auto image = *doc.editor.current ();
  image.working = image.color.profile = DT_COLORSPACE_LIN_REC709;
  image.output.type = DT_COLORSPACE_LIN_REC709;
  image.stack = { { instance_id{ 1 }, highlights_settings{} },
                  { instance_id{ 2 }, exposure_settings{} } };
  doc.editor.apply (cases::valid (image));
  check (doc.save (store, events));
  return photo;
}
}

int
main ()
{
  cases::profile paths;
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.picker-frame", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  catalog_store store (paths.database);
  edit_events events;
  work_queue queue;
  const auto a = _gray (store, events, paths.output / "a.tif", .18f);
  const auto b = _gray (store, events, paths.output / "b.tif", .25f);
  auto *window = open_window (app, "dt-picker");
  gtk_window_set_default_size (window, 900, 570);
  {
    darkroom room (editor_host{ .window = window }, store, events, queue,
                   std::make_shared<render_dispatch> ());
    room.set_panels ({});
    auto *line = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6));
    auto *side = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 12));
    gtk_widget_set_size_request (GTK_WIDGET (side), 335, -1);
    gtk_window_set_child (window, GTK_WIDGET (line));
    gtk_box_append (line, room.widget ());
    gtk_box_append (line, GTK_WIDGET (side));
    gtk_box_append (side, room.scopes ());
    auto *panel = room.color_picker ();
    gtk_box_append (side, panel);
    gtk_window_present (window);
    const auto settle = [&]
      {
        gtk_test_widget_wait_for_draw (panel);
        wait ([&] { return !room.busy (); });
        check (room.error ().empty ());
      };
    check (room.open (a));
    settle ();
    const auto click = [&] (GtkWidget *button)
      {
        check (gtk_widget_is_sensitive (button));
        g_signal_emit_by_name (button, "clicked");
        settle ();
      };
    auto *arm = cases::picker_widget (panel, "pick color from image");
    auto *add = cases::picker_widget (panel, "add sample");
    click (arm);
    click (add);
    auto *lock = cases::picker_widget (panel, "lock sample");
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (lock), true);
    settle ();
    click (add);
    click (arm);
    auto *locked = gtk_widget_get_parent (lock);
    auto *live = gtk_widget_get_next_sibling (locked);
    const auto read = [] (GtkWidget *row)
      {
        return gtk_label_get_text (GTK_LABEL (
            gtk_widget_get_next_sibling (gtk_widget_get_first_child (row))));
      };
    const auto expect = [&] (const char *step, std::string_view expected)
      {
        settle ();
        g_print ("%s live '%s' locked '%s'\n", step, read (live),
                 read (locked));
        check (read (locked) == std::string_view ("46   46   46"));
        check (read (live) == expected);
      };
    expect ("photo", "46   46   46");
    auto tool = claim_canvas (
        room.canvas (), { .view = [] (render_options &o)
                            {
                              o.view = view_of<highlights_settings> (
                                  instance_id{ 1 },
                                  highlights_view{ highlight_mask::clipped });
                            } });
    expect ("clipping mask", "46   46   46");
    check (room.view ()->accepted ()->frame->mask_displayed);
    const auto masked = room.view ()->accepted ();
    gtk_widget_set_visible (room.scopes (), false);
    expect ("scopes hidden", "46   46   46");
    check (room.view ()->accepted () == masked);
    const auto photo = room.current ();
    const auto session = photo->document.editor.id ();
    check (photo->actions.send (
               session, replace_settings{ instance_id{ 1 },
                                          highlights_settings{ .clip = .5f } })
           == action_result::changed);
    expect ("new threshold", "46   46   46");
    check (room.view ()->accepted () != masked && room.panel_frame ()
           && room.panel_frame ()->scope);
    check (photo->actions.send (session, set_exposure{ instance_id{ 2 },
                                                       exposure_field::ev, 1 })
           == action_result::changed);
    expect ("downstream exposure", "92   92   92");
    const auto clean = room.panel_frame ();
    check (clean && room.view ()->accepted ()->frame->mask_displayed);
    gtk_widget_set_visible (room.scopes (), true);
    expect ("scopes restored", "92   92   92");
    tool.reset ();
    expect ("mask off", "92   92   92");
    check (room.panel_frame () == clean && !clean->mask_displayed);

    std::binary_semaphore entered (0), release (0);
    (void)queue.submit (
        [&] (std::stop_token)
          {
            entered.release ();
            release.acquire ();
          });
    entered.acquire ();
    g_signal_emit_by_name (arm, "clicked");
    check (room.busy () && room.open (b));
    release.release ();
    expect ("next photo", "64   64   64");
    check (!gtk_widget_get_sensitive (add));
    check (room.open (a));
    expect ("reopen", "92   92   92");
    check (!gtk_widget_get_sensitive (add));
  }
  gtk_window_destroy (window);
}
