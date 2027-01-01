/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/tethering.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presenter.hpp"
#include "ui/libs/live_view.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <deque>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
constexpr auto live_group = "plugins/lighttable/live_view";
const setting<int> live_overlay_mode{
  live_group, "overlay_mode", N_ ("overlay mode"), 0, 0, 18
};
const setting<bool> split_line{ live_group, "splitline", N_ ("split line") };

struct preferences
{
  std::string code, pattern;
  int fps = 15;
  std::map<std::string, std::string> labels;

  static std::filesystem::path
  path (const settings_store *settings)
  {
    return (settings ? settings->file ().parent_path ()
                     : std::filesystem::path (g_get_user_config_dir ())
                           / "darktable")
           / "camera-gtk4.ini";
  }

  void
  validate () const
  {
    camera::destination{ ".", code, pattern }.validate ();
    if (fps < 1 || fps > 60)
      throw std::invalid_argument (_ ("invalid live view frame rate"));
  }

  static preferences
  load (const std::filesystem::path &file_path)
  {
    preferences result;
    if (!std::filesystem::exists (file_path))
      return result;
    g_autoptr (GKeyFile) file = g_key_file_new ();
    g_autoptr (GError) error = nullptr;
    if (!g_key_file_load_from_file (file, file_path.c_str (), G_KEY_FILE_NONE,
                                    &error))
      throw std::runtime_error (error->message);
    g_autofree char *code
        = g_key_file_get_string (file, "session", "jobcode", nullptr);
    g_autofree char *pattern
        = g_key_file_get_string (file, "session", "filename", nullptr);
    if (!code || !pattern)
      throw std::invalid_argument (_ ("invalid camera preferences"));
    result.code = code;
    result.pattern = pattern;
    result.fps = g_key_file_get_integer (file, "session", "fps", nullptr);
    result.labels.clear ();
    gsize n;
    g_auto (GStrv) keys
        = g_key_file_get_string_list (file, "session", "labels", &n, &error);
    if (!keys || n % 2)
      throw std::invalid_argument (_ ("invalid camera labels"));
    for (std::size_t i = 0; i < n; i += 2)
      result.labels.emplace (keys[i], keys[i + 1]);
    result.validate ();
    return result;
  }

  camera::destination
  initial (import_options options) const
  {
    camera::destination target{ .directory = options.copy_to,
                                .pattern = pattern.empty ()
                                               ? options.filename.value_or (
                                                     ingest::filename.initial)
                                               : pattern,
                                .defaults = std::move (options) };
    if (!code.empty ())
      target.jobcode = code;
    auto &defaults = target.defaults;
    if (defaults.base_pattern)
      {
        if (!defaults.jobcode.empty ())
          target.jobcode = defaults.jobcode;
      }
    else
      {
        if (target.directory.empty ())
          target.directory = defaults.environment.pictures;
        defaults.subdirectory = "$(JOBCODE)";
      }
    return target;
  }

  void
  save (const std::filesystem::path &file_path) const
  {
    validate ();
    g_autoptr (GKeyFile) file = g_key_file_new ();
    g_key_file_set_string (file, "session", "jobcode", code.c_str ());
    g_key_file_set_string (file, "session", "filename", pattern.c_str ());
    g_key_file_set_integer (file, "session", "fps", fps);
    std::vector<const char *> items;
    for (auto &[key, name] : labels)
      {
        items.push_back (key.c_str ());
        items.push_back (name.c_str ());
      }
    g_key_file_set_string_list (file, "session", "labels", items.data (),
                                items.size ());
    std::filesystem::create_directories (file_path.parent_path ());
    g_autoptr (GError) error = nullptr;
    if (!g_key_file_save_to_file (file, file_path.c_str (), &error))
      throw std::runtime_error (error->message);
  }
};

GtkBox *
_box (GtkBox *parent, GtkOrientation direction = GTK_ORIENTATION_HORIZONTAL)
{
  auto *box = gtk_box_new (direction, 5);
  gtk_box_append (parent, box);
  return GTK_BOX (box);
}

std::string
_utf8 (const std::string &text)
{
  g_autofree char *valid = g_utf8_make_valid (text.c_str (), text.size ());
  return valid;
}

GtkLabel *
_label (GtkBox *box)
{
  auto *label = gtk_label_new (nullptr);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
  gtk_box_append (box, label);
  return GTK_LABEL (label);
}

GtkWidget *
_icon (GtkBox *box, const char *icon, const char *label, bool toggle)
{
  auto *button = toggle ? gtk_toggle_button_new () : gtk_button_new ();
  gtk_button_set_icon_name (GTK_BUTTON (button), icon);
  gtk_widget_add_css_class (button, "flat");
  gtk_widget_set_hexpand (button, true);
  gtk_widget_set_tooltip_text (button, label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (button),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
  gtk_box_append (box, button);
  return button;
}

GtkStringList *
_strings (const auto &items, auto text)
{
  auto *result = gtk_string_list_new (nullptr);
  for (const auto &item : items)
    gtk_string_list_append (result, _utf8 (std::invoke (text, item)).c_str ());
  return result;
}

void
_replace (GtkDropDown *widget, const auto &items, auto text)
{
  auto *strings = _strings (items, text);
  gtk_drop_down_set_model (widget, G_LIST_MODEL (strings));
  g_object_unref (strings);
}

std::string
_text (const camera::value &v)
{
  return std::visit ([] (const auto &x) { return std::format ("{}", x); }, v);
}

GtkSelectionModel *
_card (GtkBox *box)
{
  auto *factory = gtk_signal_list_item_factory_new ();
  gtk::on (factory, "setup",
           [] (GtkListItemFactory *, GtkListItem *entry)
             {
               auto *label = gtk_label_new (nullptr);
               gtk_label_set_ellipsize (GTK_LABEL (label),
                                        PANGO_ELLIPSIZE_MIDDLE);
               gtk_label_set_xalign (GTK_LABEL (label), 0);
               gtk_list_item_set_child (entry, label);
             });
  gtk::on (factory, "bind",
           [] (GtkListItemFactory *, GtkListItem *entry)
             {
               auto *name = GTK_STRING_OBJECT (gtk_list_item_get_item (entry));
               gtk_label_set_text (GTK_LABEL (gtk_list_item_get_child (entry)),
                                   gtk_string_object_get_string (name));
             });
  auto *selected = GTK_SELECTION_MODEL (gtk_multi_selection_new (nullptr));
  auto *view = gtk_list_view_new (selected, factory);
  auto *scroll = gtk_scrolled_window_new ();
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), view);
  gtk_widget_set_size_request (scroll, 220, 150);
  gtk_box_append (box, scroll);
  return selected;
}

void
_set_files (GtkSelectionModel *selection,
            const std::vector<camera::card_file> &files)
{
  g_autoptr (GtkStringList) labels
      = _strings (files, &camera::card_file::path);
  gtk_multi_selection_set_model (GTK_MULTI_SELECTION (selection),
                                 G_LIST_MODEL (labels));
}

std::vector<camera::card_file>
_selected (GtkSelectionModel *card,
           const std::vector<camera::card_file> &objects)
{
  std::vector<camera::card_file> result;
  for (guint i = 0; i < objects.size (); ++i)
    if (gtk_selection_model_is_selected (card, i))
      result.push_back (objects.at (i));
  if (result.empty ())
    throw std::invalid_argument (_ ("select files on the camera"));
  return result;
}

}

struct camera_mount::state : std::enable_shared_from_this<state>
{
  struct picker;
  edit_events &events;
  std::function<void (std::string, severity)> report;
  std::function<void (const std::string &)> remember;
  std::shared_ptr<const camera::destination> target;
  gtk::wakeup news{ [this] { poll (); } };
  camera::controller control;
  gtk::source again;
  std::vector<camera::address> cameras;
  camera::capabilities caps{};
  std::vector<camera::property> properties;
  unsigned selected = 0;
  using listener = std::function<void (camera::report)>;
  std::weak_ptr<listener> visitor;
  bool tethered = false;
  struct batch
  {
    std::size_t total, imported = 0;
    std::set<std::filesystem::path> destinations{};
  };
  std::optional<batch> importing;
  gtk::source receipt;

  state (std::filesystem::path path, edit_events &events, work_queue &queue,
         bound_target monitor, camera::provider driver,
         std::function<void (std::string, severity)> report,
         camera::delivery_queue deliveries)
      : events (events), report (std::move (report)),
        control (std::move (path), queue, std::move (monitor),
                 std::move (driver), news.remote (), std::move (deliveries))
  {
  }

  std::shared_ptr<listener>
  observe (listener show, bool live)
  {
    auto callback = std::make_shared<listener> (std::move (show));
    visitor = callback;
    tethered = live;
    camera::report state;
    if (!cameras.empty ())
      state.devices = cameras;
    if (control.connected ())
      {
        state.opened = caps;
        state.target = target;
        state.properties = properties;
      }
    (*callback) (std::move (state));
    news ();
    return callback;
  }

  void
  progress (camera::report &r)
  {
    for (const auto &file : r.arrivals)
      if (file.version)
        {
          ++importing->imported;
          importing->destinations.insert (importing->total == 1
                                              ? file.path.filename ()
                                              : file.path.parent_path ());
        }
    if (!r.completed)
      return;
    const auto done = std::move (*importing);
    importing.reset ();
    if (!report)
      return;
    auto error = std::exchange (r.error, {});
    if (error.empty () && done.imported != done.total)
      error = r.canceled ? _ ("camera import canceled")
                         : _ ("file already imported or skipped");
    const auto level = error.empty () ? severity::note : severity::warning;
    g_autofree char *text = nullptr;
    if (!error.empty ())
      text = g_strdup_printf (_ ("%zu/%zu imported - %s"), done.imported,
                              done.total, error.c_str ());
    else if (done.destinations.size () > 1)
      text = g_strdup_printf (_ ("%zu/%zu imported to %zu folders"),
                              done.imported, done.total,
                              done.destinations.size ());
    else
      text
          = g_strdup_printf (_ ("%zu/%zu imported to %s"), done.imported,
                             done.total, done.destinations.begin ()->c_str ());
    // let lighttable.cc:121-124 announce the collection size first
    receipt = gtk::idle ([this, message = std::string (text), level]
                           { report (message, level); });
  }

  void
  poll ()
  {
    auto hold = shared_from_this ();
    const bool active = tethered && !visitor.expired ();
    auto r = control.poll (active);
    again = {};
    if (r.wait)
      again = gtk::after (r.wait->count (), [this] { poll (); });
    if (r.lost)
      {
        caps = {};
        properties.clear ();
        target.reset ();
        r.devices.emplace ();
      }
    if (r.devices)
      {
        cameras = *r.devices;
        selected = 0;
      }
    if (r.opened)
      caps = *r.opened;
    if (r.opened || r.target)
      {
        target = r.target;
        if (!r.opened && remember)
          remember (target->jobcode);
      }
    if (r.properties)
      properties = *r.properties;
    const auto current = visitor;
    if (importing)
      progress (r);
    if (!r.imported.empty ())
      events.publish (catalog_change{ std::move (r.imported) });
    if (auto show = current.lock ())
      (*show) (std::move (r));
    else if (!r.error.empty () && report)
      report (std::move (r.error), severity::warning);
  }

  void
  leave ()
  {
    visitor.reset ();
    again = {};
    control.leave ();
    news ();
  }
};

struct camera_mount::state::picker : std::enable_shared_from_this<picker>
{
  static constexpr auto title = N_ ("copy & import from camera");

  std::shared_ptr<state> mounted;
  files::form dialog;
  settings_store &settings;
  std::function<import_options ()> defaults;
  std::optional<ingest::copy_controls> rules;
  GtkCheckButton *only_new, *raw;
  GtkSelectionModel *selection
      = GTK_SELECTION_MODEL (gtk_multi_selection_new (nullptr));
  GtkLabel *summary = GTK_LABEL (gtk_label_new (nullptr));
  GtkToggleButton *all = nullptr;
  GtkWidget *submit = nullptr;
  std::vector<camera::card_file> listing, files;
  std::set<camera::object> visible;
  bool by_date = false, descending = false, repeat = false;
  // each picture belongs to one binding, independent of the selection
  struct request
  {
    camera::object file;
    gtk::weak<GtkPicture> picture;
  };
  std::deque<request> previews;
  gtk::connections links;

  picker (state &s, GtkWindow *parent, settings_store &settings,
          std::function<import_options ()> defaults)
      : mounted (s.shared_from_this ()), dialog (parent, _ (title)),
        settings (settings), defaults (std::move (defaults))
  {
  }

  void
  count ()
  {
    const bool chosen = ingest::selection_summary (summary, selection);
    gtk_widget_set_sensitive (submit, chosen && !mounted->control.busy ());
  }

  void
  select (bool fresh)
  {
    ingest::select_files (selection, [this, fresh] (guint i)
                            { return !fresh || !files[i].known; });
    count ();
  }

  void
  populate ()
  {
    std::ranges::sort (files,
                       [this] (const auto &a, const auto &b)
                         {
                           return by_date && a.modified != b.modified
                                      ? a.modified < b.modified
                                      : a.path () < b.path ();
                         });
    if (descending)
      std::ranges::reverse (files);
    _set_files (selection, files);
    gtk_widget_set_sensitive (GTK_WIDGET (all), !files.empty ());
  }

  void
  filter ()
  {
    files.clear ();
    for (const auto &file : listing)
      if (!files::read (raw) || file.raw ())
        files.push_back (file);
    populate ();
    select (files::read (only_new));
  }

  void
  sort (bool modified)
  {
    descending = modified == by_date && !descending;
    by_date = modified;
    std::set<camera::object> chosen;
    for (guint i = 0; i < files.size (); ++i)
      if (gtk_selection_model_is_selected (selection, i))
        chosen.insert (files[i].remote);
    populate ();
    ingest::select_files (selection, [&] (guint i)
                            { return chosen.contains (files[i].remote); });
    count ();
  }

  void
  accept ()
  {
    if (!gtk_widget_is_sensitive (submit))
      return;
    try
      {
        auto chosen = _selected (selection, files);
        const auto total = chosen.size ();
        auto options = defaults ();
        rules->apply (options);
        options.raw_only = files::read (raw);
        check_download_names (options, chosen.front ().remote.name);
        rules->remember (options);
        mounted->control.import_card (std::move (chosen), std::move (options));
        mounted->importing.emplace (total);
        if (!rules->repeat ())
          {
            gtk_window_destroy (dialog.window);
            return;
          }
        repeat = true;
        gtk_widget_set_sensitive (GTK_WIDGET (dialog.body), false);
        gtk_selection_model_unselect_all (selection);
        count ();
      }
    catch (const std::exception &e)
      {
        dialog.error (e.what ());
      }
  }

  void
  next ()
  {
    while (!previews.empty () && !previews.front ().picture)
      previews.pop_front ();
    if (!previews.empty () && !mounted->control.busy ())
      mounted->control.thumbnail (previews.front ().file);
    count ();
  }

  void
  show (camera::report &r)
  {
    if (!r.completed)
      return;
    if (repeat)
      {
        repeat = false;
        gtk_toggle_button_set_active (all, false);
        visible.clear ();
        mounted->control.list (true);
        return;
      }
    gtk_widget_set_sensitive (GTK_WIDGET (dialog.body), true);
    if (r.files)
      {
        const bool again = !listing.empty ();
        listing = std::move (*r.files);
        filter ();
        if (again)
          gtk_selection_model_unselect_all (selection);
        if (listing.empty ())
          dialog.error (_ ("no files on the camera"));
      }
    else if (!previews.empty ())
      {
        auto *image = previews.front ().picture.get ();
        previews.pop_front ();
        if (image && gtk_widget_get_root (GTK_WIDGET (image)))
          {
            if (r.image)
              {
                g_autoptr (GdkTexture) texture = frame_texture (*r.image);
                gtk_picture_set_paintable (image, GDK_PAINTABLE (texture));
              }
            else
              gtk_toggle_button_set_active (
                  GTK_TOGGLE_BUTTON (
                      gtk_widget_get_parent (GTK_WIDGET (image))),
                  false);
          }
      }
    if (!r.error.empty ())
      dialog.error (r.error.c_str ());
    next ();
  }

  void
  toggle (guint i, GtkToggleButton *eye)
  {
    const auto &file = files.at (i).remote;
    if (!gtk_toggle_button_get_active (eye))
      {
        visible.erase (file);
        if (!previews.empty ()
            && GTK_WIDGET (previews.front ().picture.get ())
                   == gtk_button_get_child (GTK_BUTTON (eye)))
          mounted->control.cancel ();
        gtk_button_set_icon_name (GTK_BUTTON (eye), "view-reveal-symbolic");
        return;
      }
    auto *image = gtk_picture_new ();
    gtk_widget_set_size_request (image, 100, 75);
    gtk_button_set_child (GTK_BUTTON (eye), image);
    visible.insert (file);
    previews.emplace_back (file, GTK_PICTURE (image));
    if (previews.size () == 1)
      {
        gtk_widget_set_visible (GTK_WIDGET (dialog.feedback), false);
        next ();
      }
  }

  static GtkToggleButton *
  eye_button (GtkBox *row)
  {
    auto *eye = _icon (row, "view-reveal-symbolic", _ ("show/hide thumbnails"),
                       true);
    gtk_widget_set_hexpand (eye, false);
    gtk_widget_set_size_request (eye, 128, -1);
    return GTK_TOGGLE_BUTTON (eye);
  }

  void
  bind (GtkListItem *item)
  {
    const auto i = gtk_list_item_get_position (item);
    auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
    const auto &file = files.at (i);
    auto *check = gtk_label_new (file.known ? "✓" : " ");
    gtk_widget_set_size_request (check, 14, -1);
    gtk_box_append (row, check);
    auto *name = _label (row);
    gtk_widget_set_hexpand (GTK_WIDGET (name), true);
    gtk_label_set_ellipsize (name, PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_text (name, gtk_string_object_get_string (GTK_STRING_OBJECT (
                                  gtk_list_item_get_item (item))));
    auto *when = _label (row);
    if (file.modified)
      {
        g_autoptr (GDateTime) local
            = g_date_time_new_from_unix_local (*file.modified);
        if (local)
          {
            g_autofree char *stamp = g_date_time_format (local, "%x %X");
            gtk_label_set_text (when, stamp);
          }
      }
    gtk_widget_set_size_request (GTK_WIDGET (when), 152, -1);
    auto *eye = eye_button (row);
    gtk_list_item_set_child (item, GTK_WIDGET (row));
    auto &handlers = gtk::attach<gtk::connections> (item);
    handlers.push_back (gtk::connect (eye, "clicked",
                                      [weak = weak_from_this (), i]
                                        {
                                          if (auto p = weak.lock ())
                                            gtk_selection_model_select_item (
                                                p->selection, i, true);
                                        }));
    handlers.push_back (
        gtk::connect (eye, "toggled",
                      [weak = weak_from_this (), i] (GtkToggleButton *w)
                        {
                          if (auto p = weak.lock ())
                            p->toggle (i, w);
                        }));
    handlers.push_back (
        gtk::connect (all, "toggled",
                      [eye] (GtkToggleButton *w)
                        {
                          gtk_toggle_button_set_active (
                              eye, gtk_toggle_button_get_active (w));
                        }));
    gtk_toggle_button_set_active (eye, visible.contains (file.remote));
  }

  void
  build ()
  {
    gtk_window_set_default_size (dialog.window, 800, 600);
    gtk_widget_add_css_class (gtk_window_get_child (dialog.window),
                              "workspace");
    gtk_box_set_spacing (dialog.body, 8);
    auto *options = _box (dialog.body);
    only_new = files::toggle (options, _ (ingest::select_new.label),
                              settings.get (ingest::select_new));
    raw = files::toggle (options, _ (ingest::raw_only.label),
                         settings.get (ingest::raw_only));
    gtk_box_set_homogeneous (options, true);
    links.push_back (gtk::connect (only_new, "toggled",
                                   [this]
                                     {
                                       settings.set (ingest::select_new,
                                                     files::read (only_new));
                                       if (files::read (only_new))
                                         select (true);
                                     }));
    links.push_back (gtk::connect (raw, "toggled",
                                   [this]
                                     {
                                       settings.set (ingest::raw_only,
                                                     files::read (raw));
                                       filter ();
                                     }));
    auto *head = _box (dialog.body);
    gtk_widget_set_margin_top (GTK_WIDGET (head), 9);
    auto *check = gtk_label_new ("✓");
    gtk_widget_set_tooltip_text (
        check, _ ("same filename and modification time as a previous import"));
    gtk_box_append (head, check);
    const auto weak = weak_from_this ();
    const auto sort_by = [weak] (bool modified)
      {
        if (auto p = weak.lock ())
          p->sort (modified);
      };
    auto *name
        = files::button (head, _ ("name"), [sort_by] { sort_by (false); });
    gtk_widget_set_hexpand (name, true);
    auto *modified
        = files::button (head, _ ("modified"), [sort_by] { sort_by (true); });
    gtk_widget_set_size_request (modified, 152, -1);
    gtk_widget_set_tooltip_text (
        modified,
        _ ("file modification time may differ from EXIF date and time"));
    all = eye_button (head);
    gtk_widget_set_sensitive (GTK_WIDGET (all), false);
    links.push_back (gtk::connect (all, "toggled",
                                   [this]
                                     {
                                       visible.clear ();
                                       if (gtk_toggle_button_get_active (all))
                                         for (const auto &file : files)
                                           visible.insert (file.remote);
                                     }));
    auto *factory = gtk_signal_list_item_factory_new ();
    links.push_back (gtk::connect (
        factory, "bind",
        [this] (GtkListItemFactory *, GtkListItem *item) { bind (item); }));
    gtk::on (factory, "unbind",
             [] (GtkListItemFactory *, GtkListItem *item)
               {
                 gtk::detach<gtk::connections> (item);
                 gtk_list_item_set_child (item, nullptr);
               });
    auto *list = gtk_list_view_new (selection, factory);
    auto *scroll = gtk_scrolled_window_new ();
    gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), list);
    gtk_widget_set_vexpand (scroll, true);
    gtk_box_append (dialog.body, scroll);
    links.push_back (gtk::connect (list, "activate",
                                   [this] (GtkListView *, guint i)
                                     {
                                       gtk_selection_model_select_item (
                                           selection, i, true);
                                       accept ();
                                     }));

    rules.emplace (dialog.body, settings);
    auto *buttons = dialog.buttons;
    gtk_widget_set_halign (GTK_WIDGET (buttons), GTK_ALIGN_FILL);
    auto *cancel = gtk_widget_get_first_child (GTK_WIDGET (buttons));
    files::button (buttons, _ ("select all"),
                   [weak]
                     {
                       if (auto p = weak.lock ())
                         gtk_selection_model_select_all (p->selection);
                     });
    files::button (buttons, _ ("select none"),
                   [weak]
                     {
                       if (auto p = weak.lock ())
                         gtk_selection_model_unselect_all (p->selection);
                     });
    files::button (buttons, _ ("select new"),
                   [weak]
                     {
                       if (auto p = weak.lock ())
                         p->select (true);
                     });
    gtk_widget_set_hexpand (GTK_WIDGET (summary), true);
    gtk_box_append (buttons, GTK_WIDGET (summary));
    gtk_box_reorder_child_after (buttons, cancel, GTK_WIDGET (summary));
    submit = files::button (buttons, _ (title),
                            [weak]
                              {
                                if (auto p = weak.lock ())
                                  p->accept ();
                              });
    gtk_widget_set_sensitive (submit, false);
    gtk_window_set_default_widget (dialog.window, submit);
    links.push_back (
        gtk::connect (selection, "selection-changed", [this] { count (); }));
    const auto key = [weak] (guint key, GdkModifierType)
      {
        if (key == GDK_KEY_Escape)
          {
            if (auto p = weak.lock ())
              gtk_window_close (p->dialog.window);
            return true;
          }
        if (key != GDK_KEY_Return && key != GDK_KEY_KP_Enter)
          return false;
        if (auto p = weak.lock ())
          p->accept ();
        return true;
      };
    // accept before a list row or checkbox consumes Return, but let
    // variable completion in an entry handle Return and Escape first
    bind_input (
        GTK_WIDGET (dialog.window),
        { .key =
              [w = dialog.window, key] (guint code, GdkModifierType mods)
            {
              return !GTK_IS_EDITABLE (gtk_window_get_focus (w))
                     && key (code, mods);
            },
          .capture = true });
    for (auto *entry : rules->entries ())
      bind_input (
          GTK_WIDGET (gtk_editable_get_delegate (GTK_EDITABLE (entry))),
          { .key = key, .capture = true });
    gtk_label_set_text (summary, _ ("loading images..."));
    mounted->control.list (true);
    gtk_window_present (dialog.window);
    gtk_window_set_focus (dialog.window, nullptr);
  }
};

camera_mount::camera_mount (std::filesystem::path database,
                            edit_events &events, work_queue &workers,
                            bound_target monitor, camera::provider driver,
                            std::function<void (std::string, severity)> report,
                            std::function<void (const std::string &)> remember,
                            camera::delivery_queue queue)
    : data (std::make_shared<state> (std::move (database), events, workers,
                                     std::move (monitor), std::move (driver),
                                     std::move (report), std::move (queue)))
{
  data->remember = std::move (remember);
}

bool
camera_mount::available () const
{
  return data->control.available ();
}

bool
camera_mount::ready () const
{
  return data->control.connected () && data->target;
}

bool
camera_mount::needs_destination () const
{
  return data->control.connected () && data->caps.capture && !data->target;
}

void
camera_mount::import_panel (GtkBox *parent, settings_store &settings,
                            std::function<import_options ()> options,
                            std::function<void ()> enter)
{
  struct pick
  {
    GtkDropDown *devices;
    GtkWidget *detect, *open, *close, *shoot, *list;
    std::shared_ptr<state::picker> chooser;
    std::shared_ptr<state::listener> visitor;
    void
    update (const state &s)
    {
      const auto mounted = s.control.connected ();
      const auto ready = !s.control.busy ();
      gtk_widget_set_sensitive (detect, !mounted && ready);
      gtk_widget_set_sensitive (GTK_WIDGET (devices), !mounted && ready);
      gtk_widget_set_visible (gtk_widget_get_parent (GTK_WIDGET (devices)),
                              !s.cameras.empty ());
      gtk_widget_set_visible (open, !mounted && !s.cameras.empty ());
      gtk_widget_set_sensitive (open, ready);
      gtk_widget_set_visible (close, mounted || !ready);
      gtk_widget_set_visible (shoot, mounted && s.caps.capture);
      gtk_widget_set_visible (list, mounted);
      gtk_widget_set_sensitive (list, ready && !chooser);
      gtk_widget_set_sensitive (shoot, ready && s.target);
    }
    void
    show (const state &s, camera::report reply)
    {
      if (reply.devices)
        {
          _replace (devices, s.cameras, [] (const auto &id)
                      { return id.model + " - " + id.port; });
          if (!s.cameras.empty ())
            gtk_drop_down_set_selected (devices, s.selected);
        }
      if (chooser && !s.control.connected ())
        gtk_window_destroy (chooser->dialog.window);
      if (chooser)
        chooser->show (reply);
      else if (s.report)
        {
          if (!reply.error.empty ())
            s.report (reply.error, severity::warning);
          else if (reply.devices && !reply.lost && s.cameras.empty ())
            s.report (_ ("no camera detected"), severity::warning);
        }
      update (s);
    }
  };
  auto *box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5));
  files::compact (box);
  auto &ui = gtk::attach<pick> (box);
  const auto weak = std::weak_ptr (data);
  const auto bind = [weak, owner = gtk::weak (box)] (auto action)
    {
      return [weak, owner, action]
        {
          auto mounted = weak.lock ();
          if (!mounted || !owner)
            return;
          auto &ui = *gtk::attached<pick> (owner.get ());
          if (!ui.visitor)
            return;
          action (*mounted, ui);
          if (owner && ui.visitor)
            ui.update (*mounted);
        };
    };
  ui.detect
      = files::button (box, _ ("detect cameras"),
                       bind ([] (state &s, pick &) { s.control.detect (); }));
  ui.devices
      = files::choice (box, _ ("camera"), {}, GTK_INVALID_LIST_POSITION);
  ui.open = files::button (
      box, _ ("mount camera"),
      bind (
          [options, file = preferences::path (&settings)] (state &s, pick &p)
            {
              s.selected = files::read (p.devices);
              s.control.mount (s.cameras.at (s.selected),
                               [settings = options (), file] () mutable
                                 {
                                   return preferences::load (file).initial (
                                       std::move (settings));
                                 });
            }));
  const auto dismissed = bind (
      [] (state &s, pick &p)
        {
          if (!s.importing && s.control.busy ())
            s.control.leave ();
          p.chooser.reset ();
        });
  ui.list = files::button (
      box, _ (state::picker::title),
      bind (
          [dismissed, &settings, options] (state &s, pick &p)
            {
              auto *parent = GTK_WINDOW (gtk_widget_get_root (p.list));
              p.chooser = std::make_shared<state::picker> (s, parent, settings,
                                                           options);
              p.chooser->links.push_back (
                  gtk::connect (p.chooser->dialog.window, "unmap", dismissed));
              p.chooser->build ();
            }));
  ui.shoot = files::button (box, _ ("tethered shoot"),
                            bind ([enter] (state &, pick &) { enter (); }));
  ui.close = files::button (box, _ ("unmount camera"),
                            bind (
                                [] (state &s, pick &p)
                                  {
                                    s.control.disconnect ();
                                    if (std::exchange (s.importing, {})
                                        && s.report)
                                      s.report (_ ("camera import canceled"),
                                                severity::warning);
                                    p.show (s, {});
                                  }));
  ui.update (*data);
  gtk::on (box, "map",
           [weak, &ui]
             {
               if (const auto s = weak.lock ())
                 ui.visitor = s->observe (
                     [weak, &ui] (camera::report r)
                       {
                         if (auto service = weak.lock ())
                           ui.show (*service, std::move (r));
                       },
                     false);
             });
  gtk::on (box, "unmap",
           [&ui]
             {
               if (ui.chooser)
                 gtk_window_destroy (ui.chooser->dialog.window);
               ui.visitor.reset ();
             });
  // a restored import panel can already be mapped
  gtk_box_append (parent, GTK_WIDGET (box));
}

struct tether_view::state : std::enable_shared_from_this<state>
{
  std::filesystem::path database;
  std::shared_ptr<camera_mount::state> mounted;
  std::shared_ptr<camera_mount::state::listener> visitor;
  browse_session &browse;
  work_queue &workers;
  thumb_table::loader load;
  import_options defaults;
  gtk::wakeup news{ [this] { collect (); } };
  camera::controller &control;
  camera::live_view display;
  std::unique_ptr<thumb_table> strip;
  thumb_table *observed = nullptr;
  std::optional<job<render_frame>> still;
  std::optional<version_id> anchor, outside;
  std::optional<camera::arrival> latest;
  host callbacks;
  std::vector<camera::address> cameras;
  std::vector<camera::property> properties;
  std::vector<camera::card_file> objects;
  camera::capabilities caps{};
  std::map<std::string, std::string> pinned;
  pointer_sample pressed{};
  struct position
  {
    int x, y;
  };
  std::optional<position> pan;
  bool pending_pan = false;
  std::array<GtkWidget *, decltype (controls ())::extent> live_controls{};
  gtk::owned<GtkBox> session
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5)));
  gtk::owned<GtkBox> shown
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 0)));
  gtk::owned<GtkBox> side
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 8)));
  GtkBox *root, *settings, *edit, *quick;
  GtkWidget *canvas, *scan, *open, *close, *cancel, *shoot, *create;
  GtkDropDown *device, *property, *overlay;
  GtkEntry *folder, *jobcode, *pattern, *label, *overlay_id;
  GtkSpinButton *delay, *count, *brackets, *step, *opacity, *fps;
  GtkCheckButton *skip, *split;
  GtkToggleButton *timer, *sequence, *bracket;
  GtkLabel *status = nullptr, *model, *info, *battery, *pending;
  GtkSelectionModel *card;
  std::function<camera::value ()> read;
  bool attached = true, live = false;
  bool mapped = false, creating = false, activated = false;
  gtk::connections links{}, quick_links{};
  int progress = 0, expected = 0;

  state (std::filesystem::path path,
         std::shared_ptr<camera_mount::state> session, browse_session &browse,
         work_queue &workers, thumb_table::loader load, bound_target monitor,
         import_options defaults)
      : database (std::move (path)), mounted (std::move (session)),
        browse (browse), workers (workers), load (std::move (load)),
        defaults (std::move (defaults)), control (mounted->control)
  {
    // leaving tethering would cancel the accepted import on the shared mount
    if (mounted->importing)
      throw std::invalid_argument (_ ("camera import in progress"));
    control.set_monitor (std::move (monitor));
    root = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5));
    g_object_ref_sink (root);
  }

  void
  message (const std::string &s, severity level = severity::note)
  {
    const auto text = _utf8 (s);
    if (mounted->report)
      return mounted->report (text, level);
    gtk_label_set_text (status, text.c_str ());
    gtk_widget_set_tooltip_text (GTK_WIDGET (status), text.c_str ());
  }

  auto
  run (auto action)
  {
    return [weak = weak_from_this (), fn = std::move (action)] (auto... args)
      {
        auto self = weak.lock ();
        if (!self || !self->attached)
          return;
        try
          {
            fn (*self, args...);
          }
        catch (const std::exception &e)
          {
            self->message (e.what (), severity::warning);
          }
        if (self->attached && self->mapped)
          self->sensitivity ();
      };
  }

  camera::destination
  destination () const
  {
    auto options = control.connected () ? mounted->target->defaults : defaults;
    const auto directory = files::read (folder);
    if (control.connected () && directory != mounted->target->directory)
      options.base_pattern.reset ();
    options.ignore_jpeg = files::read (skip);
    return { directory, files::read (jobcode), files::read (pattern),
             std::move (options) };
  }

  void
  draft ()
  {
    if (!control.connected ())
      return;
    const auto &current = *mounted->target;
    const bool changed = files::read (folder) != current.directory
                         || files::read (jobcode) != current.jobcode
                         || files::read (pattern) != current.pattern
                         || files::read (skip) != current.defaults.ignore_jpeg;
    gtk_widget_set_visible (GTK_WIDGET (pending), changed);
  }

  std::string
  show_target ()
  {
    creating = false;
    const auto &current = *mounted->target;
    gtk_editable_set_text (GTK_EDITABLE (folder), current.directory.c_str ());
    gtk_editable_set_text (GTK_EDITABLE (jobcode), current.jobcode.c_str ());
    gtk_editable_set_text (GTK_EDITABLE (pattern), current.pattern.c_str ());
    gtk_check_button_set_active (skip, current.defaults.ignore_jpeg);
    const auto path = current.directory / current.subfolder ();
    gtk_widget_set_tooltip_text (GTK_WIDGET (folder), path.c_str ());
    const auto hint
        = _utf8 (std::string (_ ("unapplied changes - capturing to")) + " "
                 + (path / current.pattern).string ());
    gtk_label_set_text (pending, hint.c_str ());
    gtk_widget_set_tooltip_text (GTK_WIDGET (pending), hint.c_str ());
    draft ();
    return path.string ();
  }

  void
  sensitivity ()
  {
    const bool available = control.available (),
               connected = control.connected (), ready = !control.busy ();
    if (!ready
        && (gtk_widget_is_focus (shoot)
            || std::ranges::any_of (live_controls, gtk_widget_is_focus)))
      gtk_widget_grab_focus (canvas);
    gtk_widget_set_sensitive (scan, available && ready && !connected);
    gtk_widget_set_sensitive (
        open, ready && !connected && files::read (device) < cameras.size ());
    gtk_widget_set_sensitive (close, connected || !ready);
    if (connected && creating && ready)
      show_target ();
    gtk_widget_set_sensitive (create, connected && ready);
    gtk_widget_set_sensitive (gtk_widget_get_parent (create), ready);
    gtk_widget_set_sensitive (cancel, !ready);
    gtk_widget_set_sensitive (GTK_WIDGET (device), !connected && ready);
    gtk_widget_set_sensitive (GTK_WIDGET (settings), connected && ready);
    gtk_widget_set_sensitive (shoot, connected && ready && caps.capture);
    const bool preview = connected && ready && caps.preview;
    const auto *manual = setting ("manualfocusdrive");
    const auto *automatic = setting ("autofocusdrive");
    const bool advanced = preview && (setting ("eoszoomposition") || manual);
    for (auto *button : live_controls)
      gtk_widget_set_sensitive (button, preview);
    gtk_widget_set_sensitive (live_controls[1], advanced);
    for (int i : { 5, 6, 8, 9 })
      gtk_widget_set_sensitive (live_controls[i],
                                advanced && manual && manual->writable);
    gtk_widget_set_sensitive (live_controls[7],
                              preview && automatic && automatic->writable);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (live_controls[0]), live);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (live_controls[4]),
                                  display.mirror);
  }

  void
  refresh ()
  {
    if (strip)
      strip->refresh ();
    reference ();
  }

  void
  filmstrip ()
  {
    if (strip)
      gtk_box_remove (root, strip->widget ());
    strip = std::make_unique<thumb_table> (
        browse, workers, load,
        run ([] (state &s, version_id) { s.reference (); }));
    strip->filmstrip (7);
    strip->observe (run (
        [] (state &s)
          {
            if (s.anchor != s.browse.anchor ())
              s.reference ();
          }));
    gtk_box_append (root, strip->widget ());
  }

  void
  draw ()
  {
    gtk_widget_queue_draw (canvas);
  }

  void
  show (render_frame frame)
  {
    display.show (frame);
    if (callbacks.scope)
      callbacks.scope (
          std::make_shared<const render_frame> (std::move (frame)));
    draw ();
  }

  void
  clear ()
  {
    display.image.reset ();
    if (callbacks.scope)
      callbacks.scope ({});
  }

  void
  reference ()
  {
    if (still)
      still->cancel ();
    still.reset ();
    display.reference.reset ();
    if (outside && browse.position (*outside))
      {
        const auto id = *outside;
        outside.reset ();
        browse.select ({ browse.generation (), id });
      }
    else if (anchor != browse.anchor ())
      {
        outside.reset ();
        activated = true;
      }
    anchor = browse.anchor ();
    if (!live)
      clear ();
    draw ();
    if (!gtk_widget_get_mapped (GTK_WIDGET (root)))
      return;
    const auto kind = files::read (overlay);
    if ((live && !kind) || (!activated && (!live || kind != 2)))
      return;

    auto id = outside ? outside : anchor;
    if (live && kind == 2)
      {
        const auto text = files::read (overlay_id);
        if (text.empty ())
          return;
        std::int64_t number;
        auto [end, ec] = std::from_chars (text.data (),
                                          text.data () + text.size (), number);
        if (ec != std::errc{} || end != text.data () + text.size ()
            || number <= 0)
          throw std::invalid_argument (_ ("enter a version id"));
        id = version_id{ number };
        if (callbacks.settings)
          callbacks.settings->set_text (live_group, "overlay_imgid", text);
      }
    if (!id)
      return;
    browse_page page{ browse.generation (), 0, {} };
    if (auto index = browse.position (*id))
      page = browse.page (*index, 1);
    still = workers.submit (
        [path = database, page = std::move (page), id = *id,
         load = !live && callbacks.still ? callbacks.still ()
                                         : load] (std::stop_token stop) mutable
          {
            if (page.rows.empty ())
              {
                auto db = catalog_store::read_only (path);
                const auto row = find_version (db, id);
                if (!row)
                  throw std::invalid_argument (
                      _ ("unknown reference version"));
                page.rows.push_back ({ id, row->source, row->head, 0, false });
              }
            auto frame = load (page, 1600, stop).frame;
            check_canceled (stop);
            return frame;
          },
        news.remote ());
    if (!still)
      throw std::runtime_error (_ ("preview queue closed"));
  }

  void
  reset_camera ()
  {
    control.disconnect ();
    creating = false;
    latest.reset ();
    outside.reset ();
    gtk_widget_set_visible (GTK_WIDGET (pending), false);
    live = false;
    caps = {};
    properties.clear ();
    properties_panel ();
    objects.clear ();
    expected = 0;
    clear ();
    display = {};
    pan.reset ();
    pending_pan = false;
    for (auto *label : { model, info, battery })
      gtk_label_set_text (label, "");
    gtk_multi_selection_set_model (GTK_MULTI_SELECTION (card), nullptr);
    _replace (property, properties, [] (const auto &p) { return p.label; });
  }

  void
  disconnect ()
  {
    reset_camera ();
    reference ();
    sensitivity ();
  }

  const camera::property *
  setting (std::string_view key) const
  {
    const auto it
        = std::ranges::find (properties, key, &camera::property::key);
    return it == properties.end () ? nullptr : &*it;
  }

  void
  bar ()
  {
    const auto i = files::read (device);
    gtk_label_set_text (
        model, i < cameras.size () ? _utf8 (cameras[i].model).c_str () : "");
    std::string text;
    for (const auto &[key, name] : pinned)
      if (auto *p = setting (key))
        text += "     " + name + ": " + _text (p->current);
    const auto *level = setting ("batterylevel");
    const auto charge = std::string (_ ("battery")) + ": "
                        + (level ? _text (level->current) : _ ("n/a"));
    gtk_label_set_text (battery, _utf8 (charge).c_str ());
    text = _utf8 (text);
    gtk_label_set_text (info, text.c_str ());
    gtk_widget_set_tooltip_text (GTK_WIDGET (info), text.c_str ());
  }

  void
  edit_value ()
  {
    read = {};
    while (auto *first = gtk_widget_get_first_child (GTK_WIDGET (edit)))
      gtk_box_remove (edit, first);
    const auto index = files::read (property);
    if (index >= properties.size ())
      return;
    const auto &p = properties[index];
    gtk_editable_set_text (
        GTK_EDITABLE (label),
        _utf8 (pinned.contains (p.key) ? pinned.at (p.key) : p.label)
            .c_str ());
    if (!p.writable)
      {
        gtk_label_set_text (_label (edit), _utf8 (_text (p.current)).c_str ());
        return;
      }
    if (!p.choices.empty ())
      {
        std::vector<const char *> options;
        for (const auto &item : p.choices)
          options.push_back (item.c_str ());
        const auto current
            = std::ranges::find (p.choices, std::get<std::string> (p.current));
        auto *choice
            = files::choice (edit, _ ("value"), options,
                             current == p.choices.end ()
                                 ? GTK_INVALID_LIST_POSITION
                                 : guint (current - p.choices.begin ()));
        read = [choice, choices = p.choices]
          { return choices.at (files::read (choice)); };
      }
    else if (auto *current = std::get_if<bool> (&p.current))
      {
        auto *toggle = files::toggle (edit, _ ("enabled"), *current);
        read = [toggle] { return files::read (toggle); };
      }
    else if (auto *current = std::get_if<float> (&p.current))
      {
        auto *entry = GTK_SPIN_BUTTON (
            gtk_spin_button_new_with_range (p.minimum, p.maximum, p.step));
        gtk_spin_button_set_value (entry, *current);
        gtk_accessible_update_property (GTK_ACCESSIBLE (entry),
                                        GTK_ACCESSIBLE_PROPERTY_LABEL,
                                        _ ("value"), -1);
        gtk_box_append (edit, GTK_WIDGET (entry));
        read = [entry] { return float (gtk_spin_button_get_value (entry)); };
      }
    else if (auto *current = std::get_if<int> (&p.current))
      {
        auto *entry = files::number (edit, _ ("date (Unix seconds)"), 0,
                                     INT_MAX, *current);
        read = [entry] { return files::read (entry); };
      }
    else
      {
        auto *entry
            = files::text (edit, _ ("value"), _utf8 (_text (p.current)));
        read = [entry] { return files::read (entry); };
      }
    files::button (
        edit, _ ("apply value"),
        run (
            [] (state &s)
              {
                if (s.read)
                  s.control.change (
                      s.properties.at (files::read (s.property)).key,
                      s.read ());
              }));
  }

  void
  properties_panel ()
  {
    quick_links.clear ();
    while (auto *first = gtk_widget_get_first_child (GTK_WIDGET (quick)))
      gtk_box_remove (quick, first);
    const auto add = [this] (const char *name, const char *key,
                             const char *fallback = nullptr)
      {
        auto *p = setting (key);
        if ((!p || p->choices.empty ()) && fallback)
          p = setting (fallback);
        if (!p || p->choices.empty ())
          return;
        auto *row = _box (quick);
        auto *value = files::choice (row, name, {}, GTK_INVALID_LIST_POSITION);
        _replace (value, p->choices, [] (const auto &x) { return x; });
        const auto index = std::ranges::find (
            p->choices, std::get<std::string> (p->current));
        gtk_drop_down_set_selected (value,
                                    index == p->choices.end ()
                                        ? GTK_INVALID_LIST_POSITION
                                        : guint (index - p->choices.begin ()));
        gtk_widget_set_sensitive (GTK_WIDGET (value), p->writable);
        const std::function<void ()> change = run (
            [key = p->key, value] (state &s)
              {
                const auto *value_list = s.setting (key);
                const auto &next
                    = value_list->choices.at (files::read (value));
                if (next != std::get<std::string> (value_list->current))
                  {
                    gtk_widget_grab_focus (s.canvas);
                    s.control.change (key, next);
                  }
              });
        quick_links.push_back (
            gtk::connect (value, "notify::selected", change));
        auto *eye = GTK_TOGGLE_BUTTON (
            _icon (row, "view-reveal-symbolic",
                   _ ("toggle view property in center view"), true));
        gtk_widget_set_hexpand (GTK_WIDGET (eye), false);
        gtk_toggle_button_set_active (eye, pinned.contains (p->key));
        const std::function<void ()> toggle = run (
            [key = p->key, name, eye] (state &s)
              {
                if (gtk_toggle_button_get_active (eye))
                  s.pinned[key] = name;
                else
                  s.pinned.erase (key);
                s.bar ();
              });
        quick_links.push_back (gtk::connect (eye, "toggled", toggle));
      };
    add (_ ("program"), "expprogram");
    add (_ ("focus mode"), "focusmode", "drivemode");
    add (_ ("aperture"), "f-number", "aperture");
    add (_ ("focal length"), "focallength");
    add (_ ("shutterspeed"), "shutterspeed2", "shutterspeed");
    add (_ ("ISO"), "iso");
    add (_ ("WB"), "whitebalance");
    add (_ ("quality"), "imagequality");
    add (_ ("size"), "imagesize");
  }

  void
  configure (std::vector<camera::property> values)
  {
    const auto index = files::read (property);
    const auto key
        = index < properties.size () ? properties[index].key : "shutterspeed";
    const bool changed
        = !std::ranges::equal (properties, values,
                               [] (const auto &a, const auto &b)
                                 {
                                   return a.key == b.key && a.label == b.label
                                          && a.choices == b.choices
                                          && a.writable == b.writable;
                                 });
    const bool edit_changed
        = changed
          || (index < properties.size ()
              && (properties[index].current != values[index].current
                  || properties[index].minimum != values[index].minimum
                  || properties[index].maximum != values[index].maximum
                  || properties[index].step != values[index].step));
    const bool choices_changed
        = changed
          || !std::ranges::equal (
              properties, values, [] (const auto &a, const auto &b)
                { return a.choices.empty () || a.current == b.current; });
    properties = std::move (values);
    if (changed)
      {
        _replace (property, properties,
                  [] (const auto &p) { return p.label; });
        const auto selected
            = std::ranges::find (properties, key, &camera::property::key);
        if (selected != properties.end ())
          gtk_drop_down_set_selected (property,
                                      selected - properties.begin ());
      }
    if (edit_changed)
      edit_value ();
    if (choices_changed)
      properties_panel ();
    bar ();
    if (const auto *p = zoom_control ())
      {
        display.zoom = std::get<std::string> (p->current) != "1";
        draw ();
      }
  }

  const camera::property *
  zoom_control () const
  {
    const auto *p = setting ("eoszoom");
    if (p && p->writable && std::holds_alternative<std::string> (p->current)
        && (p->choices.empty ()
            || (std::ranges::contains (p->choices, "1")
                && std::ranges::contains (p->choices, "5"))))
      return p;
    return nullptr;
  }

  void
  zoom ()
  {
    if (!live || control.busy ())
      return;
    if (const auto *p = zoom_control ())
      control.change (p->key, std::string (display.zoom ? "1" : "5"));
    else
      {
        display.zoom = !display.zoom;
        draw ();
      }
  }

  std::optional<position>
  camera_position () const
  {
    const auto *p = setting ("eoszoomposition");
    if (!p || !p->writable)
      return {};
    const auto *text = std::get_if<std::string> (&p->current);
    if (!text)
      return {};
    const auto end = text->data () + text->size ();
    position result;
    const auto [comma, error] = std::from_chars (text->data (), end, result.x);
    if (error != std::errc{} || comma == end || *comma != ',')
      return {};
    const auto [last, ec] = std::from_chars (comma + 1, end, result.y);
    if (ec != std::errc{} || last != end)
      return {};
    return result;
  }

  void
  send_pan ()
  {
    if (pending_pan && !control.busy ())
      {
        pending_pan = false;
        control.change ("eoszoomposition",
                        std::format ("{},{}", pan->x, pan->y));
      }
  }

  void
  move (drag_phase phase, pointer_sample point)
  {
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (canvas);
        pressed = point;
        if (live && display.zoom)
          {
            if (!pan || !control.busy ())
              pan = camera_position ();
            if (pan)
              gtk_widget_set_cursor_from_name (canvas, "pointer");
          }
      }
    if (live && !display.zoom)
      {
        display.drag (phase, point);
        draw ();
      }
    if (live && display.zoom && pan && phase != drag_phase::cancel)
      {
        // camera coordinates follow the rotation even on a mirrored display
        auto u = pressed.x - point.x, v = pressed.y - point.y;
        for (unsigned turn = 0; turn < display.rotation; ++turn)
          u = std::exchange (v, -u);
        pressed = point;
        if (u || v)
          {
            pan->x = int (
                std::clamp (pan->x + std::trunc (u), 0., double (INT_MAX)));
            pan->y = int (
                std::clamp (pan->y + std::trunc (v), 0., double (INT_MAX)));
            pending_pan = true;
            send_pan ();
          }
      }
    if (phase == drag_phase::cancel)
      {
        pan.reset ();
        pending_pan = false;
      }
    if (phase == drag_phase::cancel || phase == drag_phase::end)
      gtk_widget_set_cursor_from_name (canvas, "default");
  }

  void
  turn (unsigned quarters)
  {
    display.rotation = (display.rotation + quarters) % 4;
    draw ();
  }

  void
  drive (int step)
  {
    const auto *p = setting (step ? "manualfocusdrive" : "autofocusdrive");
    if (!p || !p->writable)
      throw std::invalid_argument (_ ("camera focus control unavailable"));
    if (!step)
      control.change (p->key, true);
    else if (std::holds_alternative<float> (p->current))
      {
        const float amount = std::abs (step) == 3 ? 250 : 50;
        control.change (p->key, std::clamp (step < 0 ? amount : -amount,
                                            p->minimum, p->maximum));
      }
    else if (p->choices.size () >= 7)
      control.change (p->key, p->choices.at (3 + step));
    else
      throw std::invalid_argument (_ ("unsupported focus control"));
  }

  void
  capture ()
  {
    if (!control.connected () || !caps.capture)
      return;
    if (control.busy ())
      return message (_ ("capture not started - camera busy"),
                      severity::warning);
    g_autofree char *key = g_uuid_string_random ();
    const camera::sequence plan{
      key, gtk_toggle_button_get_active (sequence) ? files::read (count) : 1,
      std::chrono::seconds (
          gtk_toggle_button_get_active (timer) ? files::read (delay) : 0),
      gtk_toggle_button_get_active (bracket) ? files::read (brackets) : 0,
      files::read (step)
    };
    control.capture (plan);
    progress = 0;
    expected = plan.total ();
    message (_ ("capturing photographs"));
  }

  void
  collect ()
  {
    const auto held = shared_from_this ();
    if (!mapped)
      return;
    try
      {
        from_catalog ();
      }
    catch (const std::exception &e)
      {
        message (e.what ());
      }
  }

  void
  from_catalog ()
  {
    auto ready = take_finished (still);
    if (!ready)
      return;
    auto frame = ready->get ();
    if (live)
      display.compare (frame);
    else
      return show (std::move (frame));
    draw ();
  }

  void
  from_camera (camera::report r)
  {
    if (r.lost && callbacks.lost)
      {
        if (!r.error.empty ())
          message (r.error, severity::warning);
        return callbacks.lost ();
      }
    if (r.devices)
      {
        cameras = std::move (*r.devices);
        _replace (device, cameras,
                  [] (const auto &d) { return d.model + " - " + d.port; });
        if (!cameras.empty ())
          gtk_drop_down_set_selected (device, mounted->selected);
        if (!r.opened)
          message (cameras.empty () ? _ ("no camera detected")
                                    : _ ("select a camera to connect"));
      }
    if (r.opened)
      caps = *r.opened;
    if (r.target)
      {
        const auto label
            = r.opened ? _ ("camera connected") : _ ("new session initiated");
        message (std::string (label) + "   " + show_target ());
        if (!r.opened && latest && callbacks.open_roll)
          callbacks.open_roll (*latest);
      }
    if (r.streaming)
      {
        live = *r.streaming;
        clear ();
        reference ();
      }
    if (r.properties)
      configure (std::move (*r.properties));
    if (r.files)
      {
        objects = std::move (*r.files);
        _set_files (card, objects);
      }
    if (r.image)
      show (std::move (*r.image));
    if (anchor != browse.anchor ())
      reference ();
    bool received = false;
    for (auto &file : r.arrivals)
      {
        if (file.version)
          {
            latest = file;
            received = true;
          }
        if (expected)
          {
            const auto prefix = std::string (_ ("captured")) + " "
                                + std::to_string (++progress) + " / "
                                + std::to_string (expected);
            message (prefix + "   " + file.path.string ());
          }
        else
          message (file.version ? file.path.string ()
                                : _ ("file already imported or skipped"));
      }
    if (r.completed || r.canceled)
      expected = 0;
    if (r.lost)
      disconnect ();
    if (!live || !display.zoom || r.canceled || !r.error.empty ())
      {
        pan.reset ();
        pending_pan = false;
      }
    else
      send_pan ();
    if (!r.error.empty ())
      message (r.error, severity::warning);
    else if (r.canceled)
      message (_ ("camera job canceled"));
    sensitivity ();
    if (received && latest)
      {
        activated = true;
        outside = latest->version;
        refresh ();
      }
  }

  void
  build (bool hosted)
  {
    auto *center = _box (root);
    auto *picture = _box (center, GTK_ORIENTATION_VERTICAL);
    gtk_widget_set_hexpand (GTK_WIDGET (picture), true);
    gtk_box_set_spacing (picture, 0);
    auto *bar = GTK_OVERLAY (gtk_overlay_new ());
    gtk_overlay_set_child (bar, drawing_area (nullptr, 0, 18,
                                              [] (const paint_context &ctx)
                                                {
                                                  cairo_set_source_rgb (
                                                      ctx.cr, 0, 0, 0);
                                                  cairo_paint (ctx.cr);
                                                }));
    auto *line = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 5));
    gtk_widget_set_margin_start (GTK_WIDGET (line), 5);
    gtk_widget_set_margin_end (GTK_WIDGET (line), 5);
    gtk_overlay_add_overlay (bar, GTK_WIDGET (line));
    model = _label (line);
    info = _label (line);
    battery = _label (line);
    gtk_widget_set_hexpand (GTK_WIDGET (info), true);
    gtk_label_set_xalign (info, .5f);
    gtk_label_set_xalign (battery, 1);
    g_autoptr (PangoAttrList) style = pango_attr_list_new ();
    pango_attr_list_insert (style, pango_attr_weight_new (PANGO_WEIGHT_BOLD));
    pango_attr_list_insert (style,
                            pango_attr_size_new_absolute (11 * PANGO_SCALE));
    for (auto *label : { model, info, battery })
      gtk_label_set_attributes (label, style);
    gtk_box_append (picture, GTK_WIDGET (bar));
    canvas = snapshot_area (_ ("tethered photograph"), 180, 130,
                            [weak = weak_from_this ()] (
                                GtkSnapshot *snapshot, int w, int h, int scale)
                              {
                                if (auto s = weak.lock ())
                                  s->display.paint (snapshot, w, h, scale,
                                                    s->live);
                              });
    gtk_widget_set_vexpand (canvas, true);
    gtk_widget_set_hexpand (canvas, true);
    gtk_widget_set_focusable (canvas, true);
    gtk_box_append (picture, canvas);
    pending = _label (picture);
    gtk_widget_set_visible (GTK_WIDGET (pending), false);
    auto *panel = side.get ();
    files::compact (panel, true);
    files::compact (session.get (), true);
    files::compact (shown.get (), true);
    if (!hosted)
      {
        status = _label (picture);
        auto *scroll = gtk_scrolled_window_new ();
        gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                        GTK_POLICY_NEVER,
                                        GTK_POLICY_AUTOMATIC);
        gtk_widget_set_size_request (scroll, 360, -1);
        gtk_box_append (center, scroll);
        gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                       GTK_WIDGET (panel));
      }
    if (!hosted)
      {
        gtk_box_append (panel, GTK_WIDGET (session.get ()));
        gtk_box_append (panel, GTK_WIDGET (shown.get ()));
      }
    const auto file = preferences::path (callbacks.settings);
    preferences saved;
    try
      {
        saved = preferences::load (file);
      }
    catch (const std::exception &e)
      {
        message (e.what ());
      }
    pinned = std::move (saved.labels);
    auto initial = control.connected () ? *mounted->target
                                        : saved.initial (std::move (defaults));
    defaults = std::move (initial.defaults);
    jobcode = files::text (session.get (), _ ("jobcode"), initial.jobcode);
    folder = files::path (session.get (), _ ("directory"), file_choice::folder,
                          initial.directory);
    pattern = files::text (session.get (), _ ("filename"), initial.pattern);
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (pattern),
        _ ("use $(JOBCODE), $(SEQUENCE), $(FILE_NAME) and $(FILE_EXTENSION)"));
    skip = files::toggle (session.get (), _ ("skip JPEG files"),
                          defaults.ignore_jpeg);
    for (auto *entry : { folder, jobcode, pattern })
      links.push_back (gtk::connect (entry, "changed", [this] { draft (); }));
    links.push_back (gtk::connect (skip, "toggled", [this] { draft (); }));
    create = files::button (session.get (), _ ("create session"),
                            run (
                                [] (state &s)
                                  {
                                    s.creating = true;
                                    s.control.start (s.destination ());
                                  }));
    gtk_box_reorder_child_after (session.get (), create,
                                 gtk_widget_get_parent (GTK_WIDGET (jobcode)));
    fps = files::number (session.get (), _ ("live view fps"), 1, 60,
                         saved.fps);
    control.frame_rate (saved.fps);
    files::button (session.get (), _ ("apply camera preferences"),
                   run (
                       [file] (state &s)
                         {
                           preferences{ files::read (s.jobcode),
                                        files::read (s.pattern),
                                        files::read (s.fps), s.pinned }
                               .save (file);
                           if (s.mounted->remember)
                             s.mounted->remember (files::read (s.jobcode));
                           s.control.frame_rate (files::read (s.fps));
                           s.message (_ ("camera preferences saved"));
                         }));

    auto *sequence_panel = files::section (panel, _ ("camera control"));
    gtk_box_set_spacing (sequence_panel, 2);
    auto *modes = _box (sequence_panel);
    gtk_label_set_text (_label (modes), _ ("modes"));
    timer = GTK_TOGGLE_BUTTON (_icon (
        modes, "alarm-symbolic", _ ("toggle delayed capture mode"), true));
    sequence = GTK_TOGGLE_BUTTON (_icon (modes, "view-grid-symbolic",
                                         _ ("toggle sequenced capture mode"),
                                         true));
    bracket = GTK_TOGGLE_BUTTON (_icon (modes, "camera-photo-symbolic",
                                        _ ("toggle bracketed capture mode"),
                                        true));
    auto field = [sequence_panel] (GtkToggleButton *enabled, const char *text,
                                   int limit)
      {
        auto *input = files::number (sequence_panel, text, 1, limit, 1);
        g_object_bind_property (enabled, "active", input, "sensitive",
                                G_BINDING_SYNC_CREATE);
        return input;
      };
    delay = field (timer, _ ("timer (s)"), 60);
    count = field (sequence, _ ("count"), 9999);
    brackets = field (bracket, _ ("brackets"), 5);
    step = field (bracket, _ ("bkt. steps"), 9);
    auto *capture_row = _box (panel);
    shoot = files::button (capture_row, _ ("capture"),
                           run ([] (state &s) { s.capture (); }));
    gtk_widget_set_hexpand (shoot, true);
    cancel = files::button (capture_row, _ ("cancel"),
                            run (
                                [] (state &s)
                                  {
                                    s.move (drag_phase::cancel, {});
                                    s.control.cancel ();
                                    if (!s.control.busy ())
                                      s.expected = 0;
                                    s.message (
                                        s.control.busy ()
                                            ? _ ("canceling camera job")
                                            : _ ("camera job canceled"));
                                  }));
    settings = _box (panel, GTK_ORIENTATION_VERTICAL);
    quick = _box (files::section (settings, _ ("properties")),
                  GTK_ORIENTATION_VERTICAL);
    gtk_box_set_spacing (quick, 2);
    auto *controls = files::group (settings, _ ("additional properties"));
    property = files::choice (controls, _ ("property"), {},
                              GTK_INVALID_LIST_POSITION);
    edit = _box (controls, GTK_ORIENTATION_VERTICAL);
    label = files::text (controls, _ ("display label"), "");
    files::changed (property,
                    run ([] (state &s, unsigned) { s.edit_value (); }));
    auto *actions = _box (controls);
    files::button (
        actions, _ ("pin label"),
        run (
            [] (state &s)
              {
                s.pinned[s.properties.at (files::read (s.property)).key]
                    = files::read (s.label);
                s.properties_panel ();
                s.bar ();
              }));
    files::button (actions, _ ("unpin"),
                   run (
                       [] (state &s)
                         {
                           s.pinned.erase (
                               s.properties.at (files::read (s.property)).key);
                           s.properties_panel ();
                           s.bar ();
                         }));
    files::button (actions, _ ("refresh"),
                   run ([] (state &s) { s.control.read_settings (); }));

    auto *storage = files::group (settings, _ ("camera storage"));
    card = _card (storage);
    auto *media = _box (storage);
    gtk_box_set_homogeneous (media, true);
    files::button (media, _ ("list files"),
                   run ([] (state &s) { s.control.list (); }));
    files::button (media, _ ("preview"),
                   run (
                       [] (state &s)
                         {
                           if (s.live)
                             throw std::invalid_argument (
                                 _ ("stop live view before previewing files"));
                           s.control.thumbnail (
                               _selected (s.card, s.objects).front ().remote);
                           if (s.still)
                             s.still->cancel ();
                           s.still.reset ();
                         }));
    files::button (
        media, _ ("import selected"),
        run ([] (state &s)
               { s.control.download (_selected (s.card, s.objects)); }));

    auto *connection_panel = files::group (panel, _ ("connection"));
    device = files::choice (connection_panel, _ ("camera"), {},
                            GTK_INVALID_LIST_POSITION);
    auto *connection = _box (connection_panel, GTK_ORIENTATION_VERTICAL);
    scan = files::button (connection, _ ("detect cameras"),
                          run (
                              [] (state &s)
                                {
                                  s.control.detect ();
                                  s.message (_ ("detecting cameras"));
                                }));
    open = files::button (connection, _ ("connect"),
                          run (
                              [] (state &s)
                                {
                                  s.control.connect (
                                      s.cameras.at (files::read (s.device)),
                                      s.destination ());
                                  s.message (_ ("connecting to camera"));
                                }));
    close = files::button (connection, _ ("disconnect"),
                           run (
                               [] (state &s)
                                 {
                                   s.disconnect ();
                                   s.message (_ ("camera disconnected"));
                                 }));

    auto *row = _box (shown.get ());
    gtk_box_set_homogeneous (row, true);
    for (std::size_t i = 0; i < live_controls.size (); ++i)
      {
        if (i == 5)
          {
            row = _box (shown.get ());
            gtk_box_set_homogeneous (row, true);
          }
        const auto &command = tether_view::controls ()[i];
        auto *button
            = _icon (row, command.icon, _ (command.label), command.toggle);
        live_controls[i] = button;
        files::clicked (button, run (command.invoke));
      }
    overlay
        = files::choice (shown.get (), _ ("overlay"),
                         { _ ("none"), _ ("selected image"), _ ("id") }, 0);
    auto *by_id = _box (shown.get (), GTK_ORIENTATION_VERTICAL);
    auto *store = callbacks.settings;
    overlay_id
        = files::text (by_id, _ ("image id"),
                       store ? store->text (live_group, "overlay_imgid") : "");
    const std::function<void ()> load_reference
        = run ([] (state &s) { s.reference (); });
    links.push_back (gtk::connect (overlay_id, "activate", load_reference));
    files::button (by_id, _ ("load reference"), load_reference);
    auto *comparison = _box (shown.get (), GTK_ORIENTATION_VERTICAL);
    files::changed (
        overlay,
        run (
            [comparison, by_id] (state &s, unsigned mode)
              {
                gtk_widget_set_visible (GTK_WIDGET (by_id), mode == 2);
                gtk_widget_set_visible (GTK_WIDGET (comparison), mode != 0);
                if (s.live)
                  s.reference ();
              }));
    auto *mode = files::choice (comparison, _ ("overlay mode"),
                                camera::live_view::operators (),
                                store ? store->get (live_overlay_mode) : 0);
    files::changed (mode, run (
                              [] (state &s, unsigned index)
                                {
                                  s.display.mode = index;
                                  if (s.callbacks.settings)
                                    s.callbacks.settings->set (
                                        live_overlay_mode, int (index));
                                  s.draw ();
                                }));
    opacity = files::number (comparison, _ ("opacity (%)"), 0, 100, 100);
    links.push_back (gtk::connect (opacity, "value-changed",
                                   [this] (GtkSpinButton *spin)
                                     {
                                       display.opacity
                                           = gtk_spin_button_get_value (spin)
                                             / 100.;
                                       draw ();
                                     }));
    display.split = store && store->get (split_line);
    split = files::toggle (comparison, _ ("split line"), display.split);
    links.push_back (
        gtk::connect (split, "toggled",
                      [this] (GtkCheckButton *button)
                        {
                          display.split = gtk_check_button_get_active (button);
                          if (callbacks.settings)
                            callbacks.settings->set (split_line,
                                                     display.split);
                          draw ();
                        }));
    files::button (comparison, _ ("rotate split"),
                   run (
                       [] (state &s)
                         {
                           s.display.rotate_split ();
                           s.draw ();
                         }));
    auto *grid = files::choice (
        shown.get (), _ ("guide"),
        { _ ("none"), _ ("thirds"), _ ("center"), _ ("grid") }, 0);
    files::changed (grid, run (
                              [] (state &s, unsigned value)
                                {
                                  s.display.guide = value;
                                  s.draw ();
                                }));
    bind_input (
        canvas,
        { .drag = run ([] (state &s, drag_phase phase, pointer_sample point)
                         { s.move (phase, point); }),
          .secondary = run ([] (state &s, pointer_sample) { s.zoom (); }),
          .middle = run ([] (state &s, pointer_sample) { s.zoom (); }) });
    bind_input (
        GTK_WIDGET (root),
        { .key
          = [weak = weak_from_this ()] (guint key, GdkModifierType modifiers)
            {
              auto s = weak.lock ();
              if (!s || !s->attached || modifiers)
                return false;
              if (key != GDK_KEY_Left && key != GDK_KEY_Right)
                return false;
              const int delta = key == GDK_KEY_Left ? -1 : 1;
              return s->strip ? s->strip->step (delta)
                              : s->browse.step (delta);
            } });
    links.push_back (gtk::connect (
        root, "map",
        [this]
          {
            mapped = true;
            visitor
                = mounted->observe (run ([] (state &s, camera::report r)
                                           { s.from_camera (std::move (r)); }),
                                    true);
            sensitivity ();
            try
              {
                refresh ();
              }
            catch (const std::exception &e)
              {
                message (e.what ());
              }
          }));
    links.push_back (gtk::connect (root, "unmap", [this] { stop (); }));
    if (!hosted)
      filmstrip ();
    if (!control.available ())
      message (_ ("camera support unavailable in this build"));
    sensitivity ();
  }

  void
  stop ()
  {
    if (!std::exchange (mapped, false))
      return;
    visitor.reset ();
    mounted->leave ();
    live = false;
    pan.reset ();
    pending_pan = false;
    if (still)
      still->cancel ();
    still.reset ();
  }

  void
  detach ()
  {
    attached = false;
    stop ();
    links.clear ();
    quick_links.clear ();
    unbind_input (canvas);
    unbind_input (GTK_WIDGET (root));
    strip.reset ();
    g_object_unref (root);
  }
};

std::span<const tether_view::command, 10>
tether_view::controls ()
{
  static constexpr std::array commands{
    command{ "lib/live_view/toggle live view", N_ ("toggle live view"),
             "view-reveal-symbolic",
             [] (state &s) { s.control.live (!s.live); }, GDK_KEY_v, true },
    command{ "lib/live_view/zoom live view", N_ ("zoom live view"),
             "zoom-in-symbolic", [] (state &s) { s.zoom (); }, GDK_KEY_w },
    command{ "lib/live_view/rotate 90 degrees CCW",
             N_ ("rotate 90 degrees CCW"), "object-rotate-left-symbolic",
             [] (state &s) { s.turn (3); } },
    command{ "lib/live_view/rotate 90 degrees CW", N_ ("rotate 90 degrees CW"),
             "object-rotate-right-symbolic", [] (state &s) { s.turn (1); } },
    command{ "lib/live_view/flip live view horizontally",
             N_ ("flip live view horizontally"),
             "object-flip-horizontal-symbolic",
             [] (state &s)
               {
                 s.display.mirror = !s.display.mirror;
                 s.draw ();
               },
             0, true },
    command{ "lib/live_view/move focus point in (big steps)",
             N_ ("move focus point in (big steps)"), "pan-start-symbolic",
             [] (state &s) { s.drive (-3); } },
    command{ "lib/live_view/move focus point in (small steps)",
             N_ ("move focus point in (small steps)"), "go-previous-symbolic",
             [] (state &s) { s.drive (-1); } },
    command{ "lib/live_view/run autofocus", N_ ("run autofocus"),
             "changes-prevent-symbolic", [] (state &s) { s.drive (0); } },
    command{ "lib/live_view/move focus point out (small steps)",
             N_ ("move focus point out (small steps)"), "go-next-symbolic",
             [] (state &s) { s.drive (1); } },
    command{ "lib/live_view/move focus point out (big steps)",
             N_ ("move focus point out (big steps)"), "pan-end-symbolic",
             [] (state &s) { s.drive (3); } }
  };
  return commands;
}

void
tether_view::activate (std::size_t index)
{
  if (gtk_widget_is_sensitive (data->live_controls.at (index)))
    data->run (controls ()[index].invoke) ();
}

void
tether_view::capture ()
{
  data->run ([] (state &s) { s.capture (); }) ();
}

tether_view::tether_view (std::filesystem::path database, edit_events &events,
                          browse_session &browse, work_queue &workers,
                          thumb_table::loader load, bound_target monitor,
                          import_options defaults, camera::provider driver)
    : data (std::make_shared<state> (
          database,
          camera_mount (database, events, workers, monitor, std::move (driver))
              .data,
          browse, workers, std::move (load), monitor, std::move (defaults)))
{
  data->build (false);
}

tether_view::tether_view (std::filesystem::path database,
                          browse_session &browse, work_queue &workers,
                          thumb_table::loader load, bound_target monitor,
                          import_options defaults, const camera_mount &mounted,
                          host callbacks)
    : data (std::make_shared<state> (
          std::move (database), mounted.data, browse, workers,
          std::move (load), std::move (monitor), std::move (defaults)))
{
  data->control.restart_sequence ();
  data->callbacks = std::move (callbacks);
  data->anchor = browse.anchor ();
  data->build (true);
}

tether_view::~tether_view () { data->detach (); }
GtkWidget *
tether_view::widget () const
{
  return GTK_WIDGET (data->root);
}
GtkWidget *
tether_view::canvas () const
{
  return data->canvas;
}
GtkWidget *
tether_view::tools () const
{
  return GTK_WIDGET (data->side.get ());
}

GtkWidget *
tether_view::session_panel () const
{
  return GTK_WIDGET (data->session.get ());
}
GtkWidget *
tether_view::live_panel () const
{
  return GTK_WIDGET (data->shown.get ());
}

bool
tether_view::busy () const
{
  return data->control.busy () || data->still
         || (data->strip && data->strip->busy ());
}
bool
tether_view::connected () const
{
  return data->control.connected ();
}
void
tether_view::watch (thumb_table &table)
{
  if (data->observed == &table)
    return;
  data->observed = &table;
  table.observe (data->run (
      [] (state &s)
        {
          s.activated = true;
          s.outside.reset ();
          s.reference ();
        }));
}

void
tether_view::refresh ()
{
  data->refresh ();
}

void
tether_view::set_monitor (bound_target monitor, thumb_table::loader load)
{
  data->control.set_monitor (std::move (monitor));
  data->load = std::move (load);
  if (data->strip)
    data->filmstrip ();
  data->refresh ();
}
}
