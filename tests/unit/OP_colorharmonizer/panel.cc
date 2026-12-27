/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/colorharmonizer/panel.hpp"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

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
  const auto source = paths.output / "photo";
  std::ofstream (source) << "photo";
  const auto version = import_source (store, events, source);
  auto document = document_session::open (store, version);
  auto &editor = document.editor;
  edit_actions actions (editor, events);
  using settings = colorharmonizer_settings;
  constexpr instance_id id{ 1 };
  if (actions.send (editor.id (), add_instance{ { id, settings{} } })
      != action_result::changed)
    return 1;

  std::function<void (std::array<float, 3>)> picked;
  std::function<void (bool)> focus;
  std::function<void (const harmony_guide &)> scope_changed;
  std::function<void (std::optional<harmony_histogram>)> detected;
  harmony_guide guide;
  int writes = 0, synced = 0, imported = 0, disconnected = 0;
  panel_context context{ editor,
                         actions,
                         events,
                         {},
                         0,
                         [&] (instance_id receiver, auto deliver)
                           {
                             if (receiver == id)
                               picked = std::move (deliver);
                           } };
  auto panel = colorharmonizer_panel (
      context, id,
      { .read_guide = [&] { return guide; },
        .write_guide =
            [&] (auto next)
          {
            guide = next;
            ++writes;
          },
        .reveal_scope
        = [&] (bool syncing) { syncing ? ++synced : ++imported; },
        .watch_scope =
            [&] (instance_id receiver, auto focused, auto changed)
          {
            pre (receiver == id);
            focus = std::move (focused);
            scope_changed = std::move (changed);
            focus (true);
            return [&] { ++disconnected; };
          },
        .read_histogram =
            [&] (instance_id receiver, auto snapshot, auto deliver)
          {
            pre (receiver == id && snapshot == editor.current ());
            detected = std::move (deliver);
          } });
  auto updates = events.subscribe (
      [&] (const edit_event &event)
        {
          if (const auto *live = std::get_if<live_edit> (&event))
            panel.refresh (present (find_instance (*live->root, id)));
        });

  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_default_size (window, 320, 530);
  gtk_window_set_child (window, panel.widget);
  gtk_window_present (window);
  gtk_test_widget_wait_for_draw (panel.widget);

  auto settings_now = [&] { return present (context.find<settings> (id)); };
  auto *rule = GTK_DROP_DOWN (panel.primary);
  auto *rule_row = gtk_widget_get_parent (panel.primary);
  auto *auto_button = gtk_widget_get_last_child (rule_row);
  auto *anchor = gtk_widget_get_next_sibling (rule_row);
  auto *count = field_control (panel, "num_custom_nodes");
  auto *swatches = gtk_widget_get_next_sibling (count);
  if (writes != 1 || synced != 1
      || std::get<wheel_rule> (guide)
             != wheel_rule{ harmony_rule::complementary, 228 }
      || !gtk_widget_get_visible (anchor) || gtk_widget_get_visible (count))
    return 2;

  focus (false);
  scope_changed (wheel_rule{ harmony_rule::dyad, 90 });
  if (settings_now ().rule != harmony_rule::complementary)
    return 3;
  focus (true);
  scope_changed (wheel_rule{ harmony_rule::square, 20 });
  if (settings_now ().rule != harmony_rule::square)
    return 4;

  gtk_drop_down_set_selected (rule, guint (harmony_rule::custom));
  if (settings_now ().num_custom_nodes != 4
      || !std::holds_alternative<wheel_nodes> (guide)
      || gtk_widget_get_visible (anchor) || gtk_widget_get_visible (swatches))
    return 5;
  auto *first_node = gtk_widget_get_next_sibling (swatches);
  auto *second_node = gtk_widget_get_next_sibling (first_node);
  auto *third_node = gtk_widget_get_next_sibling (second_node);
  auto *last_node = gtk_widget_get_next_sibling (third_node);
  auto *last_hue = gtk_widget_get_last_child (last_node);
  auto *last_hue_entry = bauhaus::entry (last_hue);
  gtk_test_accessible_assert_property (bauhaus::track (last_hue),
                                       GTK_ACCESSIBLE_PROPERTY_LABEL, "hue 4");

  const auto custom = settings_now ();
  gtk_spin_button_set_value (bauhaus::entry (count), 2);
  if (gtk_widget_get_visible (third_node) || gtk_widget_get_visible (last_node)
      || std::get<wheel_nodes> (guide).nodes.count != 2
      || settings_now ().custom_hue != custom.custom_hue)
    return 6;
  gtk_spin_button_set_value (bauhaus::entry (count), 4);
  if (!gtk_widget_get_visible (last_node)
      || settings_now ().custom_hue != custom.custom_hue)
    return 7;
  const auto before = std::get<wheel_nodes> (guide).nodes;
  gtk_spin_button_set_value (last_hue_entry, 125);
  const auto changed = settings_now ();
  const auto after = std::get<wheel_nodes> (guide).nodes;
  for (int i = 0; i < 4; ++i)
    if ((custom.custom_hue[i] == changed.custom_hue[i]) != (i != 3)
        || (before.hue[i] == after.hue[i]) != (i != 3))
      return 8;
  if (actions.send (editor.id (), undo{}) != action_result::changed
      || settings_now ().custom_hue != custom.custom_hue
      || actions.send (editor.id (), redo{}) != action_result::changed
      || settings_now ().custom_hue != changed.custom_hue)
    return 9;

  auto *last_picker = gtk_widget_get_last_child (last_hue);
  g_signal_emit_by_name (last_picker, "clicked");
  if (!picked)
    return 10;
  picked ({ .6f, .2f, .1f });
  if (settings_now ().custom_hue[3] == changed.custom_hue[3]
      || settings_now ().custom_hue[0] != changed.custom_hue[0])
    return 11;
  auto *sync_row = gtk_widget_get_next_sibling (last_node);
  auto *sync = GTK_CHECK_BUTTON (gtk_widget_get_first_child (sync_row));
  auto *import_button = gtk_widget_get_last_child (sync_row);
  gtk_check_button_set_active (sync, false);
  if (!std::holds_alternative<std::monostate> (guide)
      || !gtk_widget_get_sensitive (import_button))
    return 12;
  scope_changed (wheel_rule{ harmony_rule::triad, 20 });
  if (settings_now ().rule != harmony_rule::custom)
    return 13;
  guide = wheel_rule{ harmony_rule::triad, 20 };
  g_signal_emit_by_name (import_button, "clicked");
  if (settings_now ().rule != harmony_rule::triad || imported != 1)
    return 14;

  g_signal_emit_by_name (auto_button, "clicked");
  if (!detected || gtk_widget_get_sensitive (auto_button))
    return 15;
  harmony_histogram histogram{};
  histogram[25] = 2;
  detected (histogram);
  if (settings_now ().rule != harmony_rule::monochromatic
      || !gtk_widget_get_sensitive (auto_button))
    return 16;

  if (!document.save (store, events))
    return 17;
  auto reopened = document_session::open (store, version);
  if (*editor.current () != *reopened.editor.current ())
    return 18;
  if (actions.send (editor.id (), replace_settings{ id, settings{} })
          != action_result::changed
      || operation_values (settings_now ()) != defaults (settings::name)
      || gtk_drop_down_get_selected (rule)
             != guint (harmony_rule::complementary)
      || !gtk_widget_get_visible (anchor)
      || gtk_widget_get_visible (last_node))
    return 19;

  g_signal_emit_by_name (auto_button, "clicked");
  g_signal_emit_by_name (gtk_widget_get_last_child (anchor), "clicked");
  panel.unbind ();
  const auto before_late = editor.current ();
  detected (histogram);
  picked ({ .1f, .5f, .1f });
  focus (false);
  scope_changed (wheel_rule{ harmony_rule::triad, 90 });
  gtk_window_destroy (window);
  if (disconnected != 1 || editor.current () != before_late
      || editor.dragging ())
    return 20;
}
