/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "session/thumbnail.h"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presenter.hpp"
#include "ui/libs/file_jobs.hpp"
#include "ui/panels/variables.hpp"

#include <algorithm>
#include <glib/gi18n.h>

namespace dt::ingest
{
namespace fs = std::filesystem;

namespace
{
using namespace files;
const setting<int> width{
  "ui_last", "import_dialog_width", N_ ("width"), 800, 1, 16384
};
const setting<int> height{
  "ui_last", "import_dialog_height", N_ ("height"), 600, 1, 16384
};
const setting<int> split{
  "ui_last", "import_dialog_paned_pos", N_ ("folders"), 212, 0, 16384
};
const setting<bool> keep_open{ "ui_last", "import_keep_open",
                               N_ ("keep this window open") };
const setting<bool> naming{ "ui_last", "session_expander_import",
                            N_ ("naming rules") };
const setting<std::string> jobcode{ "ui_last", "import_jobcode",
                                    N_ ("import job"), "no_name" };
const setting<std::string> date{ "ui_last", "import_datetime_override",
                                 N_ ("override today's date") };

struct preview
{
  GtkPicture *image;
  std::optional<job<render_frame>> pending{};
  gtk::wakeup done{
    [this]
      {
        if (auto work = take_finished (pending))
          try
            {
              const auto frame = work->get ();
              g_autoptr (GdkTexture) texture = frame_texture (frame);
              gtk_picture_set_paintable (image, GDK_PAINTABLE (texture));
            }
          catch (const std::exception &e)
            {
              gtk_widget_set_tooltip_text (GTK_WIDGET (image), e.what ());
            }
      }
  };

  ~preview ()
  {
    if (pending)
      pending->cancel ();
  }

  void
  load (desk &d, const import_candidate &candidate)
  {
    pending = d.workers ().submit (
        [catalog = d.store ().file (), candidate,
         options = import_defaults (d.settings ()),
         monitor = d.output ().image, engine = d.engine (),
         filters = preferred_filters (d.settings ()),
         extent = 96 * gtk_widget_get_scale_factor (GTK_WIDGET (image))] (
            std::stop_token stop)
          {
            auto store = catalog_store::read_only (catalog);
            auto request = import_thumbnail (store, candidate, extent, monitor,
                                             filters, stop, options);
            return render_thumbnail (std::move (request), stop, engine).frame;
          },
        done.remote ());
  }
};

struct browser_window
{
  desk &d;
  bool copy;
  local_files initial;
  form dialog{ d.window (),
               copy ? _ ("copy & import") : _ ("add to library") };
  settings_store &settings = d.settings ();
  fs::path directory{};
  GtkStringList *items = gtk_string_list_new (nullptr);
  GtkSelectionModel *selection
      = GTK_SELECTION_MODEL (gtk_multi_selection_new (G_LIST_MODEL (items)));
  GtkLabel *summary = GTK_LABEL (gtk_label_new (nullptr));
  GtkWidget *submit = nullptr;
  GtkCheckButton *only_new = nullptr, *recursive_check = nullptr,
                 *raw = nullptr, *original = nullptr, *keep = nullptr;
  GtkEntry *job_name = nullptr, *override_time = nullptr, *root = nullptr,
           *pattern = nullptr, *name = nullptr;
  bool by_date = true, descending = false;
  GtkToggleButton *thumbs = nullptr;
  std::vector<import_candidate> files{};
  std::optional<job<import_listing>> pending{};
  gtk::connections links{};
  edit_events::subscription observer{};
  gtk::wakeup done{ [this] { display (); } };

  browser_window (desk &owner, bool make_copy, local_files chosen)
      : d (owner), copy (make_copy), initial (std::move (chosen))
  {
  }

  ~browser_window ()
  {
    if (pending)
      pending->cancel ();
  }

  void
  count ()
  {
    g_autoptr (GtkBitset) selected
        = gtk_selection_model_get_selection (selection);
    const std::size_t n = gtk_bitset_get_size (selected);
    g_autofree char *text
        = g_strdup_printf (ngettext ("%zu image out of %zu selected",
                                     "%zu images out of %zu selected", n),
                           n, files.size ());
    gtk_label_set_text (summary, text);
    gtk_widget_set_sensitive (submit, n != 0);
  }

  void
  select (bool fresh)
  {
    g_autoptr (GtkBitset) picked = gtk_bitset_new_empty ();
    g_autoptr (GtkBitset) all = gtk_bitset_new_range (0, files.size ());
    for (std::size_t i = 0; i < files.size (); ++i)
      if (!initial.empty () || !fresh || !files[i].known)
        gtk_bitset_add (picked, i);
    gtk_selection_model_set_selection (selection, picked, all);
    count ();
  }

  void
  populate ()
  {
    std::vector<const char *> names;
    for (const auto &file : files)
      names.push_back (file.path.c_str ());
    names.push_back (nullptr);
    gtk_string_list_splice (items, 0,
                            g_list_model_get_n_items (G_LIST_MODEL (items)),
                            names.data ());
  }

  void
  sort (bool modified)
  {
    if (by_date == modified)
      descending = !descending;
    else
      descending = false;
    by_date = modified;
    std::set<fs::path> selected;
    for (std::size_t i = 0; i < files.size (); ++i)
      if (gtk_selection_model_is_selected (selection, i))
        selected.insert (files[i].path);
    std::ranges::sort (files,
                       [this] (const auto &a, const auto &b)
                         {
                           return by_date && a.modified != b.modified
                                      ? a.modified < b.modified
                                      : a.path < b.path;
                         });
    if (descending)
      std::ranges::reverse (files);
    populate ();
    g_autoptr (GtkBitset) picked = gtk_bitset_new_empty ();
    g_autoptr (GtkBitset) all = gtk_bitset_new_range (0, files.size ());
    for (std::size_t i = 0; i < files.size (); ++i)
      if (selected.contains (files[i].path))
        gtk_bitset_add (picked, i);
    gtk_selection_model_set_selection (selection, picked, all);
  }

  void
  display ()
  {
    auto work = take_finished (pending);
    if (!work)
      return;
    try
      {
        auto found = work->get ();
        files = std::move (found.files);
        if (!found.failures.empty ())
          dialog.error (found.failures.front ().c_str ());
        std::ranges::stable_sort (files, {}, &import_candidate::modified);
        by_date = true;
        descending = false;
        populate ();
        select (read (only_new));
        initial.clear ();
      }
    catch (const std::exception &e)
      {
        dialog.error (e.what ());
      }
    count ();
  }

  void
  open (const fs::path &path)
  {
    if (pending)
      pending->cancel ();
    directory = path;
    files.clear ();
    populate ();
    count ();
    gtk_widget_set_visible (GTK_WIDGET (dialog.feedback), false);
    gtk_label_set_text (summary, _ ("loading images..."));
    settings.set_text ("ui_last", "import_last_directory",
                       directory.string ());
    settings.set (recursive, read (recursive_check));
    settings.set (raw_only, read (raw));
    pending = d.workers ().submit (
        [database = d.store ().file (), path,
         options = import_defaults (settings),
         chosen = initial] (std::stop_token stop)
          {
            auto store = catalog_store::read_only (database);
            return list_imports (store, path, options, stop, chosen);
          },
        done.remote ());
  }

  void
  accept ()
  {
    try
      {
        auto options = import_defaults (settings);
        local_files paths;
        options.new_only = read (only_new);
        for (std::size_t i = 0; i < files.size (); ++i)
          if (gtk_selection_model_is_selected (selection, i))
            {
              paths.push_back (files[i].path);
              options.selected.emplace (files[i].path, files[i].source);
              if (files[i].known)
                options.new_only = false;
            }
        if (paths.empty ())
          return;
        if (copy)
          {
            options.jobcode = read (job_name);
            options.base_pattern = read (root);
            options.subdirectory = read (pattern);
            options.original_name = read (original);
            options.filename = read (name);
            if (auto time = read (override_time); !time.empty ())
              options.environment.time = import_datetime (time);
            if (options.base_pattern->empty ())
              throw std::invalid_argument (_ ("select a destination folder"));
            settings.set (jobcode, options.jobcode);
            settings.set (date, std::string{});
            settings.set (base, *options.base_pattern);
            settings.set (folder, options.subdirectory);
            settings.set (filename, read (name));
            settings.set (keep_name, read (original));
            settings.set (keep_open, read (keep));
          }
        import_files (d, std::move (paths), options, !copy);
        if (copy && read (keep))
          {
            gtk_editable_set_text (GTK_EDITABLE (override_time), "");
            gtk_selection_model_unselect_all (selection);
          }
        else
          gtk_window_destroy (dialog.window);
      }
    catch (const std::exception &e)
      {
        dialog.error (e.what ());
      }
  }

  void
  table (GtkBox *body)
  {
    auto *head = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2));
    gtk_box_append (body, GTK_WIDGET (head));
    auto *status = gtk_label_new ("✓");
    gtk_widget_set_tooltip_text (status, _ ("mark already imported images"));
    gtk_box_append (head, status);
    auto *names = button (head, _ ("name"), [this] { sort (false); });
    gtk_widget_set_hexpand (names, true);
    auto *modified = button (head, _ ("modified"), [this] { sort (true); });
    gtk_widget_set_size_request (modified, 152, -1);
    gtk_widget_set_tooltip_text (
        modified,
        _ ("file modification time may differ from EXIF date and time"));
    thumbs = GTK_TOGGLE_BUTTON (
        gtk_toggle_button_new_with_label (_ ("thumbnails")));
    gtk_box_append (head, GTK_WIDGET (thumbs));
    auto *factory = gtk_signal_list_item_factory_new ();
    links.push_back (gtk::connect (
        factory, "bind",
        [this] (GtkListItemFactory *, GtkListItem *item)
          {
            const auto &file = files.at (gtk_list_item_get_position (item));
            auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
            auto *check = gtk_label_new (file.known ? "✓" : " ");
            gtk_widget_set_size_request (check, 14, -1);
            gtk_box_append (row, check);
            g_autofree char *name = g_filename_display_name (
                file.path.lexically_relative (directory).c_str ());
            auto *label = GTK_LABEL (gtk_label_new (name));
            gtk_label_set_xalign (label, 0);
            gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_MIDDLE);
            gtk_widget_set_hexpand (GTK_WIDGET (label), true);
            g_autofree char *full
                = g_filename_display_name (file.path.c_str ());
            gtk_widget_set_tooltip_text (GTK_WIDGET (label), full);
            gtk_box_append (row, GTK_WIDGET (label));
            g_autoptr (GDateTime) utc = g_date_time_new_from_iso8601 (
                file.modified.c_str (), nullptr);
            g_autoptr (GDateTime) local = g_date_time_to_local (utc);
            g_autofree char *stamp = g_date_time_format (local, "%x %X");
            auto *when = gtk_label_new (stamp);
            gtk_widget_set_size_request (when, 152, -1);
            gtk_box_append (row, when);
            auto *eye = gtk_toggle_button_new ();
            gtk_widget_set_size_request (eye, 90, -1);
            gtk_button_set_icon_name (GTK_BUTTON (eye),
                                      "view-reveal-symbolic");
            gtk_box_append (row, eye);
            gtk_list_item_set_child (item, GTK_WIDGET (row));
            auto &handler = gtk::attach<gtk::connections> (item);
            auto toggle_preview
                = [eye, file, &owner = d] (GtkToggleButton *self)
              {
                if (gtk_toggle_button_get_active (self))
                  {
                    auto *image = GTK_PICTURE (gtk_picture_new ());
                    gtk_widget_set_size_request (GTK_WIDGET (image), 88, 64);
                    gtk_button_set_child (GTK_BUTTON (eye),
                                          GTK_WIDGET (image));
                    gtk::attach<preview> (image, image).load (owner, file);
                  }
                else
                  gtk_button_set_icon_name (GTK_BUTTON (eye),
                                            "view-reveal-symbolic");
              };
            handler.push_back (gtk::connect (eye, "toggled", toggle_preview));
            handler.push_back (
                gtk::connect (thumbs, "toggled",
                              [eye] (GtkToggleButton *w)
                                {
                                  gtk_toggle_button_set_active (
                                      GTK_TOGGLE_BUTTON (eye),
                                      gtk_toggle_button_get_active (w));
                                }));
            gtk_toggle_button_set_active (
                GTK_TOGGLE_BUTTON (eye),
                gtk_toggle_button_get_active (thumbs));
          }));
    gtk::on (factory, "unbind",
             [] (GtkListItemFactory *, GtkListItem *item)
               {
                 gtk::detach<gtk::connections> (item);
                 gtk_list_item_set_child (item, nullptr);
               });
    auto *view = gtk_list_view_new (selection, factory);
    auto *scroll = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), view);
    gtk_widget_set_vexpand (scroll, true);
    gtk_box_append (body, scroll);
  }

  void
  rules (GtkBox *box)
  {
    compact (box, true);
    job_name = text (box, _ (jobcode.label), settings.get (jobcode));
    auto *body = group (box, _ (naming.label), settings.get (naming));
    auto *fold = GTK_EXPANDER (gtk_widget_get_last_child (GTK_WIDGET (box)));
    links.push_back (gtk::connect (
        fold, "notify::expanded",
        [this, fold]
          {
            settings.set (naming, bool (gtk_expander_get_expanded (fold)));
          }));
    override_time = text (body, _ (date.label), settings.get (date));
    gtk_entry_set_placeholder_text (override_time, _ ("YYYY:MM:DD hh:mm:ss"));
    root = path (body, _ (base.label), file_choice::folder,
                 settings.get (base));
    pattern = text (body, _ (folder.label), settings.get (folder));
    original = toggle (body, _ (keep_name.label), settings.get (keep_name));
    name = text (body, _ (filename.label), settings.get (filename));
    for (auto *entry : { root, pattern, name })
      complete_variables (entry);
    g_object_bind_property (
        original, "active", gtk_widget_get_parent (GTK_WIDGET (name)),
        "visible",
        GBindingFlags (G_BINDING_SYNC_CREATE | G_BINDING_INVERT_BOOLEAN));
    keep = toggle (box, _ (keep_open.label), settings.get (keep_open));
    gtk_widget_set_halign (GTK_WIDGET (keep), GTK_ALIGN_END);
  }

  void
  build ()
  {
    gtk_widget_add_css_class (gtk_window_get_child (dialog.window),
                              "workspace");
    gtk_window_set_default_size (dialog.window, settings.get (width),
                                 settings.get (height));
    auto *paned = GTK_PANED (gtk_paned_new (GTK_ORIENTATION_HORIZONTAL));
    gtk_widget_set_vexpand (GTK_WIDGET (paned), true);
    gtk_box_append (dialog.body, GTK_WIDGET (paned));
    auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5));
    gtk_paned_set_end_child (paned, GTK_WIDGET (box));
    directory
        = initial.empty ()
              ? fs::path (settings.text ("ui_last", "import_last_directory",
                                         g_get_home_dir ()))
              : initial.front ().parent_path ();
    auto *left = import_places (settings, directory,
                                [this] (const fs::path &path)
                                  {
                                    initial.clear ();
                                    open (path);
                                  });
    gtk_paned_set_start_child (paned, left);
    gtk_paned_set_position (paned, settings.get (split));
    gtk_paned_set_resize_start_child (paned, false);
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
    gtk_box_append (box, GTK_WIDGET (row));
    only_new = toggle (row, _ (select_new.label), settings.get (select_new));
    recursive_check
        = toggle (row, _ (recursive.label), settings.get (recursive));
    raw = toggle (row, _ (raw_only.label), settings.get (raw_only));
    table (box);
    if (copy)
      rules (box);
    auto *buttons = dialog.buttons;
    gtk_widget_set_halign (GTK_WIDGET (buttons), GTK_ALIGN_FILL);
    auto *cancel = gtk_widget_get_first_child (GTK_WIDGET (buttons));
    button (buttons, _ ("select all"),
            [this] { gtk_selection_model_select_all (selection); });
    button (buttons, _ ("select none"),
            [this] { gtk_selection_model_unselect_all (selection); });
    button (buttons, _ ("select new"), [this] { select (true); });
    gtk_widget_set_hexpand (GTK_WIDGET (summary), true);
    gtk_box_append (buttons, GTK_WIDGET (summary));
    gtk_box_reorder_child_after (buttons, cancel, GTK_WIDGET (summary));
    submit
        = button (buttons, copy ? _ ("copy & import") : _ ("add to library"),
                  [this] { accept (); });
    gtk_window_set_default_widget (dialog.window, submit);
    links.push_back (
        gtk::connect (selection, "selection-changed", [this] { count (); }));
    links.push_back (gtk::connect (only_new, "toggled",
                                   [this]
                                     {
                                       settings.set (select_new,
                                                     read (only_new));
                                       select (read (only_new));
                                     }));
    for (auto *control : { raw, recursive_check })
      links.push_back (
          gtk::connect (control, "toggled", [this] { open (directory); }));
    links.push_back (
        gtk::connect (dialog.window, "unmap",
                      [this, paned]
                        {
                          int w, h;
                          gtk_window_get_default_size (dialog.window, &w, &h);
                          settings.set (width, w);
                          settings.set (height, h);
                          settings.set (split, gtk_paned_get_position (paned));
                          observer.reset ();
                          if (pending)
                            pending->cancel ();
                          pending.reset ();
                        }));
    observer = d.events ().subscribe (
        [this] (const edit_event &event)
          {
            if (std::holds_alternative<catalog_change> (event)
                && gtk_widget_get_mapped (GTK_WIDGET (dialog.window)))
              open (directory);
          });
    open (directory);
    gtk_window_present (dialog.window);
  }
};
}

void
browser (desk &owner, bool copy, local_files preselected)
{
  auto state = std::make_shared<browser_window> (owner, copy,
                                                 std::move (preselected));
  gtk::attach<std::shared_ptr<browser_window>> (state->dialog.window, state);
  state->build ();
}
}
