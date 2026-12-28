/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/input.h"
#include "ops/profile_gamma/settings.h"
#include "runtime/photo.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/RAW_LAYOUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/panels/operation_gui.hpp"

using namespace dt;
using cases::check;
using ops::profile_gamma_settings;

static void
_panel (const cases::profile &paths, bool raw)
{
  const auto file = paths.output / (raw ? "sensor.dng" : "chart.tif");
  if (raw)
    cases::write_sensor (file, { input_kind::bayer });
  else
    cases::write_chart (file);
  work_queue workers;
  catalog_store store (paths.database);
  edit_events events;
  const auto version = import_source (store, events, file);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const auto original = std::make_shared<const decoded_image> (
      decode_source (present (pinned_source::read (file))));
  editor.apply (initial_edit (*original));
  constexpr instance_id id{ 30 };
  check (actions.send (editor.id (),
                       add_default{ { id, profile_gamma_settings{} } })
         == action_result::changed);
  const auto read = [&]
    {
      return present (find_instance (*editor.current (), id))
          .params.as<profile_gamma_settings> ();
    };
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (host));
  sample_receiver pending;
  {
    panel_stack panels (
        host, store, image, events, {}, 0, editor_panels (), {}, {},
        [&] (picker_control control, prepare_sample prepare)
          {
            check (id == control.id
                   && control.space == measurement_space::input_rgb);
            pending = prepare ();
          },
        original, {}, {}, &workers);
    gtk_window_present (window);
    check (panels.focus (id));
    auto *mode = GTK_DROP_DOWN (panels.control (id));
    auto *gray = panels.field (id, "grey_point");
    auto *linear = panels.field (id, "linear");
    auto *gamma = panels.field (id, "gamma");
    auto *safety = panels.field (id, "security_factor");
    auto *black = panels.field (id, "shadows_range");
    auto *range = panels.field (id, "dynamic_range");
    auto *auto_tune = gtk_widget_get_next_sibling (safety);
    check (gtk_widget_get_visible (gray) && !gtk_widget_get_visible (gamma));
    const auto position = [&]
      {
        auto *row = GTK_WIDGET (mode);
        while (!gtk_widget_has_css_class (row, "module"))
          row = gtk_widget_get_parent (row);
        int index = 0;
        while ((row = gtk_widget_get_prev_sibling (row)))
          ++index;
        return index;
      };
    const auto before = position ();
    check (actions.send (editor.id (), set_enabled{ id, false })
           == action_result::changed);
    check (position () == before + int (raw));
    const auto disabled = editor.current ();
    gtk_drop_down_set_selected (mode, 1);
    check (position () == before && read ().mode == ops::transfer_mode::gamma
           && present (find_instance (*editor.current (), id)).enabled);
    actions.send (editor.id (), undo{});
    check (editor.current () == disabled
           && gtk_drop_down_get_selected (mode) == 0);
    actions.send (editor.id (), undo{});
    check (position () == before);

    gtk_drop_down_set_selected (mode, 1);
    check (read ().mode == ops::transfer_mode::gamma
           && gtk_widget_get_visible (linear) && gtk_widget_get_visible (gamma)
           && !gtk_widget_get_visible (gray)
           && !gtk_widget_get_visible (auto_tune));
    gtk_spin_button_set_value (bauhaus::entry (linear), .3214);
    check (read ().linear == .3214f);
    check (panels.reset (id) && read () == profile_gamma_settings{});

    const auto set_safety = [&] (double percent)
      { gtk_spin_button_set_value (bauhaus::entry (safety), percent); };
    const auto shown = [] (GtkWidget *field)
      { return gtk_spin_button_get_value (bauhaus::entry (field)); };
    const auto initial = editor.current ();
    for (const float invalid : { -101.f, 101.f })
      {
        const auto malformed
            = profile_gamma_settings{ .security_factor = invalid };
        check (actions.send (editor.id (), replace_settings{ id, malformed })
                   == action_result::rejected
               && editor.current () == initial);
      }
    set_safety (101);
    check (shown (safety) == 100 && shown (black) == -10 && shown (range) == 20
           && read ().dynamic_range == 20 && read ().shadows_range == -10);
    actions.send (editor.id (), undo{});
    check (editor.current () == initial);
    set_safety (-101);
    check (read ().dynamic_range == .01f && read ().shadows_range == 0
           && shown (safety) == -100 && shown (range) == .01
           && shown (black) == 0);
    check (image->document.save (store, events));
    auto saved = document_session::open (store, version);
    check (*saved.editor.current () == *editor.current ());
    auto restored
        = present (find_instance (*saved.editor.current (), id)).params;
    restored.patch ({ { "security_factor", 0.f } });
    check (restored == operation_values (profile_gamma_settings{}));

    set_safety (0);
    check (read () == profile_gamma_settings{});
    set_safety (-100);
    gtk_spin_button_set_value (bauhaus::entry (range), 8);
    set_safety (0);
    check (read ().dynamic_range == 8 && read ().shadows_range == 0);
    gtk_spin_button_set_value (bauhaus::entry (black), -12);
    set_safety (100);
    check (read ().shadows_range == -16);
    const operation_shortcut step{ GDK_KEY_v,       {}, id, "profile_gamma",
                                   "dynamic_range", -1 };
    check (activate_shortcut ({ &step, 1 }, GDK_KEY_v, {}, editor, actions));
    const auto width = read ().dynamic_range;
    check (width < 16);
    set_safety (0);
    check (read ().shadows_range == -8 && read ().dynamic_range == width / 2);
    set_safety (100);
    const auto preset_name = raw ? "sensor black" : "RGB black";
    save_preset (store, preset_name,
                 { profile_gamma_settings{}, { "shadows_range" } });
    check (panels.preset (id, preset_name) && read ().shadows_range == -5);
    set_safety (0);
    check (read ().shadows_range == -2.5f);
    check (panels.reset (id));

    const picker_values sample{ { .2f, .25f, .1f },
                                { .0625f, .05f, .005f },
                                { .3f, .5f, 1.f } };
    const auto pick = [&] (GtkWidget *row)
      {
        g_signal_emit_by_name (gtk_widget_get_last_child (row), "clicked");
        check (bool (pending));
      };
    pick (gray);
    pending ({ sample });
    check (read ().grey_point == 25 && read ().shadows_range == -5);
    pick (black);
    pending ({ sample });
    check (read ().shadows_range == -2 && read ().dynamic_range == 10);
    pick (range);
    pending ({ sample });
    check (read ().dynamic_range == 4);
    check (panels.reset (id));
    set_safety (50);
    const auto unmapped = editor.current ();
    pick (auto_tune);
    pending ({ sample });
    check (read ().grey_point == 25 && read ().shadows_range == -3
           && read ().dynamic_range == 6);
    actions.send (editor.id (), undo{});
    check (editor.current () == unmapped);
    set_safety (0);
    pick (auto_tune);
    pending ({ { sample.mean, sample.mean, sample.mean } });
    check (read ().grey_point == 25 && read ().dynamic_range == .01f
           && shown (gray) == 25 && shown (black) == 0
           && shown (range) == .01);
    pick (gray);
    const auto first = pending;
    pick (black);
    const auto same = editor.current ();
    first ({});
    check (editor.current () == same);
    check (image->document.save (store, events));
  }
  gtk_window_destroy (window);
  const auto at_close = editor.current ();
  pending ({ {} });
  check (editor.current () == at_close);
  check (*document_session::open (store, version).editor.current ()
         == *at_close);
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  _panel (paths, false);
  _panel (paths, true);
}
