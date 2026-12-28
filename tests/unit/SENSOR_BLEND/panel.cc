/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "codecs/render_assets.h"
#include "ops/hotpixels/settings.h"
#include "ops/rasterfile/settings.h"
#include "ops/rawdenoise/settings.h"
#include "session/prepare_import.h"
#include "tests/unit/OP_demosaic/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/libs/modulegroups.hpp"
#include "ui/masks/editor.hpp"

#include <source_location>

using namespace dt;
using namespace dt::ops;

namespace
{
void
_check (bool ok, std::source_location at = std::source_location::current ())
{
  if (!ok)
    g_error ("failed at %u", at.line ());
}

GtkWidget *
_find (GtkWidget *widget, std::string_view name)
{
  const auto *tip = gtk_widget_get_tooltip_text (widget);
  if ((tip && name == tip) || name == gtk_widget_get_name (widget)
      || (name == "menu" && GTK_IS_POPOVER_MENU (widget)))
    return widget;
  for (auto *w = gtk_widget_get_first_child (widget); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *found = _find (w, name))
      return found;
  return nullptr;
}
}

int
main ()
{
  const cases::profile paths;
  gtk_init ();
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers{ 1 };
  const auto path = paths.output / "raw.dng";
  cases::write_mosaic (path, false);
  const auto version
      = import_photos (store, events, std::array{ prepare_import (path) })
            .front ();
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &doc = image->document;
  auto &session = doc.editor;
  const auto send = [&] (edit_command change)
    {
      _check (image->actions.send (session.id (), std::move (change))
              == action_result::changed);
    };
  constexpr instance_id file{ 21 }, hot{ 22 }, raw{ 23 };
  const auto asset = [&] (int width, float amount)
    {
      auto gray = image_buffer::allocate (
          { 0, 0, width, 1 }, { color_model::none, channel_role::coverage });
      for (int x = 0; x < width; ++x)
        gray (x, 0) = amount;
      return rasterfile_settings{ .source = doc.own (encode_raster (gray)),
                                  .width = width,
                                  .height = 1 };
    };
  const auto first = asset (2, .25f), second = asset (3, .75f);
  send (add_default{ { file, first } });
  send (add_default{ { hot, hotpixels_settings{} } });
  send (add_default{ { raw, rawdenoise_settings{} } });
  const auto original = std::make_shared<decoded_image> (
      decode_original (*session.current (), doc.resources));
  auto *window = GTK_WINDOW (gtk_window_new ());
  auto *parent = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (window, GTK_WIDGET (parent));
  auto view = std::make_shared<render_view> (session.id (), view_id{ 1 });
  auto canvas = gtk::hold (image_canvas ("image", view, original));
  {
    mask_editor editor (canvas.get (), image, events, store, workers, original,
                        view, std::make_shared<render_dispatch> (), [] {});
    std::map<instance_id, GtkWidget *> bars;
    panel_stack stack (parent, store, image, events, {}, 0, editor_panels (),
                       {}, {}, {}, original, {},
                       { .blend =
                             [&] (GtkBox *head, GtkBox *body, instance_id id)
                           {
                             bars[id] = GTK_WIDGET (body);
                             editor.attach (head, body, id);
                           } },
                       &workers);
    editor.place (stack.mask_tools ());
    gtk_window_present (window);
    const auto settle = [&]
      {
        while (g_main_context_iteration (nullptr, false))
          {
          }
        gtk_test_widget_wait_for_draw (GTK_WIDGET (window));
      };
    settle ();
    _check (!bars.contains (file) && bars.contains (hot)
            && bars.contains (raw));
    for (const auto &op : session.current ()->stack)
      if (op.params.name == "highlights")
        _check (bars.contains (op.id));
    auto *bar = bars.at (raw);
    const auto click = [&] (std::string_view name)
      {
        auto *button = _find (bar, name);
        _check (button);
        g_signal_emit_by_name (button, "clicked");
        settle ();
      };
    _check (stack.focus (raw));
    click ("blending and masks");
    auto *show = _find (bar, "show mask");
    _check (show && !gtk_widget_get_sensitive (show));
    _check (!_find (bar, "mask-channel-R") && _find (bar, "mask-circle"));
    auto *reverse = _find (bar, "reverse");
    _check (reverse);
    auto *drop = GTK_DROP_DOWN (gtk_widget_get_prev_sibling (reverse));
    auto *list = gtk_drop_down_get_model (drop);
    _check (g_list_model_get_n_items (list) == 16);
    gtk_drop_down_set_selected (drop, 10);
    settle ();
    click ("reverse");
    auto current = [&] { return *find_instance (*session.current (), raw); };
    _check (current ().mode
            == (DEVELOP_BLEND_OVERLAY | DEVELOP_BLEND_REVERSE));
    auto *mode = gtk_widget_get_parent (_find (bar, "reverse"));
    auto *opacity = gtk_widget_get_next_sibling (mode);
    gtk_spin_button_set_value (bauhaus::entry (opacity), 50);
    settle ();
    _check (current ().opacity == .5f);
    auto *import = _find (bar, "import mask");
    _check (import);
    g_signal_emit_by_name (import, "clicked");
    auto *popup = _find (import, "menu");
    _check (popup);
    auto *model = gtk_popover_menu_get_menu_model (GTK_POPOVER_MENU (popup));
    std::optional<unsigned> choice;
    for (int i = 0; i < g_menu_model_get_n_items (model); ++i)
      {
        g_autofree char *label = nullptr;
        _check (g_menu_model_get_item_attribute (
            model, i, G_MENU_ATTRIBUTE_LABEL, "s", &label));
        if (std::string_view (label).starts_with (
                "add raster mask - external raster masks"))
          choice = i;
      }
    _check (choice
            && gtk_widget_activate_action (popup, "prompt.activate", "u",
                                           *choice));
    settle ();
    const auto linked = session.current ();
    const auto coverage = present (current ().coverage);
    const auto child = std::get<mask_group> (linked->masks.at (coverage).value)
                           .members.back ()
                           .child;
    _check (linked->masks.at (child).producer == file
            && std::holds_alternative<operation_raster> (
                linked->masks.at (child).value));
    send (replace_settings{ file, second });
    const auto replaced = session.current ();
    _check (replaced->masks == linked->masks
            && current ().coverage == coverage);
    _check (stack.reset (file));
    _check (session.current ()->masks == linked->masks);
    send (undo{});
    _check (session.current () == replaced);
    send (undo{});
    _check (session.current () == linked);
    send (redo{});
    _check (doc.save (store, events));
    _check (*read_document (store, version).root == *replaced);
  }
  gtk_window_destroy (window);
}
