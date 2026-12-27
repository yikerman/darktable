/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/bilat/settings.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/libs/modulegroups.hpp"

#include <fstream>

using namespace dt;
using ops::bilat_mode;
using ops::bilat_settings;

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
  if (actions.send (editor.id (), add_instance{ { id, bilat_settings{} } })
      != action_result::changed)
    return 1;
  const instance_id other{ 2 };
  if (actions.send (editor.id (),
                    add_instance{ { other, defaults ("sigmoid") } })
      != action_result::changed)
    return 16;
  const auto read = [&]
    { return editor.current ()->stack.front ().params.as<bilat_settings> (); };
  auto *host = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  auto *window = GTK_WINDOW (gtk_window_new ());
  gtk_window_set_child (window, GTK_WIDGET (host));
  gtk::owned<GtkWidget> detail, mode;
  {
    panel_stack panels (host, store, image, events, {}, 0, editor_panels (),
                        {});
    gtk_window_present (window);
    if (!panels.focus (id))
      return 2;
    mode = gtk::hold (panels.field (id, "mode"));
    detail = gtk::hold (panels.field (id, "detail"));
    auto *coarseness = gtk_widget_get_next_sibling (detail.get ());
    auto *contrast = gtk_widget_get_next_sibling (coarseness);
    auto *highlights = gtk_widget_get_next_sibling (contrast);
    auto *shadows = gtk_widget_get_next_sibling (highlights);
    auto *midtone = panels.field (id, "midtone");
    auto select = [&] (bilat_mode selection)
      {
        gtk_drop_down_set_selected (GTK_DROP_DOWN (mode.get ()),
                                    unsigned (selection));
      };
    auto set = [] (GtkWidget *slider, double value)
      { gtk_spin_button_set_value (bauhaus::entry (slider), value); };
    auto get = [] (GtkWidget *slider)
      { return gtk_spin_button_get_value (bauhaus::entry (slider)); };

    const auto visible = [&] (bool grid)
      {
        return gtk_widget_get_visible (coarseness) == grid
               && gtk_widget_get_visible (contrast) == grid
               && gtk_widget_get_visible (highlights) != grid
               && gtk_widget_get_visible (shadows) != grid
               && gtk_widget_get_visible (midtone) != grid;
      };

    if (get (detail.get ()) != 125 || get (highlights) != 50
        || get (shadows) != 50 || get (midtone) != .5 || !visible (false))
      return 3;
    for (const auto &[shown, stored] :
         { std::pair{ 0., 0.f }, { 500., 5.f }, { 125., 1.25f } })
      {
        set (detail.get (), shown);
        if (read ().detail != stored)
          return 4;
      }

    set (shadows, 37);
    set (highlights, 109);
    set (midtone, .32);
    select (bilat_mode::grid);
    if (read ().sigma_s != 50 || read ().sigma_r != 20 || !visible (true))
      return 5;
    set (coarseness, 67);
    set (contrast, 45);
    select (bilat_mode::laplacian);
    if (read ().sigma_s != .37f || read ().sigma_r != 1.09f
        || read ().midtone != .32f || !visible (false))
      return 6;
    if (actions.send (editor.id (), set_enabled{ other, false })
        != action_result::changed)
      return 17;
    select (bilat_mode::grid);
    if (read ().sigma_s != 67 || read ().sigma_r != 45)
      return 7;
    const auto before_changed_reset = editor.revisions ().size ();
    if (!panels.reset (id) || read () != bilat_settings{}
        || editor.revisions ().size () != before_changed_reset + 1
        || get (shadows) != 50 || get (highlights) != 50 || !visible (false))
      return 8;
    select (bilat_mode::grid);
    if (read ().sigma_s != 50 || read ().sigma_r != 20)
      return 9;
    set (coarseness, 73);
    select (bilat_mode::laplacian);
    const auto before_reset = editor.current ();
    const auto revisions = editor.revisions ().size ();
    if (panels.reset (id) || before_reset != editor.current ()
        || revisions != editor.revisions ().size ())
      return 18;
    select (bilat_mode::grid);
    if (read ().sigma_s != 50 || read ().sigma_r != 20)
      return 19;
    set (coarseness, 83);
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || get (coarseness) != 50 || read ().sigma_s != 50)
      return 10;
    gtk_test_widget_wait_for_draw (mode.get ());
    const auto preset = [&] (guint index, std::string_view expected)
      {
        auto *popup = panels.menu (id);
        if (!popup)
          return false;
        auto *model
            = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
        g_autofree char *label = nullptr;
        return g_menu_model_get_item_attribute (
                   model, index, G_MENU_ATTRIBUTE_LABEL, "s", &label)
               && label == expected
               && gtk_widget_activate_action (GTK_WIDGET (popup),
                                              "prompt.activate", "u", index);
      };
    if (!preset (1, "clarity") || read ().detail != 1.33f
        || read ().sigma_s != 0 || read ().sigma_r != 0
        || get (detail.get ()) != 133)
      return 11;
    if (!preset (2, "HDR local tone-mapping") || read ().detail != 2
        || read ().midtone != .25f || get (midtone) != .25)
      return 12;
    if (actions.send (editor.id (), undo{}) != action_result::changed
        || read ().detail != 1.33f || get (detail.get ()) != 133)
      return 13;
  }
  const auto before = editor.current ();
  gtk_spin_button_set_value (bauhaus::entry (detail.get ()), 300);
  gtk_drop_down_set_selected (GTK_DROP_DOWN (mode.get ()), 0);
  gtk_window_destroy (window);
  if (editor.dragging () || before != editor.current ()
      || !image->document.save (store, events))
    return 14;
  const auto reopened = document_session::open (store, version);
  if (*reopened.editor.current () != *before)
    return 15;
}
