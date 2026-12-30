/*
    This file is part of darktable,
    Copyright (C) 2026 darktable developers.

    SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ui/views/map.hpp"
#include "session/map_tiles.hpp"
#include "ui/dtgtk/paint.hpp"
#include "ui/gtk_ffi.hpp"
#include "ui/gui/desktop/input.h"
#include "ui/gui/desktop/transfer.h"
#include "ui/gui/preferences_dialogs.hpp"
#include "ui/gui/presenter.hpp"
#include "ui/libs/geotagging.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <glib/gi18n.h>
#include <limits>
#include <numbers>
#include <ranges>
#include <utility>

namespace dt
{
namespace
{
using geo::point;
using geo::screen_point;
using texture = gtk::owned<GdkTexture>;
using geo::marker_size;
constexpr int border = 2, pointer_height = 13;

struct portrait
{
  texture image;
  // missing file glyph, common/mipmap_cache.c:207-220
  int width = marker_size * 20 / 27, height = marker_size;
};

struct marker_box
{
  int left, bottom, width, height;
  bool
  contains (screen_point p) const
  {
    return p.x >= left && p.x <= left + width && p.y <= bottom
           && p.y >= bottom - height;
  }
};

struct badge
{
  std::string text;
  int width, height, bearing;
};

badge
_number (std::size_t n)
{
  auto text = std::to_string (std::min<std::size_t> (n, 99999));
  auto *surface
      = cairo_recording_surface_create (CAIRO_CONTENT_ALPHA, nullptr);
  auto *cr = cairo_create (surface);
  cairo_surface_destroy (surface);
  cairo_set_font_size (cr, 12);
  cairo_text_extents_t extents;
  cairo_text_extents (cr, text.c_str (), &extents);
  cairo_destroy (cr);
  return { std::move (text), int (extents.width + 4 * extents.x_bearing),
           int (extents.height + 2), int (extents.x_bearing) };
}

const setting<int> marker_mode{ "plugins/map",
                                "images_thumbnail",
                                N_ ("thumbnail display"),
                                0,
                                0,
                                2,
                                { { 0, N_ ("thumbnail"), "thumbnail" },
                                  { 1, N_ ("count"), "count" },
                                  { 2, N_ ("none"), "none" } } };
const setting<bool> show_osd{ "plugins/map", "show_map_osd", N_ ("show OSD"),
                              true };
const setting<bool> filter_images{ "plugins/map", "filter_images_drawn",
                                   N_ ("only show current collection") };
const setting<int> max_images{
  "plugins/map", "max_images_drawn", N_ ("maximum markers"), 100, 10, 100000
};
const setting<int> group_size{
  "plugins/map", "epsilon_factor", N_ ("group size factor"), 25, 1, 100
};
const setting<int> min_images{
  "plugins/map", "min_images_per_group", N_ ("minimum group"), 1, 1, 10
};
const setting<int> outline_nodes{ "plugins/map",
                                  "max_outline_nodes",
                                  N_ ("maximum outline points"),
                                  geo::default_outline_nodes,
                                  3,
                                  geo::max_outline_nodes };
const setting<double> latitude{ "plugins/map", "latitude", N_ ("latitude"), 0,
                                -90,           90 };
const setting<double> longitude{
  "plugins/map", "longitude", N_ ("longitude"), 0, -180, 180
};
const setting<int> map_zoom{ "plugins/map", "zoom", N_ ("zoom"), 1, 1, 19 };

texture
_decode (geo::tile_id, const std::string &bytes)
{
  g_autoptr (GBytes) data = g_bytes_new (bytes.data (), bytes.size ());
  g_autoptr (GError) error = nullptr;
  texture image (gdk_texture_new_from_bytes (data, &error));
  if (!image)
    throw std::runtime_error (error->message);
  return image;
}

void
_draw (GtkSnapshot *snapshot, const texture &image, double x, double y,
       double side)
{
  const int w = gdk_texture_get_width (image.get ()),
            h = gdk_texture_get_height (image.get ());
  const double scale = side / std::max (w, h);
  graphene_rect_t bounds;
  graphene_rect_init (&bounds, x + (side - w * scale) * .5,
                      y + (side - h * scale) * .5, w * scale, h * scale);
  gtk_snapshot_append_texture (snapshot, image.get (), &bounds);
}

void
_draw_pin (cairo_t *cr, screen_point p)
{
  // bottom-center alignment in the 72-pixel icon (views/map.c:536-565,2592)
  constexpr double h = 72, arc = .333 * h;
  const double y = p.y - h + arc;
  cairo_set_source_rgba (cr, 0, 0, 170. / 255, 170. / 255);
  cairo_arc (cr, p.x, y, arc - 2, 5 * std::numbers::pi / 6,
             std::numbers::pi / 6);
  cairo_line_to (cr, p.x, p.y - 2);
  cairo_close_path (cr);
  cairo_fill_preserve (cr);
  cairo_set_source_rgb (cr, 0, 0, 0);
  cairo_set_line_width (cr, 1);
  cairo_stroke (cr);
  cairo_set_source_rgba (cr, 1, 1, 1, 238. / 255);
  cairo_arc (cr, p.x, y, .17 * h, 0, 2 * std::numbers::pi);
  cairo_fill (cr);
}

bool
_ready (const auto &work)
{
  const auto status = work.status ();
  return status != job_status::accepted && status != job_status::running;
}

// only the visible keys of the current provider own tickets. discarding a
// ticket revokes publication even if the worker finishes after cancellation
template <typename Key, typename Result, typename Image = texture>
struct pictures
{
  std::map<Key, Image> images;
  std::map<Key, job<Result>> requests;

  void
  clear ()
  {
    for (auto &[key, work] : requests)
      work.cancel ();
    requests.clear ();
    images.clear ();
  }

  void
  load (const std::set<Key> &needed, std::size_t limit, auto submit)
  {
    std::erase_if (images, [&] (const auto &item)
                     { return !needed.contains (item.first); });
    std::erase_if (requests,
                   [&] (const auto &item)
                     {
                       if (needed.contains (item.first))
                         return false;
                       item.second.cancel ();
                       return true;
                     });
    for (const auto key : needed)
      {
        if (requests.size () >= limit)
          break;
        if (images.contains (key) || requests.contains (key))
          continue;
        auto job = submit (key);
        if (job)
          requests.emplace (key, std::move (*job));
      }
  }

  void
  collect (auto convert, auto fail)
  {
    for (auto it = requests.begin (); it != requests.end ();)
      {
        if (!_ready (it->second))
          {
            ++it;
            continue;
          }
        auto pending = requests.extract (it++);
        auto &result = images[pending.key ()];
        try
          {
            result = convert (pending.key (), pending.mapped ().get ());
          }
        catch (const job_canceled &)
          {
          }
        catch (const std::exception &error)
          {
            fail (error.what ());
          }
      }
  }
};

GtkBox *
_row (GtkBox *parent)
{
  auto *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_append (parent, row);
  return GTK_BOX (row);
}

void
_clear (GtkBox *box)
{
  while (auto *first = gtk_widget_get_first_child (GTK_WIDGET (box)))
    gtk_box_remove (box, first);
}

gtk::owned<GtkWidget>
_panel (bool inline_fields = false)
{
  auto panel = gtk::hold (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
  gtk_widget_set_margin_start (panel.get (), 10);
  gtk_widget_set_margin_end (panel.get (), 10);
  gtk_widget_set_margin_top (panel.get (), 4);
  files::compact (GTK_BOX (panel.get ()), inline_fields);
  return panel;
}

enum class framing
{
  initial,
  selection,
  all
};

enum class tool
{
  navigate,
  position,
  rectangle,
  ellipse,
  polygon
};
enum class display
{
  thumbnail,
  count,
  none
};

bool
_inside (const geo::region &area, point gps)
{
  return area.kind != geo::shape::polygon && geo::contains (area, gps);
}

struct gesture_state
{
  geo::viewport start;
  pointer_sample cursor;
  tool action;
  browse_targets targets;
  std::optional<geo::saved_region> area{};
  std::optional<geo::region> boundary{};
  std::optional<screen_point> marker{};
};
}

struct map_view::state : std::enable_shared_from_this<state>
{
  catalog_store &store;
  edit_events &events;
  browse_session &browse;
  work_queue &workers;
  thumb_table::loader loader;
  gtk::weak<GtkWidget> strip;
  std::uint64_t generation = 0;
  edit_events::subscription listener;
  geo::viewport view;
  geo::photographs photos;
  std::vector<geo::saved_region> areas;
  std::size_t selected = 0;
  geotagging tagging;
  settings_store &preferences;
  std::function<void ()> reveal;
  std::function<void (version_id)> open;
  std::optional<version_id> hovered;
  std::optional<screen_point> pointer;
  gtk::weak<GtkPopover> chooser;
  std::map<std::size_t, badge> counts;
  std::vector<geo::marker> markers;
  std::optional<gesture_state> drag;
  std::optional<geo::region> draft;
  std::optional<point> pin;
  std::optional<geo::place> location;
  std::vector<point> search_track;
  catalog_history &history;
  geo::tile_layer source;
  pictures<geo::tile_id, std::string> tiles;
  pictures<version_id, thumbnail_result, portrait> thumbs;
  std::optional<job<std::vector<geo::place>>> search;
  gint64 next_search = 0;
  gtk::wakeup arrived{ [this]
                         {
                           const auto held = shared_from_this ();
                           poll ();
                         } };
  gtk::connections links;
  bool mapped = false, initial = true;
  gtk::owned<GtkWidget> canvas;
  gtk::owned<GtkWidget> location_panel = _panel ();
  gtk::owned<GtkWidget> locations_panel = _panel ();
  gtk::owned<GtkWidget> settings_panel = _panel (true);
  GtkBox *places;
  gtk::owned<GtkLabel> status
      = gtk::hold (GTK_LABEL (gtk_label_new (nullptr)));
  GtkDropDown *mode, *style, *regions;
  GtkEntry *query, *region_name;
  GtkCheckButton *network, *overlays, *filtered, *all_areas, *outlines;
  GtkSpinButton *spacing, *minimum, *maximum, *nodes;

  state (catalog_store &store, edit_events &events, browse_session &browse,
         work_queue &workers, thumb_table::loader load,
         catalog_history &history, geotagging &tagging,
         settings_store &preferences, std::function<void ()> reveal,
         std::function<void (version_id)> open)
      : store (store), events (events), browse (browse), workers (workers),
        loader (std::move (load)), tagging (tagging),
        preferences (preferences), reveal (std::move (reveal)),
        open (std::move (open)), history (history)
  {
  }

  ~state ()
  {
    listener.reset ();
    stop ();
    links.clear ();
    unbind_input (canvas.get ());
    unbind_input (GTK_WIDGET (region_name));
    unbind_transfer (canvas.get ());
  }

  void
  message (const std::string &text)
  {
    g_autofree char *safe = g_utf8_make_valid (text.c_str (), text.size ());
    gtk_label_set_text (status.get (), safe);
  }

  auto
  action (auto invoke)
  {
    return [weak = weak_from_this (), invoke = std::move (invoke)]
      {
        auto self = weak.lock ();
        if (!self || !self->mapped)
          return;
        try
          {
            invoke (*self);
          }
        catch (const std::exception &error)
          {
            self->message (error.what ());
          }
      };
  }

  GtkWidget *
  button (GtkBox *box, const char *title, auto invoke)
  {
    return files::button (box, title, action (invoke));
  }

  void
  stop ()
  {
    if (mapped)
      tagging.map ({});
    mapped = false;
    hover ({});
    pointer.reset ();
    cancel_drag ();
    if (auto *popup = chooser.get ())
      gtk_popover_popdown (popup);
    cancel_dialog (canvas.get ());
    if (search)
      search->cancel ();
    search.reset ();
    tiles.clear ();
    thumbs.clear ();
  }

  bool
  busy () const
  {
    return !tiles.requests.empty () || !thumbs.requests.empty ()
           || tagging.busy () || search;
  }

  void
  poll ()
  {
    // each failure is its own, one call can stand for several results
    const auto finish = [this] (auto &work, auto use)
      {
        auto done = take_finished (work);
        if (!done)
          return;
        try
          {
            use (done->get ());
          }
        catch (const std::exception &error)
          {
            message (error.what ());
          }
      };
    finish (search,
            [this] (const std::vector<geo::place> &found)
              {
                show_results (found);
                message (found.empty ()
                             ? _ ("no matching places")
                             : _ ("search results from OpenStreetMap"));
              });
    auto fail = [this] (const char *error) { message (error); };
    tiles.collect (_decode, fail);
    thumbs.collect (
        [&] (version_id id, const thumbnail_result &result)
          {
            const auto &ticket = *result.ticket;
            if (ticket.cell != browse_cell{ browse.generation (), id }
                || ticket.version.id != id
                || ticket.kind != thumbnail_kind::edited
                || ticket.extent < marker_size)
              return portrait{};
            const auto bounds = result.full;
            const auto side = [&] (int length)
              {
                return std::max (
                    1, int (double (length) * marker_size
                            / std::max (bounds.width, bounds.height)));
              };
            return portrait{ texture (frame_texture (result.frame)),
                             side (bounds.width), side (bounds.height) };
          },
        fail);
    request ();
    gtk_widget_queue_draw (canvas.get ());
  }

  void
  layer (geo::tile_layer next)
  {
    tiles.clear ();
    source = std::move (next);
    request ();
    gtk_widget_queue_draw (canvas.get ());
  }

  void
  request ()
  {
    if (!mapped || drag)
      return;
    std::set<geo::tile_id> needed;
    if (!std::holds_alternative<std::monostate> (source))
      for (const auto &tile : view.tiles ())
        if (needed.size () < 64)
          needed.insert (tile.id);
    tiles.load (needed, 3,
                [&] (geo::tile_id id)
                  {
                    return workers.submit (
                        [provider = source, id] (std::stop_token stop)
                          { return geo::load_tile (provider, id, stop); },
                        arrived.remote ());
                  });

    std::set<version_id> portraits;
    if (display (files::read (style)) == display::thumbnail)
      for (const auto &item : markers)
        portraits.insert (item.versions.front ());
    else if (hovered)
      portraits.insert (*hovered);
    thumbs.load (portraits, 2,
                 [&] (version_id id)
                   {
                     browse_page row{ browse.generation (), 0, {} };
                     if (auto at = browse.position (id))
                       row = browse.page (*at, 1);
                     return workers.submit (
                         [id, path = store.file (), row = std::move (row),
                          load = loader] (std::stop_token stop) mutable
                           {
                             if (row.rows.empty ())
                               {
                                 auto db = catalog_store::read_only (path);
                                 const auto version = find_version (db, id);
                                 if (!version)
                                   throw std::invalid_argument (
                                       _ ("unknown photograph"));
                                 row.rows.push_back ({ id, version->source,
                                                       version->head, 0,
                                                       false });
                               }
                             return load (row, marker_size, stop);
                           },
                         arrived.remote ());
                   });
  }

  const geo::saved_region *
  current_area () const
  {
    return selected < areas.size () ? &areas[selected] : nullptr;
  }

  void
  reset_editor ()
  {
    draft.reset ();
    const auto *area = current_area ();
    gtk_editable_set_text (GTK_EDITABLE (region_name),
                           area ? area->value.name.c_str () : "");
  }

  void
  refresh ()
  {
    if (!mapped)
      return;
    cancel_drag ();
    tagging.refresh ();
    photos = geo::read_photos (store);
    auto next = geo::regions (store);
    const auto *current = current_area ();
    const auto found = current ? std::ranges::find (next, current->id,
                                                    &geo::saved_region::id)
                               : next.end ();
    const bool changed
        = current && (found == next.end () || current->value != found->value);
    selected = found - next.begin ();
    areas = std::move (next);
    g_autoptr (GtkStringList) names = gtk_string_list_new (nullptr);
    const auto sizes = geo::region_counts (areas, photos);
    for (std::size_t i = 0; i < areas.size (); ++i)
      {
        const auto count = sizes[i];
        const auto &name = areas[i].value.name;
        gtk_string_list_append (
            names, count ? std::format ("{} ({})", name, count).c_str ()
                         : name.c_str ());
      }
    // selecting row zero during model replacement would discard the draft
    gtk_string_list_append (names, _ ("no location"));
    g_object_freeze_notify (G_OBJECT (regions));
    gtk_drop_down_set_model (regions, G_LIST_MODEL (names));
    gtk_drop_down_set_selected (regions, selected);
    g_object_thaw_notify (G_OBJECT (regions));
    if (changed)
      reset_editor ();
    thumbs.clear ();
    if (initial && view.width > 1)
      {
        initial = false;
        fit (framing::initial);
      }
    else
      update ();
  }

  void
  fit (framing scope)
  {
    std::vector<point> positions;
    if (scope != framing::all)
      for (const auto &[id, photo] : photos)
        if (photo.gps && browse.selection ().contains (id))
          positions.push_back (*photo.gps);
    if (positions.empty () && scope != framing::selection)
      {
        const bool all = scope == framing::all && !files::read (filtered);
        for (const auto &[id, photo] : photos)
          if (photo.gps && (all || browse.position (id)))
            positions.push_back (*photo.gps);
      }
    if (const auto anchor = browse.anchor ();
        positions.empty () && scope == framing::selection && anchor)
      if (auto p = photos.at (*anchor).gps)
        positions.push_back (*p);
    view.fit (positions, true);
    update ();
  }

  void
  center (version_id id)
  {
    const auto it = photos.find (id);
    if (it == photos.end () || !it->second.gps)
      return;
    view.center = *it->second.gps;
    gtk_editable_set_text (GTK_EDITABLE (query),
                           geo::encode (view.center).c_str ());
    update ();
  }

  void
  update ()
  {
    if (!mapped)
      return;
    if (generation != browse.generation ())
      {
        generation = browse.generation ();
        thumbs.clear ();
      }
    cancel_transfer (canvas.get ());
    hover ({});
    markers.clear ();
    counts.clear ();
    const auto mode = display (files::read (style));
    if (mode != display::none)
      {
        markers
            = view.markers (photos, tagging.preview (),
                            files::read (filtered) ? &browse : nullptr,
                            files::read (spacing), files::read (minimum),
                            mode == display::thumbnail
                                ? files::read (maximum)
                                : std::numeric_limits<std::size_t>::max ());
        counts.emplace (1, _number (1));
        for (const auto &marker : markers)
          if (auto n = marker.versions.size (); !counts.contains (n))
            counts.emplace (n, _number (n));
      }
    request ();
    gtk_widget_queue_draw (canvas.get ());
  }

  void
  commit (geo::edits changes)
  {
    auto result = geo::apply (store, events, changes);
    message (std::to_string (result.versions.size ()) + " "
             + _ ("photographs updated"));
    history.record (std::move (result));
  }

  void
  place (const browse_targets &targets, std::optional<point> where)
  {
    if (targets.generation != browse.generation ())
      throw std::invalid_argument (_ ("the collection changed"));
    if (targets.versions.empty ())
      throw std::invalid_argument (_ ("select photographs first"));
    geo::edits modifications;
    for (auto id : targets.versions)
      {
        const auto &before = photos.at (id);
        auto after = before;
        after.gps = where;
        modifications[id] = { before, std::move (after) };
      }
    commit (std::move (modifications));
  }

  void
  cancel_drag ()
  {
    if (!drag)
      return;
    view = drag->start;
    drag.reset ();
    update ();
  }

  bool
  over_strip (screen_point p) const
  {
    auto *target = strip.get ();
    if (!target || !gtk_widget_get_mapped (target))
      return false;
    auto *window = GTK_WIDGET (gtk_widget_get_root (canvas.get ()));
    const graphene_point_t from{ float (p.x), float (p.y) };
    graphene_point_t to;
    if (!gtk_widget_compute_point (canvas.get (), window, &from, &to))
      return false;
    auto *hit = gtk_widget_pick (window, to.x, to.y, GTK_PICK_DEFAULT);
    return hit && (hit == target || gtk_widget_is_ancestor (hit, target));
  }

  const portrait *
  photograph (const geo::marker &marker) const
  {
    const auto photo = thumbs.images.find (marker.versions.front ());
    return photo != thumbs.images.end () ? &photo->second : nullptr;
  }

  marker_box
  box (const geo::marker &marker) const
  {
    const auto &count = counts.at (marker.versions.size ());
    const auto *photo = photograph (marker);
    return { int (std::round (marker.position.x)),
             int (std::round (marker.position.y)) - pointer_height,
             photo ? photo->width : count.width,
             photo ? photo->height : count.height };
  }

  geo::marker *
  hit (screen_point p)
  {
    for (auto &marker : std::views::reverse (markers))
      if (box (marker).contains (p))
        return &marker;
    return nullptr;
  }

  void
  hover (std::optional<version_id> id)
  {
    if (std::exchange (hovered, id) == id)
      return;
    if (id && browse.position (*id))
      browse.hover (browse_cell{ browse.generation (), *id });
    else
      browse.hover ({});
    if (mapped && display (files::read (style)) == display::count)
      {
        request ();
        gtk_widget_queue_draw (canvas.get ());
      }
  }

  bool
  navigate (screen_point p)
  {
    if (!files::read (overlays))
      return false;
    const auto dx = p.x - 41, dy = p.y - 41;
    if (std::hypot (dx, dy) <= 30)
      {
        if (std::abs (dx) > std::abs (dy))
          view.pan (dx < 0 ? 5 : -5, 0);
        else if (dy)
          view.pan (0, dy < 0 ? 5 : -5);
        update ();
      }
    else if (std::hypot (std::max (0., std::abs (dx) - 15), p.y - 93) <= 15)
      zoom (dx < 0 ? -1 : 1);
    else
      return false;
    return true;
  }

  std::optional<std::size_t>
  hit_area (screen_point p, GdkModifierType mods) const
  {
    if (mods == GDK_CONTROL_MASK)
      return {};
    const auto gps = view.unproject (p);
    if (const auto *area = current_area ();
        area && mods != GDK_SHIFT_MASK && _inside (area->value, gps))
      return selected;
    if (files::read (all_areas))
      for (std::size_t i = 0; i < areas.size (); ++i)
        if (i != selected && _inside (areas[i].value, gps))
          return i;
    return {};
  }

  void
  activate (pointer_sample cursor)
  {
    const screen_point p{ cursor.x, cursor.y };
    if (navigate (p) || hit_area (p, cursor.modifiers))
      return;
    if (const auto *marker = hit (p))
      {
        if (open)
          open (marker->versions.front ());
        return;
      }
    view.center = view.unproject (p);
    zoom (1);
  }

  void
  press (pointer_sample cursor)
  {
    gtk_widget_grab_focus (canvas.get ());
    const screen_point p{ cursor.x, cursor.y };
    if (navigate (p))
      return;
    gesture_state start{
      view, cursor, tool (files::read (mode)), { browse.generation (), {} }
    };
    if (start.action == tool::position)
      start.targets = browse.freeze (true, false);
    else if (start.action == tool::navigate)
      {
        if (auto index = hit_area (p, cursor.modifiers))
          {
            if (*index != selected)
              {
                gtk_drop_down_set_selected (regions, *index);
                return;
              }
            start.area = areas[*index];
          }
        else if (const auto *marker = hit (p))
          {
            if (cursor.modifiers == GDK_SHIFT_MASK)
              start.targets.versions = marker->versions;
            else
              start.targets.versions = { marker->versions.front () };
          }
      }
    drag = std::move (start);
  }

  void
  gesture (drag_phase phase, pointer_sample cursor)
  {
    const screen_point p{ cursor.x, cursor.y };
    if (phase == drag_phase::begin)
      {
        press (cursor);
        return;
      }
    if (!drag)
      return;
    const double dx = p.x - drag->cursor.x, dy = p.y - drag->cursor.y;
    const bool moved = std::abs (dx) + std::abs (dy) > 8;
    const bool photo
        = drag->action == tool::navigate && !drag->targets.versions.empty ();
    const bool pan = drag->action == tool::navigate && !photo && !drag->area;
    const bool outside
        = p.x < 0 || p.y < 0 || p.x >= view.width || p.y >= view.height;
    if (phase == drag_phase::cancel
        || drag->targets.generation != browse.generation ()
        || (phase == drag_phase::end && !pan && outside
            && (!moved || !photo || !over_strip (p))))
      {
        cancel_drag ();
        return;
      }
    if (photo || drag->area)
      {
        if (moved || drag->marker)
          {
            drag->marker = p;
            if (drag->area)
              drag->boundary = geo::move_region (drag->area->value,
                                                 drag->start.unproject (p));
          }
        if (phase == drag_phase::end)
          {
            auto gesture = std::exchange (drag, {});
            // ctrl at drop requests a copy or link. the map accepts moves only
            if (gesture->marker && !(cursor.modifiers & GDK_CONTROL_MASK))
              {
                if (gesture->area)
                  commit_area (std::move (gesture->boundary),
                               std::move (gesture->area));
                else
                  place (gesture->targets,
                         outside ? std::nullopt
                                 : std::optional (view.unproject (p)));
              }
            if (gesture->marker)
              hover ({});
            request ();
          }
        gtk_widget_queue_draw (canvas.get ());
        return;
      }
    if (pan)
      {
        view = drag->start;
        view.pan (dx, dy);
      }
    else if (drag->action == tool::rectangle || drag->action == tool::ellipse)
      {
        drag->boundary = geo::region{
          {},
          drag->action == tool::rectangle ? geo::shape::rectangle
                                          : geo::shape::ellipse,
          { view.unproject ({ drag->cursor.x, drag->cursor.y }),
            view.unproject (p) }
        };
      }
    else
      drag->marker = p;
    if (const auto gesture
        = phase == drag_phase::end ? std::exchange (drag, {}) : std::nullopt)
      {
        if (gesture->boundary)
          draft = gesture->boundary;
        else if (gesture->action == tool::position)
          place (gesture->targets, view.unproject (p));
        else if (gesture->action == tool::polygon)
          {
            if (!draft || draft->kind != geo::shape::polygon)
              draft = geo::region{ {}, geo::shape::polygon, {} };
            draft->vertices.push_back (view.unproject (p));
          }
      }
    update ();
  }

  void
  read_track (const std::filesystem::path &path)
  {
    if (!mapped)
      throw std::invalid_argument (
          _ ("open the map before importing a track"));
    if (reveal)
      reveal ();
    tagging.load_track (path);
  }

  void
  track_changed (bool fit)
  {
    if (fit)
      {
        std::vector<point> points;
        for (const auto &part : tagging.segments ())
          if (part.enabled)
            for (const auto &sample : part.samples)
              points.push_back (sample.gps);
        if (!points.empty ())
          view.fit (points);
      }
    update ();
  }

  void
  clear_search ()
  {
    if (search)
      search->cancel ();
    search.reset ();
    location.reset ();
    if (draft && !draft->name.empty ())
      draft.reset ();
    _clear (places);
  }

  void
  select_place (const geo::place &entry)
  {
    gtk_drop_down_set_selected (regions, areas.size ());
    location = entry;
    draft.reset ();
    pin.reset ();
    search_track.clear ();
    const auto limit = std::size_t (files::read (nodes));
    if (entry.outline.size () <= limit)
      {
        if (entry.marker == geo::place_marker::polygon)
          draft
              = geo::region{ entry.name, geo::shape::polygon, entry.outline };
        else if (entry.marker == geo::place_marker::line)
          search_track = geo::map_track (entry.outline, limit);
      }
    if (entry.search)
      view.locate (entry.center, *entry.search);
    else if (draft)
      view.fit (draft->vertices);
    else
      view.fit (std::array{ entry.center });
    gtk_editable_set_text (GTK_EDITABLE (region_name), entry.name.c_str ());
    update ();
  }

  void
  show_results (std::span<const geo::place> found)
  {
    for (const auto &entry : found)
      {
        const auto coordinates = geo::encode (entry.center);
        const auto caption = entry.name == coordinates
                                 ? coordinates
                                 : entry.name + "\n" + coordinates;
        auto *control = files::button (
            places, caption.c_str (),
            action ([entry] (state &s) { s.select_place (entry); }));
        auto *label = GTK_LABEL (gtk_button_get_child (GTK_BUTTON (control)));
        gtk_label_set_xalign (label, 0);
        gtk_label_set_max_width_chars (label, 30);
        gtk_label_set_ellipsize (label, PANGO_ELLIPSIZE_END);
        gtk_widget_set_tooltip_text (control, entry.name.c_str ());
      }
    if (found.size () == 1)
      select_place (found.front ());
  }

  void
  apply_location (const std::string &text)
  {
    const auto entry = geo::decode_place (text);
    clear_search ();
    gtk_editable_set_text (GTK_EDITABLE (query), "");
    show_results (std::span (&entry, 1));
    message ({});
  }

  void
  find ()
  {
    const auto name = files::read (query);
    if (name.empty ())
      return;
    clear_search ();
    point center;
    try
      {
        center = geo::parse_point (name);
      }
    catch (const std::invalid_argument &)
      {
        update ();
        if (!files::read (network))
          throw std::invalid_argument (
              _ ("enter latitude, longitude or enable online search"));
        const auto now = g_get_monotonic_time ();
        if (now < next_search)
          throw std::invalid_argument (
              _ ("wait a second before searching again"));
        next_search = now + G_TIME_SPAN_SECOND;
        const auto limit = std::size_t (files::read (nodes));
        search = workers.submit (
            [name, limit] (std::stop_token stop)
              { return geo::search_places (name, stop, limit); },
            arrived.remote ());
        if (!search)
          throw std::runtime_error (_ ("cannot start place search"));
        return;
      }
    show_results (std::array{ geo::place{ geo::encode (center), center } });
    message ({});
  }

  geo::saved_region
  selected_area () const
  {
    if (const auto *area = current_area ())
      return *area;
    throw std::invalid_argument (_ ("choose a saved location"));
  }

  void
  commit_area (std::optional<geo::region> area,
               std::optional<geo::saved_region> previous)
  {
    if (!area)
      throw std::invalid_argument (_ ("location exceeds the map limits"));
    if (previous && previous->value == *area)
      {
        reset_editor ();
        update ();
        return;
      }
    auto saved = geo::save_region (store, events, std::move (*area), previous);
    history.record (geo::region_change{
        saved.id, previous ? std::optional (previous->value) : std::nullopt,
        saved.value });
    if (!previous)
      {
        auto it = std::ranges::find (areas, saved.id, &geo::saved_region::id);
        gtk_drop_down_set_selected (regions, it - areas.begin ());
      }
    message ({});
  }

  void
  save_area (bool replace)
  {
    auto previous = replace ? std::optional{ selected_area () } : std::nullopt;
    if (!draft && !previous)
      throw std::invalid_argument (_ ("draw a boundary first"));
    auto area = draft ? *draft : previous->value;
    area.name = files::read (region_name);
    commit_area (std::move (area), std::move (previous));
  }

  void
  new_area ()
  {
    const auto kind = tool (files::read (mode)) == tool::rectangle
                          ? geo::shape::rectangle
                          : geo::shape::ellipse;
    auto area = view.new_region (kind);
    if (!area)
      throw std::invalid_argument (_ ("location exceeds the map limits"));
    gtk_drop_down_set_selected (regions, areas.size ());
    gtk_drop_down_set_selected (mode, unsigned (tool::navigate));
    draft = std::move (area);
    const auto *base = _ ("new location");
    std::string name = base;
    for (unsigned i = 1; std::ranges::any_of (
             areas, [&] (const auto &a) { return a.value.name == name; });
         ++i)
      name = std::format ("{} {}", base, i);
    gtk_editable_set_text (GTK_EDITABLE (region_name), name.c_str ());
    gtk_widget_grab_focus (GTK_WIDGET (region_name));
    gtk_editable_select_region (GTK_EDITABLE (region_name), 0, -1);
    update ();
  }

  void
  region_controls ()
  {
    auto *box = GTK_BOX (locations_panel.get ());
    const auto *hint
        = _ ("drag to pan, scroll to zoom, drop photographs or a GPX file");
    gtk_accessible_update_property (GTK_ACCESSIBLE (canvas.get ()),
                                    GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, hint,
                                    -1);
    auto *help = GTK_LABEL (gtk_label_new (hint));
    gtk_label_set_wrap (help, true);
    gtk_label_set_xalign (help, 0);
    gtk_box_append (box, GTK_WIDGET (help));
    mode = files::choice (box, _ ("drag or click"),
                          { _ ("navigate"), _ ("place selection"),
                            _ ("rectangle"), _ ("ellipse"), _ ("polygon") },
                          0);
    files::changed (mode,
                    [weak = weak_from_this ()] (unsigned)
                      {
                        if (auto s = weak.lock ())
                          s->cancel_drag ();
                      });
    regions = files::choice (box, _ ("saved locations"), {}, 0);
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (regions),
        _ ("in navigate mode, drag inside a selected ellipse or rectangle to "
           "move it\n"
           "hold ctrl when grabbing a photograph to move it instead, then "
           "release ctrl before dropping\n"
           "scroll inside the location to resize it, shift for width or ctrl "
           "for height"));
    auto *bar = _row (box);
    button (bar, _ ("go to"),
            [] (state &s)
              {
                const auto area = s.selected_area ();
                s.reset_editor ();
                s.view.fit (area.value.vertices);
                s.update ();
              });
    button (bar, _ ("select within"),
            [] (state &s)
              {
                const auto area = s.selected_area ();
                std::vector<version_id> ids;
                for (const auto &[id, photo] : s.photos)
                  if (photo.gps && geo::contains (area.value, *photo.gps))
                    ids.push_back (id);
                s.browse.clear_selection ();
                for (auto id : ids)
                  s.browse.select ({ s.browse.generation (), id },
                                   selection_mode::toggle);
                s.tagging.refresh ();
                gtk_widget_queue_draw (s.canvas.get ());
              });
    bar = _row (box);
    button (bar, _ ("filter"),
            [] (state &s)
              {
                auto query = s.browse.filter ();
                const auto id = s.selected_area ().id;
                query.region = query.region == id ? 0 : id;
                s.browse.refresh (s.store, query);
                s.refresh ();
              });
    auto *create
        = button (bar, _ ("new location"), [] (state &s) { s.new_area (); });
    gtk_widget_set_tooltip_text (create,
                                 _ ("start a centered ellipse or rectangle, "
                                    "enter a name and press return"));
    region_name = files::text (box, _ ("location name"), {});
    files::changed (regions,
                    [weak = weak_from_this ()] (unsigned index)
                      {
                        if (auto s = weak.lock (); s && s->selected != index)
                          {
                            s->cancel_drag ();
                            s->selected = index;
                            s->reset_editor ();
                            s->update ();
                          }
                      });
    links.push_back (
        gtk::connect (region_name, "activate",
                      action (
                          [] (state &s)
                            {
                              s.save_area (s.current_area () != nullptr);
                              gtk_widget_grab_focus (s.canvas.get ());
                            })));
    bind_input (GTK_WIDGET (region_name),
                { .key =
                      [this] (guint key, GdkModifierType)
                    {
                      if (key != GDK_KEY_Escape)
                        return false;
                      reset_editor ();
                      gtk_widget_grab_focus (canvas.get ());
                      update ();
                      return true;
                    },
                  .capture = true });
    bar = _row (box);
    button (bar, _ ("create"), [] (state &s) { s.save_area (false); });
    button (bar, _ ("update"), [] (state &s) { s.save_area (true); });
    bar = _row (box);
    button (bar, _ ("delete"),
            [] (state &s)
              {
                const auto area = s.selected_area ();
                ask (s.canvas.get (), _ ("delete this location?"),
                     { { _ ("delete"), s.action (
                                           [area] (state &now)
                                             {
                                               geo::delete_region (now.store,
                                                                   now.events,
                                                                   area);
                                               now.history.record (
                                                   geo::region_change{
                                                       area.id,
                                                       area.value,
                                                       {} });
                                             }) } });
              });
    button (bar, _ ("clear drawing"),
            [] (state &s)
              {
                gtk_drop_down_set_selected (s.regions, s.areas.size ());
                s.reset_editor ();
                s.pin.reset ();
                s.location.reset ();
                s.update ();
              });
  }

  void
  location_controls ()
  {
    auto *box = GTK_BOX (location_panel.get ());
    query = files::text (box, _ ("latitude, longitude"), {});
    gtk_entry_set_placeholder_text (query, _ ("or place name"));
    auto find_place = action ([] (state &s) { s.find (); });
    links.push_back (gtk::connect (query, "activate", find_place));
    auto *bar = _row (box);
    button (bar, _ ("find"), [] (state &s) { s.find (); });
    button (bar, _ ("set coordinates"),
            [] (state &s)
              {
                s.place (s.browse.freeze (),
                         geo::parse_point (files::read (s.query)));
              });
    places = GTK_BOX (gtk_box_new (GTK_ORIENTATION_VERTICAL, 3));
    gtk_box_append (box, GTK_WIDGET (places));
  }

  void
  settings ()
  {
    auto *box = GTK_BOX (settings_panel.get ());
    auto *bar = _row (box);
    button (bar, _ ("offline grid"), [] (state &s) { s.layer ({}); });
    button (bar, _ ("local XYZ tiles"),
            [] (state &s)
              {
                choose_files (s.canvas.get (), file_choice::folder,
                              _ ("choose a folder with z/x/y.png tiles"),
                              [weak = s.weak_from_this ()] (file_reply reply)
                                {
                                  if (auto owner = weak.lock ())
                                    owner->action (
                                        [&] (state &now)
                                          {
                                            if (!reply.error.empty ())
                                              now.message (reply.error);
                                            else if (!reply.paths.empty ())
                                              now.layer (reply.paths.front ());
                                          }) ();
                                });
              });
    const auto option = [box] (const char *title, bool enabled)
      {
        auto *toggle = GTK_CHECK_BUTTON (gtk_check_button_new ());
        auto *caption = gtk_label_new (title);
        gtk_label_set_wrap (GTK_LABEL (caption), true);
        gtk_label_set_wrap_mode (GTK_LABEL (caption), PANGO_WRAP_WORD_CHAR);
        gtk_check_button_set_child (toggle, caption);
        gtk_check_button_set_active (toggle, enabled);
        gtk_box_append (box, GTK_WIDGET (toggle));
        return toggle;
      };
    network = option (_ ("allow online maps and place searches"), false);
    gtk_widget_set_tooltip_text (
        GTK_WIDGET (network),
        _ ("send requested tile coordinates or place names to OpenStreetMap"));
    button (box, _ ("OpenStreetMap"),
            [] (state &s)
              {
                if (!files::read (s.network))
                  throw std::invalid_argument (_ ("enable online maps first"));
                s.layer (geo::openstreetmap{});
              });
    bar = _row (box);
    button (bar, _ ("fit all"), [] (state &s) { s.fit (framing::all); });
    button (bar, _ ("fit selection"),
            [] (state &s) { s.fit (framing::selection); });
    bar = _row (box);
    button (bar, _ ("zoom in"), [] (state &s) { s.zoom (1); });
    button (bar, _ ("zoom out"), [] (state &s) { s.zoom (-1); });
    bar = _row (box);
    button (bar, _ ("clear GPS"),
            [] (state &s) { s.place (s.browse.freeze (), std::nullopt); });
    button (bar, _ ("undo"),
            [] (state &s)
              {
                if (!s.history.undo ())
                  throw std::invalid_argument (_ ("the photographs changed"));
              });
    button (box, _ ("place selection at map center"),
            [] (state &s) { s.place (s.browse.freeze (), s.view.center); });
    overlays = option (_ (show_osd.label), preferences.get (show_osd));
    filtered
        = option (_ (filter_images.label), preferences.get (filter_images));
    all_areas = option (_ ("show all locations"), false);
    outlines = option (_ ("show search outline"), true);
    std::vector<const char *> labels;
    for (const auto &choice : marker_mode.choices)
      labels.push_back (_ (choice.label));
    style = files::choice (box, _ (marker_mode.label), labels,
                           preferences.get (marker_mode));
    const auto number = [&] (const setting<int> &s)
      {
        return files::number (box, _ (s.label), s.minimum, s.maximum,
                              preferences.get (s));
      };
    spacing = number (group_size);
    minimum = number (min_images);
    maximum = number (max_images);
    nodes = number (outline_nodes);
    for (auto *toggle : { network, overlays, filtered, all_areas, outlines })
      links.push_back (gtk::connect (
          toggle, "toggled",
          [this]
            {
              if (!files::read (network))
                {
                  if (search)
                    search->cancel ();
                  search.reset ();
                  if (std::holds_alternative<geo::openstreetmap> (source))
                    layer ({});
                }
              update ();
            }));
    for (auto *control : { spacing, minimum, maximum })
      links.push_back (
          gtk::connect (control, "value-changed", [this] { update (); }));
    files::changed (style,
                    [weak = weak_from_this ()] (unsigned)
                      {
                        if (auto s = weak.lock ())
                          s->update ();
                      });
  }

  void
  zoom (double direction)
  {
    view.zoom_at ({ view.width * .5, view.height * .5 }, direction);
    update ();
  }

  bool
  key (guint key, GdkModifierType mods)
  {
    if (mods)
      return false;
    if (key == GDK_KEY_plus || key == GDK_KEY_KP_Add || key == GDK_KEY_equal)
      zoom (1);
    else if (key == GDK_KEY_minus || key == GDK_KEY_KP_Subtract)
      zoom (-1);
    else if (key == GDK_KEY_Home)
      fit (framing::all);
    else if (key == GDK_KEY_Escape)
      {
        reset_editor ();
        pin.reset ();
        location.reset ();
        tagging.hide_preview ();
        gtk_drop_down_set_selected (mode, unsigned (tool::navigate));
      }
    else
      return false;
    update ();
    return true;
  }

  void
  bind ()
  {
    bind_input (
        canvas.get (),
        { .drag = [this] (drag_phase phase, pointer_sample point)
            { action ([=] (state &s) { s.gesture (phase, point); }) (); },
          .motion =
              [this] (pointer_sample p)
            {
              pointer = screen_point{ p.x, p.y };
              if (const auto *marker = hit (*pointer))
                hover (marker->versions.front ());
              else
                hover ({});
            },
          .leave =
              [this]
            {
              pointer.reset ();
              hover ({});
            },
          .secondary =
              [this] (pointer_sample p)
            {
              cancel_drag ();
              auto targets = browse.freeze (true, false);
              auto gps = view.unproject ({ p.x, p.y });
              const GdkRectangle at{ int (p.x), int (p.y), 1, 1 };
              popup_menu (canvas.get (),
                          { { _ ("place selection here"),
                              action ([targets, gps] (state &s)
                                        { s.place (targets, gps); }) },
                            { _ ("use coordinates"),
                              action (
                                  [gps] (state &s)
                                    {
                                      gtk_editable_set_text (
                                          GTK_EDITABLE (s.query),
                                          geo::encode (gps).c_str ());
                                      s.pin = gps;
                                      s.update ();
                                    }) } },
                          &at);
            },
          .scroll =
              [this] (pointer_sample p, double, double dy)
            {
              if (drag || !dy)
                return false;
              const screen_point at{ p.x, p.y };
              if (auto *marker = hit (at))
                {
                  auto &ids = marker->versions;
                  std::ranges::rotate (ids, dy > 0 ? ids.begin () + 1
                                                   : ids.end () - 1);
                  hover (ids.front ());
                  request ();
                  gtk_widget_queue_draw (canvas.get ());
                  return true;
                }
              if (const auto *area = current_area ();
                  area && _inside (area->value, view.unproject (at)))
                {
                  const double factor = dy < 0 ? 1.1 : 1 / 1.1;
                  const auto width
                      = p.modifiers == GDK_CONTROL_MASK ? 1 : factor;
                  const auto height
                      = p.modifiers == GDK_SHIFT_MASK ? 1 : factor;
                  action (
                      [&] (state &s)
                        {
                          s.commit_area (
                              geo::resize_region (area->value, width, height),
                              *area);
                        }) ();
                  return true;
                }
              view.zoom_at (at, -dy);
              update ();
              return true;
            },
          .key =
              [this] (guint pressed, GdkModifierType modifiers)
            {
              try
                {
                  return key (pressed, modifiers);
                }
              catch (const std::exception &error)
                {
                  message (error.what ());
                  return true;
                }
            },
          .double_click = [this] (pointer_sample p)
            { action ([p] (state &s) { s.activate (p); }) (); },
          .discrete = true,
          .double_click_enabled
          = [this] { return tool (files::read (mode)) == tool::navigate; } });
    bind_transfer (
        canvas.get (),
        [this] (transfer_payload payload, std::optional<drop_point> p)
          {
            try
              {
                if (auto *drop = std::get_if<version_transfer> (&payload);
                    drop && p)
                  place ({ drop->session.value, drop->versions },
                         view.unproject ({ p->x, p->y }));
                else if (auto *files = std::get_if<local_files> (&payload);
                         files && files->size () == 1)
                  read_track (files->front ());
                else
                  return false;
                return true;
              }
            catch (const std::exception &error)
              {
                message (error.what ());
                return false;
              }
          });
  }

  void
  attach ()
  {
    auto weak = weak_from_this ();
    canvas = gtk::hold (snapshot_area (
        _ ("photo map"), 180, 140,
        [weak] (GtkSnapshot *snapshot, int w, int h, int)
          {
            if (auto self = weak.lock ())
              self->draw (snapshot, w, h);
          },
        GTK_ACCESSIBLE_ROLE_GROUP));
    view.center = { preferences.get (latitude), preferences.get (longitude) };
    view.zoom = preferences.get (map_zoom);
    gtk_widget_set_hexpand (canvas.get (), true);
    gtk_widget_set_vexpand (canvas.get (), true);
    gtk_widget_set_focusable (canvas.get (), true);
    gtk_label_set_ellipsize (status.get (), PANGO_ELLIPSIZE_END);
    gtk_widget_set_vexpand (GTK_WIDGET (status.get ()), true);
    location_controls ();
    region_controls ();
    settings ();
    bind ();
    links.push_back (gtk::connect (canvas.get (), "map",
                                   [this]
                                     {
                                       mapped = true;
                                       tagging.map (
                                           [this] (bool fit)
                                             { track_changed (fit); });
                                       action ([] (state &s)
                                                 { s.refresh (); }) ();
                                     }));
    links.push_back (
        gtk::connect (canvas.get (), "unmap", [this] { stop (); }));
    links.push_back (gtk::connect (canvas.get (), "resize",
                                   [this] (GtkDrawingArea *, int w, int h)
                                     {
                                       cancel_drag ();
                                       view.width = w;
                                       view.height = h;
                                       if (!mapped)
                                         return;
                                       if (initial)
                                         {
                                           initial = false;
                                           fit (framing::initial);
                                         }
                                       else
                                         update ();
                                     }));
    listener = events.subscribe (
        [weak] (const edit_event &change)
          {
            if (std::holds_alternative<live_edit> (change))
              return;
            if (auto s = weak.lock ())
              s->action ([] (state &s) { s.refresh (); }) ();
          });
  }

  void
  draw_path (cairo_t *cr, std::span<const point> vertices, bool closed) const
  {
    const double world = 256 * std::exp2 (view.zoom);
    auto a = view.project (vertices.front ());
    cairo_set_source_rgba (cr, .6, 0, 0, .6);
    cairo_set_line_width (cr, 4);
    cairo_set_line_join (cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to (cr, std::round (a.x), std::round (a.y));
    for (auto vertex : vertices.subspan (1))
      {
        const auto p = view.project (vertex);
        a.x += std::remainder (p.x - a.x, world);
        cairo_line_to (cr, std::round (a.x), std::round (p.y));
      }
    if (closed)
      cairo_close_path (cr);
    cairo_stroke (cr);
  }

  void
  outline (cairo_t *cr, const geo::region &area, int stroke = 0) const
  {
    const auto &v = area.vertices;
    if (v.empty ())
      return;
    const auto a = view.project (v.front ());
    const auto local = [&] (point p)
      {
        const double dx
            = std::remainder (p.longitude - v.front ().longitude, 360.);
        return screen_point{ a.x + 256 * std::exp2 (view.zoom) * dx / 360.,
                             view.project (p).y };
      };
    const auto b = local (v.back ());
    if (area.kind == geo::shape::polygon)
      {
        cairo_move_to (cr, a.x, a.y);
        for (const auto &p : v)
          {
            const auto xy = local (p);
            cairo_line_to (cr, xy.x, xy.y);
          }
        cairo_close_path (cr);
      }
    else if (area.kind == geo::shape::rectangle)
      cairo_rectangle (cr, a.x, a.y, b.x - a.x, b.y - a.y);
    else if (b.x != a.x && b.y != a.y)
      {
        cairo_save (cr);
        cairo_translate (cr, (a.x + b.x) * .5, (a.y + b.y) * .5);
        cairo_scale (cr, (b.x - a.x) * .5, (b.y - a.y) * .5);
        cairo_arc (cr, 0, 0, 1, 0, 2 * std::numbers::pi);
        cairo_restore (cr);
      }
    if (stroke)
      {
        if (area.kind != geo::shape::polygon)
          {
            const auto x = (a.x + b.x) * .5, y = (a.y + b.y) * .5;
            cairo_move_to (cr, x - 16, y);
            cairo_rel_line_to (cr, 32, 0);
            cairo_move_to (cr, x, y - 16);
            cairo_rel_line_to (cr, 0, 32);
          }
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_set_line_width (cr, 2 * stroke);
        cairo_stroke_preserve (cr);
        cairo_set_source_rgb (cr, 1, 1, .8);
        cairo_set_line_width (cr, stroke);
      }
    cairo_stroke (cr);
  }

  void
  draw_marker (GtkSnapshot *snapshot, const geo::marker &marker,
               bool moving = false) const
  {
    auto [x, bottom, w, h] = box (marker);
    if (moving)
      {
        x += int (drag->marker->x - drag->cursor.x);
        bottom += int (drag->marker->y - drag->cursor.y);
      }
    const auto y = bottom - border - h;
    const auto *photo = photograph (marker);
    if (photo && photo->image)
      {
        const auto content = GRAPHENE_RECT_INIT (float (x + border), float (y),
                                                 float (w), float (h));
        gtk_snapshot_append_texture (snapshot, photo->image.get (), &content);
      }
    const auto frame = GRAPHENE_RECT_INIT (
        float (x), float (y - border), float (w + 2 * border),
        float (h + 2 * border + pointer_height));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &frame);
    if (photo && !photo->image)
      {
        cairo_save (cr);
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_rectangle (cr, x + border, y, w, h);
        cairo_fill (cr);
        cairo_translate (cr, x + border, y);
        cairo_scale (cr, w / 20., h / 27.);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_set_line_width (cr, 1);
        cairo_move_to (cr, 1.5, 1.5);
        cairo_line_to (cr, 13.5, 1.5);
        cairo_line_to (cr, 18.5, 6.5);
        cairo_line_to (cr, 18.5, 25.5);
        cairo_line_to (cr, 1.5, 25.5);
        cairo_close_path (cr);
        cairo_move_to (cr, 13.5, 1.5);
        cairo_rel_line_to (cr, 0, 5);
        cairo_rel_line_to (cr, 5, 0);
        cairo_move_to (cr, 4, 10);
        cairo_line_to (cr, 16, 22);
        cairo_move_to (cr, 4, 22);
        cairo_line_to (cr, 16, 10);
        cairo_stroke (cr);
        cairo_restore (cr);
      }
    const bool selected = std::ranges::any_of (
        marker.versions,
        [&] (auto id) { return browse.selection ().contains (id); });
    if (moving || selected)
      cairo_set_source_rgba (cr, 1, 1, 1, 238. / 255);
    else
      cairo_set_source_rgba (cr, 0, 0, 0, 170. / 255);
    cairo_set_line_width (cr, border);
    cairo_rectangle (cr, x + border * .5, y - border * .5, w + border,
                     h + border);
    cairo_stroke (cr);
    cairo_set_source_rgba (cr, 0, 0, 0, 170. / 255);
    cairo_move_to (cr, x + .2 * pointer_height, bottom);
    cairo_line_to (cr, x, bottom + pointer_height);
    cairo_line_to (cr, x + .7 * pointer_height, bottom);
    cairo_fill (cr);
    const auto &count = counts.at (moving ? drag->targets.versions.size ()
                                          : marker.versions.size ());
    cairo_rectangle (cr, x + border, bottom - border - count.height,
                     count.width, count.height);
    cairo_set_source_rgb (cr, 0, 0, 0);
    cairo_fill (cr);
    if (marker.same_location || moving)
      cairo_set_source_rgb (cr, 1, 1, 1);
    else
      cairo_set_source_rgb (cr, 1, .85, 0);
    cairo_set_font_size (cr, 12);
    cairo_move_to (cr, x + border + count.bearing, bottom - border - 1);
    cairo_show_text (cr, count.text.c_str ());
    cairo_destroy (cr);
  }

  static void
  caption (cairo_t *cr, const char *text, double x, double y, double align)
  {
    cairo_text_extents_t extents;
    cairo_text_extents (cr, text, &extents);
    cairo_move_to (cr, x - extents.width * align, y);
    cairo_text_path (cr, text);
    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_set_line_width (cr, 2);
    cairo_stroke_preserve (cr);
    cairo_set_source_rgb (cr, 0, 0, 0);
    cairo_fill (cr);
  }

  void
  draw_controls (cairo_t *cr) const
  {
    constexpr double pi = std::numbers::pi;
    cairo_save (cr);
    cairo_set_line_width (cr, 1);
    for (int shift : { 4, 0 })
      {
        cairo_new_sub_path (cr);
        cairo_arc (cr, 41 + shift, 41 + shift, 30, 0, 2 * pi);
        cairo_new_sub_path (cr);
        cairo_arc (cr, 56 + shift, 93 + shift, 15, -pi * .5, pi * .5);
        cairo_arc (cr, 26 + shift, 93 + shift, 15, pi * .5, pi * 1.5);
        cairo_close_path (cr);
        if (shift)
          {
            cairo_set_source_rgba (cr, 0, 0, 0, .2);
            cairo_fill (cr);
          }
        else
          {
            cairo_set_source_rgb (cr, .8, .8, .8);
            cairo_fill_preserve (cr);
            cairo_set_source_rgb (cr, 0, 0, 0);
            cairo_stroke (cr);
          }
      }
    for (int x : { 26, 56 })
      {
        cairo_move_to (cr, x - 10, 93);
        cairo_rel_line_to (cr, 20, 0);
      }
    cairo_move_to (cr, 56, 83);
    cairo_rel_line_to (cr, 0, 20);
    cairo_translate (cr, 41, 41);
    for (int side = 0; side < 4; ++side)
      {
        cairo_move_to (cr, -7, -17);
        cairo_line_to (cr, 0, -24);
        cairo_line_to (cr, 7, -17);
        cairo_rotate (cr, pi * .5);
      }
    cairo_stroke (cr);
    cairo_restore (cr);

    cairo_select_font_face (cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                            CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size (cr, 12);
    const auto coordinates
        = [] (double value, const char *directions, int places)
      {
        const auto minutes = std::lround (std::abs (value) * 60000);
        return std::format ("{} {:0{}}° {:06.3f}'", directions[value < 0],
                            minutes / 60000, places,
                            (minutes % 60000) / 1000.);
      };
    caption (cr, coordinates (view.center.latitude, "NS", 2).c_str (),
             view.width - 18, view.height - 30, 1);
    caption (cr, coordinates (view.center.longitude, "EW", 3).c_str (),
             view.width - 18, view.height - 16, 1);
    const double meters = 40075017.
                          * std::cos (view.center.latitude * pi / 180)
                          / (256 * std::exp2 (view.zoom));
    const int y = view.height - 25;
    const auto scale = [&] (double units, const char *name, int side)
      {
        const double magnitude
            = std::pow (10., std::floor (std::log10 (100 * units)));
        const auto value = magnitude
                           * (5 * magnitude <= 100 * units   ? 5
                              : 2 * magnitude <= 100 * units ? 2
                                                             : 1);
        const double length = std::round (value / units);
        cairo_move_to (cr, 12, y + side * 9);
        cairo_line_to (cr, 12, y);
        cairo_rel_line_to (cr, length, 0);
        cairo_rel_line_to (cr, 0, side * 9);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_set_line_width (cr, 4);
        cairo_stroke_preserve (cr);
        cairo_set_source_rgb (cr, 0, 0, 0);
        cairo_set_line_width (cr, 2);
        cairo_stroke (cr);
        caption (cr, std::format ("{:g} {}", value, name).c_str (), 16,
                 y + (side < 0 ? -3 : 13), 0);
      };
    if (meters >= 10)
      scale (meters / 1000., _ ("km"), -1);
    else
      scale (meters, _ ("m"), -1);
    if (meters * 100 >= 1609.344)
      scale (meters / 1609.344, _ ("mi"), 1);
    else
      scale (meters / .9144, _ ("yd"), 1);
  }

  void
  draw (GtkSnapshot *snapshot, int w, int h) const
  {
    const auto area = GRAPHENE_RECT_INIT (0, 0, float (w), float (h));
    auto *cr = gtk_snapshot_append_cairo (snapshot, &area);
    cairo_set_source_rgb (cr, .14, .17, .19);
    cairo_paint (cr);
    for (const auto &tile : view.tiles ())
      {
        const auto xy = tile.corner;
        auto it = tiles.images.find (tile.id);
        if (it != tiles.images.end () && it->second)
          _draw (snapshot, it->second, xy.x, xy.y, tile.side);
        else
          {
            cairo_set_source_rgb (cr, .18, .23, .25);
            cairo_rectangle (cr, xy.x, xy.y, tile.side, tile.side);
            cairo_fill_preserve (cr);
            cairo_set_source_rgb (cr, .29, .36, .38);
            cairo_set_line_width (cr, 1);
            cairo_stroke (cr);
            cairo_move_to (cr, xy.x + 8, xy.y + 16);
            const auto label = std::to_string (tile.id.zoom) + "/"
                               + std::to_string (tile.id.x) + "/"
                               + std::to_string (tile.id.y);
            cairo_show_text (cr, label.c_str ());
          }
      }
    cairo_destroy (cr);
    cr = gtk_snapshot_append_cairo (snapshot, &area);
    if (files::read (all_areas))
      for (std::size_t i = 0; i < areas.size (); ++i)
        if (i != selected)
          outline (cr, areas[i].value, 1);
    cairo_set_line_width (cr, 2);
    cairo_set_source_rgb (cr, .92, .86, .36);
    const bool show = files::read (outlines);
    if (location && show)
      {
        cairo_save (cr);
        if (!search_track.empty ())
          draw_path (cr, search_track, false);
        else if (!pin && location->marker == geo::place_marker::pin)
          _draw_pin (cr, view.project (location->outline.front ()));
        else if (draft && !draft->name.empty () && location->search)
          draw_path (cr, draft->vertices, true);
        cairo_restore (cr);
      }
    if (drag && drag->boundary && !drag->area)
      outline (cr, *drag->boundary);
    else if (draft
             && (draft->name.empty ()
                 || (show && location && !location->search)))
      outline (cr, *draft);
    if (pin || (location && !location->search))
      {
        const auto xy = view.project (pin ? *pin : location->center);
        cairo_arc (cr, xy.x, xy.y, 7, 0, 2 * std::numbers::pi);
        cairo_stroke (cr);
      }
    cairo_set_source_rgb (cr, .38, .72, .99);
    for (const auto &part : tagging.segments ())
      {
        if (!part.enabled)
          continue;
        std::optional<double> last;
        for (const auto &sample : part.samples)
          {
            const auto p = view.project (sample.gps);
            if (!last || std::abs (*last - p.x) > 128 * std::exp2 (view.zoom))
              cairo_move_to (cr, p.x, p.y);
            else
              cairo_line_to (cr, p.x, p.y);
            last = p.x;
          }
        cairo_stroke (cr);
      }
    cairo_destroy (cr);
    const geo::marker *moving = nullptr;
    for (const auto &marker : markers)
      {
        if (drag && drag->action == tool::navigate && !drag->area
            && drag->marker
            && drag->targets.versions.front () == marker.versions.front ())
          {
            moving = &marker;
            if (drag->targets.versions.size () == marker.versions.size ())
              continue;
          }
        draw_marker (snapshot, marker);
      }
    if (moving)
      draw_marker (snapshot, *moving, true);
    cr = gtk_snapshot_append_cairo (snapshot, &area);
    if (const auto *area = current_area ())
      outline (cr,
               drag && drag->area && drag->boundary ? *drag->boundary
                                                    : area->value,
               2);
    if (drag && drag->marker && drag->action != tool::navigate)
      {
        const auto xy = *drag->marker;
        cairo_set_source_rgba (cr, 1, .66, .2, .8);
        cairo_arc (cr, xy.x, xy.y, 10, 0, 2 * std::numbers::pi);
        cairo_fill (cr);
      }
    if (files::read (overlays))
      draw_controls (cr);
    if (std::holds_alternative<geo::openstreetmap> (source))
      caption (cr, "© OpenStreetMap contributors", w * .5, h - 10, .5);
    cairo_destroy (cr);
  }
};

map_view::map_view (catalog_store &store, edit_events &events,
                    browse_session &browse, work_queue &workers,
                    thumb_table::loader load, catalog_history &history,
                    geotagging &tagging, settings_store &preferences,
                    std::function<void ()> reveal,
                    std::function<void (version_id)> open)
    : data (std::make_shared<state> (
          store, events, browse, workers, std::move (load), history, tagging,
          preferences, std::move (reveal), std::move (open)))
{
  data->attach ();
}

map_view::~map_view () = default;
GtkWidget *
map_view::widget () const
{
  return canvas ();
}
GtkWidget *
map_view::status () const
{
  return GTK_WIDGET (data->status.get ());
}
GtkWidget *
map_view::locations_panel () const
{
  return data->locations_panel.get ();
}
GtkWidget *
map_view::settings_panel () const
{
  return data->settings_panel.get ();
}
void
map_view::bind_filmstrip (thumb_table &table, GtkWidget *area)
{
  data->strip = area;
  table.observe (data->action (
      [] (state &s)
        {
          if (auto id = s.browse.anchor ();
              id && s.browse.selection ().contains (*id))
            s.center (*id);
        }));
}
void
map_view::center (version_id id)
{
  data->center (id);
}
void
map_view::pan (int dx, int dy)
{
  data->view.pan (dx, dy);
  data->update ();
}
void
map_view::choose_markers ()
{
  if (data->chooser)
    return;
  data->cancel_drag ();
  // the sidebar control can be unmounted, even while its shortcut is active
  auto *popup = GTK_POPOVER (gtk_popover_new ());
  data->chooser = popup;
  gtk_widget_set_parent (GTK_WIDGET (popup), canvas ());
  gtk_popover_set_has_arrow (popup, false);
  gtk_widget_add_css_class (GTK_WIDGET (popup), "map-marker-choices");
  auto *body = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 16);
  gtk_popover_set_child (popup, body);
  auto *title = gtk_label_new (_ (marker_mode.label));
  gtk_widget_set_valign (title, GTK_ALIGN_START);
  gtk_box_append (GTK_BOX (body), title);
  auto *list = GTK_LIST_BOX (gtk_list_box_new ());
  gtk_box_append (GTK_BOX (body), GTK_WIDGET (list));
  for (const auto &choice : marker_mode.choices)
    {
      auto *label = GTK_LABEL (gtk_label_new (_ (choice.label)));
      gtk_label_set_xalign (label, 1);
      gtk_label_set_width_chars (label, 12);
      gtk_list_box_append (list, GTK_WIDGET (label));
    }
  auto *active
      = gtk_list_box_get_row_at_index (list, files::read (data->style));
  gtk_list_box_select_row (list, active);
  gtk::on (
      list, "row-activated",
      [weak = std::weak_ptr (data), popup] (GtkListBox *, GtkListBoxRow *row)
        {
          if (auto s = weak.lock ())
            gtk_drop_down_set_selected (s->style,
                                        gtk_list_box_row_get_index (row));
          gtk_popover_popdown (popup);
        });
  gtk::on (popup, "closed",
           [] (GtkPopover *menu)
             {
               auto *widget = GTK_WIDGET (menu);
               auto *parent = gtk_widget_get_parent (widget);
               if (gtk_widget_get_mapped (parent))
                 gtk_widget_grab_focus (parent);
               gtk_widget_unparent (widget);
             });
  const auto at = data->pointer.value_or (
      screen_point{ data->view.width * .5, data->view.height * .5 });
  const GdkRectangle anchor{ int (at.x), int (at.y), 1, 1 };
  gtk_popover_set_pointing_to (popup, &anchor);
  gtk_popover_popup (popup);
  gtk_widget_grab_focus (GTK_WIDGET (active));
}
void
map_view::toggle_filter ()
{
  gtk_check_button_set_active (data->filtered, !files::read (data->filtered));
}
void
map_view::reset_settings ()
{
  gtk_check_button_set_active (data->overlays, show_osd.initial);
  gtk_check_button_set_active (data->filtered, filter_images.initial);
  gtk_check_button_set_active (data->all_areas, false);
  gtk_check_button_set_active (data->outlines, true);
  gtk_drop_down_set_selected (data->style, marker_mode.initial);
  gtk_spin_button_set_value (data->spacing, group_size.initial);
  gtk_spin_button_set_value (data->minimum, min_images.initial);
  gtk_spin_button_set_value (data->maximum, max_images.initial);
  gtk_spin_button_set_value (data->nodes, outline_nodes.initial);
}
void
map_view::save_settings () const
{
  auto &prefs = data->preferences;
  prefs.set (show_osd, files::read (data->overlays));
  prefs.set (filter_images, files::read (data->filtered));
  prefs.set (marker_mode, int (files::read (data->style)));
  prefs.set (group_size, files::read (data->spacing));
  prefs.set (min_images, files::read (data->minimum));
  prefs.set (max_images, files::read (data->maximum));
  prefs.set (outline_nodes, files::read (data->nodes));
  if (display (files::read (data->style)) != display::none)
    {
      prefs.set (latitude, data->view.center.latitude);
      prefs.set (longitude, data->view.center.longitude);
      prefs.set (map_zoom, int (data->view.zoom));
    }
}
void
map_view::selection_changed ()
{
  data->tagging.refresh ();
  if (data->generation != data->browse.generation ())
    data->update ();
  else
    gtk_widget_queue_draw (data->canvas.get ());
}
panel_instance
map_view::location_panel () const
{
  const auto weak = std::weak_ptr (data);
  return { .widget = data->location_panel.get (),
           .reset = data->action (
               [] (state &s)
                 {
                   s.clear_search ();
                   gtk_editable_set_text (GTK_EDITABLE (s.query), "");
                   s.message ({});
                   s.update ();
                 }),
           .presets = { .kind = "location",
                        .capture =
                            [weak]
                          {
                            if (auto s = weak.lock (); s && s->location)
                              return geo::encode_place (*s->location);
                            return std::string{};
                          },
                        .apply =
                            [weak] (const std::string &text)
                          {
                            if (auto s = weak.lock ())
                              s->apply_location (text);
                          },
                        .can_store =
                            [weak]
                          {
                            const auto s = weak.lock ();
                            return s && s->location.has_value ();
                          } } };
}

GtkWidget *
map_view::canvas () const
{
  return data->canvas.get ();
}
geo::viewport
map_view::viewport () const
{
  return data->view;
}
void
map_view::refresh ()
{
  data->refresh ();
}
void
map_view::set_loader (thumb_table::loader load)
{
  data->thumbs.clear ();
  data->loader = std::move (load);
  data->request ();
  gtk_widget_queue_draw (data->canvas.get ());
}
bool
map_view::busy () const
{
  return data->busy ();
}
void
map_view::local_tiles (std::filesystem::path path)
{
  data->layer (std::move (path));
}
void
map_view::load_track (std::filesystem::path path)
{
  data->read_track (path);
}
}
