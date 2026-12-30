/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/gtk_ffi.hpp"
#include "ui/gui/import_metadata.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <glib/gi18n.h>
#include <ranges>

namespace dt::ingest
{
namespace fs = std::filesystem;

namespace
{
gboolean
_directory (gpointer data, gpointer)
{
  auto *info = G_FILE_INFO (data);
  return g_file_info_get_file_type (info) == G_FILE_TYPE_DIRECTORY
         && !g_file_info_get_is_hidden (info)
         && !g_file_info_get_is_symlink (info);
}

int
_compare (gconstpointer a, gconstpointer b, gpointer descending)
{
  const auto label = [] (gconstpointer data)
    {
      return g_file_info_get_display_name (
          G_FILE_INFO (const_cast<gpointer> (data)));
    };
  return descending ? g_utf8_collate (label (b), label (a))
                    : g_utf8_collate (label (a), label (b));
}

GFile *
_file (GFileInfo *item)
{
  return G_FILE (g_file_info_get_attribute_object (item, "standard::file"));
}

GListModel *
_children (gpointer data, gpointer descending)
{
  auto *source
      = gtk_directory_list_new ("standard::type,standard::display-name,"
                                "standard::is-hidden,standard::is-symlink",
                                _file (G_FILE_INFO (data)));
  gtk_directory_list_set_monitored (source, false);
  auto *filter
      = gtk_custom_filter_new (gtk::entry<_directory>, nullptr, nullptr);
  auto *list
      = gtk_filter_list_model_new (G_LIST_MODEL (source), GTK_FILTER (filter));
  auto *sorter
      = gtk_custom_sorter_new (gtk::entry<_compare>, descending, nullptr);
  return G_LIST_MODEL (
      gtk_sort_list_model_new (G_LIST_MODEL (list), GTK_SORTER (sorter)));
}

fs::path
_path (GtkTreeListRow *row)
{
  g_autoptr (GFileInfo) info = G_FILE_INFO (gtk_tree_list_row_get_item (row));
  g_autofree char *path = g_file_get_path (_file (info));
  return path;
}

bool
_directory_exists (const fs::path &path)
{
  std::error_code error;
  return fs::is_directory (path, error);
}

struct locations
{
  settings_store &settings;
  std::function<void (fs::path)> open;
  GtkListBox *places;
  gtk::owned<GtkSingleSelection> folders{ gtk_single_selection_new (nullptr) };
  local_files custom{}, defaults{};
  fs::path current{}, root{};
  bool descending = false;
  gtk::connection loading{};
  gtk::source pending{};

  void
  reveal ()
  {
    if (current.empty ())
      return;
    auto *tree = GTK_TREE_LIST_MODEL (
        gtk_single_selection_get_model (folders.get ()));
    for (guint i = 0; i < g_list_model_get_n_items (G_LIST_MODEL (tree)); ++i)
      {
        g_autoptr (GtkTreeListRow) row = gtk_tree_list_model_get_row (tree, i);
        const auto path = _path (row);
        if (path == current)
          {
            loading = {};
            gtk_single_selection_set_selected (folders.get (), i);
            return;
          }
        if (std::ranges::starts_with (current, path)
            && !gtk_tree_list_row_get_expanded (row))
          {
            gtk_tree_list_row_set_expanded (row, true);
            return;
          }
      }
  }

  void
  display (const fs::path &parent, const fs::path &selected)
  {
    loading = {};
    pending = {};
    root = parent;
    current = selected;
    settings.set_text ("ui_last", "import_last_place", root.string ());
    g_autoptr (GFile) file = g_file_new_for_path (root.c_str ());
    g_autoptr (GFileInfo) info = g_file_info_new ();
    g_autofree char *name = g_filename_display_basename (root.c_str ());
    g_file_info_set_display_name (info, name);
    g_file_info_set_attribute_object (info, "standard::file", G_OBJECT (file));
    auto *model = g_list_store_new (G_TYPE_FILE_INFO);
    g_list_store_append (model, info);
    g_autoptr (GtkTreeListModel) tree = gtk_tree_list_model_new (
        G_LIST_MODEL (model), false, false, gtk::entry<_children>,
        GINT_TO_POINTER (descending), nullptr);
    gtk_single_selection_set_model (folders.get (), G_LIST_MODEL (tree));
    for (std::size_t i = 0; i < custom.size () + defaults.size (); ++i)
      if (root
          == (i < defaults.size () ? defaults[i]
                                   : custom[i - defaults.size ()]))
        {
          gtk_list_box_select_row (places,
                                   gtk_list_box_get_row_at_index (places, i));
          break;
        }
    loading
        = gtk::connect (tree, "items-changed", [this]
                          { pending = gtk::idle ([this] { reveal (); }); });
    g_autoptr (GtkTreeListRow) first = gtk_tree_list_model_get_row (tree, 0);
    gtk_tree_list_row_set_expanded (first, true);
    reveal ();
  }

  void
  select (const fs::path &path)
  {
    display (path, {});
    open ({});
  }

  fs::path
  rebuild ()
  {
    gtk_list_box_remove_all (places);
    auto add = [&] (const fs::path &path, const char *name)
      {
        auto *label = gtk_label_new (name);
        gtk_label_set_xalign (GTK_LABEL (label), 0);
        gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_MIDDLE);
        g_autofree char *full = g_filename_display_name (path.c_str ());
        gtk_widget_set_tooltip_text (label, full);
        gtk_list_box_append (places, label);
      };
    defaults.clear ();
    auto place = [&] (const char *key, const char *label, const char *path)
      {
        if (path && settings.text ("ui_last", key, "1") != "0")
          {
            defaults.emplace_back (path);
            add (path, label);
          }
      };
    place ("import_dialog_show_home", _ ("home"), g_get_home_dir ());
    place ("import_dialog_show_pictures", _ ("pictures"),
           g_get_user_special_dir (G_USER_DIRECTORY_PICTURES));
    auto system_places = defaults | std::views::reverse;
    auto usable = std::ranges::find_if (system_places, _directory_exists);
    auto fallback = usable == system_places.end () ? fs::path{} : *usable;
    g_autoptr (GVolumeMonitor) volumes = g_volume_monitor_get ();
    GList *mounts = g_volume_monitor_get_mounts (volumes);
    for (auto *it = mounts; it; it = it->next)
      {
        auto *mount = G_MOUNT (it->data);
        g_autoptr (GFile) root = g_mount_get_root (mount);
        g_autofree char *path = g_file_get_path (root);
        g_autofree char *name = g_mount_get_name (mount);
        place ("import_dialog_show_mounted", name, path);
      }
    g_list_free_full (mounts, g_object_unref);
    for (const auto &path : custom)
      {
        g_autofree char *name = g_filename_display_basename (path.c_str ());
        add (path, name);
      }
    return fallback;
  }

  void
  save ()
  {
    GVariantBuilder values;
    g_variant_builder_init (&values, G_VARIANT_TYPE ("as"));
    for (const auto &path : custom)
      g_variant_builder_add (&values, "s", path.c_str ());
    g_autoptr (GVariant) data
        = g_variant_ref_sink (g_variant_builder_end (&values));
    g_autofree char *text = g_variant_print (data, false);
    settings.set_text ("ui_last", "import_places", text);
    rebuild ();
  }
};
}

std::pair<GtkWidget *, fs::path>
import_places (settings_store &settings, fs::path selected,
               std::function<void (fs::path)> browse)
{
  auto *split = GTK_PANED (gtk_paned_new (GTK_ORIENTATION_VERTICAL));
  static const setting<int> position{
    "ui_last", "import_dialog_paned_places_pos", N_ ("places"), 150, 0, 16384
  };
  gtk_paned_set_position (split, settings.get (position));
  gtk_paned_set_resize_start_child (split, false);
  gtk::on (split, "notify::position",
           [&settings] (GtkPaned *paned)
             {
               if (gtk_widget_get_mapped (GTK_WIDGET (paned)))
                 settings.set (position, gtk_paned_get_position (paned));
             });
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_paned_set_start_child (split, GTK_WIDGET (box));
  auto *head = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
  gtk_box_append (box, GTK_WIDGET (head));
  auto *caption = gtk_label_new (_ ("places"));
  gtk_widget_set_hexpand (caption, true);
  gtk_label_set_xalign (GTK_LABEL (caption), 0);
  gtk_box_append (head, caption);
  auto *list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_widget_add_css_class (GTK_WIDGET (list), "collection-list");
  auto *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                 GTK_WIDGET (list));
  gtk_widget_set_size_request (scroll, 190, -1);
  gtk_widget_set_vexpand (scroll, true);
  gtk_box_append (box, scroll);
  auto *title = GTK_LABEL (gtk_label_new (_ ("folders")));
  auto state
      = std::make_shared<locations> (settings, std::move (browse), list);
  g_autoptr (GVariant) stored = g_variant_parse (
      G_VARIANT_TYPE ("as"),
      settings.text ("ui_last", "import_places", "[]").c_str (), nullptr,
      nullptr, nullptr);
  if (stored)
    {
      GVariantIter it;
      const char *path;
      g_variant_iter_init (&it, stored);
      while (g_variant_iter_next (&it, "&s", &path))
        state->custom.emplace_back (path);
    }
  const auto fallback = state->rebuild ();
  gtk::on (list, "row-activated",
           [state] (GtkListBox *, GtkListBoxRow *row)
             {
               const std::size_t index = gtk_list_box_row_get_index (row);
               state->select (
                   index < state->defaults.size ()
                       ? state->defaults.at (index)
                       : state->custom.at (index - state->defaults.size ()));
             });
  auto *add = files::button (
      head, "+",
      [state, box]
        {
          choose_files (
              GTK_WIDGET (box), file_choice::folder, _ ("select directory"),
              [state] (file_reply reply)
                {
                  if (reply.paths.empty ())
                    return;
                  const auto &dir = reply.paths.front ();
                  if (!std::ranges::contains (state->custom, dir)
                      && !std::ranges::contains (state->defaults, dir))
                    state->custom.push_back (dir);
                  state->save ();
                  state->select (dir);
                },
              state->current);
        });
  gtk_widget_set_tooltip_text (add, _ ("add a custom place"));
  auto *remove = files::button (
      head, "-",
      [state, list]
        {
          if (auto *row = gtk_list_box_get_selected_row (list))
            {
              const std::size_t index = gtk_list_box_row_get_index (row);
              if (index < state->defaults.size ())
                {
                  const auto &path = state->defaults[index];
                  const auto *pics
                      = g_get_user_special_dir (G_USER_DIRECTORY_PICTURES);
                  state->settings.set_text (
                      "ui_last",
                      path == g_get_home_dir () ? "import_dialog_show_home"
                      : pics && path == pics    ? "import_dialog_show_pictures"
                                                : "import_dialog_show_mounted",
                      "0");
                }
              else
                state->custom.erase (state->custom.begin ()
                                     + (index - state->defaults.size ()));
              state->save ();
            }
        });
  gtk_widget_set_tooltip_text (remove, _ ("remove the selected custom place"));
  auto *restore = files::button (
      head, "↺",
      [state]
        {
          for (const auto *key :
               { "import_dialog_show_home", "import_dialog_show_pictures",
                 "import_dialog_show_mounted" })
            state->settings.set_text ("ui_last", key, "1");
          state->rebuild ();
        });
  gtk_widget_set_tooltip_text (
      restore, _ ("restore all default places you have removed"));
  auto *lower = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 4));
  gtk_paned_set_end_child (split, GTK_WIDGET (lower));
  auto *order = gtk_button_new ();
  gtk_button_set_child (GTK_BUTTON (order), GTK_WIDGET (title));
  gtk_box_append (lower, order);
  state->descending
      = settings.text ("ui_last", "import_last_folder_descending") == "1";
  gtk::on (order, "clicked",
           [state]
             {
               state->descending = !state->descending;
               state->settings.set_text ("ui_last",
                                         "import_last_folder_descending",
                                         state->descending ? "1" : "0");
               if (!state->root.empty ())
                 state->display (state->root, state->current);
             });
  auto *factory = gtk_signal_list_item_factory_new ();
  gtk::on (factory, "bind",
           [] (GtkListItemFactory *, GtkListItem *item)
             {
               auto *row = GTK_TREE_LIST_ROW (gtk_list_item_get_item (item));
               g_autoptr (GFileInfo) info
                   = G_FILE_INFO (gtk_tree_list_row_get_item (row));
               auto *label = GTK_LABEL (
                   gtk_label_new (g_file_info_get_display_name (info)));
               gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_MIDDLE);
               gtk_label_set_xalign (label, 0);
               auto *expand = GTK_TREE_EXPANDER (gtk_tree_expander_new ());
               gtk_tree_expander_set_list_row (expand, row);
               gtk_tree_expander_set_indent_for_icon (expand, false);
               gtk_tree_expander_set_child (expand, GTK_WIDGET (label));
               gtk_list_item_set_child (item, GTK_WIDGET (expand));
             });
  gtk_single_selection_set_autoselect (state->folders.get (), false);
  auto *folders = gtk_list_view_new (
      GTK_SELECTION_MODEL (g_object_ref (state->folders.get ())), factory);
  gtk_list_view_set_single_click_activate (GTK_LIST_VIEW (folders), true);
  gtk::on (folders, "activate",
           [state] (GtkListView *, guint n)
             {
               state->loading = {};
               state->pending = {};
               g_autoptr (GtkTreeListRow) row
                   = GTK_TREE_LIST_ROW (g_list_model_get_item (
                       G_LIST_MODEL (state->folders.get ()), n));
               state->current = _path (row);
               gtk_single_selection_set_selected (state->folders.get (), n);
               state->open (state->current);
             });
  fs::path root = settings.text ("ui_last", "import_last_place");
  if ((!std::ranges::contains (state->defaults, root)
       && !std::ranges::contains (state->custom, root))
      || !_directory_exists (root))
    root = fallback;
  if (selected.empty ())
    {
      const auto *home = g_get_home_dir ();
      fs::path remembered = settings.text ("ui_last", "import_last_directory",
                                           root == home ? home : "");
      if (_directory_exists (remembered))
        selected = std::move (remembered);
    }
  if (root.empty ()
      || (!selected.empty () && !std::ranges::starts_with (selected, root)))
    root = selected;
  if (!root.empty ())
    state->display (root, selected);
  scroll = gtk_scrolled_window_new ();
  gtk_widget_set_vexpand (scroll, true);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), folders);
  gtk_box_append (lower, scroll);
  return { GTK_WIDGET (split), std::move (selected) };
}
}
