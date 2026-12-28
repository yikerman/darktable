/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/negadoctor/pick.h"
#include "tests/unit/COLOR_BOUNDARY/check.h"
#include "tests/unit/RECIPES/menu.h"
#include "tests/unit/support/operations.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/panels/operation_gui.hpp"

#include <cmath>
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
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &editor = image->document.editor;
  auto &actions = image->actions;
  const instance_id id{ 8 };
  actions.send (editor.id (), add_instance{ { id, defaults ("negadoctor") } });
  auto read = [&]
    {
      return editor.current ()
          ->stack.front ()
          .params.as<negadoctor_settings> ();
    };
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (box));
  sample_receiver receive;
  {
    panel_stack panels (box, store, image, events, {}, 0, editor_panels (), {},
                        {},
                        [&] (picker_control control, prepare_sample prepare)
                          {
                            if (control.id == id
                                && control.space == measurement_space::working)
                              receive = prepare ();
                          });
    gtk_window_present (window);
    if (!panels.focus (id))
      return 1;
    auto *stock = panels.control (id);
    gtk_test_widget_wait_for_draw (stock);
    auto *tabs = GTK_NOTEBOOK (gtk_widget_get_next_sibling (stock));
    if (gtk_notebook_get_n_pages (tabs) != 3)
      return 2;
    const auto field
        = [&] (const char *key) { return panels.field (id, key); };
    const auto value = [&] (const char *key)
      { return gtk_spin_button_get_value (bauhaus::entry (field (key))); };
    auto *group = gtk_widget_get_parent (field ("base_red"));
    auto *row = gtk_widget_get_prev_sibling (group);
    auto *base = GTK_COLOR_DIALOG_BUTTON (gtk_widget_get_first_child (row));
    const auto save = [&]
      {
        if (!image->document.save (store, events))
          g_error ("save failed");
        return document_session::open (store, version)
            .editor.current ()
            ->stack.front ()
            .params;
      };
    gtk_spin_button_set_value (bauhaus::entry (field ("shadows_red")), 1.3);
    gtk_spin_button_set_value (bauhaus::entry (field ("illuminant_blue")), .8);
    const auto before = read ();
    const GdkRGBA color{ .75f, .5f, .125f, 1 };
    gtk_color_dialog_button_set_rgba (base, &color);
    auto expected = before;
    expected.base = { .75f, .5f, .125f };
    if (read () != expected || value ("base_red") != 75
        || value ("base_green") != 50 || value ("base_blue") != 12.5
        || save () != operation_values (expected))
      return 3;
    actions.send (editor.id (), undo{});
    if (read () != before || value ("base_red") != 100
        || std::abs (value ("base_green") - 45) > 1e-4
        || value ("base_blue") != 25)
      return 4;
    if (!panels.reset (id) || read () != negadoctor_settings{})
      return 5;
    auto *button = gtk_widget_get_last_child (row);
    g_signal_emit_by_name (button, "clicked");
    if (!receive)
      return 6;
    const auto stale = receive;
    auto *dmax = gtk_widget_get_last_child (field ("dmax"));
    g_signal_emit_by_name (dmax, "clicked");
    stale ({ { { .42f, .32f, .21f }, {}, {} } });
    if (read () != negadoctor_settings{})
      return 7;
    const auto unpicked = editor.current ();
    receive ({ { { .5f, .2f, .1f }, { 0, 0, 0 }, { 1, 1, 1 } } });
    const auto loaded = save ();
    if (value ("dmax") != 6 || read ().dmax != 6 || loaded.get ("dmax") != 6)
      return 8;
    auto input = image_buffer::allocate (
        { 0, 0, 1, 1 }, { color_model::rgb, channel_role::alpha });
    for (int c = 0; c < 4; ++c)
      input (0, 0, c) = .01f;
    const auto print = [&] (const operation_values &p)
      {
        const auto out
            = cases::apply (p, input, backend::cpu, memory_budget{ 4096 });
        return out.pixels (0, 0, 0);
      };
    cases::close (print (loaded), .14014636, 1e-6);
    actions.send (editor.id (), undo{});
    cases::check (editor.current () == unpicked
                  && value ("dmax") == read ().dmax);
    cases::close (print (read ()), .67832177, 1e-6);
    actions.send (editor.id (), redo{});
    cases::check (value ("dmax") == 6 && loaded == read ());
    cases::close (print (read ()), .14014636, 1e-6);
    const picker_values sample{ { .24f, .09f, .07f },
                                { .01f, .01f, .01f },
                                { .9f, .4f, .2f } };
    const auto check_pick = [&] (GtkWidget *widget, film_pick pick)
      {
        const auto original = read ();
        g_signal_emit_by_name (gtk_widget_get_last_child (widget), "clicked");
        receive ({ sample });
        if (read () == original
            || read () != sample_film (original, pick, sample))
          g_error ("wrong film pick %d", int (pick));
        actions.send (editor.id (), undo{});
        if (read () != original)
          g_error ("wrong film pick undo");
      };
    check_pick (row, film_pick::base);
    check_pick (field ("offset"), film_pick::offset);
    gtk_notebook_set_current_page (tabs, 1);
    auto *low = gtk_widget_get_prev_sibling (field ("shadows_red"));
    auto *high = gtk_widget_get_prev_sibling (field ("illuminant_red"));
    check_pick (low, film_pick::shadows);
    check_pick (high, film_pick::illuminant);
    const GdkRGBA orange{ 1, .5f, 0, 1 };
    for (auto *w : { low, high })
      {
        gtk_color_dialog_button_set_rgba (
            GTK_COLOR_DIALOG_BUTTON (gtk_widget_get_first_child (w)), &orange);
        const auto p = read ();
        if ((w == low ? p.shadows : p.illuminant)
            != negadoctor_settings::rgb{ 1, 1.5f, 2 })
          return 10;
        actions.send (editor.id (), undo{});
      }
    gtk_notebook_set_current_page (tabs, 2);
    check_pick (field ("black"), film_pick::black);
    check_pick (field ("ev"), film_pick::exposure);
    // at zero bias and paper black, a channel at or above the film
    // base gives a nonpositive denominator for the entire exposure pick
    const negadoctor_settings clear{ .base = { 1, 1, 1 },
                                     .offset = 0,
                                     .black = 0 };
    actions.send (editor.id (), replace_settings{ id, clear });
    actions.send (editor.id (), set_enabled{ id, false });
    const auto disabled = editor.current ();
    for (const float red : { 1.f, 1.5f })
      {
        const std::array area{ red, .1f, .01f };
        g_signal_emit_by_name (gtk_widget_get_last_child (field ("ev")),
                               "clicked");
        receive ({ { area, area, area } });
        cases::check (editor.current () == disabled
                      && value ("ev") == clear.ev);
      }
    actions.send (editor.id (), undo{});
    cases::check (editor.current ()->stack.front ().enabled
                  && read () == clear);
    gtk_notebook_set_current_page (tabs, 0);
    for (const auto &choice : operation ("negadoctor").presets)
      {
        const auto preset_values = preset ("negadoctor", choice);
        if (!cases::activate_preset (panels.menu (id), choice.label)
            || save () != preset_values
            || read () != preset_values.as<negadoctor_settings> ())
          return 11;
      }
    auto *mono = gtk_widget_get_next_sibling (group);
    if (gtk_widget_get_visible (group) || !gtk_widget_get_visible (mono)
        || field ("base_red") != mono)
      return 12;
    gtk_spin_button_set_value (bauhaus::entry (mono), 60);
    if (read ().base != negadoctor_settings::rgb{ .6f, .6f, .6f })
      return 13;
    actions.send (editor.id (), undo{});
    if (read ().base != negadoctor_settings::rgb{ 1, 1, 1 })
      return 14;
    g_signal_emit_by_name (button, "clicked");
  }
  const auto saved = editor.current ();
  receive ({ { { .5f, .2f, .1f }, {}, {} } });
  gtk_window_destroy (window);
  if (editor.current () != saved)
    return 15;
}
