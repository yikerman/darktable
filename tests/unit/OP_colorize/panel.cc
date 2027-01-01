/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/support/operations.h"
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
  const instance_id id{ 1 };
  actions.send (editor.id (), add_instance{ { id, defaults ("colorize") } });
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
  const auto definition
      = std::ranges::find (editor_panels (), std::string_view ("colorize"),
                           &panel_definition::name);
  if (definition == editor_panels ().end ())
    return 1;
  auto panel = definition->build (context, id);
  auto quick = definition->quick (context, id);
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

  auto *hue = panel.primary;
  auto *sat = field_control (panel, "saturation");
  auto *lightness = gtk_widget_get_next_sibling (sat);
  auto *mix = gtk_widget_get_next_sibling (lightness);
  const auto check_text = [] (GtkWidget *slider, const char *expected)
    {
      gtk_test_accessible_assert_property (bauhaus::track (slider),
                                           GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT,
                                           expected);
    };
  for (auto *slider : { hue, quick.primary })
    {
      gtk_test_accessible_assert_property (
          bauhaus::track (slider), GTK_ACCESSIBLE_PROPERTY_LABEL, "hue");
      check_text (slider, "0.00°");
    }
  check_text (sat, "50%");
  for (auto *slider : { lightness, mix })
    check_text (slider, "50.00%");
  auto *button = gtk_widget_get_last_child (hue);
  if (!GTK_IS_BUTTON (button) || gtk_widget_get_next_sibling (mix))
    return 11;
  gtk_spin_button_set_value (bauhaus::entry (hue), 180);
  auto values = [&] { return editor.current ()->stack.front ().params; };
  if (values ().get ("hue") != .5f
      || gtk_spin_button_get_value (bauhaus::entry (quick.primary)) != 180)
    return 2;
  gtk_spin_button_set_value (bauhaus::entry (sat), 80);
  gtk_spin_button_set_value (bauhaus::entry (lightness), 40);
  gtk_spin_button_set_value (bauhaus::entry (mix), 87);
  if (values ().get ("saturation") != .8f)
    return 3;
  const auto before = editor.current ();
  g_signal_emit_by_name (button, "clicked");
  if (armed.button != button || armed.id != id
      || armed.extent != sample_extent::point
      || armed.space != measurement_space::linear_rec709)
    return 4;
  // linear Rec.709 converted to sRGB (.22091636, .46135613, .63425274)
  const auto first = prepare ();
  first (reading ({ .04f, .18f, .36f }));
  if (std::abs (values ().get ("hue") - .56971586f) > 1e-5f
      || std::abs (values ().get ("saturation") - .48333876f) > 1e-5f
      || values ().get ("lightness") != 40
      || values ().get ("source_mix") != 87
      || std::abs (gtk_spin_button_get_value (bauhaus::entry (hue))
                   - 205.09771)
             > .001)
    g_error ("picked hue %g, saturation %g", values ().get ("hue"),
             values ().get ("saturation"));
  const auto after = editor.current ();
  const auto undone = prepare ();
  actions.send (editor.id (), undo{});
  undone (reading ({ 1, 0, 0 }));
  if (editor.current () != before)
    return 6;
  actions.send (editor.id (), redo{});
  if (editor.current () != after || !doc.save (store, events))
    return 7;
  if (*document_session::open (store, version).editor.current () != *after)
    return 8;

  auto *quick_picker = gtk_widget_get_last_child (quick.primary);
  g_signal_emit_by_name (quick_picker, "clicked");
  prepare () (reading ({ .18f, .18f, .18f }));
  if (values ().get ("hue") != 0 || values ().get ("saturation") != 0)
    return 12;
  const auto neutral = editor.current ();
  // preserve the hue of extended sRGB (-.1292, .4845292, 1.121871)
  prepare () (reading ({ -.01f, .2f, 1.3f }));
  if (std::abs (values ().get ("hue") - .58490616f) > 1e-5f
      || values ().get ("saturation") != 1)
    return 13;

  const auto tint = editor.current ();
  auto lab = image_buffer::allocate (
      { 0, 0, 1, 1 }, { color_model::lab, channel_role::alpha });
  lab (0, 0, 0) = 50;
  lab (0, 0, 1) = lab (0, 0, 2) = 0;
  lab (0, 0, 3) = 1;
  const auto verify
      = [&] (const valid_edit &root, const char *percent, double lightness)
    {
      check_text (sat, percent);
      const auto result = cases::apply (root->stack.front ().params, lab,
                                        backend::cpu, memory_budget{ 4096 });
      cases::close (result.pixels (0, 0, 0), lightness, 4e-6);
    };
  // D50 L* for linear Rec.709 (0, .8 * (4 - 6 * hue), .8) and neutral .4
  verify (tint, "100%", 64.147717);
  actions.send (editor.id (), undo{});
  cases::check (editor.current () == neutral);
  verify (neutral, "0%", 69.469531);
  actions.send (editor.id (), redo{});
  cases::check (editor.current () == tint && doc.save (store, events));
  const auto reopened
      = document_session::open (store, version).editor.current ();
  cases::check (*reopened == *tint);
  verify (reopened, "100%", 64.147717);

  bauhaus::reset (hue);
  if (values ().get ("hue") != 0 || values ().get ("source_mix") != 87)
    return 9;
  g_signal_emit_by_name (button, "clicked");
  const auto detached = editor.current ();
  const auto late = prepare ();
  connection.reset ();
  quick.unbind ();
  panel.unbind ();
  gtk_spin_button_set_value (bauhaus::entry (hue), 270);
  g_object_unref (quick.widget);
  g_object_unref (panel.widget);
  late (reading ({ 0, 0, 1 }));
  if (editor.current () != detached)
    return 10;
}
