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
#include <glib/gi18n.h>
#include <numbers>
#include <utility>

namespace dt
{
namespace
{
using geo::point;
using geo::screen_point;
using texture = gtk::owned<GdkTexture>;
constexpr int marker_size = 56;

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

bool
_ready (const auto &work)
{
  const auto status = work.status ();
  return status != job_status::accepted && status != job_status::running;
}

// only the visible keys of the current provider own tickets. discarding a
// ticket revokes publication even if the worker finishes after cancellation
template <typename Key, typename Result> struct pictures
{
  std::map<Key, texture> images;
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
  count,
  thumbnail,
  none
};

struct gesture_state
{
  geo::viewport start;
  pointer_sample cursor;
  tool action;
  browse_targets targets;
  std::vector<version_id> hit;
  std::optional<geo::region> previous{};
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
  geotagging tagging;
  std::function<void ()> reveal;
  std::vector<geo::marker> markers;
  std::optional<gesture_state> drag;
  std::optional<geo::region> draft;
  std::optional<point> pin;
  std::optional<geo::place> location;
  catalog_history &history;
  geo::tile_layer source;
  pictures<geo::tile_id, std::string> tiles;
  pictures<version_id, thumbnail_result> thumbs;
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
         std::function<void ()> reveal)
      : store (store), events (events), browse (browse), workers (workers),
        loader (std::move (load)), tagging (tagging),
        reveal (std::move (reveal)), history (history)
  {
  }

  ~state ()
  {
    listener.reset ();
    stop ();
    links.clear ();
    unbind_input (canvas.get ());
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

  void
  button (GtkBox *box, const char *title, auto invoke)
  {
    files::button (box, title, action (invoke));
  }

  void
  stop ()
  {
    if (mapped)
      tagging.map ({});
    mapped = false;
    cancel_drag ();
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
            if (ticket.cell.id != id || !browse.current (ticket.cell)
                || ticket.version.id != id
                || ticket.kind != thumbnail_kind::edited
                || ticket.extent < marker_size)
              return texture{};
            return texture (frame_texture (result.frame));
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
        {
          auto id = item.versions.front ();
          if (browse.position (id) && portraits.size () < 100)
            portraits.insert (id);
        }
    thumbs.load (portraits, 2,
                 [&] (version_id id)
                   {
                     auto row = browse.page (*browse.position (id), 1);
                     return workers.submit (
                         [row = std::move (row),
                          load = loader] (std::stop_token stop)
                           { return load (row, marker_size, stop); },
                         arrived.remote ());
                   });
  }

  void
  refresh ()
  {
    if (!mapped)
      return;
    cancel_drag ();
    tagging.refresh ();
    photos = geo::read_photos (store);
    const auto index = files::read (regions);
    std::optional<std::int64_t> selected;
    if (index < areas.size ())
      selected = areas[index].id;
    areas = geo::regions (store);
    auto *names = gtk_string_list_new (nullptr);
    for (const auto &area : areas)
      gtk_string_list_append (names, area.value.name.c_str ());
    gtk_drop_down_set_model (regions, G_LIST_MODEL (names));
    g_object_unref (names);
    if (selected)
      if (auto it
          = std::ranges::find (areas, *selected, &geo::saved_region::id);
          it != areas.end ())
        gtk_drop_down_set_selected (regions, it - areas.begin ());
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
    view.fit (positions);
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
    markers.clear ();
    if (display (files::read (style)) != display::none)
      markers = view.markers (photos, tagging.preview (),
                              files::read (filtered) ? &browse : nullptr,
                              files::read (spacing), files::read (minimum),
                              files::read (maximum));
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
  restore (bool forward)
  {
    if (!(forward ? history.redo () : history.undo ()))
      throw std::invalid_argument (_ ("the photographs changed"));
  }

  void
  cancel_drag ()
  {
    if (!drag)
      return;
    view = drag->start;
    if (drag->action == tool::rectangle || drag->action == tool::ellipse)
      draft = std::move (drag->previous);
    drag.reset ();
    update ();
  }

  void
  select (const std::vector<version_id> &ids, GdkModifierType mods)
  {
    auto mode = mods & GDK_SHIFT_MASK     ? selection_mode::extend
                : mods & GDK_CONTROL_MASK ? selection_mode::toggle
                                          : selection_mode::replace;
    for (auto id : ids)
      if (browse.select ({ browse.generation (), id }, mode))
        mode = selection_mode::toggle;
    tagging.refresh ();
    gtk_widget_queue_draw (canvas.get ());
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

  void
  gesture (drag_phase phase, pointer_sample cursor)
  {
    const screen_point p{ cursor.x, cursor.y };
    if (phase == drag_phase::begin)
      {
        gtk_widget_grab_focus (canvas.get ());
        drag.emplace (gesture_state{ view,
                                     cursor,
                                     tool (files::read (mode)),
                                     { browse.generation (), {} },
                                     {} });
        if (drag->action == tool::position)
          drag->targets = browse.freeze ();
        else if (drag->action == tool::rectangle
                 || drag->action == tool::ellipse)
          drag->previous = std::exchange (draft, {});
        else if (drag->action == tool::navigate)
          for (auto it = markers.rbegin (); it != markers.rend (); ++it)
            if (std::hypot (it->position.x - p.x, it->position.y - p.y) < 15)
              {
                drag->hit = it->versions;
                if (cursor.modifiers == GDK_SHIFT_MASK)
                  drag->targets.versions = drag->hit;
                else
                  drag->targets.versions = { drag->hit.front () };
                break;
              }
        return;
      }
    if (!drag)
      return;
    const double dx = p.x - drag->cursor.x, dy = p.y - drag->cursor.y;
    const bool moved = std::hypot (dx, dy) >= 4;
    const bool pan = drag->action == tool::navigate && drag->hit.empty ();
    const bool outside
        = p.x < 0 || p.y < 0 || p.x >= view.width || p.y >= view.height;
    if (phase == drag_phase::cancel
        || drag->targets.generation != browse.generation ()
        || (phase == drag_phase::end && !pan && outside
            && (!moved || drag->hit.empty () || !over_strip (p))))
      {
        cancel_drag ();
        return;
      }
    if (pan)
      {
        view = drag->start;
        view.pan (dx, dy);
      }
    else if (drag->action == tool::rectangle || drag->action == tool::ellipse)
      {
        draft = geo::region{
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
        if (gesture->action == tool::navigate && !gesture->hit.empty ()
            && !moved)
          select (gesture->hit, cursor.modifiers);
        // the map accepts moves only. ctrl at drop requests a copy or link
        else if (gesture->action == tool::position
                 || (!gesture->hit.empty ()
                     && !(cursor.modifiers & GDK_CONTROL_MASK)))
          place (gesture->targets,
                 outside ? std::nullopt : std::optional (view.unproject (p)));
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
    location = entry;
    draft.reset ();
    pin.reset ();
    if (entry.outline.size () >= 3
        && entry.outline.size () <= std::size_t (files::read (nodes)))
      {
        draft = geo::region{ entry.name, geo::shape::polygon, entry.outline };
        view.fit (entry.outline);
      }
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

  std::string
  capture_location () const
  {
    if (!location)
      return {};
    GVariantBuilder points;
    g_variant_builder_init (&points, G_VARIANT_TYPE ("as"));
    for (const auto point : location->outline)
      g_variant_builder_add (&points, "s", geo::encode (point).c_str ());
    g_autoptr (GVariant) value = g_variant_ref_sink (
        g_variant_new ("(ssas)", location->name.c_str (),
                       geo::encode (location->center).c_str (), &points));
    g_autofree char *text = g_variant_print (value, false);
    return text;
  }

  void
  apply_location (const std::string &text)
  {
    g_autoptr (GVariant) value
        = g_variant_parse (G_VARIANT_TYPE ("(ssas)"), text.data (),
                           text.data () + text.size (), nullptr, nullptr);
    if (!value)
      throw std::invalid_argument (_ ("invalid location preset"));
    const char *name, *center;
    g_autoptr (GVariantIter) points = nullptr;
    g_variant_get (value, "(&s&sas)", &name, &center, &points);
    geo::place entry{ name, geo::parse_point (center), {} };
    const char *point;
    while (g_variant_iter_next (points, "&s", &point))
      entry.outline.push_back (geo::parse_point (point));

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
        search = workers.submit ([name] (std::stop_token stop)
                                   { return geo::search_places (name, stop); },
                                 arrived.remote ());
        if (!search)
          throw std::runtime_error (_ ("cannot start place search"));
        return;
      }
    show_results (
        std::array{ geo::place{ geo::encode (center), center, {} } });
    message ({});
  }

  geo::saved_region
  selected_area () const
  {
    const auto index = files::read (regions);
    if (index >= areas.size ())
      throw std::invalid_argument (_ ("choose a saved location"));
    return areas[index];
  }

  void
  save_area (bool replace)
  {
    auto previous = replace ? std::optional{ selected_area () } : std::nullopt;
    if (!draft && !previous)
      throw std::invalid_argument (_ ("draw a boundary first"));
    auto area = draft ? *draft : previous->value;
    area.name = files::read (region_name);
    auto saved = geo::save_region (store, events, std::move (area), previous);
    history.record (geo::region_change{
        saved.id, previous ? std::optional (previous->value) : std::nullopt,
        saved.value });
    draft.reset ();
    auto it = std::ranges::find (areas, saved.id, &geo::saved_region::id);
    gtk_drop_down_set_selected (regions, it - areas.begin ());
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
    auto *bar = _row (box);
    button (bar, _ ("go to"),
            [] (state &s)
              {
                const auto area = s.selected_area ();
                gtk_editable_set_text (GTK_EDITABLE (s.region_name),
                                       area.value.name.c_str ());
                s.draft.reset ();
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
                s.select (ids, GdkModifierType{});
              });
    button (box, _ ("filter"),
            [] (state &s)
              {
                auto query = s.browse.filter ();
                const auto id = s.selected_area ().id;
                query.region = query.region == id ? 0 : id;
                s.browse.refresh (s.store, query);
                s.refresh ();
              });
    region_name = files::text (box, _ ("location name"), {});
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
                s.draft.reset ();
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
    button (bar, _ ("undo"), [] (state &s) { s.restore (false); });
    button (box, _ ("place selection at map center"),
            [] (state &s) { s.place (s.browse.freeze (), s.view.center); });
    overlays = option (_ ("show map coordinates"), true);
    filtered = option (_ ("only show current collection"), true);
    all_areas = option (_ ("show all locations"), true);
    outlines = option (_ ("show search outline"), true);
    style = files::choice (box, _ ("photo markers"),
                           { _ ("count"), _ ("thumbnail"), _ ("none") }, 0);
    spacing = files::number (box, _ ("group size in pixels"), 1, 100, 25);
    minimum = files::number (box, _ ("minimum group"), 1, 10, 1);
    maximum = files::number (box, _ ("maximum markers"), 10, 100000, 100);
    nodes
        = files::number (box, _ ("maximum outline points"), 3, 100000, 10000);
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
    for (auto *control : { style, regions })
      files::changed (control,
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
    if (key == GDK_KEY_z && mods == GDK_CONTROL_MASK)
      restore (false);
    else if (key == GDK_KEY_y && mods == GDK_CONTROL_MASK)
      restore (true);
    else if (key == GDK_KEY_s && mods == GDK_CONTROL_MASK)
      gtk_check_button_set_active (filtered, !files::read (filtered));
    else if (key == GDK_KEY_s && mods == GDK_SHIFT_MASK)
      gtk_drop_down_set_selected (style, (files::read (style) + 1) % 3);
    else if (key == GDK_KEY_plus || key == GDK_KEY_KP_Add
             || key == GDK_KEY_equal)
      zoom (1);
    else if (key == GDK_KEY_minus || key == GDK_KEY_KP_Subtract)
      zoom (-1);
    else if (key == GDK_KEY_Home)
      fit (framing::all);
    else if (key == GDK_KEY_Left)
      view.pan (50, 0);
    else if (key == GDK_KEY_Right)
      view.pan (-50, 0);
    else if (key == GDK_KEY_Up)
      view.pan (0, 50);
    else if (key == GDK_KEY_Down)
      view.pan (0, -50);
    else if (key == GDK_KEY_Escape)
      {
        draft.reset ();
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
          .secondary =
              [this] (pointer_sample p)
            {
              auto targets = browse.freeze ();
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
              if (drag)
                return false;
              view.zoom_at (
                  { p.x, p.y },
                  -dy * (p.unit == GDK_SCROLL_UNIT_WHEEL ? .5 : .01));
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
            } });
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
  outline (cairo_t *cr, const geo::region &area) const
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
    cairo_stroke (cr);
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
    cairo_set_line_width (cr, 2);
    cairo_set_source_rgb (cr, .3, .92, .85);
    for (std::size_t i = 0; i < areas.size (); ++i)
      if (files::read (all_areas) || files::read (regions) == i)
        outline (cr, areas[i].value);
    cairo_set_source_rgb (cr, .92, .86, .36);
    if (draft && (draft->name.empty () || files::read (outlines)))
      outline (cr, *draft);
    if (pin || location)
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
    for (const auto &marker : markers)
      if (const auto it = thumbs.images.find (marker.versions.front ());
          it != thumbs.images.end () && it->second)
        _draw (snapshot, it->second, marker.position.x - marker_size * .5,
               marker.position.y - marker_size - 8, marker_size);
    cr = gtk_snapshot_append_cairo (snapshot, &area);
    for (const auto &marker : markers)
      {
        const auto p = marker.position;
        const auto selected = std::ranges::any_of (
            marker.versions,
            [&] (auto id) { return browse.selection ().contains (id); });
        if (selected)
          cairo_set_source_rgb (cr, 1, .66, .20);
        else
          cairo_set_source_rgb (cr, .86, .90, .94);
        cairo_arc (cr, p.x, p.y, 12, 0, 2 * std::numbers::pi);
        cairo_fill (cr);
        cairo_set_source_rgb (cr, .08, .10, .13);
        const auto text = std::to_string (marker.versions.size ());
        cairo_text_extents_t extents;
        cairo_text_extents (cr, text.c_str (), &extents);
        cairo_move_to (cr, p.x - extents.width * .5,
                       p.y + extents.height * .5);
        cairo_show_text (cr, text.c_str ());
      }
    const auto caption = [&] (const char *text, double y)
      {
        cairo_text_extents_t extents;
        cairo_text_extents (cr, text, &extents);
        cairo_set_source_rgba (cr, 0, 0, 0, .72);
        cairo_rectangle (cr, 4, y - 15, extents.width + 16, 21);
        cairo_fill (cr);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_move_to (cr, 12, y);
        cairo_show_text (cr, text);
      };
    if (drag && drag->marker)
      {
        const auto xy = *drag->marker;
        cairo_set_source_rgba (cr, 1, .66, .2, .8);
        cairo_arc (cr, xy.x, xy.y, 10, 0, 2 * std::numbers::pi);
        cairo_fill (cr);
      }
    if (files::read (overlays))
      {
        cairo_set_source_rgba (cr, 1, 1, 1, .85);
        cairo_set_line_width (cr, 1.);
        cairo_move_to (cr, view.width * .5 - 7, view.height * .5);
        cairo_rel_line_to (cr, 14, 0);
        cairo_move_to (cr, view.width * .5, view.height * .5 - 7);
        cairo_rel_line_to (cr, 0, 14);
        cairo_stroke (cr);
        g_autofree char *coords
            = g_strdup_printf ("%.5f, %.5f   %.1f×", view.center.latitude,
                               view.center.longitude, view.zoom);
        caption (coords, 21);
      }
    if (std::holds_alternative<geo::openstreetmap> (source))
      caption ("© OpenStreetMap contributors", h - 10);
    cairo_destroy (cr);
  }
};

map_view::map_view (catalog_store &store, edit_events &events,
                    browse_session &browse, work_queue &workers,
                    thumb_table::loader load, catalog_history &history,
                    geotagging &tagging, std::function<void ()> reveal)
    : data (std::make_shared<state> (store, events, browse, workers,
                                     std::move (load), history, tagging,
                                     std::move (reveal)))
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
                            if (auto s = weak.lock ())
                              return s->capture_location ();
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
