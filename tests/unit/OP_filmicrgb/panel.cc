/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/filmicrgb/settings.h"
#include "runtime/analysis.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <fstream>

using namespace dt;
using namespace dt::ops;

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  const auto path = paths.output / "photo";
  std::ofstream (path) << "photo";
  const auto version = import_source (store, events, path);
  auto doc = document_session::open (store, version);
  auto &editor = doc.editor;
  edit_actions actions (editor, events);
  const instance_id id{ 1 };
  actions.send (editor.id (), add_instance{ { id, defaults ("filmicrgb") } });
  sample_receiver receive;
  panel_context context{ .editor = editor,
                         .actions = actions,
                         .events = events,
                         .facts = {},
                         .pick_area
                         = [&] (instance_id target, measurement_space space,
                                sample_receiver callback)
                           {
                             if (target == id
                                 && space == measurement_space::working)
                               receive = std::move (callback);
                           } };
  const auto def
      = std::ranges::find (editor_panels (), std::string_view ("filmicrgb"),
                           &panel_definition::name);
  if (def == editor_panels ().end ())
    return 1;
  auto panel = def->build (context, id), quick = def->quick (context, id);
  auto owner = gtk::hold (panel.widget), small = gtk::hold (quick.widget);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *change = std::get_if<live_edit> (&event))
            {
              panel.refresh (change->root->stack.front ());
              quick.refresh (change->root->stack.front ());
            }
        });
  const auto settings
      = [&] { return present (context.find<filmicrgb_settings> (id)); };
  auto *book = gtk_widget_get_last_child (panel.widget);
  if (!GTK_IS_NOTEBOOK (book)
      || gtk_notebook_get_n_pages (GTK_NOTEBOOK (book)) != 5)
    return 2;
  auto *saturation = field_control (panel, "saturation");
  auto *chooser = field_control (panel, "version");
  auto *preserve = field_control (panel, "preserve_color");
  const auto labels = [&] (const char *expected)
    {
      gtk_test_accessible_assert_property (bauhaus::track (saturation),
                                           GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           expected);
      gtk_test_accessible_assert_property (bauhaus::entry (saturation),
                                           GTK_ACCESSIBLE_PROPERTY_LABEL,
                                           expected);
    };
  labels ("highlights saturation mix");
  if (gtk_widget_get_visible (preserve))
    return 3;
  gtk_drop_down_set_selected (GTK_DROP_DOWN (chooser), 3);
  labels ("extreme luminance saturation");
  if (!gtk_widget_get_visible (preserve))
    return 4;
  gtk_drop_down_set_selected (GTK_DROP_DOWN (chooser), 2);
  labels ("mid-tones saturation");
  auto *threshold = field_control (panel, "reconstruct_threshold");
  auto *details = field_control (panel, "reconstruct_bloom_vs_details");
  if (gtk_widget_get_sensitive (details))
    return 5;
  const auto old = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (threshold), -1);
  if (!settings ().enable_highlight_reconstruction
      || !gtk_widget_get_sensitive (details))
    return 6;
  actions.send (editor.id (), undo{});
  if (editor.current () != old || gtk_widget_get_sensitive (details))
    return 7;
  auto *scale = field_control (panel, "security_factor");
  gtk_spin_button_set_value (bauhaus::entry (scale), 50);
  if (settings ().black_point_source != -12
      || settings ().white_point_source != 6)
    return 8;
  bauhaus::reset (scale);
  if (settings ().white_point_source != 4
      || settings ().black_point_source != -8)
    return 9;
  const auto before = editor.current ();
  auto *pick = gtk_widget_get_last_child (quick.primary);
  g_signal_emit_by_name (pick, "clicked");
  if (!receive)
    return 10;
  const picker_values values{ { .3, .3, .3 }, { 0, 0, 0 }, { .2, .2, 1.476 } };
  receive (values);
  const auto after = editor.current ();
  if (settings ().white_point_source != 3)
    return 11;
  actions.send (editor.id (), undo{});
  if (editor.current () != before)
    return 12;
  actions.send (editor.id (), redo{});
  if (editor.current () != after || !doc.save (store, events)
      || *document_session::open (store, version).editor.current () != *after)
    return 13;
  g_signal_emit_by_name (pick, "clicked");
  connection.reset ();
  quick.unbind ();
  panel.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (scale), 30);
  receive ({});
  if (editor.current () != after)
    return 14;
}
