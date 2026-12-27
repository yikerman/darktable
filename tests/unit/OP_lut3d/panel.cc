/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ops/lut3d/settings.h"
#include "runtime/photo.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/profile.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/settings.hpp"
#include "ui/libs/modulegroups.hpp"

#include <fstream>
#include <source_location>

using namespace dt;

namespace
{
using lut = ops::lut3d_settings;
void
_wait (auto ready, std::source_location at = std::source_location::current ())
{
  const auto end = g_get_monotonic_time () + 5 * G_TIME_SPAN_SECOND;
  do
    {
      while (g_main_context_iteration (nullptr, false))
        {
        }
      if (ready ())
        return;
      g_usleep (1000);
    }
  while (g_get_monotonic_time () < end);
  throw std::runtime_error ("timed out at line "
                            + std::to_string (at.line ()));
}

GtkWidget *
_child (GtkWidget *root, GType type)
{
  if (G_TYPE_CHECK_INSTANCE_TYPE (root, type))
    return root;
  for (auto *w = gtk_widget_get_first_child (root); w;
       w = gtk_widget_get_next_sibling (w))
    if (auto *search = _child (w, type))
      return search;
  return nullptr;
}
}

int
main ()
{
  cases::profile paths;
  gtk_init ();
  catalog_store store (paths.database);
  edit_events events;
  work_queue workers;
  const auto source = paths.output / "image.tif";
  cases::write_chart (source);
  const auto version = import_source (store, events, source);
  auto image = std::make_shared<bound_image> (store, version, events);
  auto &doc = image->document;
  constexpr instance_id id{ 1 };
  const auto send = [&] (edit_command command)
    {
      if (image->actions.send (doc.editor.id (), std::move (command))
          != action_result::changed)
        throw std::runtime_error ("expected an edit");
    };
  const auto read
      = [&] { return doc.editor.current ()->stack.back ().params.as<lut> (); };
  const auto sample = [&] (const std::string &dir)
    {
      std::filesystem::create_directory (paths.output / dir);
      const auto file = dir + "/match.cube";
      const auto path = paths.output / file;
      std::ofstream (path)
          << "LUT_3D_SIZE 2\n0 0 0\n1 0 0\n0 1 0\n1 1 0\n0 0 1\n1 0 1\n0 1 1\n"
          << (dir == "one" ? "1 1 1" : "0 0 0");
      const auto table = ops::read_lut3d (path);
      return lut{ .cube = doc.own (table.cube),
                  .level = table.level,
                  .filepath = file };
    };
  const auto first = sample ("one"), second = sample ("two");
  send (add_default{ { id, first } });
  const auto config = paths.config / "preferences.ini";
  {
    settings_store s (config);
    s.set_text ("plugins/darkroom/lut3d", "def_path", paths.output.string ());
    s.save ();
  }
  settings_store settings (config);
  auto *host = GTK_WINDOW (gtk_window_new ());
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0));
  gtk_window_set_child (host, GTK_WIDGET (box));
  gtk_window_present (host);
  gtk::owned<GtkDropDown> held;
  {
    auto original = std::make_shared<decoded_image> (
        decode_original (*doc.editor.current (), doc.resources));
    panel_stack stack (box, store, image, events, {}, 0, editor_panels (), {},
                       {}, {}, original, {}, { .preferences = &settings },
                       &workers);
    if (!stack.focus (id) || stack.focused () != id)
      return 1;
    auto *button = stack.control (id);
    gtk_test_accessible_assert_property (GTK_ACCESSIBLE (button),
                                         GTK_ACCESSIBLE_PROPERTY_LABEL,
                                         "select LUT file");
    auto *files = GTK_DROP_DOWN (gtk_widget_get_next_sibling (button));
    held = gtk::hold (files);
    const auto selected = [&]
      {
        auto *item = gtk_drop_down_get_selected_item (files);
        return item ? std::string (gtk_string_object_get_string (
                          GTK_STRING_OBJECT (item)))
                    : std::string{};
      };
    _wait ([&] { return selected () == first.filepath; });
    send (replace_settings{ id, second });
    _wait (
        [&]
          {
            return selected () == second.filepath
                   && g_list_model_get_n_items (
                          gtk_drop_down_get_model (files))
                          == 2;
          });
    auto *search
        = GTK_EDITABLE (_child (GTK_WIDGET (files), GTK_TYPE_SEARCH_ENTRY));
    auto *view
        = GTK_LIST_VIEW (_child (GTK_WIDGET (files), GTK_TYPE_LIST_VIEW));
    const auto filtered = [&]
      {
        return g_list_model_get_n_items (
            G_LIST_MODEL (gtk_list_view_get_model (view)));
      };
    gtk_editable_set_text (search, "one/");
    _wait ([&] { return filtered () == 1; });
    gtk_editable_set_text (search, "");
    _wait ([&] { return filtered () == 2; });
    if (selected () != second.filepath || read () != second)
      return 2;
    gtk_drop_down_set_selected (files, 0);
    _wait ([&] { return read () == first; });
    gtk_drop_down_set_selected (GTK_DROP_DOWN (stack.field (id, "colorspace")),
                                5);
    gtk_drop_down_set_selected (
        GTK_DROP_DOWN (stack.field (id, "interpolation")), 2);
    if (read ().colorspace != lut::space::prophoto
        || read ().interpolation != lut::method::pyramid)
      return 3;
    if (!stack.reset (id) || read () != lut{}
        || gtk_widget_get_sensitive (GTK_WIDGET (files)))
      return 4;
    send (undo{});
    _wait ([&] { return selected () == first.filepath; });
    send (replace_settings{ id, second });
    _wait ([&] { return selected () == second.filepath; });
    if (ops::lut3d_gmic ())
      {
        const auto file = paths.output / "multi.gmz";
        std::filesystem::copy_file (DT_GMZ_FIXTURE, file);
        const auto archive = ops::read_lut3d (file);
        const lut compressed{ .cube = doc.own (archive.cube),
                              .level = archive.level,
                              .filepath = "multi.gmz",
                              .lutname = "identity" };
        send (replace_settings{ id, compressed });
        auto *query = gtk_widget_get_next_sibling (
            gtk_widget_get_next_sibling (gtk_widget_get_parent (button)));
        auto *scroll = gtk_widget_get_next_sibling (query);
        auto *list = GTK_LIST_BOX (gtk_viewport_get_child (GTK_VIEWPORT (
            gtk_scrolled_window_get_child (GTK_SCROLLED_WINDOW (scroll)))));
        _wait (
            [&]
              { return gtk_list_box_get_row_at_index (list, 2) != nullptr; });
        if (gtk_widget_get_visible (query) || !gtk_widget_get_visible (scroll))
          return 6;
        gtk_list_box_select_row (list,
                                 gtk_list_box_get_row_at_index (list, 1));
        _wait ([&] { return read ().lutname == "invert"; });
        if (read ().cube == compressed.cube)
          return 7;
        send (undo{});
        if (read () != compressed
            || gtk_list_box_get_selected_row (list)
                   != gtk_list_box_get_row_at_index (list, 0))
          return 8;
        send (replace_settings{ id, second });
        _wait ([&] { return selected () == second.filepath; });
      }
    gtk_drop_down_set_selected (files, 0);
  }
  gtk_drop_down_set_selected (held.get (), 1);
  workers.drain ();
  while (g_main_context_iteration (nullptr, false))
    {
    }
  gtk_window_destroy (host);
  return read () == second ? 0 : 5;
}
