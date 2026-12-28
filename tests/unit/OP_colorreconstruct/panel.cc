/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/edit_style.h"
#include "ops/colorreconstruct/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

#include <fstream>

using namespace dt;
using namespace dt::ops;
using namespace std::string_view_literals;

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
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 1 };
  if (actions.send (editor.id (),
                    add_instance{ { id, colorreconstruct_settings{} } })
      != action_result::changed)
    return 1;
  const auto initial = editor.current ();
  const auto read = [&]
    {
      return present (find_instance (*editor.current (), id))
          .params.as<colorreconstruct_settings> ();
    };
  constexpr auto preset_name = "warm priorities";
  save_preset (
      store, preset_name,
      { colorreconstruct_settings{ 85, 12, 40, color_precedence::hue, .125f },
        { "threshold", "spatial", "range", "precedence", "hue" } });

  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, GTK_WIDGET (host));
  GtkWidget *hue;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    auto *threshold = panels.control (id);
    auto *spatial = gtk_widget_get_next_sibling (threshold);
    auto *range = gtk_widget_get_next_sibling (spatial);
    auto *priority = gtk_widget_get_next_sibling (range);
    hue = gtk_widget_get_next_sibling (priority);
    if (gtk_widget_get_visible (hue) || !panels.preset (id, preset_name)
        || !gtk_widget_get_visible (hue)
        || gtk_spin_button_get_value (bauhaus::entry (hue)) != 45
        || present (find_instance (*editor.current (), id)).name
               != preset_name)
      return 3;
    gtk_test_widget_wait_for_draw (bauhaus::track (hue));
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (bauhaus::track (hue)),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL, "hue");
    if (!gtk_widget_grab_focus (bauhaus::track (hue)))
      return 4;
    auto *entry = bauhaus::entry (hue);
    gtk_editable_set_text (GTK_EDITABLE (entry), "180");
    gtk_spin_button_update (entry);
    if (read ().hue != .5f || editor.dragging ())
      return 5;
    const auto changed = editor.current ();
    bauhaus::reset (hue);
    if (read ().hue != .66f || read ().threshold != 85
        || actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != changed)
      return 6;
    auto reset = *initial;
    std::ranges::find (reset.stack, id, &instance::id)->name = preset_name;
    if (!panels.reset (id) || *editor.current () != reset
        || gtk_widget_get_visible (hue)
        || actions.send (editor.id (), undo{}) != action_result::changed
        || editor.current () != changed || !gtk_widget_get_visible (hue))
      return 7;
    g_object_ref (hue);
  }
  const auto saved = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (hue), 60);
  g_object_unref (hue);
  if (saved != editor.current () || !image->document.save (store, events)
      || *document_session::open (store, version).editor.current () != *saved)
    return 8;
  gtk_window_destroy (window);

  const auto gray = paths.output / "gray.dng";
  cases::write_sensor (gray, { input_kind::monochrome });
  const auto versions
      = import_photos (store, events, std::array{ prepare_import (gray) });
  auto mono = std::make_shared<bound_image> (store, versions.front (), events);
  auto &mono_editor = mono->document.editor;
  const instance_id late{ 999 };
  if (mono_editor.current ()->input.kind != input_kind::monochrome
      || mono->actions.send (
             mono_editor.id (),
             add_instance{ { late, colorreconstruct_settings{} } })
             != action_result::changed)
    return 9;
  const auto definitions = editor_panels ();
  const auto definition = std::ranges::find (definitions, "colorreconstruct"sv,
                                             &panel_definition::name);
  if (definition == definitions.end ())
    return 10;
  const panel_context context{ mono_editor, mono->actions, events, {} };
  const auto unavailable
      = gtk::hold (definition->build (context, late).widget);
  return GTK_IS_LABEL (unavailable.get ())
                 && std::string_view (
                        gtk_label_get_text (GTK_LABEL (unavailable.get ())))
                        == "not applicable"
             ? 0
             : 11;
}
