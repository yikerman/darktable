/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/libs/geotagging.hpp"
#include "catalog/browse.h"
#include "session/map_tiles.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/metadata_tags.hpp"
#include "ui/gui/preferences_dialogs.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <glib/gi18n.h>
#include <sstream>

namespace dt
{
namespace
{
using namespace std::chrono;
using fields = std::array<GtkWidget *, 7>;
const setting<std::string> camera_zone{ "plugins/lighttable/geotagging", "tz",
                                        N_ ("camera time zone"), "UTC" };

GtkBox *
_row (GtkBox *box, bool equal = false)
{
  auto *row = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4));
  gtk_box_set_homogeneous (row, equal);
  gtk_box_append (box, GTK_WIDGET (row));
  return row;
}

GtkWidget *
_label (GtkBox *box, const char *title)
{
  auto *label = gtk_label_new (title);
  gtk_label_set_xalign (GTK_LABEL (label), 0);
  gtk_box_append (box, label);
  return label;
}

void
_text (GtkWidget *entry, const std::string &value)
{
  gtk_editable_set_text (GTK_EDITABLE (entry), value.c_str ());
}

void
_display (const fields &cells, std::optional<geo::timestamp> date)
{
  if (!date)
    {
      for (auto *entry : cells)
        _text (entry, "-");
      return;
    }
  const auto day = floor<days> (*date);
  const year_month_day ymd (day);
  const hh_mm_ss time (floor<milliseconds> (*date - day));
  _text (cells[0], std::format ("{:%Y}", ymd));
  _text (cells[1], std::format ("{:%m}", ymd));
  _text (cells[2], std::format ("{:%d}", ymd));
  _text (cells[3], std::format ("{:02}", time.hours ().count ()));
  _text (cells[4], std::format ("{:02}", time.minutes ().count ()));
  _text (cells[5], std::format ("{:02}", time.seconds ().count ()));
  _text (cells[6], std::format ("{:03}", time.subseconds ().count ()));
}

std::optional<geo::timestamp>
_read (const fields &cells)
{
  std::array<unsigned, 7> values{};
  for (unsigned i = 0; i < values.size (); ++i)
    {
      const std::string_view text
          = gtk_editable_get_text (GTK_EDITABLE (cells[i]));
      const auto end = text.data () + text.size ();
      const auto result = std::from_chars (text.data (), end, values[i]);
      if (result.ec != std::errc{} || result.ptr != end)
        return {};
    }
  const auto [y, m, d, h, min, s, ms] = values;
  const auto date = year (int (y)) / m / d;
  if (!date.ok () || y == 0 || h >= 24 || min >= 60 || s >= 60)
    return {};
  return sys_days (date) + hours (h) + minutes (min) + seconds (s)
         + milliseconds (ms);
}

geo::timestamp
_step (geo::timestamp time, unsigned field, int n)
{
  if (field < 2)
    {
      const auto day = floor<days> (time);
      auto next = year_month_day (day) + months (field ? n : 12 * n);
      if (!next.ok ())
        next = next.year () / next.month () / last;
      return sys_days (next) + (time - day);
    }
  constexpr std::array<milliseconds, 5> unit{ days (1), hours (1), minutes (1),
                                              seconds (1), milliseconds (1) };
  return time + unit[field - 2] * n;
}

std::string
_local (geo::timestamp time, const std::string &zone)
{
  g_autoptr (GTimeZone) tz = g_time_zone_new_identifier (zone.c_str ());
  if (!tz)
    throw std::invalid_argument (_ ("invalid camera time zone"));
  g_autoptr (GDateTime) utc = g_date_time_new_from_unix_utc (
      floor<seconds> (time).time_since_epoch ().count ());
  g_autoptr (GDateTime) date = g_date_time_to_timezone (utc, tz);
  g_autofree char *text = g_date_time_format (date, "%Y:%m:%d %H:%M:%S");
  return text;
}

std::vector<std::string>
_zones (std::stop_token stop)
{
  std::vector<std::string> zones{ "UTC" };
  std::ifstream table ("/usr/share/zoneinfo/zone.tab");
  for (std::string line; std::getline (table, line);)
    {
      check_canceled (stop);
      if (line.starts_with ('#'))
        continue;
      std::istringstream row (line);
      std::string country, coordinates, zone;
      if (row >> country >> coordinates >> zone)
        zones.push_back (std::move (zone));
    }
  std::ranges::sort (zones.begin () + 1, zones.end ());
  return zones;
}
}

struct geotagging::state : std::enable_shared_from_this<state>
{
  catalog_store &store;
  edit_events &events;
  browse_session &browse;
  work_queue &workers;
  catalog_history &history;
  settings_store &settings;

  std::function<void (bool)> redraw;
  gtk::owned<GtkBox> box;
  fields date{}, original{}, difference{};
  GtkWidget *lock, *sign, *apply_date, *apply_offset, *zone, *star, *direct,
      *section, *path, *select, *apply, *total, *status;
  GtkCheckButton *preview, *all;
  GtkBox *list;
  std::vector<GtkWidget *> fractions;
  std::optional<geo::timestamp> base;
  microseconds offset{};
  std::vector<version_id> targets;
  geo::photographs photos;
  std::optional<geo::track_file> track;
  geo::assignments matches;
  std::optional<job<geo::track_file>> loading;
  std::optional<job<std::vector<std::string>>> reading;
  std::vector<std::string> zones;
  std::function<void (geo::track_file)> loaded;
  gtk::weak<GtkWindow> dialog;
  gtk::wakeup ready{ [this] { finish (); } };
  gtk::connections links, row_links;
  edit_events::subscription listener;
  bool dirty = true, selected = false;
  struct segment_row
  {
    GtkBox *row;
    GtkLabel *start, *count;
  };
  std::vector<segment_row> entries;

  state (catalog_store &store, edit_events &events, browse_session &browse,
         work_queue &workers, catalog_history &history,
         settings_store &settings)
      : store (store), events (events), browse (browse), workers (workers),
        history (history), settings (settings)
  {
  }

  ~state ()
  {
    cancel ();
    if (reading)
      reading->cancel ();
    if (box)
      {
        for (auto *cell : date)
          unbind_input (cell);
        unbind_input (zone);
        unbind_input (GTK_WIDGET (list));
      }
  }

  void
  cancel ()
  {
    if (loading)
      {
        loading->cancel ();
        message ("");
      }
    loading.reset ();
    loaded = {};
    if (dialog)
      {
        auto *window = dialog.get ();
        dialog = {};
        gtk_window_destroy (window);
      }
  }

  void
  message (const std::string &text)
  {
    g_autofree char *safe = g_utf8_make_valid (text.c_str (), text.size ());
    gtk_label_set_text (GTK_LABEL (status), safe);
    gtk_widget_set_visible (status, !text.empty ());
  }

  bool
  locked () const
  {
    return gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (lock));
  }

  void
  adjust (microseconds value)
  {
    offset = value;
    _display (date, base ? std::optional (*base + offset) : std::nullopt);
    const auto n = abs (offset);
    const bool valid = base && n < days (10000);
    const auto days_part = floor<days> (n);
    const hh_mm_ss time (floor<milliseconds> (n - days_part));
    gtk_label_set_text (GTK_LABEL (sign),
                        valid && offset.count () < 0 ? "-" : "");
    _text (difference[2],
           valid ? std::format ("{:04}", days_part.count ()) : "-");
    _text (difference[3],
           valid ? std::format ("{:02}", time.hours ().count ()) : "-");
    _text (difference[4],
           valid ? std::format ("{:02}", time.minutes ().count ()) : "-");
    _text (difference[5],
           valid ? std::format ("{:02}", time.seconds ().count ()) : "-");
    _text (difference[6],
           valid ? std::format ("{:03}", time.subseconds ().count ()) : "-");
    const bool enabled = selected && valid && offset.count ();
    gtk_widget_set_sensitive (direct, selected);
    gtk_widget_set_sensitive (apply_offset, enabled);
    gtk_widget_set_sensitive (lock, locked () || enabled);
    gtk_widget_set_sensitive (apply_date, base && !locked () && selected);
    for (auto *field : date)
      gtk_widget_set_sensitive (field, base && !locked ());
    if (redraw)
      update ();
  }

  void
  refresh ()
  {
    for (auto *w : fractions)
      gtk_widget_set_visible (w, settings.get (labels::show_milliseconds));
    auto ids = browse.freeze (true, browse.selection ().empty ()).versions;
    const bool selection = !browse.selection ().empty ();
    if (targets == ids && selected == selection && !dirty)
      return;
    auto current = geo::read_photos (store, ids);
    dirty = false;
    if (targets == ids && selected == selection && photos == current)
      return;
    targets = std::move (ids);
    photos = std::move (current);
    selected = selection;
    base.reset ();
    if (!targets.empty ())
      {
        const auto &text = photos.at (targets.front ()).capture_time;
        if (!text.empty ())
          base = geo::parse_time (
              text.substr (0, text.find_first_of ("Zz+-", 19)), "UTC");
      }
    _display (original, base);
    adjust (locked () ? offset : microseconds{});
  }

  void
  commit (const geo::edits &changes)
  {
    if (!changes.empty ())
      history.record (geo::apply (store, events, changes));
  }

  void
  save (bool fixed)
  {
    if (targets != browse.freeze (true, false).versions
        || browse.selection ().empty ())
      {
        refresh ();
        return;
      }
    if (base)
      {
        const auto value
            = fixed ? std::format ("{:%FT%T}", *base + offset) : std::string{};
        commit (geo::adjust_time (photos, offset, value));
        refresh ();
      }
  }

  void
  build_date (fields &row, const char *name)
  {
    const bool edit = &row == &date, delta = &row == &difference;
    const char *tooltip
        = edit    ? _ ("enter the new date/time (YYYY:MM:DD hh:mm:ss[.sss])"
                       "\nkey in the new numbers or scroll over the cell")
          : delta ? _ ("offset or difference ([-]dd hh:mm:ss[.sss])")
                  : nullptr;
    auto *fields_box = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
    gtk_box_append (box.get (), GTK_WIDGET (fields_box));
    gtk_widget_set_tooltip_text (GTK_WIDGET (fields_box), tooltip);
    auto *title = _label (fields_box, name);
    auto *part = _row (fields_box);
    gtk_widget_set_halign (GTK_WIDGET (part), GTK_ALIGN_END);
    gtk_box_set_spacing (part, 0);
    if (delta)
      {
        lock = gtk_toggle_button_new ();
        gtk_button_set_icon_name (GTK_BUTTON (lock),
                                  "changes-prevent-symbolic");
        gtk_widget_set_tooltip_text (lock,
                                     _ ("lock date/time offset value to apply "
                                        "it onto another selection"));
        gtk_box_append (part, lock);
        sign = _label (part, "");
        gtk_label_set_width_chars (GTK_LABEL (sign), 5);
      }
    for (unsigned i = delta ? 2 : 0; i < row.size (); ++i)
      {
        if (i == 3)
          {
            part = _row (fields_box);
            gtk_widget_set_halign (GTK_WIDGET (part), GTK_ALIGN_END);
            gtk_box_set_spacing (part, 0);
          }
        else if (i && !(delta && i == 2))
          {
            auto *separator = _label (part, i < 3 ? "-" : i == 6 ? "." : ":");
            if (i == 6)
              fractions.push_back (separator);
          }
        const int width = i == 0 || (i == 2 && delta) ? 4 : i == 6 ? 3 : 2;
        auto *entry = row[i] = gtk_entry_new ();
        gtk_editable_set_width_chars (GTK_EDITABLE (entry), width);
        gtk_editable_set_max_width_chars (GTK_EDITABLE (entry), width);
        gtk_entry_set_alignment (GTK_ENTRY (entry), .5);
        gtk_entry_set_max_length (GTK_ENTRY (entry), width);
        gtk_entry_set_input_purpose (GTK_ENTRY (entry),
                                     GTK_INPUT_PURPOSE_DIGITS);
        gtk_widget_set_sensitive (entry, edit);
        gtk_box_append (part, entry);
        if (i == 6)
          fractions.push_back (entry);
        if (!edit)
          continue;
        gtk_widget_set_tooltip_text (entry, tooltip);
        if (!i)
          gtk_label_set_mnemonic_widget (GTK_LABEL (title), entry);
        constexpr std::array labels{ N_ ("year"),       N_ ("month"),
                                     N_ ("day"),        N_ ("hour"),
                                     N_ ("minute"),     N_ ("second"),
                                     N_ ("millisecond") };
        gtk_accessible_update_property (GTK_ACCESSIBLE (entry),
                                        GTK_ACCESSIBLE_PROPERTY_LABEL,
                                        _ (labels[i]), -1);
        bind_input (
            entry,
            { .scroll =
                  [this, i] (pointer_sample p, double, double dy)
                {
                  if (!base || locked () || !dy)
                    return false;
                  const auto value
                      = _step (*base + offset, i,
                               (dy < 0 ? 1 : -1)
                                   * (p.modifiers == GDK_SHIFT_MASK ? 10 : 1));
                  if (value >= sys_days (year (1) / 1 / 1)
                      && value < sys_days (year (10000) / 1 / 1))
                    adjust (value - *base);
                  return true;
                },
              .key =
                  [this] (guint key, GdkModifierType)
                {
                  if (key == GDK_KEY_Escape)
                    {
                      adjust ({});
                      gtk_root_set_focus (
                          gtk_widget_get_root (GTK_WIDGET (box.get ())),
                          nullptr);
                      return true;
                    }
                  if (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter
                      || key == GDK_KEY_Tab || key == GDK_KEY_ISO_Left_Tab)
                    accept_date ();
                  return false;
                },
              .capture = true,
              .discrete = true });
        auto *focus = gtk_event_controller_focus_new ();
        links.push_back (
            gtk::connect (focus, "leave", [this] { accept_date (); }));
        gtk_widget_add_controller (entry, focus);
      }
  }

  void
  accept_date ()
  {
    if (base && !locked ())
      {
        const auto value = _read (date);
        if (value && *value != floor<milliseconds> (*base + offset))
          adjust (*value - *base);
        else
          _display (date, *base + offset);
      }
  }

  void
  save_zone ()
  {
    std::string name = gtk_editable_get_text (GTK_EDITABLE (zone));
    if (!std::ranges::contains (zones, name)
        && name != settings.get (camera_zone))
      name = "UTC";
    settings.set (camera_zone, name);
    _text (zone, name);
    gtk_label_set_text (GTK_LABEL (star), "");
    if (redraw)
      update ();
  }

  void
  build_zone ()
  {
    auto *row = _row (box.get (), true);
    auto *label = _label (row, _ ("camera time zone"));
    gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
    gtk_widget_set_tooltip_text (
        label,
        _ ("most cameras don't store the time zone in EXIF. give the "
           "correct time zone so the GPX data can be correctly matched"));
    auto *group = GTK_BOX (gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0));
    gtk_box_append (row, GTK_WIDGET (group));
    zone = gtk_entry_new ();
    gtk_editable_set_width_chars (GTK_EDITABLE (zone), 5);
    gtk_widget_set_hexpand (zone, true);
    gtk_label_set_mnemonic_widget (GTK_LABEL (label), zone);
    gtk_box_append (group, zone);
    star = _label (group, "");
    _text (zone, settings.get (camera_zone));
    gtk_widget_set_tooltip_text (
        zone, _ ("start typing to show a list of permitted values and select "
                 "your timezone.\npress enter to confirm, so that the "
                 "asterisk * disappears"));
    auto *suggestions = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append (box.get (), suggestions);
    links.push_back (gtk::connect (
        zone, "changed",
        [this, suggestions]
          {
            while (auto *child = gtk_widget_get_first_child (suggestions))
              gtk_box_remove (GTK_BOX (suggestions), child);
            const std::string query
                = gtk_editable_get_text (GTK_EDITABLE (zone));
            const bool changed = query != settings.get (camera_zone);
            gtk_label_set_text (GTK_LABEL (star), changed ? " *" : "");
            if (query.empty () || !changed)
              return;
            unsigned count = 0;
            for (const auto &name : zones)
              if (std::search (
                      name.begin (), name.end (), query.begin (), query.end (),
                      [] (char a, char b)
                        { return g_ascii_tolower (a) == g_ascii_tolower (b); })
                  != name.end ())
                {
                  auto *item
                      = files::button (GTK_BOX (suggestions), name.c_str (),
                                       [weak = weak_from_this (), name]
                                         {
                                           if (auto s = weak.lock ())
                                             {
                                               _text (s->zone, name);
                                               s->save_zone ();
                                             }
                                         });
                  gtk_widget_set_focus_on_click (item, false);
                  if (++count == 5)
                    break;
                }
          }));
    bind_input (zone,
                { .key =
                      [this] (guint key, GdkModifierType)
                    {
                      if (key == GDK_KEY_Escape)
                        _text (zone, settings.get (camera_zone));
                      else if (key != GDK_KEY_Return && key != GDK_KEY_KP_Enter
                               && key != GDK_KEY_Tab)
                        return false;
                      gtk_root_set_focus (gtk_widget_get_root (zone), nullptr);
                      return true;
                    },
                  .capture = true });
    auto *focus = gtk_event_controller_focus_new ();
    links.push_back (gtk::connect (focus, "leave", [this] { save_zone (); }));
    gtk_widget_add_controller (zone, focus);
    reading = workers.submit (_zones, ready.remote ());
  }

  const geo::photographs &
  selection () const
  {
    static const geo::photographs empty;
    return selected ? photos : empty;
  }

  void
  update (bool fit = false)
  {
    const auto zone_name = settings.get (camera_zone);
    matches = track ? track->match (selection (), zone_name, offset)
                    : geo::assignments{};
    const auto n = matches.selected.size ();
    gtk_label_set_text (
        GTK_LABEL (total),
        std::format ("{}/{}", n, selection ().size ()).c_str ());
    gtk_widget_set_sensitive (select, n && n < photos.size ());
    gtk_widget_set_sensitive (apply, n != 0);
    gtk_button_set_label (GTK_BUTTON (apply),
                          offset.count () ? _ ("apply offset and geo-location")
                                          : _ ("apply geo-location"));
    gtk_label_set_ellipsize (
        GTK_LABEL (gtk_button_get_child (GTK_BUTTON (apply))),
        PANGO_ELLIPSIZE_END);
    gtk_widget_set_tooltip_text (
        apply, offset.count ()
                   ? _ ("apply offset and geo-location to matching "
                        "images\ndouble operation: two ctrl+z to undo")
                   : _ ("apply geo-location to matching images"));
    gtk_widget_set_sensitive (GTK_WIDGET (preview), bool (track));
    if (track)
      {
        for (std::size_t i = 0; i < entries.size (); ++i)
          {
            const auto &samples = track->parts ()[i].samples;
            const auto start = _local (samples.front ().time, zone_name);
            const auto &item = entries[i];
            gtk_label_set_text (item.start, start.c_str ());
            gtk_label_set_text (item.count,
                                std::to_string (matches.counts[i]).c_str ());
            gtk_widget_set_tooltip_text (
                GTK_WIDGET (item.row),
                std::format ("{}  {} - {}\nUTC  {} - {}", zone_name, start,
                             _local (samples.back ().time, zone_name),
                             _local (samples.front ().time, "UTC"),
                             _local (samples.back ().time, "UTC"))
                    .c_str ());
          }
      }
    if (redraw)
      redraw (fit);
  }

  void
  rows ()
  {
    row_links.clear ();
    entries.clear ();
    while (auto *child = gtk_widget_get_first_child (GTK_WIDGET (list)))
      gtk_box_remove (list, child);
    if (track)
      for (std::size_t i = 0; i < track->parts ().size (); ++i)
        {
          track->enable (i, files::read (all));
          const auto &s = track->parts ()[i];
          auto *row = _row (list);
          auto *toggle = GTK_CHECK_BUTTON (gtk_check_button_new ());
          gtk_check_button_set_active (toggle, s.enabled);
          gtk_box_append (row, GTK_WIDGET (toggle));
          auto *start = _label (row, "");
          gtk_widget_set_hexpand (start, true);
          gtk_label_set_ellipsize (GTK_LABEL (start), PANGO_ELLIPSIZE_START);
          gtk_label_set_width_chars (
              GTK_LABEL (
                  _label (row, std::to_string (s.samples.size ()).c_str ())),
              5);
          auto *count = GTK_LABEL (_label (row, ""));
          gtk_label_set_width_chars (count, 5);
          entries.push_back ({ row, GTK_LABEL (start), count });
          row_links.push_back (gtk::connect (toggle, "toggled",
                                             [this, i, toggle]
                                               {
                                                 const bool active
                                                     = files::read (toggle);
                                                 track->enable (i, active);
                                                 update (active);
                                               }));
        }
    update (true);
  }

  void
  build_track ()
  {
    direct = files::button (box.get (), _ ("apply GPX track file..."),
                            [weak = weak_from_this ()]
                              {
                                if (auto s = weak.lock ())
                                  s->choose ();
                              });
    gtk_widget_set_tooltip_text (
        direct,
        _ ("parses a GPX file and updates location of selected images"));
    auto *area = files::section (box.get (), _ ("GPX file"));
    section = GTK_WIDGET (area);
    auto *row = _row (area);
    auto *open = gtk_button_new_from_icon_name ("folder-open-symbolic");
    gtk_widget_set_tooltip_text (open, _ ("select a GPX track file..."));
    gtk_box_append (row, open);
    links.push_back (gtk::connect (open, "clicked", [this] { choose (); }));
    path = _label (row, "");
    gtk_label_set_ellipsize (GTK_LABEL (path), PANGO_ELLIPSIZE_MIDDLE);
    row = _row (area);
    all = GTK_CHECK_BUTTON (gtk_check_button_new ());
    gtk_widget_set_tooltip_text (GTK_WIDGET (all),
                                 _ ("select all track segments"));
    gtk_box_append (row, GTK_WIDGET (all));
    gtk_widget_set_hexpand (_label (row, _ ("start time")), true);
    _label (row, _ ("points"));
    _label (row, _ ("images"));
    auto *scroll = GTK_SCROLLED_WINDOW (gtk_scrolled_window_new ());
    gtk_scrolled_window_set_policy (scroll, GTK_POLICY_NEVER,
                                    GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height (scroll, 100);
    list = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1));
    gtk_scrolled_window_set_child (scroll, GTK_WIDGET (list));
    gtk_box_append (area, GTK_WIDGET (scroll));
    bind_input (GTK_WIDGET (list), { .double_click = [this] (pointer_sample)
                                       { update (true); } });
    links.push_back (gtk::connect (all, "toggled",
                                   [this]
                                     {
                                       if (track)
                                         rows ();
                                     }));
    row = _row (area);
    preview = GTK_CHECK_BUTTON (gtk_check_button_new ());
    auto *caption = gtk_label_new (_ ("preview images"));
    gtk_label_set_ellipsize (GTK_LABEL (caption), PANGO_ELLIPSIZE_END);
    gtk_check_button_set_child (preview, caption);
    gtk_widget_set_tooltip_text (GTK_WIDGET (preview),
                                 _ ("show on map matching images"));
    gtk_check_button_set_active (preview, true);
    gtk_box_append (row, GTK_WIDGET (preview));
    links.push_back (gtk::connect (preview, "toggled", [this] { update (); }));
    select = files::button (
        row, _ ("select images"),
        [weak = weak_from_this ()]
          {
            if (auto s = weak.lock ())
              {
                const auto ids = s->matches.selected;
                auto mode = selection_mode::replace;
                for (auto id : ids)
                  if (s->browse.select ({ s->browse.generation (), id }, mode))
                    mode = selection_mode::toggle;
                s->refresh ();
              }
          });
    gtk_widget_set_tooltip_text (select, _ ("select matching images"));
    total = _label (row, "0/0");
    gtk_widget_set_tooltip_text (
        total, _ ("number of matching images versus selected images"));
    apply = files::button (area, _ ("apply geo-location"),
                           [weak = weak_from_this ()]
                             {
                               if (auto s = weak.lock ())
                                 {
                                   const auto plan = s->matches;
                                   gtk_check_button_set_active (s->preview,
                                                                false);
                                   s->commit (plan.times);
                                   s->commit (plan.locations);
                                   s->refresh ();
                                 }
                             });
    gtk_widget_set_visible (section, false);
  }

  void
  finish ()
  {
    if (auto done = take_finished (reading))
      zones = done->get ();
    if (auto done = take_finished (loading))
      {
        auto use = std::exchange (loaded, {});
        message ("");
        try
          {
            use (done->get ());
          }
        catch (const std::exception &error)
          {
            message (error.what ());
          }
      }
  }

  void
  load (const std::filesystem::path &file,
        std::function<void (geo::track_file)> use)
  {
    cancel ();
    loading = workers.submit (
        [file] (std::stop_token stop)
          { return geo::track_file (geo::read_gpx (file, stop)); },
        ready.remote ());
    if (!loading)
      throw std::runtime_error (_ ("cannot start GPX import"));
    loaded = std::move (use);
    message (_ ("reading GPX track"));
  }

  void
  display_track (const std::filesystem::path &file, geo::track_file value)
  {
    track = std::move (value);
    g_autofree char *safe = g_filename_display_name (file.c_str ());
    gtk_label_set_text (GTK_LABEL (path), safe);
    rows ();
  }

  void
  choose ()
  {
    refresh ();
    if (!redraw && !selected)
      return;
    choose_files (
        GTK_WIDGET (box.get ()), file_choice::open, _ ("open GPX file"),
        [weak = weak_from_this (), selected = selection (),
         zone_name = settings.get (camera_zone)] (file_reply reply)
          {
            auto s = weak.lock ();
            if (!s)
              return;
            if (!reply.error.empty ())
              s->message (reply.error);
            else if (!reply.paths.empty ())
              {
                auto file = reply.paths.front ();
                s->settings.set_text ("ui_last", "gpx_last_directory",
                                      file.parent_path ().string ());
                s->load (
                    file,
                    [weak, selected, zone_name, file] (geo::track_file value)
                      {
                        if (auto owner = weak.lock ())
                          owner->show_file (file, std::move (value), selected,
                                            zone_name);
                      });
              }
          },
        {},
        { _ ("GPS data exchange format"),
          { "gpx" },
          settings.text ("ui_last", "gpx_last_directory") });
  }

  void
  show_file (const std::filesystem::path &file, geo::track_file value,
             const geo::photographs &selected, const std::string &zone_name)
  {
    files::form form (
        GTK_WINDOW (gtk_widget_get_root (GTK_WIDGET (box.get ()))),
        _ ("GPX file track segments"));
    dialog = form.window;
    gtk::on (form.window, "unmap",
             [weak = weak_from_this ()]
               {
                 if (auto s = weak.lock ())
                   s->dialog = {};
               });
    auto *grid = GTK_GRID (gtk_grid_new ());
    gtk_grid_set_column_spacing (grid, 10);
    gtk_grid_set_row_spacing (grid, 4);
    gtk_box_append (form.body, GTK_WIDGET (grid));
    const auto plan
        = value.match (selected, zone_name, redraw ? offset : microseconds{});
    int row = 0;
    auto line = [&] (std::array<std::string, 5> fields)
      {
        for (int i = 0; i < 5; ++i)
          {
            auto *label = gtk_label_new (fields[i].c_str ());
            gtk_label_set_xalign (GTK_LABEL (label), i > 2 ? 1 : 0);
            if (i == 0)
              gtk_label_set_ellipsize (GTK_LABEL (label), PANGO_ELLIPSIZE_END);
            gtk_grid_attach (grid, label, i, row, 1, 1);
          }
        ++row;
      };
    line ({ _ ("name"), _ ("start time"), _ ("end time"), _ ("points"),
            _ ("images") });
    std::size_t points = 0;
    for (std::size_t i = 0; i < value.parts ().size (); ++i)
      {
        const auto &s = value.parts ()[i];
        points += s.samples.size ();
        line ({ s.name, _local (s.samples.front ().time, zone_name),
                _local (s.samples.back ().time, zone_name),
                std::to_string (s.samples.size ()),
                std::to_string (plan.counts[i]) });
      }
    line (
        { "", "", "", std::to_string (points),
          std::format ("{} / {}", plan.selected.size (), selected.size ()) });
    gtk_window_set_default_size (form.window, 640, 230);
    form.accept (
        _ ("open"),
        [weak = weak_from_this (), window = form.window, file,
         value = std::move (value), changes = plan.locations] () mutable
          {
            if (auto s = weak.lock (); s && s->dialog.get () == window)
              {
                if (s->redraw)
                  s->display_track (file, std::move (value));
                else
                  {
                    s->commit (changes);
                    s->message (std::format ("{} {}", changes.size (),
                                             _ ("photographs matched")));
                  }
              }
          });
  }

  void
  build ()
  {
    listener = events.subscribe (
        [this] (const edit_event &event)
          {
            if (std::holds_alternative<catalog_change> (event))
              dirty = true;
          });
    box = gtk::hold (GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 1)));
    gtk_widget_set_margin_start (GTK_WIDGET (box.get ()), 10);
    gtk_widget_set_margin_end (GTK_WIDGET (box.get ()), 10);
    build_date (date, _ ("date/time"));
    build_date (original, _ ("original date/time"));
    build_date (difference, _ ("date/time offset"));
    auto *row = _row (box.get ());
    apply_offset = files::button (row, _ ("apply offset"),
                                  [weak = weak_from_this ()]
                                    {
                                      if (auto s = weak.lock ())
                                        s->save (false);
                                    });
    apply_date = files::button (row, _ ("apply date/time"),
                                [weak = weak_from_this ()]
                                  {
                                    if (auto s = weak.lock ())
                                      s->save (true);
                                  });
    for (auto *button : { apply_offset, apply_date })
      {
        gtk_widget_set_hexpand (button, true);
        gtk_label_set_ellipsize (
            GTK_LABEL (gtk_button_get_child (GTK_BUTTON (button))),
            PANGO_ELLIPSIZE_END);
      }
    gtk_widget_set_tooltip_text (apply_offset,
                                 _ ("apply offset to selected images"));
    gtk_widget_set_tooltip_text (
        apply_date, _ ("apply the same date/time to selected images"));
    links.push_back (
        gtk::connect (lock, "toggled", [this] { adjust (offset); }));
    build_zone ();
    build_track ();
    status = _label (box.get (), "");
    gtk_label_set_wrap (GTK_LABEL (status), true);
    gtk_widget_set_visible (status, false);
    links.push_back (
        gtk::connect (box.get (), "unmap", [this] { cancel (); }));
    _display (original, {});
    adjust ({});
    refresh ();
  }
};

geotagging::geotagging (catalog_store &store, edit_events &events,
                        browse_session &browse, work_queue &workers,
                        catalog_history &history, settings_store &settings)
    : data (std::make_shared<state> (store, events, browse, workers, history,
                                     settings))
{
}

GtkWidget *
geotagging::widget ()
{
  if (!data->box)
    data->build ();
  return GTK_WIDGET (data->box.get ());
}
void
geotagging::refresh ()
{
  widget ();
  data->refresh ();
}

void
geotagging::reset ()
{
  data->cancel ();
  gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (data->lock), false);
  data->adjust ({});
  if (data->redraw)
    {
      data->track.reset ();
      gtk_label_set_text (GTK_LABEL (data->path), "");
      data->rows ();
    }
}

void
geotagging::map (std::function<void (bool)> redraw)
{
  widget ();
  data->cancel ();
  data->redraw = std::move (redraw);
  gtk_widget_set_visible (data->section, bool (data->redraw));
  gtk_widget_set_visible (data->direct, !data->redraw);
  if (data->redraw)
    {
      data->refresh ();
      data->update ();
    }
}

void
geotagging::load_track (const std::filesystem::path &file)
{
  data->load (file, [s = data.get (), file] (geo::track_file value)
                { s->display_track (file, std::move (value)); });
}
bool
geotagging::busy () const
{
  return bool (data->loading);
}
std::span<const geo::segment>
geotagging::segments () const
{
  if (data->track)
    return data->track->parts ();
  return {};
}
const geo::edits &
geotagging::preview () const
{
  static const geo::edits empty;
  return files::read (data->preview) ? data->matches.locations : empty;
}
void
geotagging::hide_preview ()
{
  gtk_check_button_set_active (data->preview, false);
}
}
