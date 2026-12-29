/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "core/work_queue.h"
#include "tests/unit/OP_spektrafilm/fixture.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"
#include <algorithm>

using namespace dt;
using cases::require_film;

static GtkWidget *
find (GtkWidget *root, const char *name)
{
  if (auto address = gtk::attached<field_address> (root);
      address && address->key == name)
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *match = find (w, name))
      return match;
  return nullptr;
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  auto photo = paths.output / "photo";
  std::ofstream (photo) << "photo";
  auto version = import_source (store, events, photo);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  instance_id id{ 1 };
  require_film (actions.send (editor.id (),
                              add_instance{ { id, defaults ("spektrafilm") } })
                == action_result::changed);
  work_queue workers;
  panel_context c{ editor, actions, events, {} };
  c.workers = &workers;
  c.own_asset
      = [&] (pinned_asset asset) { return doc.own (std::move (asset)); };
  c.asset = [&] (asset_id key) { return doc.resources.assets.at (key); };
  auto def
      = std::ranges::find (editor_panels (), std::string_view ("spektrafilm"),
                           &panel_definition::name);
  require_film (def != editor_panels ().end ());
  auto panel = def->build (c, id);
  auto held = gtk::hold (panel.widget);
  auto *notice = gtk_widget_get_first_child (panel.widget);
  auto *button = gtk_widget_get_next_sibling (notice);
  auto listen = events.subscribe (
      [&] (const edit_event &event)
        {
          if (std::holds_alternative<live_edit> (event) && c.find (id))
            panel.refresh (*c.find (id));
        });
  auto settle = [&]
    {
      auto barrier = workers.submit ([] (std::stop_token) {});
      barrier->get ();
      while (g_main_context_iteration (nullptr, false))
        {
        }
    };
  settle ();
  require_film (gtk_widget_get_visible (notice)
                && gtk_widget_get_visible (button)
                && !find (panel.widget, "film"));
  auto folder = paths.output / "stock";
  cases::write_film (folder);
  const auto pack = ops::film::pin (folder);
  const auto valid = c.own_asset (pack);
  const auto invalid
      = c.own_asset (pinned_asset (std::array<uint8_t, 1>{ 1 }));
  auto replace = [&] (asset_id key)
    {
      auto p = present (c.find<ops::spektrafilm_settings> (id));
      p.pack = key;
      require_film (actions.send (editor.id (), replace_settings{ id, p })
                    == action_result::changed);
    };
  // a completed load stays in the main loop while another edit supersedes it
  replace (valid);
  auto barrier = workers.submit ([] (std::stop_token) {});
  barrier->get ();
  replace (invalid);
  settle ();
  require_film (!find (panel.widget, "film")
                && gtk_widget_get_visible (notice));
  auto alternate = paths.home / "data" / "darktable" / "spektrafilm" / "packs"
                   / "feed0001";
  cases::write_film (alternate);
  std::ofstream (alternate / ".published") << "feed0001";
  // same label, revised irradiance data and identical reflectance method
  {
    std::fstream lut (alternate / "spectra_lut.f32",
                      std::ios::in | std::ios::out | std::ios::binary);
    lut.seekp (24);
    lut.put (3);
  }
  auto published = ops::film::pin (alternate, true);
  replace (valid);
  settle ();
  auto read = [&] { return present (c.find<ops::spektrafilm_settings> (id)); };
  require_film (!gtk_widget_get_visible (button)
                && find (panel.widget, "film"));
  auto methods
      = [&] () { return GTK_DROP_DOWN (find (panel.widget, "upsampling")); };
  require_film (g_list_model_get_n_items (gtk_drop_down_get_model (methods ()))
                == 3);
  gtk_drop_down_set_selected (methods (), 2);
  settle ();
  require_film (read ().pack == published.id ()
                && ops::spektrafilm_published (c.asset (*read ().pack)));
  std::filesystem::remove_all (alternate);
  require_film (actions.send (editor.id (), undo{}) == action_result::changed);
  settle ();
  require_film (read ().pack == valid
                && !ops::spektrafilm_published (c.asset (*read ().pack)));
  require_film (actions.send (editor.id (), redo{}) == action_result::changed);
  settle ();
  require_film (read ().pack == published.id ()
                && c.asset (*read ().pack) == published);
  gtk_drop_down_set_selected (methods (), 2);
  settle ();
  require_film (read ().pack == valid && c.asset (*read ().pack) == pack);
  auto *exposure = find (panel.widget, "exposure_ev");
  require_film (
      exposure && find (panel.widget, "scan_white_correction")
      && !gtk_widget_get_sensitive (find (panel.widget, "scan_white_level")));
  gtk_spin_button_set_value (bauhaus::entry (exposure), 1.25);
  require_film (read ().exposure_ev == 1.25f);
  require_film (actions.send (editor.id (), undo{}) == action_result::changed
                && read ().exposure_ev == 0);
  require_film (actions.send (editor.id (), redo{}) == action_result::changed
                && read ().exposure_ev == 1.25f);
  bauhaus::reset (exposure);
  require_film (read ().exposure_ev == 0);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (find (panel.widget, "film")), 1);
  settle ();
  require_film (read ().scan_film && read ().scan_white_correction
                && read ().film == "slide"
                && !gtk_widget_get_sensitive (find (panel.widget, "paper")));
  gtk_drop_down_set_selected (
      GTK_DROP_DOWN (find (panel.widget, "upsampling")), 1);
  require_film (read ().upsampling == "surface"
                && !gtk_widget_get_sensitive (
                    find (panel.widget, "adaptation_bandwidth")));
  gtk_check_button_set_active (
      GTK_CHECK_BUTTON (find (panel.widget, "grain_on")), false);
  require_film (
      !read ().grain_on
      && !gtk_widget_get_sensitive (find (panel.widget, "grain_amount")));
  require_film (bool (doc.save (store, events)));
  auto reopened = document_session::open (store, version);
  require_film (reopened.editor.current ()->stack.front ().params
                    == operation_values (read ())
                && reopened.resources.assets.contains (valid));
  std::filesystem::remove (folder / "profiles" / "paper.json");
  const auto direct = c.own_asset (ops::film::pin (folder));
  ops::spektrafilm_settings scan{ .pack = direct,
                                  .film = "kodak_gold_200",
                                  .scan_film = true };
  require_film (actions.send (editor.id (), replace_settings{ id, scan })
                == action_result::changed);
  settle ();
  std::filesystem::remove_all (folder);
  auto *paper = GTK_DROP_DOWN (find (panel.widget, "paper"));
  require_film (paper && !gtk_widget_get_visible (notice));
  gtk_drop_down_set_selected (paper, 1);
  require_film (!read ().scan_film && read ().pack == direct
                && gtk_widget_get_visible (notice)
                && std::string_view (gtk_label_get_text (GTK_LABEL (notice)))
                       .contains ("no print paper"));
  gtk_drop_down_set_selected (paper, 0);
  require_film (read ().scan_film && read ().pack == direct
                && !gtk_widget_get_visible (notice));
  auto *slider = find (panel.widget, "exposure_ev");
  auto keep = gtk::hold (slider);
  // leave this binding while the panel still awaits a different pack
  replace (published.id ());
  panel.unbind ();
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (slider), 2);
  settle ();
  require_film (before == editor.current ()
                && read ().pack == published.id ());
}
