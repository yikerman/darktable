/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/tethering.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presenter.hpp"
#include "ui/libs/live_view.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <glib/gi18n.h>
#include <utility>

namespace dt
{
namespace
{
struct preferences
{
  std::string code, pattern;
  int fps = 15;
  std::map<std::string, std::string> labels{ { "iso", "ISO" },
                                             { "aperture", _ ("aperture") },
                                             { "shutterspeed",
                                               _ ("shutter") } };

  static std::filesystem::path
  path ()
  {
    return std::filesystem::path (g_get_user_config_dir ()) / "darktable"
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
  load ()
  {
    preferences result;
    if (!std::filesystem::exists (path ()))
      return result;
    g_autoptr (GKeyFile) file = g_key_file_new ();
    g_autoptr (GError) error = nullptr;
    if (!g_key_file_load_from_file (file, path ().c_str (), G_KEY_FILE_NONE,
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
  save () const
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
    std::filesystem::create_directories (path ().parent_path ());
    g_autoptr (GError) error = nullptr;
    if (!g_key_file_save_to_file (file, path ().c_str (), &error))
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

GtkStringList *
_strings (const auto &items, auto text)
{
  auto *result = gtk_string_list_new (nullptr);
  for (const auto &item : items)
    gtk_string_list_append (result, _utf8 (text (item)).c_str ());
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

std::vector<camera::object>
_selected (GtkSelectionModel *card, const std::vector<camera::object> &objects)
{
  std::vector<camera::object> result;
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
  edit_events &events;
  std::function<void (std::string)> report;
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

  state (std::filesystem::path path, edit_events &events, work_queue &queue,
         bound_target monitor, camera::provider driver,
         std::function<void (std::string)> report)
      : events (events), report (std::move (report)),
        control (std::move (path), queue, std::move (monitor),
                 std::move (driver), news.remote ())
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
  poll ()
  {
    auto hold = shared_from_this ();
    const bool active = tethered && !visitor.expired ();
    auto r = control.poll (active);
    again = {};
    if (r.wait)
      again = gtk::after (r.wait->count (), [this] { poll (); });
    if (r.devices)
      {
        cameras = *r.devices;
        selected = 0;
      }
    if (r.opened)
      caps = *r.opened;
    if (r.target)
      {
        target = r.target;
        if (!r.opened && remember)
          remember (target->jobcode);
      }
    if (r.properties)
      properties = *r.properties;
    const auto current = visitor;
    if (!r.imported.empty ())
      events.publish (catalog_change{ std::move (r.imported) });
    if (auto show = current.lock ())
      (*show) (std::move (r));
    else if (!r.error.empty () && report)
      report (std::move (r.error));
  }

  void
  leave ()
  {
    visitor.reset ();
    again = {};
    if (control.busy ())
      control.cancel ();
    news ();
  }
};

camera_mount::camera_mount (std::filesystem::path database,
                            edit_events &events, work_queue &workers,
                            bound_target monitor, camera::provider driver,
                            std::function<void (std::string)> report,
                            std::function<void (const std::string &)> remember)
    : data (std::make_shared<state> (std::move (database), events, workers,
                                     std::move (monitor), std::move (driver),
                                     std::move (report)))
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
  return data->control.connected () && data->caps.capture;
}

void
camera_mount::import_panel (GtkBox *parent,
                            std::function<import_options ()> options,
                            std::function<void ()> enter)
{
  struct pick
  {
    GtkDropDown *devices;
    GtkWidget *detect, *open, *close, *shoot, *list, *get, *selection;
    GtkSelectionModel *card;
    std::vector<camera::object> files;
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
      gtk_widget_set_sensitive (list, ready);
      gtk_widget_set_sensitive (shoot, ready);
      gtk_widget_set_visible (selection, mounted && !files.empty ());
      gtk_widget_set_sensitive (get, ready);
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
      if (!s.control.connected () || reply.files)
        {
          files = reply.files ? std::move (*reply.files)
                              : std::vector<camera::object>{};
          auto *labels = _strings (files, [] (const auto &f)
                                     { return f.folder + "/" + f.name; });
          gtk_multi_selection_set_model (GTK_MULTI_SELECTION (card),
                                         G_LIST_MODEL (labels));
          g_object_unref (labels);
        }
      if (s.report)
        {
          if (!reply.error.empty ())
            s.report (reply.error);
          else if (reply.devices && s.cameras.empty ())
            s.report (_ ("no camera detected"));
          else if (reply.files && files.empty ())
            s.report (_ ("no files on the camera"));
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
          [options] (state &s, pick &p)
            {
              s.selected = files::read (p.devices);
              s.control.connect (s.cameras.at (s.selected),
                                 preferences::load ().initial (options ()));
            }));
  ui.list
      = files::button (box, _ ("import from camera"),
                       bind ([] (state &s, pick &) { s.control.list (); }));
  auto *selection = _box (box, GTK_ORIENTATION_VERTICAL);
  ui.selection = GTK_WIDGET (selection);
  ui.card = _card (selection);
  ui.get = files::button (
      selection, _ ("import selected"),
      bind ([] (state &s, pick &p)
              { s.control.download (_selected (p.card, p.files)); }));
  ui.shoot = files::button (box, _ ("tethered shoot"),
                            bind ([enter] (state &, pick &) { enter (); }));
  ui.close = files::button (box, _ ("unmount camera"),
                            bind (
                                [] (state &s, pick &p)
                                  {
                                    s.control.disconnect ();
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
  gtk::on (box, "unmap", [&ui] { ui.visitor.reset (); });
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
  std::optional<job<render_frame>> still;
  std::optional<version_id> anchor, outside;
  std::optional<camera::arrival> latest;
  std::function<void (const camera::arrival &)> open_roll;
  std::vector<camera::address> cameras;
  std::vector<camera::property> properties;
  std::vector<camera::object> objects;
  camera::capabilities caps{};
  std::map<std::string, std::string> pinned;
  pointer_sample pressed{};
  gtk::owned<GtkBox> side
      = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 8)));
  GtkBox *root, *settings, *edit, *focus;
  GtkWidget *canvas, *scope, *scan, *open, *close, *cancel, *shoot, *stream,
      *create;
  GtkDropDown *device, *property, *overlay;
  GtkEntry *folder, *jobcode, *pattern, *label, *overlay_id;
  GtkSpinButton *delay, *count, *brackets, *step, *opacity, *fps;
  GtkCheckButton *skip, *split;
  GtkLabel *status, *info, *pending;
  GtkSelectionModel *card;
  std::function<camera::value ()> read;
  bool attached = true, live = false;
  bool mapped = false, creating = false;
  gtk::connections links{};
  int progress = 0, expected = 0;

  state (std::filesystem::path path,
         std::shared_ptr<camera_mount::state> session, browse_session &browse,
         work_queue &workers, thumb_table::loader load, bound_target monitor,
         import_options defaults)
      : database (std::move (path)), mounted (std::move (session)),
        browse (browse), workers (workers), load (std::move (load)),
        defaults (std::move (defaults)), control (mounted->control)
  {
    control.set_monitor (std::move (monitor));
    root = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 5));
    g_object_ref_sink (root);
  }

  void
  message (const std::string &s)
  {
    const auto text = _utf8 (s);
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
            self->message (e.what ());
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
        && (gtk_widget_is_focus (shoot) || gtk_widget_is_focus (stream)))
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
    gtk_widget_set_sensitive (stream, connected && ready && caps.preview);
    gtk_widget_set_sensitive (GTK_WIDGET (focus), connected && ready && live);
    const auto *text = live ? _ ("stop live view") : _ ("live view");
    if (std::strcmp (gtk_button_get_label (GTK_BUTTON (stream)), text))
      gtk_button_set_label (GTK_BUTTON (stream), text);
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
    gtk_widget_queue_draw (scope);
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
      outside.reset ();
    anchor = browse.anchor ();
    if (!live)
      {
        display.image.reset ();
        display.histogram.reset ();
      }
    draw ();
    if (!gtk_widget_get_mapped (GTK_WIDGET (root)))
      return;
    const auto kind = files::read (overlay);
    if (live && !kind)
      return;

    auto id = outside ? outside : anchor;
    if (live && kind == 2)
      {
        const auto text = files::read (overlay_id);
        std::int64_t number;
        auto [end, ec] = std::from_chars (text.data (),
                                          text.data () + text.size (), number);
        if (ec != std::errc{} || end != text.data () + text.size ()
            || number <= 0)
          throw std::invalid_argument (_ ("enter a version id"));
        id = version_id{ number };
      }
    if (!id)
      return;
    browse_page page{ browse.generation (), 0, {} };
    if (auto index = browse.position (*id))
      page = browse.page (*index, 1);
    still = workers.submit (
        [path = database, page = std::move (page), id = *id,
         load = load] (std::stop_token stop) mutable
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
            auto codes = encode_frame (frame);
            frame.observations.push_back (on_host (
                [&] (device_chain &chain)
                  {
                    return measure (chain, codes,
                                    { measurement_kind::histogram,
                                      measurement_space::delivery,
                                      codes.bounds () });
                  }));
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
    objects.clear ();
    expected = 0;
    display.image.reset ();
    display.reference.reset ();
    display.histogram.reset ();
    gtk_label_set_text (info, "");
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
    std::string text = i < cameras.size () ? cameras[i].model : "";
    for (const auto &[key, name] : pinned)
      if (auto *p = setting (key))
        text += "     " + name + " " + _text (p->current);
    if (auto *p = setting ("batterylevel"))
      text += std::string ("     ") + _ ("battery") + " " + _text (p->current);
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
  configure (std::vector<camera::property> values)
  {
    const auto index = files::read (property);
    const auto key
        = index < properties.size () ? properties[index].key : "shutterspeed";
    properties = std::move (values);
    _replace (property, properties, [] (const auto &p) { return p.label; });
    const auto selected
        = std::ranges::find (properties, key, &camera::property::key);
    if (selected != properties.end ())
      gtk_drop_down_set_selected (property, selected - properties.begin ());
    edit_value ();
    bar ();
  }

  void
  zoom ()
  {
    const auto *p = setting ("eoszoom");
    if (live && p && p->writable
        && std::holds_alternative<std::string> (p->current)
        && (p->choices.empty ()
            || (std::ranges::find (p->choices, "5") != p->choices.end ()
                && std::ranges::find (p->choices, "1") != p->choices.end ())))
      control.change (
          p->key,
          std::string (std::get<std::string> (p->current) == "1" ? "5" : "1"));
    else
      {
        display.reset_zoom ();
        draw ();
      }
  }

  void
  move (drag_phase phase, pointer_sample point)
  {
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (canvas);
        pressed = point;
      }
    display.drag (phase, point);
    draw ();
    if (!live || display.split || phase != drag_phase::end || control.busy ())
      return;
    const auto *z = setting ("eoszoom"), *p = setting ("eoszoomposition");
    if (!p || !z || !p->writable
        || !std::holds_alternative<std::string> (z->current)
        || std::get<std::string> (z->current) == "1")
      return;
    const auto *position = std::get_if<std::string> (&p->current);
    if (!position)
      return;
    const auto end = position->data () + position->size ();
    int x, y;
    auto [comma, error] = std::from_chars (position->data (), end, x);
    if (error != std::errc{} || comma == end || *comma != ',')
      return;
    auto [last, ec] = std::from_chars (comma + 1, end, y);
    if (ec != std::errc{} || last != end)
      return;
    auto u = (pressed.x - point.x) * (display.mirror ? -1 : 1);
    auto v = pressed.y - point.y;
    for (unsigned turn = 0; turn < display.rotation; ++turn)
      u = std::exchange (v, -u);
    control.change (p->key,
                    std::format ("{},{}", std::max (0L, x + std::lround (u)),
                                 std::max (0L, y + std::lround (v))));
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
    if (!control.connected () || control.busy () || !caps.capture)
      return;
    g_autofree char *key = g_uuid_string_random ();
    const camera::sequence plan{ key, files::read (count),
                                 std::chrono::seconds (files::read (delay)),
                                 files::read (brackets), files::read (step) };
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
    const auto frame = ready->get ();
    if (live)
      display.compare (frame);
    else
      display.show (frame);
    draw ();
  }

  void
  from_camera (camera::report r)
  {
    if (r.devices)
      {
        cameras = std::move (*r.devices);
        _replace (device, cameras,
                  [] (const auto &d) { return d.model + " - " + d.port; });
        if (!cameras.empty ())
          gtk_drop_down_set_selected (device, mounted->selected);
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
        if (!r.opened && latest && open_roll)
          open_roll (*latest);
      }
    if (r.streaming)
      {
        live = *r.streaming;
        display.image.reset ();
        display.histogram.reset ();
        reference ();
      }
    if (r.properties)
      configure (std::move (*r.properties));
    if (r.files)
      {
        objects = std::move (*r.files);
        auto *list = _strings (objects, [] (const auto &f)
                                 { return f.folder + "/" + f.name; });
        gtk_multi_selection_set_model (GTK_MULTI_SELECTION (card),
                                       G_LIST_MODEL (list));
        g_object_unref (list);
      }
    if (r.image)
      {
        display.show (*r.image);
        draw ();
      }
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
    if (!r.error.empty ())
      message (r.error);
    else if (r.canceled)
      message (_ ("camera job canceled"));
    sensitivity ();
    if (received && latest)
      {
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
    info = _label (picture);
    canvas = snapshot_area (_ ("tethered photograph"), 180, 130,
                            [weak = weak_from_this ()] (
                                GtkSnapshot *snapshot, int w, int h, int scale)
                              {
                                if (auto s = weak.lock ())
                                  s->display.paint (snapshot, w, h, scale);
                              });
    gtk_widget_set_vexpand (canvas, true);
    gtk_widget_set_hexpand (canvas, true);
    gtk_widget_set_focusable (canvas, true);
    gtk_box_append (picture, canvas);
    pending = _label (picture);
    gtk_widget_set_visible (GTK_WIDGET (pending), false);
    status = _label (picture);
    auto *panel = side.get ();
    if (hosted)
      files::compact (panel);
    else
      {
        auto *scroll = gtk_scrolled_window_new ();
        gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll),
                                        GTK_POLICY_NEVER,
                                        GTK_POLICY_AUTOMATIC);
        gtk_widget_set_size_request (scroll, 360, -1);
        gtk_box_append (center, scroll);
        gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll),
                                       GTK_WIDGET (panel));
      }
    device
        = files::choice (panel, _ ("camera"), {}, GTK_INVALID_LIST_POSITION);
    auto *connection = _box (panel, hosted ? GTK_ORIENTATION_VERTICAL
                                           : GTK_ORIENTATION_HORIZONTAL);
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
    auto *session = files::group (panel, _ ("session"), true);
    preferences saved;
    try
      {
        saved = preferences::load ();
      }
    catch (const std::exception &e)
      {
        message (e.what ());
      }
    pinned = std::move (saved.labels);
    auto initial = control.connected () ? *mounted->target
                                        : saved.initial (std::move (defaults));
    defaults = std::move (initial.defaults);
    folder = files::path (session, _ ("directory"), file_choice::folder,
                          initial.directory);
    jobcode = files::text (session, _ ("jobcode"), initial.jobcode);
    pattern = files::text (session, _ ("filename"), initial.pattern);
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (pattern),
        _ ("use $(JOBCODE), $(SEQUENCE), $(FILE_NAME) and $(FILE_EXTENSION)"));
    skip
        = files::toggle (session, _ ("skip JPEG files"), defaults.ignore_jpeg);
    for (auto *entry : { folder, jobcode, pattern })
      links.push_back (gtk::connect (entry, "changed", [this] { draft (); }));
    links.push_back (gtk::connect (skip, "toggled", [this] { draft (); }));
    create = files::button (session, _ ("create session"),
                            run (
                                [] (state &s)
                                  {
                                    s.creating = true;
                                    s.control.start (s.destination ());
                                  }));
    fps = files::number (session, _ ("live view fps"), 1, 60, saved.fps);
    control.frame_rate (saved.fps);
    files::button (session, _ ("apply camera preferences"),
                   run (
                       [] (state &s)
                         {
                           preferences{ files::read (s.jobcode),
                                        files::read (s.pattern),
                                        files::read (s.fps), s.pinned }
                               .save ();
                           if (s.mounted->remember)
                             s.mounted->remember (files::read (s.jobcode));
                           s.control.frame_rate (files::read (s.fps));
                           s.message (_ ("camera preferences saved"));
                         }));

    auto *capture_row = _box (panel);
    shoot = files::button (capture_row, _ ("capture"),
                           run ([] (state &s) { s.capture (); }));
    stream = files::button (capture_row, _ ("live view"),
                            run ([] (state &s) { s.control.live (!s.live); }));
    cancel = files::button (capture_row, _ ("cancel"),
                            run (
                                [] (state &s)
                                  {
                                    s.control.cancel ();
                                    s.message (
                                        s.control.busy ()
                                            ? _ ("canceling camera job")
                                            : _ ("camera job canceled"));
                                  }));
    auto *sequence = files::group (panel, _ ("sequence"));
    delay = files::number (sequence, _ ("delay (s)"), 0, 60, 0);
    count = files::number (sequence, _ ("count"), 1, 9999, 1);
    brackets = files::number (sequence, _ ("brackets on each side"), 0, 5, 0);
    step = files::number (sequence, _ ("shutter steps"), 1, 9, 1);
    settings = _box (panel, GTK_ORIENTATION_VERTICAL);
    auto *controls = files::group (settings, _ ("camera properties"));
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
                s.bar ();
              }));
    files::button (actions, _ ("unpin"),
                   run (
                       [] (state &s)
                         {
                           s.pinned.erase (
                               s.properties.at (files::read (s.property)).key);
                           s.bar ();
                         }));
    files::button (actions, _ ("refresh"),
                   run ([] (state &s) { s.control.read_settings (); }));

    auto *storage = files::group (settings, _ ("camera storage"));
    card = _card (storage);
    auto *media = _box (storage);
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
                               _selected (s.card, s.objects).front ());
                           if (s.still)
                             s.still->cancel ();
                           s.still.reset ();
                         }));
    files::button (
        media, _ ("import selected"),
        run ([] (state &s)
               { s.control.download (_selected (s.card, s.objects)); }));

    scope = snapshot_area (
        _ ("RGB histogram"), 180, 95,
        [weak = weak_from_this ()] (GtkSnapshot *snapshot, int w, int h,
                                    int scale)
          {
            if (auto s = weak.lock ())
              snapshot_raster (
                  snapshot, w, h, scale, [&] (cairo_t *cr)
                    { s->display.scope ({ cr, w, h, scale, {}, {} }); });
          });
    auto *shown = files::group (panel, _ ("live view settings"));
    focus = _box (shown, hosted ? GTK_ORIENTATION_VERTICAL
                                : GTK_ORIENTATION_HORIZONTAL);
    for (const auto &[name, step] :
         std::initializer_list<std::pair<const char *, int>>{
             { N_ ("near +"), -3 },
             { N_ ("near"), -1 },
             { N_ ("autofocus"), 0 },
             { N_ ("far"), 1 },
             { N_ ("far +"), 3 } })
      files::button (focus, _ (name),
                     run ([amount = step] (state &s) { s.drive (amount); }));

    auto *orientation = _box (shown);
    files::button (orientation, _ ("left"),
                   run (
                       [] (state &s)
                         {
                           s.display.rotation = (s.display.rotation + 3) % 4;
                           s.draw ();
                         }));
    files::button (orientation, _ ("right"),
                   run (
                       [] (state &s)
                         {
                           s.display.rotation = (s.display.rotation + 1) % 4;
                           s.draw ();
                         }));
    files::button (orientation, _ ("mirror"),
                   run (
                       [] (state &s)
                         {
                           s.display.mirror = !s.display.mirror;
                           s.draw ();
                         }));
    files::button (orientation, _ ("zoom"),
                   run ([] (state &s) { s.zoom (); }));
    auto *grid = files::choice (
        shown, _ ("guide"),
        { _ ("none"), _ ("thirds"), _ ("center"), _ ("grid") }, 0);
    files::changed (grid, run (
                              [] (state &s, unsigned value)
                                {
                                  s.display.guide = value;
                                  s.draw ();
                                }));
    overlay = files::choice (
        shown, _ ("overlay"),
        { _ ("none"), _ ("selected image"), _ ("version id") }, 0);
    overlay_id = files::text (shown, _ ("version id"), "");
    files::changed (overlay, run (
                                 [] (state &s, unsigned mode)
                                   {
                                     gtk_widget_set_sensitive (
                                         GTK_WIDGET (s.overlay_id), mode == 2);
                                     if (s.live)
                                       s.reference ();
                                   }));
    files::button (shown, _ ("load reference"),
                   run ([] (state &s) { s.reference (); }));
    auto *mode = files::choice (shown, _ ("overlay mode"),
                                camera::live_view::operators (), 0);
    files::changed (mode, run (
                              [] (state &s, unsigned index)
                                {
                                  s.display.mode = index;
                                  s.draw ();
                                }));
    opacity = files::number (shown, _ ("opacity (%)"), 0, 100, 100);
    links.push_back (gtk::connect (opacity, "value-changed",
                                   [this] (GtkSpinButton *spin)
                                     {
                                       display.opacity
                                           = gtk_spin_button_get_value (spin)
                                             / 100.;
                                       draw ();
                                     }));
    split = files::toggle (shown, _ ("split line"), false);
    links.push_back (
        gtk::connect (split, "toggled",
                      [this] (GtkCheckButton *button)
                        {
                          display.split = gtk_check_button_get_active (button);
                          draw ();
                        }));
    files::button (shown, _ ("rotate split"),
                   run (
                       [] (state &s)
                         {
                           s.display.side = (s.display.side + 1) % 4;
                           s.draw ();
                         }));
    gtk_box_append (panel, scope);
    bind_input (
        canvas,
        { .drag = run ([] (state &s, drag_phase phase, pointer_sample point)
                         { s.move (phase, point); }),
          .secondary = run ([] (state &s, pointer_sample) { s.zoom (); }) });
    bind_input (
        GTK_WIDGET (root),
        { .key
          = [weak = weak_from_this ()] (guint key, GdkModifierType modifiers)
            {
              auto s = weak.lock ();
              if (!s || !s->attached || modifiers)
                return false;
              if (key == GDK_KEY_space && gtk_widget_is_sensitive (s->shoot))
                g_signal_emit_by_name (s->shoot, "clicked");
              else if (key == GDK_KEY_Left || key == GDK_KEY_Right)
                {
                  const int delta = key == GDK_KEY_Left ? -1 : 1;
                  return s->strip ? s->strip->step (delta)
                                  : s->browse.step (delta);
                }
              else
                return false;
              return true;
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
    unbind_input (canvas);
    unbind_input (GTK_WIDGET (root));
    strip.reset ();
    g_object_unref (root);
  }
};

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

tether_view::tether_view (
    std::filesystem::path database, browse_session &browse,
    work_queue &workers, thumb_table::loader load, bound_target monitor,
    import_options defaults, const camera_mount &mounted,
    std::function<void (const camera::arrival &)> open_roll)
    : data (std::make_shared<state> (
          std::move (database), mounted.data, browse, workers,
          std::move (load), std::move (monitor), std::move (defaults)))
{
  data->control.restart_sequence ();
  data->open_roll = std::move (open_roll);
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
