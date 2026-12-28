/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ir/edit_codec.h"
#include "ops/demosaic/settings.h"
#include "ops/exposure/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/edits.h"
#include "tests/unit/support/profile.h"
#include "ui/gui/settings.hpp"
#include "ui/views/darkroom.hpp"

#include <latch>

using namespace dt;
using namespace dt::ops;
using cases::check;
using cases::close;

namespace
{
void
_test (GtkWindow *window, const cases::profile &paths)
{
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  settings_store prefs (paths.config / "darktablerc");
  prefs.override ("plugins/darkroom/demosaic/fdc_xover_iso=3200");
  const auto bayer = paths.home / "bayer.dng", fuji = paths.home / "fuji.dng",
             gray = paths.home / "gray.dng", four = paths.home / "four.dng";
  cases::write_mosaic (bayer, false, true);
  cases::write_mosaic (fuji, true);
  cases::write_sensor (gray,
                       { .kind = input_kind::monochrome, .orientation = 6 });
  cases::write_sensor (four, { input_kind::four_color });
  const auto photos = import_photos (
      store, events,
      std::array{ prepare_import (bayer), prepare_import (fuji),
                  prepare_import (gray), prepare_import (four) });
  darkroom room ({ .window = window, .preferences = &prefs }, store, events,
                 workers, std::make_shared<render_dispatch> ());
  auto *layout = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_append (GTK_BOX (layout), room.widget ());
  auto *scroll = gtk_scrolled_window_new ();
  gtk_widget_set_size_request (scroll, 280, -1);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                 room.page (panel_page::modules));
  gtk_box_append (GTK_BOX (layout), scroll);
  gtk_window_set_child (window, layout);
  gtk_window_present (window);
  const auto wait = [&]
    {
      while (room.busy ())
        g_main_context_iteration (nullptr, true);
      if (!room.error ().empty ())
        g_error ("%s", room.error ().c_str ());
    };
  const auto step = [&] () -> const instance &
    {
      return cases::step<demosaic_settings> (
          *room.current ()->document.editor.current ());
    };
  const auto params = [&] { return step ().params.as<demosaic_settings> (); };
  const auto field = [&] (const char *key)
    { return room.panels ()->field (step ().id, key); };
  const auto visible
      = [&] (const char *key) { return gtk_widget_get_visible (field (key)); };
  const auto sensitive = [&] (const char *key)
    { return gtk_widget_is_sensitive (field (key)); };
  const auto choice
      = [&] (const char *key) { return GTK_DROP_DOWN (field (key)); };
  const auto options = [&] (const char *key)
    {
      return g_list_model_get_n_items (gtk_drop_down_get_model (choice (key)));
    };
  const auto select = [&] (unsigned index)
    {
      gtk_drop_down_set_selected (choice ("method"), index);
      wait ();
      check (gtk_drop_down_get_selected (choice ("method")) == index);
    };
  const auto open = [&] (int index)
    {
      check (room.open (photos.at (index)));
      wait ();
      check (room.panels ()->focus (step ().id));
      wait ();
      check (!field ("fdc_iso") && !field ("gain_map"));
    };
  const auto show = [&] (const char *key)
    {
      auto *toggle
          = GTK_TOGGLE_BUTTON (gtk_widget_get_last_child (field (key)));
      gtk_toggle_button_set_active (toggle, true);
      wait ();
      check (gtk_toggle_button_get_active (toggle));
      return toggle;
    };
  const auto showing = [&] (std::optional<demosaic_mask> mask)
    {
      const auto frame = room.view ()->accepted ();
      const auto &options = frame->request->options;
      check (options.show_mask == bool (mask)
             && frame->frame->mask_displayed == bool (mask));
      if (mask)
        check (options.view
               == view_of<demosaic_settings> (step ().id,
                                              demosaic_view{ *mask }));
      else
        check (!options.view);
    };
  const auto sharpen = [&] { return GTK_CHECK_BUTTON (field ("sharpen")); };
  const auto measure = [&]
    {
      auto *button = gtk_widget_get_last_child (field ("radius"));
      check (GTK_IS_BUTTON (button) && gtk_widget_is_sensitive (button));
      g_signal_emit_by_name (button, "clicked");
    };

  open (0);
  check (options ("method") == 9 && params ().method == reconstruction::rcd
         && options ("smooth") == 6 && visible ("smooth") && visible ("greens")
         && !visible ("dual_threshold") && !visible ("median")
         && !visible ("refine"));
  check (!gtk_check_button_get_active (sharpen ()) && !sensitive ("radius"));
  gtk_drop_down_set_selected (choice ("smooth"), 5);
  wait ();
  check (params ().smooth == 5);
  select (0);
  check (visible ("median") && !visible ("refine"));
  select (4);
  check (!visible ("median") && visible ("refine") && options ("refine") == 5);
  select (5);
  check (visible ("dual_threshold") && visible ("greens")
         && !visible ("smooth") && !visible ("refine"));
  auto &editor = room.current ()->document.editor;
  const auto id = step ().id;
  const auto before = editor.current ();
  const auto count = editor.revisions ().size ();
  auto *dual = show ("dual_threshold");
  showing (demosaic_mask::dual);
  check (editor.current () == before && editor.revisions ().size () == count);
  gtk_spin_button_set_value (bauhaus::entry (field ("dual_threshold")), .45);
  wait ();
  showing (demosaic_mask::dual);
  close (params ().dual_threshold, .45, 1e-6);
  gtk_check_button_set_active (sharpen (), true);
  wait ();
  showing ({});
  check (params ().sharpen && sensitive ("radius") && sensitive ("boost")
         && sensitive ("iterations") && sensitive ("sensitivity")
         && !sensitive ("center"));
  const auto saved = encode_edit (editor.current ());
  check (editor.revisions ().size () == count + 2);
  auto *contrast = show ("sensitivity");
  showing (demosaic_mask::contrast);
  auto *overall = show ("boost");
  showing (demosaic_mask::radius);
  check (!gtk_toggle_button_get_active (contrast)
         && !gtk_toggle_button_get_active (dual));
  check (encode_edit (editor.current ()) == saved
         && editor.revisions ().size () == count + 2);
  gtk_spin_button_set_value (bauhaus::entry (field ("boost")), .5);
  wait ();
  showing (demosaic_mask::radius);
  check (sensitive ("center"));
  check (room.panels ()->focus (
      cases::step<exposure_settings> (*editor.current ()).id));
  wait ();
  check (!gtk_toggle_button_get_active (overall));
  showing ({});
  check (room.panels ()->focus (id));
  wait ();
  show ("dual_threshold");
  select (7);
  showing ({});
  check (!visible ("greens") && !visible ("smooth") && !sensitive ("sharpen"));
  select (8);
  check (!sensitive ("sharpen") && !visible ("dual_threshold"));
  select (3);
  auto p = params ();
  p.radius = 0;
  p.sensitivity = .75f;
  p.boost = .75f;
  check (
      room.current ()->actions.send (editor.id (), replace_settings{ id, p })
      == action_result::changed);
  check (sensitive ("center") && sensitive ("sensitivity"));
  const auto prior = editor.selected ();
  measure ();
  wait ();
  close (params ().radius, .5, 1e-6);
  close (params ().sensitivity, .33, 1e-6);
  check (editor.selected () == prior + 1);
  room.history (false);
  wait ();
  check (params () == p);
  show ("boost");
  check (room.panels ()->reset (id));
  wait ();
  showing ({});
  check (!params ().sharpen && !sensitive ("iterations")
         && params ().smooth == 0);
  check (room.save ());

  open (1);
  check (options ("method") == 7 && !visible ("greens") && visible ("smooth")
         && params ().method == reconstruction::markesteijn);
  select (3);
  check (params ().method == reconstruction::fdc && params ().fdc_iso == 3200);
  select (4);
  check (visible ("dual_threshold") && !visible ("smooth"));
  show ("dual_threshold");
  showing (demosaic_mask::dual);
  select (6);
  showing ({});
  check (!sensitive ("sharpen") && !visible ("smooth"));
  open (3);
  check (options ("method") == 3 && !visible ("smooth") && !visible ("greens")
         && !sensitive ("sharpen") && !sensitive ("radius"));
  open (2);
  check (options ("method") == 1 && !visible ("smooth") && !visible ("greens")
         && sensitive ("sharpen"));
  gtk_check_button_set_active (sharpen (), true);
  wait ();
  show ("sensitivity");
  showing (demosaic_mask::contrast);
  check (room.save ());
  const auto old = room.current ();
  const auto original = old->document.editor.current ();
  std::latch gate (1);
  auto blocked = workers.submit ([&] (std::stop_token) { gate.wait (); });
  check (blocked.has_value ());
  measure ();
  check (room.busy ());
  check (room.open (photos[0]));
  gate.count_down ();
  blocked->get ();
  wait ();
  check (old->document.editor.current () == original);
  open (2);
  check (encode_edit (room.current ()->document.editor.current ())
         == encode_edit (original));
  showing ({});
  gtk_window_set_child (window, nullptr);
}
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 620, 470);
  _test (window, paths);
  gtk_window_destroy (window);
}
