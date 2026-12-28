/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "catalog/photo_groups.h"
#include "ops/exposure/settings.h"
#include "tests/unit/DESK/steps.h"
#include "tests/unit/INPUT/fixtures.h"
#include "tests/unit/support/gtk_x11.h"
#include "tests/unit/support/profile.h"
#include "ui/views/preview.hpp"

#include <format>

using namespace dt;
using namespace dt::cases;

namespace
{
std::vector<guchar>
_hover (desk &d, GtkWidget *row, int size)
{
  gtk_test_widget_wait_for_draw (row);
  auto *root = GTK_WIDGET (d.window ());
  graphene_rect_t bounds;
  check (gtk_widget_compute_bounds (row, root, &bounds));
  const auto scale = gtk_widget_get_scale_factor (row);
  const int x = int ((bounds.origin.x + 20) * scale);
  const int y = int ((bounds.origin.y + bounds.size.height / 2) * scale);
  if (scale == 2)
    send (std::format ("windowmove -- %1 {} {}", 650 - x, 50 - y));
  send (std::format ("windowfocus --sync mousemove --window %1 {} {}", x, y));
  auto tooltip = [root]
    {
      return find (root,
                   [] (GtkWidget *w)
                     {
                       return gtk_widget_get_mapped (w)
                              && !g_strcmp0 (gtk_widget_get_css_name (w),
                                             "tooltip");
                     });
    };
  wait ([&] { return tooltip (); });
  const auto body = gtk::hold (tooltip ());
  auto picture = [&body]
    {
      return find (body.get (),
                   [] (GtkWidget *w) { return GTK_IS_PICTURE (w); });
    };
  wait (
      [&]
        {
          return picture ()
                 && gtk_picture_get_paintable (GTK_PICTURE (picture ()));
        });
  int width, height;
  gtk_widget_get_size_request (gtk_widget_get_parent (picture ()), &width,
                               &height);
  check (width == size && height == size);
  for (const char *text : { "amber", "warm | portrait", "● exposure (0)" })
    check (find (body.get (),
                 [text] (GtkWidget *w)
                   {
                     return GTK_IS_LABEL (w)
                            && !g_strcmp0 (gtk_label_get_text (GTK_LABEL (w)),
                                           text);
                   }));
  auto *texture
      = GDK_TEXTURE (gtk_picture_get_paintable (GTK_PICTURE (picture ())));
  auto *download = gdk_texture_downloader_new (texture);
  gdk_texture_downloader_set_format (download, GDK_MEMORY_R8G8B8A8);
  const auto stride = 4 * gdk_texture_get_width (texture);
  std::vector<guchar> bytes (stride * gdk_texture_get_height (texture));
  gdk_texture_downloader_download_into (download, bytes.data (), stride);
  gdk_texture_downloader_free (download);
  send ("mousemove 10 10");
  wait ([&] { return !tooltip (); });
  return bytes;
}

void
_resize_list (desk &d, GtkWidget *panel, const std::filesystem::path &config)
{
  constexpr auto group = "plugins/lighttable/style";
  constexpr auto key = "windowheight";
  auto *widget
      = find (panel, [] (GtkWidget *w) { return GTK_IS_SCROLLED_WINDOW (w); });
  check (widget);
  auto *scroll = GTK_SCROLLED_WINDOW (widget);
  const auto height = [widget]
    {
      int natural;
      gtk_widget_measure (widget, GTK_ORIENTATION_VERTICAL, -1, nullptr,
                          &natural, nullptr, nullptr);
      return natural;
    };
  const auto wheel = [&] (const std::string &events)
    {
      gtk_test_widget_wait_for_draw (widget);
      graphene_rect_t bounds;
      check (gtk_widget_compute_bounds (widget, GTK_WIDGET (d.window ()),
                                        &bounds));
      const auto scale = gtk_widget_get_scale_factor (widget);
      const auto x = int ((bounds.origin.x + 40) * scale);
      const auto y = int ((bounds.origin.y + 8) * scale);
      send (std::format ("windowmove -- %1 {} {}", 650 - x, 50 - y));
      send (std::format ("windowfocus --sync mousemove --window %1 {} {} {}",
                         x, y, events));
    };
  const auto resize = [&] (int button, int count, const char *expected)
    {
      wheel (std::format ("keydown Shift keydown Alt click --repeat {} "
                          "--delay 12 {} keyup Alt keyup Shift",
                          count, button));
      wait ([&] { return d.settings ().text (group, key, "") == expected; });
    };

  const int sparse = height ();
  wheel ("keydown Shift click 5 keyup Shift keydown Alt click 5 keyup Alt");
  resize (4, 3, "322");
  // the reference rounds its 250 px floor to a whole row
  check (sparse == 260 && height () == sparse);
  check (posted (d, "never show more than 13 lines"));

  const auto style = load_style (d.store (), "amber");
  for (int i = 0; i < 80; ++i)
    save_style (d.store (), std::format ("entry {:02}", i), style.fragment);
  d.changed ();
  wait ([&] { return height () == 338; });
  auto *adjustment = gtk_scrolled_window_get_vadjustment (scroll);
  wheel ("click 5");
  wait ([&] { return gtk_adjustment_get_value (adjustment) > 0; });
  check (d.settings ().text (group, key, "") == "322");
  resize (4, 15, "1");
  check (height () == 26);
  resize (5, 42, "1000");
  check (height () == 1014);
  resize (4, 26, "324");
  check (height () == 338);

  d.settings ().save ();
  check (settings_store (config).text (group, key, "") == "324");
}
}

int
main ()
{
  cases::profile paths;
  g_set_application_name ("darktable");
  g_log_set_writer_func (cases::popup_log, nullptr, nullptr);
  g_autoptr (GtkApplication) app = gtk_application_new (
      "org.darktable.test.modules.styles", G_APPLICATION_NON_UNIQUE);
  check (g_application_register (G_APPLICATION (app), nullptr, nullptr));
  g_object_set (gtk_settings_get_default (), "gtk-enable-animations", false,
                nullptr);
  const auto config = paths.config / "desktop-gtk4.ini";
  cases::desktop d (app, paths.database, config);
  auto &b = d.browse ();
  const auto original = [&] (int orientation)
    {
      const auto path = paths.output / std::format ("{}.tif", orientation);
      write_chart (path, orientation);
      return import_source (d.store (), d.events (), path);
    };
  const auto first = original (1), hidden = original (2), last = original (3);
  group_versions (d.store (), d.events (), std::array{ first, hidden });
  d.filter ({ .group_sources = true });
  wait ([&] { return !d.busy () && b.size () == 2; });
  check (!b.position (hidden));
  auto cell
      = [&] (version_id id) { return browse_cell{ b.generation (), id }; };
  check (b.select (cell (first)));
  for (const auto &[name, ev] :
       { std::pair{ "amber", 1.f }, std::pair{ "blue", -2.f } })
    save_style (d.store (), name,
                checked (validate_fragment (
                    { { { { 1 }, exposure_settings{ ev } } }, {} })),
                {}, { .description = "warm|portrait" });
  check (d.panels ().reveal ("styles"));
  auto *panel = d.panels ().widget ("styles");
  wait ([&] { return button (panel, "apply"); });
  auto *list = GTK_LIST_BOX (
      find (panel, [] (GtkWidget *w) { return GTK_IS_LIST_BOX (w); }));
  wait ([&] { return gtk_list_box_get_row_at_index (list, 1); });
  auto *amber = gtk_list_box_get_row_at_index (list, 0);
  auto *blue = gtk_list_box_get_row_at_index (list, 1);
  check (amber && blue);
  // the 2x test display is 480 logical pixels high including tooltip text
  const bool small = gtk_widget_get_scale_factor (panel) == 2;
  const int large = small ? 300 : 500;
  if (small)
    d.settings ().set_text ("ui/style", "large_preview_size", "300");
  _hover (d, GTK_WIDGET (amber), 250);
  for (const auto &entry : d.panels ().entries ())
    if (std::string_view (entry.spec->name) == "styles")
      entry.spec->preferences (d);
  auto *dialog = GTK_WIDGET (window ("style preview settings"));
  check (dialog);
  auto *choice = GTK_DROP_DOWN (
      find (dialog, [] (GtkWidget *w) { return GTK_IS_DROP_DOWN (w); }));
  check (choice && gtk_drop_down_get_selected (choice) == 0);
  gtk_drop_down_set_selected (choice, 1);
  click (dialog, "save");
  const auto base = _hover (d, GTK_WIDGET (amber), large);

  auto stack = [&] (version_id id)
    { return read_document (d.store (), id).root->stack; };
  for (auto id : { first, hidden, last })
    check (!find_version (d.store (), id)->head);
  gtk_list_box_select_row (list, blue);
  gtk_list_box_select_row (list, amber);
  check (b.select (cell (last)));
  check (b.hover (cell (first)));
  g_signal_emit_by_name (list, "row-activated", blue);
  check (stack (first).size () == 1
         && stack (first).front ().params.get ("ev") == -2);
  check (stack (last).empty () && stack (hidden).empty ());
  wait ([&] { return !d.busy (); });
  check (b.select (cell (first)));
  auto *mode = GTK_DROP_DOWN (
      find (panel, [] (GtkWidget *w) { return GTK_IS_DROP_DOWN (w); }));
  const auto append = _hover (d, GTK_WIDGET (amber), large);
  check (append != base);
  gtk_drop_down_set_selected (mode, 1);
  check (_hover (d, GTK_WIDGET (amber), large) == append);
  check (d.run ("catalog/undo"));
  wait ([&] { return !d.busy (); });
  check (b.select (cell (first)));
  check (b.select (cell (last), selection_mode::toggle));
  check (d.run ("culling/dynamic"));
  wait ([&] { return !d.busy () && d.table ()->rows ().size () == 2; });
  b.hover ({});
  click (panel, "apply");
  for (const auto id : { first, last })
    {
      const auto applied = stack (id);
      check (applied.size () == 2 && applied.front ().params.get ("ev") == 1
             && applied.back ().params.get ("ev") == -2);
    }
  check (stack (hidden).empty ());
  check (d.run ("catalog/undo"));
  for (auto id : { first, hidden, last })
    check (stack (id).empty ());
  _resize_list (d, panel, config);
}
