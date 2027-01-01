/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>

using namespace dt;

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
  const instance_id id{ 8 };
  actions.send (editor.id (),
                add_instance{ { id, defaults ("splittoning") } });
  auto values = [&] { return editor.current ()->stack.front ().params; };
  picker_control armed{};
  prepare_sample prepare;
  panel_context context{ .editor = editor,
                         .actions = actions,
                         .events = events,
                         .facts = {},
                         .pick_area
                         = [&] (picker_control control, prepare_sample next)
                           {
                             if (armed.canceled)
                               armed.canceled ();
                             armed = std::move (control);
                             prepare = std::move (next);
                           } };
  const auto reading = [] (std::array<float, 3> rgb)
    {
      return picked_colors{
        .input = { .mean = rgb, .minimum = rgb, .maximum = rgb }
      };
    };
  const auto def
      = std::ranges::find (editor_panels (), std::string_view ("splittoning"),
                           &panel_definition::name);
  if (def == editor_panels ().end ())
    return 1;
  auto panel = def->build (context, id);
  auto quick = def->quick (context, id);
  g_object_ref_sink (panel.widget);
  g_object_ref_sink (quick.widget);
  auto connection = events.subscribe (
      [&] (const edit_event &event)
        {
          if (auto *change = std::get_if<live_edit> (&event))
            {
              panel.refresh (change->root->stack.front ());
              quick.refresh (change->root->stack.front ());
            }
        });
  auto *shadow = field_control (panel, "shadow_hue");
  auto *highlight = field_control (panel, "highlight_hue");
  auto *swatch = GTK_COLOR_DIALOG_BUTTON (
      gtk_widget_get_next_sibling (gtk_widget_get_parent (shadow)));
  auto *balance = field_control (panel, "balance");
  if (gtk_widget_get_next_sibling (quick.primary)
      || !gtk_widget_get_focusable (bauhaus::track (balance)))
    return 2;

  const auto original = editor.current ();
  const GdkRGBA midtone{ .04f, .18f, .36f, 1 };
  gtk_color_dialog_button_set_rgba (swatch, &midtone);
  if (std::abs (values ().get ("shadow_hue") - .59375f) > 1e-6f
      || std::abs (values ().get ("shadow_saturation") - .8f) > 1e-6f)
    return 15;
  actions.send (editor.id (), undo{});
  const GdkRGBA green{ 0, .25f, 0, 1 };
  gtk_color_dialog_button_set_rgba (swatch, &green);
  if (std::abs (values ().get ("shadow_hue") - 1.f / 3) > 1e-6f
      || values ().get ("shadow_saturation") != 1
      || std::abs (gtk_spin_button_get_value (bauhaus::entry (quick.primary))
                   - 120.)
             > .001)
    return 3;
  gtk_color_dialog_button_set_rgba (swatch, &green);
  if (gtk_color_dialog_button_get_rgba (swatch)->green != 1)
    return 14;
  actions.send (editor.id (), undo{});
  if (editor.current () != original)
    return 4;
  actions.send (editor.id (), redo{});

  g_signal_emit_by_name (gtk_widget_get_last_child (shadow), "clicked");
  if (armed.button != gtk_widget_get_last_child (shadow) || armed.id != id
      || armed.extent != sample_extent::point
      || armed.space != measurement_space::working)
    return 5;
  const auto stale = prepare ();
  g_signal_emit_by_name (gtk_widget_get_last_child (highlight), "clicked");
  const auto before = editor.current ();
  stale (reading ({ 1, 0, 0 }));
  if (editor.current () != before)
    return 6;
  prepare () (reading ({ .6f, .5f, .2f }));
  if (std::abs (values ().get ("highlight_hue") - .125f) > 1e-6f
      || std::abs (values ().get ("highlight_saturation") - .5f) > 1e-6f)
    return 7;

  auto expected = values ();
  for (float amount : { 0.f, 100.f, 50.f, 17.0625f })
    {
      gtk_spin_button_set_value (bauhaus::entry (balance), amount);
      expected.fields.at ("balance") = amount;
      if (values () != expected || !doc.save (store, events)
          || *document_session::open (store, version).editor.current ()
                 != *editor.current ())
        return 8;
    }
  bauhaus::reset (balance);
  if (values ().get ("balance") != 50)
    return 9;
  actions.send (editor.id (), undo{});
  if (values () != expected)
    return 10;

  const auto edited = editor.current ();
  g_signal_emit_by_name (gtk_widget_get_last_child (shadow), "clicked");
  const auto late = prepare ();
  connection.reset ();
  quick.unbind ();
  panel.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (balance), 99);
  const GdkRGBA red{ 1, 0, 0, 1 };
  gtk_color_dialog_button_set_rgba (swatch, &red);
  g_object_unref (quick.widget);
  g_object_unref (panel.widget);
  late (reading ({ 1, 0, 0 }));
  if (editor.current () != edited)
    return 13;
}
